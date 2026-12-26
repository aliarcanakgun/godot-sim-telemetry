// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#include "ac_provider.h"
#include "helper.h"
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <cmath>
#include <algorithm>
#include <climits>
#include <windows.h>
#include <map>

using namespace godot;

ACProvider::ACProvider() {
    hMapPhysics = NULL;
    hMapGraphic = NULL;
    hMapStatic = NULL;
    dataPhysics = nullptr;
    dataGraphic = nullptr;
    dataStatic = nullptr;
}

ACProvider::~ACProvider() {
    is_logging = false;
    if (logging_thread.joinable()) {
        logging_thread.join();
    }
    disconnect_provider();
}

bool ACProvider::check_is_active() {
    HANDLE hMapStatic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_static");
    if (hMapStatic) {
        void* map_data = MapViewOfFile(hMapStatic, FILE_MAP_READ, 0, 0, 60);
        if (map_data) {
            String smVersion = wchar_to_gdstring((const wchar_t*)map_data, 15);
            UnmapViewOfFile(map_data);
            CloseHandle(hMapStatic);
            if (!smVersion.begins_with("1.7")) return false; // can be improved
            
            HANDLE hMapGraphic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_graphics");
            if (hMapGraphic) {
                void* graphic_data = MapViewOfFile(hMapGraphic, FILE_MAP_READ, 0, 0, sizeof(AC_SPageGraphic));
                if (graphic_data) {
                    AC_STATUS status = ((AC_SPageGraphic*)graphic_data)->status;
                    UnmapViewOfFile(graphic_data);
                    CloseHandle(hMapGraphic);
                    return status != AC_OFF;
                }
                CloseHandle(hMapGraphic);
            }
            return false;
        }
        CloseHandle(hMapStatic);
    }
    return false;
}

String ACProvider::connect_provider() {
    is_connected_flag = false;

    if (dataPhysics) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; }
    if (dataGraphic) { UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; }
    if (hMapPhysics) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; }
    if (hMapGraphic) { CloseHandle(hMapGraphic); hMapGraphic = nullptr; }

    hMapPhysics = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_physics");
    if (hMapPhysics == NULL) return "Physics Map Error";

    dataPhysics = (AC_SPagePhysics*)MapViewOfFile(hMapPhysics, FILE_MAP_READ, 0, 0, sizeof(AC_SPagePhysics));
    if (dataPhysics == nullptr) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; return "Physics MapViewOfFile failed"; }

    hMapGraphic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_graphics");
    if (hMapGraphic == NULL) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr; return "Graphic Map Error"; }
    
    dataGraphic = (AC_SPageGraphic*)MapViewOfFile(hMapGraphic, FILE_MAP_READ, 0, 0, sizeof(AC_SPageGraphic));
    if (dataGraphic == nullptr) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        CloseHandle(hMapGraphic); hMapGraphic = nullptr; return "Graphic MapViewOfFile failed";
    }

    hMapStatic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_static");
    if (hMapStatic == NULL) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; CloseHandle(hMapGraphic); hMapGraphic = nullptr; return "Static Map Error";
    }
    
    dataStatic = (AC_SPageStatic*)MapViewOfFile(hMapStatic, FILE_MAP_READ, 0, 0, sizeof(AC_SPageStatic));
    if (dataStatic == nullptr) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; CloseHandle(hMapGraphic); hMapGraphic = nullptr;
        CloseHandle(hMapStatic); hMapStatic = nullptr; return "Static MapViewOfFile failed";
    }

    is_connected_flag = true;
    return "";
}

void ACProvider::disconnect_provider() {
    stop_capture();
    is_connected_flag = false;
    if (dataPhysics) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; }
    if (dataGraphic) { UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; }
    if (dataStatic) { UnmapViewOfFile(dataStatic); dataStatic = nullptr; }
    if (hMapPhysics) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; }
    if (hMapGraphic) { CloseHandle(hMapGraphic); hMapGraphic = nullptr; }
    if (hMapStatic) { CloseHandle(hMapStatic); hMapStatic = nullptr; }
}

void ACProvider::update() {
    if (!is_connected_flag) return;
    if (game_disconnected.load()) {
        game_disconnected.store(false);
        if (is_connected_flag) {
            stop_capture(session_output_file_path);
            is_connected_flag = false;
        }
        return;
    }
    if (!dataPhysics || !dataGraphic) {
        if (is_connected_flag) {
            is_connected_flag = false;
            stop_capture(session_output_file_path);
        }
    }
}

void ACProvider::set_auto_save_callback(std::function<void(godot::String)> callback) {
    auto_save_callback = callback;
}

void ACProvider::set_live_lap_completed_callback(std::function<void(int)> callback) {
    live_lap_completed_callback = callback;
}

void ACProvider::set_live_session_reset_callback(std::function<void(int64_t)> callback) {
    live_session_reset_callback = callback;
}

String ACProvider::start_capture(const String& output_file_path, bool p_save_to_disk) {
    if (p_save_to_disk && output_file_path.is_empty()) return "Output file path is empty.";
    if (is_logging) return "Already logging.";
    session_output_file_path = output_file_path;
    save_to_disk.store(p_save_to_disk);

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        session_type_counts.clear();
        sessions_data.clear();
        live_session_gen.fetch_add(1);
    }
    {
        std::lock_guard<std::mutex> slock(live_summary_mutex);
        live_summaries_gen = -1;
        live_lap_summaries.clear();
        live_sector_positions_norm = Dictionary();
        live_sector_positions_m = Dictionary();
    }

    last_lap_count = 0;
    last_physics_packet_id = -1;
    last_i_current_time = 0;
    last_recorded_meter = -1.0;
    game_disconnected.store(false);
    is_logging = true;

    logging_thread = std::thread(&ACProvider::logging_loop, this);
    return "";
}

String ACProvider::promote_to_disk(const String& output_file_path) {
    if (!is_connected_flag) return "AC is not connected.";
    if (!is_logging) return "Telemetry is not working.";
    if (output_file_path.is_empty()) return "Output file path is empty.";

    std::lock_guard<std::mutex> lock(data_mutex);
    if (save_to_disk.load()) return "";
    session_output_file_path = output_file_path;
    save_to_disk.store(true);
    return "";
}

String ACProvider::stop_capture(const String& output_file_path) {
    if (!is_connected_flag) return "AC is not connected.";
    if (!is_logging) return "Telemetry is not working.";

    is_logging = false;
    if (logging_thread.joinable()) {
        logging_thread.join();
    }
    
    std::lock_guard<std::mutex> lock(data_mutex);

    if (!save_to_disk.load()) {
        sessions_data.clear();
        live_session_gen.fetch_add(1);
        return "";
    }

    // remove empty/junk laps
    for (auto it = sessions_data.begin(); it != sessions_data.end(); ) {
        if (!(*it) || (*it)->speedKmh.empty() || (*it)->iCurrentTime.empty() || (*it)->timestamp.size() < 10) {
            it = sessions_data.erase(it);
        } else {
            ++it;
        }
    }
    
    if (sessions_data.empty()) return "No valid telemetry data was recorded.";

    String output = output_file_path;
    if (output.is_empty()) output = session_output_file_path;

    int current_count = ++session_type_counts[dataGraphic->session];
    String session_suffix = _get_session_suffix(dataGraphic->session);
    if (current_count > 1) {
        session_suffix += "_" + String::num_int64(current_count);
    }

    String extension = output.get_extension();
    String base_path = output.get_basename();
    String final_path = base_path + session_suffix + "." + extension;

    std::vector<std::shared_ptr<AC_LapDataChannels>> data_to_save = std::move(sessions_data);
    sessions_data.clear();
    live_session_gen.fetch_add(1);
    
    AC_SPageStatic static_copy = *dataStatic;

    double s_spm = samples_per_meter;
    std::thread([this, data_to_save = std::move(data_to_save), static_copy, s_spm, final_path]() mutable {
        this->_flush_sessions_to_disk(std::move(data_to_save), static_copy, s_spm, final_path);
    }).detach();

    return final_path;
}

String ACProvider::_get_session_suffix(int session_enum) {
    switch (session_enum) {
        case AC_UNKNOWN: return "";
        case AC_PRACTICE: return ".prac";
        case AC_QUALIFY: return ".quali";
        case AC_RACE: return ".race";
        case AC_HOTLAP: return ".hl";
        case AC_TIME_ATTACK: return ".ta";
        case AC_DRIFT: return ".drift";
        case AC_DRAG: return ".drag";
        default: return "";
    }
}

void ACProvider::_flush_sessions_to_disk(std::vector<std::shared_ptr<AC_LapDataChannels>> data_to_save, AC_SPageStatic static_data_copy, double save_spm, String path) {
    if (data_to_save.empty()) return;

    String os_path = path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }

    CharString cs = os_path.utf8();
    std::string std_path(cs.get_data(), cs.length());

    TelemetryFile outfile;
    if (!outfile.open_write()) return;

    CharString utf8_signature = save_file_signature.utf8();
    outfile.write(utf8_signature.get_data(), utf8_signature.length());
    if (outfile.fail()) { outfile.close(); return; }

    int64_t session_timestamp = Time::get_singleton()->get_unix_time_from_system();
    outfile.write(&session_timestamp, sizeof(int64_t));
    if (outfile.fail()) { outfile.close(); return; }

    outfile.write(&static_data_copy, sizeof(AC_SPageStatic));
    if (outfile.fail()) { outfile.close(); return; }

    outfile.write(&save_spm, sizeof(double));

    uint64_t total_laps = data_to_save.size();
    outfile.write(&total_laps, sizeof(total_laps));

    uint64_t offsets_pos = outfile.tellp();
    std::vector<uint64_t> lap_offsets(total_laps, 0);
    outfile.write(lap_offsets.data(), total_laps * sizeof(uint64_t));

    for (uint64_t idx = 0; idx < data_to_save.size(); ++idx) {
        lap_offsets[idx] = outfile.tellp();
        if (data_to_save[idx]) {
            data_to_save[idx]->write_to_stream(outfile);
            data_to_save[idx].reset();
        }
    }
    std::vector<std::shared_ptr<AC_LapDataChannels>>().swap(data_to_save);

    outfile.seekp(offsets_pos);
    outfile.write(lap_offsets.data(), total_laps * sizeof(uint64_t));

    outfile.close_and_save(os_path, compression_method == COMPRESSION_ZSTD);
}

bool ACProvider::is_logging_active() const {
    return is_logging.load();
}

int ACProvider::get_provider_status() const {
    if (!dataGraphic) return 0;
    return dataGraphic->status;
}

void ACProvider::apply_math_conversions_in_place(AC_LapDataChannels& lap) {
    // transform vectors for godot dict arrays
    
    // pct
    for (size_t i=0; i<lap.gas.size(); ++i) lap.gas[i] *= 100.0f;
    for (size_t i=0; i<lap.brake.size(); ++i) lap.brake[i] *= 100.0f;
    for (size_t i=0; i<lap.steerAngle.size(); ++i) lap.steerAngle[i] *= 100.0f;
    for (size_t i=0; i<lap.tc.size(); ++i) lap.tc[i] *= 100.0f;
    for (size_t i=0; i<lap.abs.size(); ++i) lap.abs[i] *= 100.0f;
    for (size_t i=0; i<lap.kersCharge.size(); ++i) lap.kersCharge[i] *= 100.0f;
    for (size_t i=0; i<lap.kersInput.size(); ++i) lap.kersInput[i] *= 100.0f;
    for (size_t i=0; i<lap.brakeBias.size(); ++i) lap.brakeBias[i] *= 100.0f;
    for (size_t i=0; i<lap.clutch.size(); ++i) lap.clutch[i] = (1.0f - lap.clutch[i]) * 100.0f;

    // offset
    for (size_t i=0; i<lap.gear.size(); ++i) lap.gear[i] -= 1;
    
    // rad to deg
    auto to_deg = [](std::vector<float>& v) { for (size_t i=0; i<v.size(); ++i) v[i] *= 57.29578f; };
    to_deg(lap.camberRAD_fl); to_deg(lap.camberRAD_fr); to_deg(lap.camberRAD_rl); to_deg(lap.camberRAD_rr);
    to_deg(lap.heading); to_deg(lap.pitch); to_deg(lap.roll);
    to_deg(lap.localAngularVel_x); to_deg(lap.localAngularVel_y); to_deg(lap.localAngularVel_z);
    
    // m to mm
    auto to_mm = [](std::vector<float>& v) { for (size_t i=0; i<v.size(); ++i) v[i] *= 1000.0f; };
    to_mm(lap.cgHeight); to_mm(lap.rideHeight_f); to_mm(lap.rideHeight_r);
    to_mm(lap.suspensionTravel_fl); to_mm(lap.suspensionTravel_fr); to_mm(lap.suspensionTravel_rl); to_mm(lap.suspensionTravel_rr);
    
    // rad/s to rpm
    auto to_rpm = [](std::vector<float>& v) { for (size_t i=0; i<v.size(); ++i) v[i] *= 9.549297f; };
    to_rpm(lap.wheelAngularSpeed_fl); to_rpm(lap.wheelAngularSpeed_fr); to_rpm(lap.wheelAngularSpeed_rl); to_rpm(lap.wheelAngularSpeed_rr);
}

Dictionary ACProvider::_lap_to_dict(const AC_LapDataChannels& c, const AC_SPageStatic& stat, double spm) {
    Dictionary d;
    if (spm <= 0.0) spm = samples_per_meter;
    // map vectors to godot packed arrays
    d["timestamp"] = to_float_array(c.timestamp);
    d["packetId_graphic"] = to_int_array(c.packetId_graphic);
    d["iCurrentTime"] = to_int_array(c.iCurrentTime);
    d["iLastTime"] = to_int_array(c.iLastTime);
    d["iBestTime"] = to_int_array(c.iBestTime);
    d["normalizedCarPosition"] = to_float_array(c.normalizedCarPosition);
    d["distanceTraveled"] = to_float_array(c.distanceTraveled);
    d["replayTimeMultiplier"] = to_float_array(c.replayTimeMultiplier);
    d["numberOfLaps"] = to_int_array(c.numberOfLaps);
    d["completedLaps"] = to_int_array(c.completedLaps);
    
    d["currentTime"] = to_string_array(c.currentTime);
    d["lastTime"] = to_string_array(c.lastTime);
    d["bestTime"] = to_string_array(c.bestTime);
    d["split"] = to_string_array(c.split);
    d["tyreCompound"] = to_string_array(c.tyreCompound);

    d["packetId_physics"] = to_int_array(c.packetId_physics);
    d["gas"] = to_float_array(c.gas); // already converted
    d["brake"] = to_float_array(c.brake); // already converted
    d["fuel"] = to_float_array(c.fuel);
    d["gear"] = to_int_array(c.gear); // already converted
    d["rpms"] = to_int_array(c.rpms);
    d["steerAngle"] = to_float_array(c.steerAngle); // already converted
    
    int derivative_smoothing_window = std::max(3, (int)(5.0 * spm));
    if (derivative_smoothing_window % 2 == 0) derivative_smoothing_window += 1;
    d["steerVelo"] = calc_derivative(c.steerAngle, c.iCurrentTime, derivative_smoothing_window, 1.0f);
    
    d["speedKmh"] = to_float_array(c.speedKmh);
    d["isAIControlled"] = to_int_array(c.isAIControlled);
    
    // combined gas/brake
    PackedFloat32Array combined_pedals;
    combined_pedals.resize(c.gas.size());
    float* combined_ptr = combined_pedals.ptrw();
    for (size_t i = 0; i < c.gas.size(); i++) {
        combined_ptr[i] = c.gas[i] - c.brake[i];
    }
    d["gasBrakeCombined"] = combined_pedals;

    d["velocity_x"] = to_float_array(c.velocity_x);
    d["velocity_y"] = to_float_array(c.velocity_y);
    d["velocity_z"] = to_float_array(c.velocity_z);
    d["accG_x"] = to_float_array(c.accG_x);
    d["accG_y"] = to_float_array(c.accG_y);
    d["accG_z"] = to_float_array(c.accG_z);

    d["wheelSlip_fl"] = to_float_array(c.wheelSlip_fl); d["wheelSlip_fr"] = to_float_array(c.wheelSlip_fr); d["wheelSlip_rl"] = to_float_array(c.wheelSlip_rl); d["wheelSlip_rr"] = to_float_array(c.wheelSlip_rr);
    d["wheelLoad_fl"] = to_float_array(c.wheelLoad_fl); d["wheelLoad_fr"] = to_float_array(c.wheelLoad_fr); d["wheelLoad_rl"] = to_float_array(c.wheelLoad_rl); d["wheelLoad_rr"] = to_float_array(c.wheelLoad_rr);
    d["wheelsPressure_fl"] = to_float_array(c.wheelsPressure_fl); d["wheelsPressure_fr"] = to_float_array(c.wheelsPressure_fr); d["wheelsPressure_rl"] = to_float_array(c.wheelsPressure_rl); d["wheelsPressure_rr"] = to_float_array(c.wheelsPressure_rr);
    
    d["wheelAngularSpeed_fl"] = to_float_array(c.wheelAngularSpeed_fl); d["wheelAngularSpeed_fr"] = to_float_array(c.wheelAngularSpeed_fr); d["wheelAngularSpeed_rl"] = to_float_array(c.wheelAngularSpeed_rl); d["wheelAngularSpeed_rr"] = to_float_array(c.wheelAngularSpeed_rr);
    d["tyreWear_fl"] = to_float_array(c.tyreWear_fl); d["tyreWear_fr"] = to_float_array(c.tyreWear_fr); d["tyreWear_rl"] = to_float_array(c.tyreWear_rl); d["tyreWear_rr"] = to_float_array(c.tyreWear_rr);
    d["tyreDirtyLevel_fl"] = to_float_array(c.tyreDirtyLevel_fl); d["tyreDirtyLevel_fr"] = to_float_array(c.tyreDirtyLevel_fr); d["tyreDirtyLevel_rl"] = to_float_array(c.tyreDirtyLevel_rl); d["tyreDirtyLevel_rr"] = to_float_array(c.tyreDirtyLevel_rr);
    d["tyreCoreTemperature_fl"] = to_float_array(c.tyreCoreTemperature_fl); d["tyreCoreTemperature_fr"] = to_float_array(c.tyreCoreTemperature_fr); d["tyreCoreTemperature_rl"] = to_float_array(c.tyreCoreTemperature_rl); d["tyreCoreTemperature_rr"] = to_float_array(c.tyreCoreTemperature_rr);
    
    d["camberDEG_fl"] = to_float_array(c.camberRAD_fl); d["camberDEG_fr"] = to_float_array(c.camberRAD_fr); d["camberDEG_rl"] = to_float_array(c.camberRAD_rl); d["camberDEG_rr"] = to_float_array(c.camberRAD_rr);
    d["suspensionTravel_fl"] = to_float_array(c.suspensionTravel_fl); d["suspensionTravel_fr"] = to_float_array(c.suspensionTravel_fr); d["suspensionTravel_rl"] = to_float_array(c.suspensionTravel_rl); d["suspensionTravel_rr"] = to_float_array(c.suspensionTravel_rr);
    
    d["damperVelocity_fl"] = calc_derivative(c.suspensionTravel_fl, c.iCurrentTime, derivative_smoothing_window, 1.0f);
    d["damperVelocity_fr"] = calc_derivative(c.suspensionTravel_fr, c.iCurrentTime, derivative_smoothing_window, 1.0f);
    d["damperVelocity_rl"] = calc_derivative(c.suspensionTravel_rl, c.iCurrentTime, derivative_smoothing_window, 1.0f);
    d["damperVelocity_rr"] = calc_derivative(c.suspensionTravel_rr, c.iCurrentTime, derivative_smoothing_window, 1.0f);

    d["brakeTemp_fl"] = to_float_array(c.brakeTemp_fl); d["brakeTemp_fr"] = to_float_array(c.brakeTemp_fr); d["brakeTemp_rl"] = to_float_array(c.brakeTemp_rl); d["brakeTemp_rr"] = to_float_array(c.brakeTemp_rr);
    d["tyreTempI_fl"] = to_float_array(c.tyreTempI_fl); d["tyreTempI_fr"] = to_float_array(c.tyreTempI_fr); d["tyreTempI_rl"] = to_float_array(c.tyreTempI_rl); d["tyreTempI_rr"] = to_float_array(c.tyreTempI_rr);
    d["tyreTempM_fl"] = to_float_array(c.tyreTempM_fl); d["tyreTempM_fr"] = to_float_array(c.tyreTempM_fr); d["tyreTempM_rl"] = to_float_array(c.tyreTempM_rl); d["tyreTempM_rr"] = to_float_array(c.tyreTempM_rr);
    d["tyreTempO_fl"] = to_float_array(c.tyreTempO_fl); d["tyreTempO_fr"] = to_float_array(c.tyreTempO_fr); d["tyreTempO_rl"] = to_float_array(c.tyreTempO_rl); d["tyreTempO_rr"] = to_float_array(c.tyreTempO_rr);
    
    d["tyreContactPoint_fl_x"] = to_float_array(c.tyreContactPoint_fl_x); d["tyreContactPoint_fl_y"] = to_float_array(c.tyreContactPoint_fl_y); d["tyreContactPoint_fl_z"] = to_float_array(c.tyreContactPoint_fl_z);
    d["tyreContactPoint_fr_x"] = to_float_array(c.tyreContactPoint_fr_x); d["tyreContactPoint_fr_y"] = to_float_array(c.tyreContactPoint_fr_y); d["tyreContactPoint_fr_z"] = to_float_array(c.tyreContactPoint_fr_z);
    d["tyreContactPoint_rl_x"] = to_float_array(c.tyreContactPoint_rl_x); d["tyreContactPoint_rl_y"] = to_float_array(c.tyreContactPoint_rl_y); d["tyreContactPoint_rl_z"] = to_float_array(c.tyreContactPoint_rl_z);
    d["tyreContactPoint_rr_x"] = to_float_array(c.tyreContactPoint_rr_x); d["tyreContactPoint_rr_y"] = to_float_array(c.tyreContactPoint_rr_y); d["tyreContactPoint_rr_z"] = to_float_array(c.tyreContactPoint_rr_z);

    d["tyreContactNormal_fl_x"] = to_float_array(c.tyreContactNormal_fl_x); d["tyreContactNormal_fl_y"] = to_float_array(c.tyreContactNormal_fl_y); d["tyreContactNormal_fl_z"] = to_float_array(c.tyreContactNormal_fl_z);
    d["tyreContactNormal_fr_x"] = to_float_array(c.tyreContactNormal_fr_x); d["tyreContactNormal_fr_y"] = to_float_array(c.tyreContactNormal_fr_y); d["tyreContactNormal_fr_z"] = to_float_array(c.tyreContactNormal_fr_z);
    d["tyreContactNormal_rl_x"] = to_float_array(c.tyreContactNormal_rl_x); d["tyreContactNormal_rl_y"] = to_float_array(c.tyreContactNormal_rl_y); d["tyreContactNormal_rl_z"] = to_float_array(c.tyreContactNormal_rl_z);
    d["tyreContactNormal_rr_x"] = to_float_array(c.tyreContactNormal_rr_x); d["tyreContactNormal_rr_y"] = to_float_array(c.tyreContactNormal_rr_y); d["tyreContactNormal_rr_z"] = to_float_array(c.tyreContactNormal_rr_z);

    d["tyreContactHeading_fl_x"] = to_float_array(c.tyreContactHeading_fl_x); d["tyreContactHeading_fl_y"] = to_float_array(c.tyreContactHeading_fl_y); d["tyreContactHeading_fl_z"] = to_float_array(c.tyreContactHeading_fl_z);
    d["tyreContactHeading_fr_x"] = to_float_array(c.tyreContactHeading_fr_x); d["tyreContactHeading_fr_y"] = to_float_array(c.tyreContactHeading_fr_y); d["tyreContactHeading_fr_z"] = to_float_array(c.tyreContactHeading_fr_z);
    d["tyreContactHeading_rl_x"] = to_float_array(c.tyreContactHeading_rl_x); d["tyreContactHeading_rl_y"] = to_float_array(c.tyreContactHeading_rl_y); d["tyreContactHeading_rl_z"] = to_float_array(c.tyreContactHeading_rl_z);
    d["tyreContactHeading_rr_x"] = to_float_array(c.tyreContactHeading_rr_x); d["tyreContactHeading_rr_y"] = to_float_array(c.tyreContactHeading_rr_y); d["tyreContactHeading_rr_z"] = to_float_array(c.tyreContactHeading_rr_z);

    d["drs"] = to_float_array(c.drs);
    d["tc"] = to_float_array(c.tc);
    d["heading"] = to_float_array(c.heading);
    d["pitch"] = to_float_array(c.pitch);
    d["roll"] = to_float_array(c.roll);
    d["cgHeight"] = to_float_array(c.cgHeight);
    d["pitLimiterOn"] = to_int_array(c.pitLimiterOn);
    d["abs"] = to_float_array(c.abs);
    d["kersCharge"] = to_float_array(c.kersCharge);
    d["kersInput"] = to_float_array(c.kersInput);
    d["autoShifterOn"] = to_int_array(c.autoShifterOn);
    d["rideHeight_f"] = to_float_array(c.rideHeight_f);
    d["rideHeight_r"] = to_float_array(c.rideHeight_r);
    d["turboBoost"] = to_float_array(c.turboBoost);
    d["ballast"] = to_float_array(c.ballast);
    d["airDensity"] = to_float_array(c.airDensity);
    d["airTemp"] = to_float_array(c.airTemp);
    d["roadTemp"] = to_float_array(c.roadTemp);
    d["localAngularVel_x"] = to_float_array(c.localAngularVel_x);
    d["localAngularVel_y"] = to_float_array(c.localAngularVel_y);
    d["localAngularVel_z"] = to_float_array(c.localAngularVel_z);
    d["finalFF"] = to_float_array(c.finalFF);
    d["performanceMeter"] = to_float_array(c.performanceMeter);
    d["engineBrake"] = to_int_array(c.engineBrake);
    d["ersRecoveryLevel"] = to_int_array(c.ersRecoveryLevel);
    d["ersPowerLevel"] = to_int_array(c.ersPowerLevel);
    d["ersHeatCharging"] = to_int_array(c.ersHeatCharging);
    d["ersIsCharging"] = to_int_array(c.ersIsCharging);
    d["kersCurrentKJ"] = to_float_array(c.kersCurrentKJ);
    d["drsAvailable"] = to_int_array(c.drsAvailable);
    d["drsEnabled"] = to_int_array(c.drsEnabled);
    d["clutch"] = to_float_array(c.clutch);
    d["brakeBias"] = to_float_array(c.brakeBias);
    d["localVelocity_x"] = to_float_array(c.localVelocity_x);
    d["localVelocity_y"] = to_float_array(c.localVelocity_y);
    d["localVelocity_z"] = to_float_array(c.localVelocity_z);

    int balance_smooth_win = std::max(3, (int)std::round(2.0 * spm));
    if (balance_smooth_win % 2 == 0) balance_smooth_win += 1;

    PackedFloat32Array slip_fl = calc_tyre_slip_angle(
        c.tyreContactPoint_fl_x, c.tyreContactPoint_fl_y, c.tyreContactPoint_fl_z,
        c.tyreContactNormal_fl_x, c.tyreContactNormal_fl_y, c.tyreContactNormal_fl_z,
        c.tyreContactHeading_fl_x, c.tyreContactHeading_fl_y, c.tyreContactHeading_fl_z,
        c.speedKmh, c.wheelLoad_fl, spm);
    PackedFloat32Array slip_fr = calc_tyre_slip_angle(
        c.tyreContactPoint_fr_x, c.tyreContactPoint_fr_y, c.tyreContactPoint_fr_z,
        c.tyreContactNormal_fr_x, c.tyreContactNormal_fr_y, c.tyreContactNormal_fr_z,
        c.tyreContactHeading_fr_x, c.tyreContactHeading_fr_y, c.tyreContactHeading_fr_z,
        c.speedKmh, c.wheelLoad_fr, spm);
    PackedFloat32Array slip_rl = calc_tyre_slip_angle(
        c.tyreContactPoint_rl_x, c.tyreContactPoint_rl_y, c.tyreContactPoint_rl_z,
        c.tyreContactNormal_rl_x, c.tyreContactNormal_rl_y, c.tyreContactNormal_rl_z,
        c.tyreContactHeading_rl_x, c.tyreContactHeading_rl_y, c.tyreContactHeading_rl_z,
        c.speedKmh, c.wheelLoad_rl, spm);
    PackedFloat32Array slip_rr = calc_tyre_slip_angle(
        c.tyreContactPoint_rr_x, c.tyreContactPoint_rr_y, c.tyreContactPoint_rr_z,
        c.tyreContactNormal_rr_x, c.tyreContactNormal_rr_y, c.tyreContactNormal_rr_z,
        c.tyreContactHeading_rr_x, c.tyreContactHeading_rr_y, c.tyreContactHeading_rr_z,
        c.speedKmh, c.wheelLoad_rr, spm);

    d["slipAngle_FL"] = slip_fl;
    d["slipAngle_FR"] = slip_fr;
    d["slipAngle_RL"] = slip_rl;
    d["slipAngle_RR"] = slip_rr;
    d["chassisSlipAngle"] = calc_chassis_slip_angle(c.localVelocity_x, c.localVelocity_z);
    d["understeerAngle"] = calc_understeer_angle(slip_fl, slip_fr, slip_rl, slip_rr, c.speedKmh, balance_smooth_win);

    const float* radii = stat.tyreRadius;
    if (radii[0] <= 0.05f && dataStatic) radii = dataStatic->tyreRadius;
    PackedFloat32Array sr_fl = calc_tyre_slip_ratio(c.wheelAngularSpeed_fl, c.localVelocity_z, c.wheelLoad_fl, radii[0]);
    PackedFloat32Array sr_fr = calc_tyre_slip_ratio(c.wheelAngularSpeed_fr, c.localVelocity_z, c.wheelLoad_fr, radii[1]);
    PackedFloat32Array sr_rl = calc_tyre_slip_ratio(c.wheelAngularSpeed_rl, c.localVelocity_z, c.wheelLoad_rl, radii[2]);
    PackedFloat32Array sr_rr = calc_tyre_slip_ratio(c.wheelAngularSpeed_rr, c.localVelocity_z, c.wheelLoad_rr, radii[3]);
    d["slipRatio_FL"] = sr_fl;
    d["slipRatio_FR"] = sr_fr;
    d["slipRatio_RL"] = sr_rl;
    d["slipRatio_RR"] = sr_rr;
    d["peakSlipRatio"] = calc_peak_slip_ratio(sr_fl, sr_fr, sr_rl, sr_rr, c.speedKmh);
    
    d["carDamage_0"] = to_float_array(c.carDamage_0);
    d["carDamage_1"] = to_float_array(c.carDamage_1);
    d["carDamage_2"] = to_float_array(c.carDamage_2);
    d["carDamage_3"] = to_float_array(c.carDamage_3);
    d["carDamage_4"] = to_float_array(c.carDamage_4);
    d["numberOfTyresOut"] = to_int_array(c.numberOfTyresOut);

    d["status"] = to_int_array(c.status);
    d["session"] = to_int_array(c.session);
    d["position"] = to_int_array(c.position);
    d["sessionTimeLeft"] = to_float_array(c.sessionTimeLeft);
    d["isInPit"] = to_int_array(c.isInPit);
    d["currentSectorIndex"] = to_int_array(c.currentSectorIndex);
    d["lastSectorTime"] = to_int_array(c.lastSectorTime);
    d["carCoordinates_x"] = to_float_array(c.carCoordinates_x);
    d["carCoordinates_y"] = to_float_array(c.carCoordinates_y);
    d["carCoordinates_z"] = to_float_array(c.carCoordinates_z);
    d["penaltyTime"] = to_float_array(c.penaltyTime);
    d["flag"] = to_int_array(c.flag);
    d["idealLineOn"] = to_int_array(c.idealLineOn);
    d["isInPitLane"] = to_int_array(c.isInPitLane);
    d["surfaceGrip"] = to_float_array(c.surfaceGrip);
    d["mandatoryPitDone"] = to_int_array(c.mandatoryPitDone);
    d["windSpeed"] = to_float_array(c.windSpeed);
    d["windDirection"] = to_float_array(c.windDirection);

    return d;
}

Dictionary ACProvider::get_live_snapshot() {
    if (!is_connected_flag || !dataPhysics || !dataGraphic) {
        return Dictionary();
    }
    // copy last lap to prevent modification
    AC_LapDataChannels lap_copy;
    AC_SPageStatic static_copy{};
    double spm = samples_per_meter;
    {
        std::lock_guard<std::mutex> lock(data_mutex);
        if (sessions_data.empty() || !sessions_data.back()) {
            return Dictionary();
        }
        lap_copy = *sessions_data.back();
        if (dataStatic) static_copy = *dataStatic;
    }

    _unwrap_lap_positions(lap_copy);
    apply_math_conversions_in_place(lap_copy);
    return _lap_to_dict(lap_copy, static_copy, spm);
}

Dictionary ACProvider::get_live_frame() {
    if (!is_connected_flag || !dataPhysics || !dataGraphic) {
        return Dictionary();
    }

    AC_SPagePhysics phys = *dataPhysics;
    AC_SPageGraphic gfx = *dataGraphic;

    Dictionary d;
    d["status"] = (int)gfx.status;
    d["session"] = (int)gfx.session;
    d["flag"] = (int)gfx.flag;
    d["is_in_pit"] = gfx.isInPit != 0;
    d["is_in_pit_lane"] = gfx.isInPitLane != 0;
    d["pit_limiter_on"] = phys.pitLimiterOn != 0;
    d["session_time_left"] = gfx.sessionTimeLeft;

    d["completed_laps"] = gfx.completedLaps;
    d["current_sector"] = gfx.currentSectorIndex;
    d["i_current_time"] = gfx.iCurrentTime;
    d["i_last_time"] = gfx.iLastTime;
    d["i_best_time"] = gfx.iBestTime;
    d["last_sector_time"] = gfx.lastSectorTime;
    d["current_time"] = wchar_to_gdstring(gfx.currentTime, 15);
    d["last_time"] = wchar_to_gdstring(gfx.lastTime, 15);
    d["best_time"] = wchar_to_gdstring(gfx.bestTime, 15);
    d["normalized_car_position"] = gfx.normalizedCarPosition;
    d["car_position"] = Vector3(gfx.carCoordinates[0], gfx.carCoordinates[1], gfx.carCoordinates[2]);
    d["position"] = gfx.position;

    d["speed"] = phys.speedKmh;
    d["rpm"] = phys.rpms;
    d["gear"] = phys.gear - 1;
    d["throttle"] = phys.gas * 100.0f;
    d["brake"] = phys.brake * 100.0f;
    d["clutch"] = (1.0f - phys.clutch) * 100.0f;
    d["steer_angle"] = phys.steerAngle * 100.0f;
    d["fuel"] = phys.fuel;
    d["brake_bias"] = phys.brakeBias * 100.0f;
    d["tc"] = phys.tc * 100.0f;
    d["abs"] = phys.abs * 100.0f;
    d["drs_available"] = phys.drsAvailable != 0;
    d["drs_enabled"] = phys.drsEnabled != 0;

    d["tyre_temp_core"] = Vector4(phys.tyreCoreTemperature[0], phys.tyreCoreTemperature[1], phys.tyreCoreTemperature[2], phys.tyreCoreTemperature[3]);
    d["tyre_temp_i"] = Vector4(phys.tyreTempI[0], phys.tyreTempI[1], phys.tyreTempI[2], phys.tyreTempI[3]);
    d["tyre_temp_m"] = Vector4(phys.tyreTempM[0], phys.tyreTempM[1], phys.tyreTempM[2], phys.tyreTempM[3]);
    d["tyre_temp_o"] = Vector4(phys.tyreTempO[0], phys.tyreTempO[1], phys.tyreTempO[2], phys.tyreTempO[3]);
    d["tyre_pressure"] = Vector4(phys.wheelsPressure[0], phys.wheelsPressure[1], phys.wheelsPressure[2], phys.wheelsPressure[3]);
    d["tyre_wear"] = Vector4(phys.tyreWear[0], phys.tyreWear[1], phys.tyreWear[2], phys.tyreWear[3]);
    d["brake_temp"] = Vector4(phys.brakeTemp[0], phys.brakeTemp[1], phys.brakeTemp[2], phys.brakeTemp[3]);
    d["tyre_compound"] = wchar_to_gdstring(gfx.tyreCompound, 33);

    d["air_temp"] = phys.airTemp;
    d["road_temp"] = phys.roadTemp;
    d["wind_speed"] = gfx.windSpeed;
    d["wind_direction"] = gfx.windDirection;
    d["surface_grip"] = gfx.surfaceGrip;
    d["performance_meter"] = phys.performanceMeter;
    d["number_of_tyres_out"] = phys.numberOfTyresOut;
    d["penalty_time"] = gfx.penaltyTime;

    return d;
}

int ACProvider::get_live_lap_count() {
    std::lock_guard<std::mutex> lock(data_mutex);
    return (int)sessions_data.size();
}

Dictionary ACProvider::get_live_lap_data(int lap_index) {
    if (!is_connected_flag) return Dictionary();

    std::shared_ptr<AC_LapDataChannels> lap_ptr;
    AC_LapDataChannels active_copy;
    bool is_active_lap = false;
    AC_SPageStatic static_copy{};
    double spm = samples_per_meter;

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        if (lap_index < 0 || lap_index >= (int)sessions_data.size() || !sessions_data[lap_index]) {
            return Dictionary();
        }
        if (lap_index < (int)sessions_data.size() - 1) {
            // completed laps are immutable
            lap_ptr = sessions_data[lap_index];
        } else {
            active_copy = *sessions_data[lap_index];
            is_active_lap = true;
        }
        if (dataStatic) static_copy = *dataStatic;
    }

    AC_LapDataChannels work = is_active_lap ? std::move(active_copy) : *lap_ptr;
    if (work.speedKmh.empty()) return Dictionary();

    _unwrap_lap_positions(work);
    apply_math_conversions_in_place(work);
    return _lap_to_dict(work, static_copy, spm);
}

bool ACProvider::_is_windowed_channel(const String& ch) {
    return ch == "steerVelo" ||
           ch == "damperVelocity_fl" || ch == "damperVelocity_fr" || ch == "damperVelocity_rl" || ch == "damperVelocity_rr" ||
           ch == "slipAngle_FL" || ch == "slipAngle_FR" || ch == "slipAngle_RL" || ch == "slipAngle_RR" ||
           ch == "understeerAngle";
}

AC_LapDataChannels ACProvider::_copy_lap_slice(const AC_LapDataChannels& src, size_t start, size_t count, const std::vector<String>& channels) const {
    AC_LapDataChannels out;
    if (channels.empty()) {
        #define COPY_ALL(vec) out.vec = copy_vec_slice(src.vec, start, count)
        COPY_ALL(timestamp); COPY_ALL(packetId_graphic); COPY_ALL(iCurrentTime); COPY_ALL(iLastTime); COPY_ALL(iBestTime);
        COPY_ALL(normalizedCarPosition); COPY_ALL(distanceTraveled); COPY_ALL(replayTimeMultiplier); COPY_ALL(numberOfLaps); COPY_ALL(completedLaps);
        COPY_ALL(currentTime); COPY_ALL(lastTime); COPY_ALL(bestTime); COPY_ALL(split); COPY_ALL(tyreCompound);
        COPY_ALL(packetId_physics); COPY_ALL(gas); COPY_ALL(brake); COPY_ALL(fuel); COPY_ALL(gear); COPY_ALL(rpms);
        COPY_ALL(steerAngle); COPY_ALL(speedKmh); COPY_ALL(isAIControlled);
        COPY_ALL(velocity_x); COPY_ALL(velocity_y); COPY_ALL(velocity_z);
        COPY_ALL(accG_x); COPY_ALL(accG_y); COPY_ALL(accG_z);
        COPY_ALL(wheelSlip_fl); COPY_ALL(wheelSlip_fr); COPY_ALL(wheelSlip_rl); COPY_ALL(wheelSlip_rr);
        COPY_ALL(wheelLoad_fl); COPY_ALL(wheelLoad_fr); COPY_ALL(wheelLoad_rl); COPY_ALL(wheelLoad_rr);
        COPY_ALL(wheelsPressure_fl); COPY_ALL(wheelsPressure_fr); COPY_ALL(wheelsPressure_rl); COPY_ALL(wheelsPressure_rr);
        COPY_ALL(wheelAngularSpeed_fl); COPY_ALL(wheelAngularSpeed_fr); COPY_ALL(wheelAngularSpeed_rl); COPY_ALL(wheelAngularSpeed_rr);
        COPY_ALL(tyreWear_fl); COPY_ALL(tyreWear_fr); COPY_ALL(tyreWear_rl); COPY_ALL(tyreWear_rr);
        COPY_ALL(tyreDirtyLevel_fl); COPY_ALL(tyreDirtyLevel_fr); COPY_ALL(tyreDirtyLevel_rl); COPY_ALL(tyreDirtyLevel_rr);
        COPY_ALL(tyreCoreTemperature_fl); COPY_ALL(tyreCoreTemperature_fr); COPY_ALL(tyreCoreTemperature_rl); COPY_ALL(tyreCoreTemperature_rr);
        COPY_ALL(camberRAD_fl); COPY_ALL(camberRAD_fr); COPY_ALL(camberRAD_rl); COPY_ALL(camberRAD_rr);
        COPY_ALL(suspensionTravel_fl); COPY_ALL(suspensionTravel_fr); COPY_ALL(suspensionTravel_rl); COPY_ALL(suspensionTravel_rr);
        COPY_ALL(brakeTemp_fl); COPY_ALL(brakeTemp_fr); COPY_ALL(brakeTemp_rl); COPY_ALL(brakeTemp_rr);
        COPY_ALL(tyreTempI_fl); COPY_ALL(tyreTempI_fr); COPY_ALL(tyreTempI_rl); COPY_ALL(tyreTempI_rr);
        COPY_ALL(tyreTempM_fl); COPY_ALL(tyreTempM_fr); COPY_ALL(tyreTempM_rl); COPY_ALL(tyreTempM_rr);
        COPY_ALL(tyreTempO_fl); COPY_ALL(tyreTempO_fr); COPY_ALL(tyreTempO_rl); COPY_ALL(tyreTempO_rr);
        COPY_ALL(tyreContactPoint_fl_x); COPY_ALL(tyreContactPoint_fl_y); COPY_ALL(tyreContactPoint_fl_z);
        COPY_ALL(tyreContactPoint_fr_x); COPY_ALL(tyreContactPoint_fr_y); COPY_ALL(tyreContactPoint_fr_z);
        COPY_ALL(tyreContactPoint_rl_x); COPY_ALL(tyreContactPoint_rl_y); COPY_ALL(tyreContactPoint_rl_z);
        COPY_ALL(tyreContactPoint_rr_x); COPY_ALL(tyreContactPoint_rr_y); COPY_ALL(tyreContactPoint_rr_z);
        COPY_ALL(tyreContactNormal_fl_x); COPY_ALL(tyreContactNormal_fl_y); COPY_ALL(tyreContactNormal_fl_z);
        COPY_ALL(tyreContactNormal_fr_x); COPY_ALL(tyreContactNormal_fr_y); COPY_ALL(tyreContactNormal_fr_z);
        COPY_ALL(tyreContactNormal_rl_x); COPY_ALL(tyreContactNormal_rl_y); COPY_ALL(tyreContactNormal_rl_z);
        COPY_ALL(tyreContactNormal_rr_x); COPY_ALL(tyreContactNormal_rr_y); COPY_ALL(tyreContactNormal_rr_z);
        COPY_ALL(tyreContactHeading_fl_x); COPY_ALL(tyreContactHeading_fl_y); COPY_ALL(tyreContactHeading_fl_z);
        COPY_ALL(tyreContactHeading_fr_x); COPY_ALL(tyreContactHeading_fr_y); COPY_ALL(tyreContactHeading_fr_z);
        COPY_ALL(tyreContactHeading_rl_x); COPY_ALL(tyreContactHeading_rl_y); COPY_ALL(tyreContactHeading_rl_z);
        COPY_ALL(tyreContactHeading_rr_x); COPY_ALL(tyreContactHeading_rr_y); COPY_ALL(tyreContactHeading_rr_z);
        COPY_ALL(drs); COPY_ALL(tc); COPY_ALL(heading); COPY_ALL(pitch); COPY_ALL(roll); COPY_ALL(cgHeight);
        COPY_ALL(pitLimiterOn); COPY_ALL(abs); COPY_ALL(kersCharge); COPY_ALL(kersInput); COPY_ALL(autoShifterOn);
        COPY_ALL(rideHeight_f); COPY_ALL(rideHeight_r); COPY_ALL(turboBoost); COPY_ALL(ballast); COPY_ALL(airDensity);
        COPY_ALL(airTemp); COPY_ALL(roadTemp);
        COPY_ALL(localAngularVel_x); COPY_ALL(localAngularVel_y); COPY_ALL(localAngularVel_z);
        COPY_ALL(finalFF); COPY_ALL(performanceMeter); COPY_ALL(engineBrake); COPY_ALL(ersRecoveryLevel);
        COPY_ALL(ersPowerLevel); COPY_ALL(ersHeatCharging); COPY_ALL(ersIsCharging); COPY_ALL(kersCurrentKJ);
        COPY_ALL(drsAvailable); COPY_ALL(drsEnabled); COPY_ALL(clutch); COPY_ALL(brakeBias);
        COPY_ALL(localVelocity_x); COPY_ALL(localVelocity_y); COPY_ALL(localVelocity_z);
        COPY_ALL(carDamage_0); COPY_ALL(carDamage_1); COPY_ALL(carDamage_2); COPY_ALL(carDamage_3); COPY_ALL(carDamage_4);
        COPY_ALL(numberOfTyresOut);
        COPY_ALL(status); COPY_ALL(session); COPY_ALL(position); COPY_ALL(sessionTimeLeft); COPY_ALL(isInPit);
        COPY_ALL(currentSectorIndex); COPY_ALL(lastSectorTime);
        COPY_ALL(carCoordinates_x); COPY_ALL(carCoordinates_y); COPY_ALL(carCoordinates_z);
        COPY_ALL(penaltyTime); COPY_ALL(flag); COPY_ALL(idealLineOn); COPY_ALL(isInPitLane);
        COPY_ALL(surfaceGrip); COPY_ALL(mandatoryPitDone); COPY_ALL(windSpeed); COPY_ALL(windDirection);
        #undef COPY_ALL
        return out;
    }

    #define ENSURE(vec) if (out.vec.empty()) out.vec = copy_vec_slice(src.vec, start, count)
    #define ENSURE_SLIP(w) \
        ENSURE(tyreContactPoint_##w##_x); ENSURE(tyreContactPoint_##w##_y); ENSURE(tyreContactPoint_##w##_z); \
        ENSURE(tyreContactNormal_##w##_x); ENSURE(tyreContactNormal_##w##_y); ENSURE(tyreContactNormal_##w##_z); \
        ENSURE(tyreContactHeading_##w##_x); ENSURE(tyreContactHeading_##w##_y); ENSURE(tyreContactHeading_##w##_z); \
        ENSURE(wheelLoad_##w); ENSURE(speedKmh)

    for (const String& ch : channels) {
        if (ch == "timestamp") { ENSURE(timestamp); continue; }
        if (ch == "packetId_graphic") { ENSURE(packetId_graphic); continue; }
        if (ch == "iCurrentTime") { ENSURE(iCurrentTime); continue; }
        if (ch == "iLastTime") { ENSURE(iLastTime); continue; }
        if (ch == "iBestTime") { ENSURE(iBestTime); continue; }
        if (ch == "normalizedCarPosition") { ENSURE(normalizedCarPosition); continue; }
        if (ch == "distanceTraveled") { ENSURE(distanceTraveled); continue; }
        if (ch == "replayTimeMultiplier") { ENSURE(replayTimeMultiplier); continue; }
        if (ch == "numberOfLaps") { ENSURE(numberOfLaps); continue; }
        if (ch == "completedLaps") { ENSURE(completedLaps); continue; }
        if (ch == "currentTime") { ENSURE(currentTime); continue; }
        if (ch == "lastTime") { ENSURE(lastTime); continue; }
        if (ch == "bestTime") { ENSURE(bestTime); continue; }
        if (ch == "split") { ENSURE(split); continue; }
        if (ch == "tyreCompound") { ENSURE(tyreCompound); continue; }
        if (ch == "packetId_physics") { ENSURE(packetId_physics); continue; }
        if (ch == "gas") { ENSURE(gas); continue; }
        if (ch == "brake") { ENSURE(brake); continue; }
        if (ch == "fuel") { ENSURE(fuel); continue; }
        if (ch == "gear") { ENSURE(gear); continue; }
        if (ch == "rpms") { ENSURE(rpms); continue; }
        if (ch == "steerAngle") { ENSURE(steerAngle); continue; }
        if (ch == "steerVelo") { ENSURE(steerAngle); ENSURE(iCurrentTime); continue; }
        if (ch == "speedKmh") { ENSURE(speedKmh); continue; }
        if (ch == "isAIControlled") { ENSURE(isAIControlled); continue; }
        if (ch == "gasBrakeCombined") { ENSURE(gas); ENSURE(brake); continue; }
        if (ch == "velocity_x") { ENSURE(velocity_x); continue; }
        if (ch == "velocity_y") { ENSURE(velocity_y); continue; }
        if (ch == "velocity_z") { ENSURE(velocity_z); continue; }
        if (ch == "accG_x") { ENSURE(accG_x); continue; }
        if (ch == "accG_y") { ENSURE(accG_y); continue; }
        if (ch == "accG_z") { ENSURE(accG_z); continue; }
        if (ch == "wheelSlip_fl") { ENSURE(wheelSlip_fl); continue; }
        if (ch == "wheelSlip_fr") { ENSURE(wheelSlip_fr); continue; }
        if (ch == "wheelSlip_rl") { ENSURE(wheelSlip_rl); continue; }
        if (ch == "wheelSlip_rr") { ENSURE(wheelSlip_rr); continue; }
        if (ch == "wheelLoad_fl") { ENSURE(wheelLoad_fl); continue; }
        if (ch == "wheelLoad_fr") { ENSURE(wheelLoad_fr); continue; }
        if (ch == "wheelLoad_rl") { ENSURE(wheelLoad_rl); continue; }
        if (ch == "wheelLoad_rr") { ENSURE(wheelLoad_rr); continue; }
        if (ch == "wheelsPressure_fl") { ENSURE(wheelsPressure_fl); continue; }
        if (ch == "wheelsPressure_fr") { ENSURE(wheelsPressure_fr); continue; }
        if (ch == "wheelsPressure_rl") { ENSURE(wheelsPressure_rl); continue; }
        if (ch == "wheelsPressure_rr") { ENSURE(wheelsPressure_rr); continue; }
        if (ch == "wheelAngularSpeed_fl") { ENSURE(wheelAngularSpeed_fl); continue; }
        if (ch == "wheelAngularSpeed_fr") { ENSURE(wheelAngularSpeed_fr); continue; }
        if (ch == "wheelAngularSpeed_rl") { ENSURE(wheelAngularSpeed_rl); continue; }
        if (ch == "wheelAngularSpeed_rr") { ENSURE(wheelAngularSpeed_rr); continue; }
        if (ch == "tyreWear_fl") { ENSURE(tyreWear_fl); continue; }
        if (ch == "tyreWear_fr") { ENSURE(tyreWear_fr); continue; }
        if (ch == "tyreWear_rl") { ENSURE(tyreWear_rl); continue; }
        if (ch == "tyreWear_rr") { ENSURE(tyreWear_rr); continue; }
        if (ch == "tyreDirtyLevel_fl") { ENSURE(tyreDirtyLevel_fl); continue; }
        if (ch == "tyreDirtyLevel_fr") { ENSURE(tyreDirtyLevel_fr); continue; }
        if (ch == "tyreDirtyLevel_rl") { ENSURE(tyreDirtyLevel_rl); continue; }
        if (ch == "tyreDirtyLevel_rr") { ENSURE(tyreDirtyLevel_rr); continue; }
        if (ch == "tyreCoreTemperature_fl") { ENSURE(tyreCoreTemperature_fl); continue; }
        if (ch == "tyreCoreTemperature_fr") { ENSURE(tyreCoreTemperature_fr); continue; }
        if (ch == "tyreCoreTemperature_rl") { ENSURE(tyreCoreTemperature_rl); continue; }
        if (ch == "tyreCoreTemperature_rr") { ENSURE(tyreCoreTemperature_rr); continue; }
        if (ch == "camberDEG_fl") { ENSURE(camberRAD_fl); continue; }
        if (ch == "camberDEG_fr") { ENSURE(camberRAD_fr); continue; }
        if (ch == "camberDEG_rl") { ENSURE(camberRAD_rl); continue; }
        if (ch == "camberDEG_rr") { ENSURE(camberRAD_rr); continue; }
        if (ch == "suspensionTravel_fl") { ENSURE(suspensionTravel_fl); continue; }
        if (ch == "suspensionTravel_fr") { ENSURE(suspensionTravel_fr); continue; }
        if (ch == "suspensionTravel_rl") { ENSURE(suspensionTravel_rl); continue; }
        if (ch == "suspensionTravel_rr") { ENSURE(suspensionTravel_rr); continue; }
        if (ch == "damperVelocity_fl") { ENSURE(suspensionTravel_fl); ENSURE(iCurrentTime); continue; }
        if (ch == "damperVelocity_fr") { ENSURE(suspensionTravel_fr); ENSURE(iCurrentTime); continue; }
        if (ch == "damperVelocity_rl") { ENSURE(suspensionTravel_rl); ENSURE(iCurrentTime); continue; }
        if (ch == "damperVelocity_rr") { ENSURE(suspensionTravel_rr); ENSURE(iCurrentTime); continue; }
        if (ch == "brakeTemp_fl") { ENSURE(brakeTemp_fl); continue; }
        if (ch == "brakeTemp_fr") { ENSURE(brakeTemp_fr); continue; }
        if (ch == "brakeTemp_rl") { ENSURE(brakeTemp_rl); continue; }
        if (ch == "brakeTemp_rr") { ENSURE(brakeTemp_rr); continue; }
        if (ch == "tyreTempI_fl") { ENSURE(tyreTempI_fl); continue; }
        if (ch == "tyreTempI_fr") { ENSURE(tyreTempI_fr); continue; }
        if (ch == "tyreTempI_rl") { ENSURE(tyreTempI_rl); continue; }
        if (ch == "tyreTempI_rr") { ENSURE(tyreTempI_rr); continue; }
        if (ch == "tyreTempM_fl") { ENSURE(tyreTempM_fl); continue; }
        if (ch == "tyreTempM_fr") { ENSURE(tyreTempM_fr); continue; }
        if (ch == "tyreTempM_rl") { ENSURE(tyreTempM_rl); continue; }
        if (ch == "tyreTempM_rr") { ENSURE(tyreTempM_rr); continue; }
        if (ch == "tyreTempO_fl") { ENSURE(tyreTempO_fl); continue; }
        if (ch == "tyreTempO_fr") { ENSURE(tyreTempO_fr); continue; }
        if (ch == "tyreTempO_rl") { ENSURE(tyreTempO_rl); continue; }
        if (ch == "tyreTempO_rr") { ENSURE(tyreTempO_rr); continue; }
        if (ch == "drs") { ENSURE(drs); continue; }
        if (ch == "tc") { ENSURE(tc); continue; }
        if (ch == "heading") { ENSURE(heading); continue; }
        if (ch == "pitch") { ENSURE(pitch); continue; }
        if (ch == "roll") { ENSURE(roll); continue; }
        if (ch == "cgHeight") { ENSURE(cgHeight); continue; }
        if (ch == "pitLimiterOn") { ENSURE(pitLimiterOn); continue; }
        if (ch == "abs") { ENSURE(abs); continue; }
        if (ch == "kersCharge") { ENSURE(kersCharge); continue; }
        if (ch == "kersInput") { ENSURE(kersInput); continue; }
        if (ch == "autoShifterOn") { ENSURE(autoShifterOn); continue; }
        if (ch == "rideHeight_f") { ENSURE(rideHeight_f); continue; }
        if (ch == "rideHeight_r") { ENSURE(rideHeight_r); continue; }
        if (ch == "turboBoost") { ENSURE(turboBoost); continue; }
        if (ch == "ballast") { ENSURE(ballast); continue; }
        if (ch == "airDensity") { ENSURE(airDensity); continue; }
        if (ch == "airTemp") { ENSURE(airTemp); continue; }
        if (ch == "roadTemp") { ENSURE(roadTemp); continue; }
        if (ch == "localAngularVel_x") { ENSURE(localAngularVel_x); continue; }
        if (ch == "localAngularVel_y") { ENSURE(localAngularVel_y); continue; }
        if (ch == "localAngularVel_z") { ENSURE(localAngularVel_z); continue; }
        if (ch == "finalFF") { ENSURE(finalFF); continue; }
        if (ch == "performanceMeter") { ENSURE(performanceMeter); continue; }
        if (ch == "engineBrake") { ENSURE(engineBrake); continue; }
        if (ch == "ersRecoveryLevel") { ENSURE(ersRecoveryLevel); continue; }
        if (ch == "ersPowerLevel") { ENSURE(ersPowerLevel); continue; }
        if (ch == "ersHeatCharging") { ENSURE(ersHeatCharging); continue; }
        if (ch == "ersIsCharging") { ENSURE(ersIsCharging); continue; }
        if (ch == "kersCurrentKJ") { ENSURE(kersCurrentKJ); continue; }
        if (ch == "drsAvailable") { ENSURE(drsAvailable); continue; }
        if (ch == "drsEnabled") { ENSURE(drsEnabled); continue; }
        if (ch == "clutch") { ENSURE(clutch); continue; }
        if (ch == "brakeBias") { ENSURE(brakeBias); continue; }
        if (ch == "localVelocity_x") { ENSURE(localVelocity_x); continue; }
        if (ch == "localVelocity_y") { ENSURE(localVelocity_y); continue; }
        if (ch == "localVelocity_z") { ENSURE(localVelocity_z); continue; }
        if (ch == "chassisSlipAngle") { ENSURE(localVelocity_x); ENSURE(localVelocity_z); continue; }
        if (ch == "slipAngle_FL") { ENSURE_SLIP(fl); continue; }
        if (ch == "slipAngle_FR") { ENSURE_SLIP(fr); continue; }
        if (ch == "slipAngle_RL") { ENSURE_SLIP(rl); continue; }
        if (ch == "slipAngle_RR") { ENSURE_SLIP(rr); continue; }
        if (ch == "understeerAngle") { ENSURE_SLIP(fl); ENSURE_SLIP(fr); ENSURE_SLIP(rl); ENSURE_SLIP(rr); continue; }
        if (ch == "slipRatio_FL") { ENSURE(wheelAngularSpeed_fl); ENSURE(localVelocity_z); ENSURE(wheelLoad_fl); continue; }
        if (ch == "slipRatio_FR") { ENSURE(wheelAngularSpeed_fr); ENSURE(localVelocity_z); ENSURE(wheelLoad_fr); continue; }
        if (ch == "slipRatio_RL") { ENSURE(wheelAngularSpeed_rl); ENSURE(localVelocity_z); ENSURE(wheelLoad_rl); continue; }
        if (ch == "slipRatio_RR") { ENSURE(wheelAngularSpeed_rr); ENSURE(localVelocity_z); ENSURE(wheelLoad_rr); continue; }
        if (ch == "peakSlipRatio") {
            ENSURE(wheelAngularSpeed_fl); ENSURE(wheelAngularSpeed_fr); ENSURE(wheelAngularSpeed_rl); ENSURE(wheelAngularSpeed_rr);
            ENSURE(wheelLoad_fl); ENSURE(wheelLoad_fr); ENSURE(wheelLoad_rl); ENSURE(wheelLoad_rr);
            ENSURE(localVelocity_z); ENSURE(speedKmh);
            continue;
        }
        if (ch == "carDamage_0") { ENSURE(carDamage_0); continue; }
        if (ch == "carDamage_1") { ENSURE(carDamage_1); continue; }
        if (ch == "carDamage_2") { ENSURE(carDamage_2); continue; }
        if (ch == "carDamage_3") { ENSURE(carDamage_3); continue; }
        if (ch == "carDamage_4") { ENSURE(carDamage_4); continue; }
        if (ch == "numberOfTyresOut") { ENSURE(numberOfTyresOut); continue; }
        if (ch == "status") { ENSURE(status); continue; }
        if (ch == "session") { ENSURE(session); continue; }
        if (ch == "position") { ENSURE(position); continue; }
        if (ch == "sessionTimeLeft") { ENSURE(sessionTimeLeft); continue; }
        if (ch == "isInPit") { ENSURE(isInPit); continue; }
        if (ch == "currentSectorIndex") { ENSURE(currentSectorIndex); continue; }
        if (ch == "lastSectorTime") { ENSURE(lastSectorTime); continue; }
        if (ch == "carCoordinates_x") { ENSURE(carCoordinates_x); continue; }
        if (ch == "carCoordinates_y") { ENSURE(carCoordinates_y); continue; }
        if (ch == "carCoordinates_z") { ENSURE(carCoordinates_z); continue; }
        if (ch == "penaltyTime") { ENSURE(penaltyTime); continue; }
        if (ch == "flag") { ENSURE(flag); continue; }
        if (ch == "idealLineOn") { ENSURE(idealLineOn); continue; }
        if (ch == "isInPitLane") { ENSURE(isInPitLane); continue; }
        if (ch == "surfaceGrip") { ENSURE(surfaceGrip); continue; }
        if (ch == "mandatoryPitDone") { ENSURE(mandatoryPitDone); continue; }
        if (ch == "windSpeed") { ENSURE(windSpeed); continue; }
        if (ch == "windDirection") { ENSURE(windDirection); continue; }
    }

    #undef ENSURE_SLIP
    #undef ENSURE
    return out;
}

Variant ACProvider::_extract_channel_slice(const AC_LapDataChannels& c, const String& ch, size_t emit_offset, size_t emit_count, const AC_SPageStatic& stat, double spm) const {
    if (spm <= 0.0) spm = samples_per_meter;
    int deriv_win = std::max(3, (int)(5.0 * spm));
    if (deriv_win % 2 == 0) deriv_win += 1;

    #define FLT(vec) return to_float_array_slice(c.vec, emit_offset, emit_count)
    #define INTV(vec) return to_int_array_slice(c.vec, emit_offset, emit_count)
    #define STRV(vec) return to_string_array_slice(c.vec, emit_offset, emit_count)

    if (ch == "timestamp") FLT(timestamp);
    if (ch == "packetId_graphic") INTV(packetId_graphic);
    if (ch == "iCurrentTime") INTV(iCurrentTime);
    if (ch == "iLastTime") INTV(iLastTime);
    if (ch == "iBestTime") INTV(iBestTime);
    if (ch == "normalizedCarPosition") FLT(normalizedCarPosition);
    if (ch == "distanceTraveled") FLT(distanceTraveled);
    if (ch == "replayTimeMultiplier") FLT(replayTimeMultiplier);
    if (ch == "numberOfLaps") INTV(numberOfLaps);
    if (ch == "completedLaps") INTV(completedLaps);
    if (ch == "currentTime") STRV(currentTime);
    if (ch == "lastTime") STRV(lastTime);
    if (ch == "bestTime") STRV(bestTime);
    if (ch == "split") STRV(split);
    if (ch == "tyreCompound") STRV(tyreCompound);
    if (ch == "packetId_physics") INTV(packetId_physics);
    if (ch == "gas") FLT(gas);
    if (ch == "brake") FLT(brake);
    if (ch == "fuel") FLT(fuel);
    if (ch == "gear") INTV(gear);
    if (ch == "rpms") INTV(rpms);
    if (ch == "steerAngle") FLT(steerAngle);
    if (ch == "steerVelo") return trim_float_head(calc_derivative(c.steerAngle, c.iCurrentTime, deriv_win, 1.0f), (int)emit_offset);
    if (ch == "speedKmh") FLT(speedKmh);
    if (ch == "isAIControlled") INTV(isAIControlled);
    if (ch == "gasBrakeCombined") {
        PackedFloat32Array out;
        size_t avail = std::min(c.gas.size(), c.brake.size());
        if (emit_offset < avail) {
            size_t n = std::min(emit_count, avail - emit_offset);
            out.resize(n);
            float* ptr = out.ptrw();
            for (size_t i = 0; i < n; ++i) ptr[i] = c.gas[emit_offset + i] - c.brake[emit_offset + i];
        }
        return out;
    }
    if (ch == "velocity_x") FLT(velocity_x);
    if (ch == "velocity_y") FLT(velocity_y);
    if (ch == "velocity_z") FLT(velocity_z);
    if (ch == "accG_x") FLT(accG_x);
    if (ch == "accG_y") FLT(accG_y);
    if (ch == "accG_z") FLT(accG_z);
    if (ch == "wheelSlip_fl") FLT(wheelSlip_fl);
    if (ch == "wheelSlip_fr") FLT(wheelSlip_fr);
    if (ch == "wheelSlip_rl") FLT(wheelSlip_rl);
    if (ch == "wheelSlip_rr") FLT(wheelSlip_rr);
    if (ch == "wheelLoad_fl") FLT(wheelLoad_fl);
    if (ch == "wheelLoad_fr") FLT(wheelLoad_fr);
    if (ch == "wheelLoad_rl") FLT(wheelLoad_rl);
    if (ch == "wheelLoad_rr") FLT(wheelLoad_rr);
    if (ch == "wheelsPressure_fl") FLT(wheelsPressure_fl);
    if (ch == "wheelsPressure_fr") FLT(wheelsPressure_fr);
    if (ch == "wheelsPressure_rl") FLT(wheelsPressure_rl);
    if (ch == "wheelsPressure_rr") FLT(wheelsPressure_rr);
    if (ch == "wheelAngularSpeed_fl") FLT(wheelAngularSpeed_fl);
    if (ch == "wheelAngularSpeed_fr") FLT(wheelAngularSpeed_fr);
    if (ch == "wheelAngularSpeed_rl") FLT(wheelAngularSpeed_rl);
    if (ch == "wheelAngularSpeed_rr") FLT(wheelAngularSpeed_rr);
    if (ch == "tyreWear_fl") FLT(tyreWear_fl);
    if (ch == "tyreWear_fr") FLT(tyreWear_fr);
    if (ch == "tyreWear_rl") FLT(tyreWear_rl);
    if (ch == "tyreWear_rr") FLT(tyreWear_rr);
    if (ch == "tyreDirtyLevel_fl") FLT(tyreDirtyLevel_fl);
    if (ch == "tyreDirtyLevel_fr") FLT(tyreDirtyLevel_fr);
    if (ch == "tyreDirtyLevel_rl") FLT(tyreDirtyLevel_rl);
    if (ch == "tyreDirtyLevel_rr") FLT(tyreDirtyLevel_rr);
    if (ch == "tyreCoreTemperature_fl") FLT(tyreCoreTemperature_fl);
    if (ch == "tyreCoreTemperature_fr") FLT(tyreCoreTemperature_fr);
    if (ch == "tyreCoreTemperature_rl") FLT(tyreCoreTemperature_rl);
    if (ch == "tyreCoreTemperature_rr") FLT(tyreCoreTemperature_rr);
    if (ch == "camberDEG_fl") FLT(camberRAD_fl);
    if (ch == "camberDEG_fr") FLT(camberRAD_fr);
    if (ch == "camberDEG_rl") FLT(camberRAD_rl);
    if (ch == "camberDEG_rr") FLT(camberRAD_rr);
    if (ch == "suspensionTravel_fl") FLT(suspensionTravel_fl);
    if (ch == "suspensionTravel_fr") FLT(suspensionTravel_fr);
    if (ch == "suspensionTravel_rl") FLT(suspensionTravel_rl);
    if (ch == "suspensionTravel_rr") FLT(suspensionTravel_rr);
    if (ch == "damperVelocity_fl") return trim_float_head(calc_derivative(c.suspensionTravel_fl, c.iCurrentTime, deriv_win, 1.0f), (int)emit_offset);
    if (ch == "damperVelocity_fr") return trim_float_head(calc_derivative(c.suspensionTravel_fr, c.iCurrentTime, deriv_win, 1.0f), (int)emit_offset);
    if (ch == "damperVelocity_rl") return trim_float_head(calc_derivative(c.suspensionTravel_rl, c.iCurrentTime, deriv_win, 1.0f), (int)emit_offset);
    if (ch == "damperVelocity_rr") return trim_float_head(calc_derivative(c.suspensionTravel_rr, c.iCurrentTime, deriv_win, 1.0f), (int)emit_offset);
    if (ch == "brakeTemp_fl") FLT(brakeTemp_fl);
    if (ch == "brakeTemp_fr") FLT(brakeTemp_fr);
    if (ch == "brakeTemp_rl") FLT(brakeTemp_rl);
    if (ch == "brakeTemp_rr") FLT(brakeTemp_rr);
    if (ch == "tyreTempI_fl") FLT(tyreTempI_fl);
    if (ch == "tyreTempI_fr") FLT(tyreTempI_fr);
    if (ch == "tyreTempI_rl") FLT(tyreTempI_rl);
    if (ch == "tyreTempI_rr") FLT(tyreTempI_rr);
    if (ch == "tyreTempM_fl") FLT(tyreTempM_fl);
    if (ch == "tyreTempM_fr") FLT(tyreTempM_fr);
    if (ch == "tyreTempM_rl") FLT(tyreTempM_rl);
    if (ch == "tyreTempM_rr") FLT(tyreTempM_rr);
    if (ch == "tyreTempO_fl") FLT(tyreTempO_fl);
    if (ch == "tyreTempO_fr") FLT(tyreTempO_fr);
    if (ch == "tyreTempO_rl") FLT(tyreTempO_rl);
    if (ch == "tyreTempO_rr") FLT(tyreTempO_rr);
    if (ch == "drs") FLT(drs);
    if (ch == "tc") FLT(tc);
    if (ch == "heading") FLT(heading);
    if (ch == "pitch") FLT(pitch);
    if (ch == "roll") FLT(roll);
    if (ch == "cgHeight") FLT(cgHeight);
    if (ch == "pitLimiterOn") INTV(pitLimiterOn);
    if (ch == "abs") FLT(abs);
    if (ch == "kersCharge") FLT(kersCharge);
    if (ch == "kersInput") FLT(kersInput);
    if (ch == "autoShifterOn") INTV(autoShifterOn);
    if (ch == "rideHeight_f") FLT(rideHeight_f);
    if (ch == "rideHeight_r") FLT(rideHeight_r);
    if (ch == "turboBoost") FLT(turboBoost);
    if (ch == "ballast") FLT(ballast);
    if (ch == "airDensity") FLT(airDensity);
    if (ch == "airTemp") FLT(airTemp);
    if (ch == "roadTemp") FLT(roadTemp);
    if (ch == "localAngularVel_x") FLT(localAngularVel_x);
    if (ch == "localAngularVel_y") FLT(localAngularVel_y);
    if (ch == "localAngularVel_z") FLT(localAngularVel_z);
    if (ch == "finalFF") FLT(finalFF);
    if (ch == "performanceMeter") FLT(performanceMeter);
    if (ch == "engineBrake") INTV(engineBrake);
    if (ch == "ersRecoveryLevel") INTV(ersRecoveryLevel);
    if (ch == "ersPowerLevel") INTV(ersPowerLevel);
    if (ch == "ersHeatCharging") INTV(ersHeatCharging);
    if (ch == "ersIsCharging") INTV(ersIsCharging);
    if (ch == "kersCurrentKJ") FLT(kersCurrentKJ);
    if (ch == "drsAvailable") INTV(drsAvailable);
    if (ch == "drsEnabled") INTV(drsEnabled);
    if (ch == "clutch") FLT(clutch);
    if (ch == "brakeBias") FLT(brakeBias);
    if (ch == "localVelocity_x") FLT(localVelocity_x);
    if (ch == "localVelocity_y") FLT(localVelocity_y);
    if (ch == "localVelocity_z") FLT(localVelocity_z);
    if (ch == "chassisSlipAngle") return trim_float_head(calc_chassis_slip_angle(c.localVelocity_x, c.localVelocity_z), (int)emit_offset);

    auto calc_wheel_slip = [&](const std::vector<float>& px, const std::vector<float>& py, const std::vector<float>& pz,
                               const std::vector<float>& nx, const std::vector<float>& ny, const std::vector<float>& nz,
                               const std::vector<float>& hx, const std::vector<float>& hy, const std::vector<float>& hz,
                               const std::vector<float>& load) {
        return calc_tyre_slip_angle(px, py, pz, nx, ny, nz, hx, hy, hz, c.speedKmh, load, spm);
    };

    if (ch == "slipAngle_FL") return trim_float_head(calc_wheel_slip(c.tyreContactPoint_fl_x, c.tyreContactPoint_fl_y, c.tyreContactPoint_fl_z, c.tyreContactNormal_fl_x, c.tyreContactNormal_fl_y, c.tyreContactNormal_fl_z, c.tyreContactHeading_fl_x, c.tyreContactHeading_fl_y, c.tyreContactHeading_fl_z, c.wheelLoad_fl), (int)emit_offset);
    if (ch == "slipAngle_FR") return trim_float_head(calc_wheel_slip(c.tyreContactPoint_fr_x, c.tyreContactPoint_fr_y, c.tyreContactPoint_fr_z, c.tyreContactNormal_fr_x, c.tyreContactNormal_fr_y, c.tyreContactNormal_fr_z, c.tyreContactHeading_fr_x, c.tyreContactHeading_fr_y, c.tyreContactHeading_fr_z, c.wheelLoad_fr), (int)emit_offset);
    if (ch == "slipAngle_RL") return trim_float_head(calc_wheel_slip(c.tyreContactPoint_rl_x, c.tyreContactPoint_rl_y, c.tyreContactPoint_rl_z, c.tyreContactNormal_rl_x, c.tyreContactNormal_rl_y, c.tyreContactNormal_rl_z, c.tyreContactHeading_rl_x, c.tyreContactHeading_rl_y, c.tyreContactHeading_rl_z, c.wheelLoad_rl), (int)emit_offset);
    if (ch == "slipAngle_RR") return trim_float_head(calc_wheel_slip(c.tyreContactPoint_rr_x, c.tyreContactPoint_rr_y, c.tyreContactPoint_rr_z, c.tyreContactNormal_rr_x, c.tyreContactNormal_rr_y, c.tyreContactNormal_rr_z, c.tyreContactHeading_rr_x, c.tyreContactHeading_rr_y, c.tyreContactHeading_rr_z, c.wheelLoad_rr), (int)emit_offset);
    if (ch == "understeerAngle") {
        int balance_win = std::max(3, (int)std::round(2.0 * spm));
        if (balance_win % 2 == 0) balance_win += 1;
        PackedFloat32Array sfl = calc_wheel_slip(c.tyreContactPoint_fl_x, c.tyreContactPoint_fl_y, c.tyreContactPoint_fl_z, c.tyreContactNormal_fl_x, c.tyreContactNormal_fl_y, c.tyreContactNormal_fl_z, c.tyreContactHeading_fl_x, c.tyreContactHeading_fl_y, c.tyreContactHeading_fl_z, c.wheelLoad_fl);
        PackedFloat32Array sfr = calc_wheel_slip(c.tyreContactPoint_fr_x, c.tyreContactPoint_fr_y, c.tyreContactPoint_fr_z, c.tyreContactNormal_fr_x, c.tyreContactNormal_fr_y, c.tyreContactNormal_fr_z, c.tyreContactHeading_fr_x, c.tyreContactHeading_fr_y, c.tyreContactHeading_fr_z, c.wheelLoad_fr);
        PackedFloat32Array srl = calc_wheel_slip(c.tyreContactPoint_rl_x, c.tyreContactPoint_rl_y, c.tyreContactPoint_rl_z, c.tyreContactNormal_rl_x, c.tyreContactNormal_rl_y, c.tyreContactNormal_rl_z, c.tyreContactHeading_rl_x, c.tyreContactHeading_rl_y, c.tyreContactHeading_rl_z, c.wheelLoad_rl);
        PackedFloat32Array srr = calc_wheel_slip(c.tyreContactPoint_rr_x, c.tyreContactPoint_rr_y, c.tyreContactPoint_rr_z, c.tyreContactNormal_rr_x, c.tyreContactNormal_rr_y, c.tyreContactNormal_rr_z, c.tyreContactHeading_rr_x, c.tyreContactHeading_rr_y, c.tyreContactHeading_rr_z, c.wheelLoad_rr);
        return trim_float_head(calc_understeer_angle(sfl, sfr, srl, srr, c.speedKmh, balance_win), (int)emit_offset);
    }

    const float* radii = stat.tyreRadius;
    if (ch == "slipRatio_FL") return trim_float_head(calc_tyre_slip_ratio(c.wheelAngularSpeed_fl, c.localVelocity_z, c.wheelLoad_fl, radii[0]), (int)emit_offset);
    if (ch == "slipRatio_FR") return trim_float_head(calc_tyre_slip_ratio(c.wheelAngularSpeed_fr, c.localVelocity_z, c.wheelLoad_fr, radii[1]), (int)emit_offset);
    if (ch == "slipRatio_RL") return trim_float_head(calc_tyre_slip_ratio(c.wheelAngularSpeed_rl, c.localVelocity_z, c.wheelLoad_rl, radii[2]), (int)emit_offset);
    if (ch == "slipRatio_RR") return trim_float_head(calc_tyre_slip_ratio(c.wheelAngularSpeed_rr, c.localVelocity_z, c.wheelLoad_rr, radii[3]), (int)emit_offset);
    if (ch == "peakSlipRatio") {
        PackedFloat32Array sr_fl = calc_tyre_slip_ratio(c.wheelAngularSpeed_fl, c.localVelocity_z, c.wheelLoad_fl, radii[0]);
        PackedFloat32Array sr_fr = calc_tyre_slip_ratio(c.wheelAngularSpeed_fr, c.localVelocity_z, c.wheelLoad_fr, radii[1]);
        PackedFloat32Array sr_rl = calc_tyre_slip_ratio(c.wheelAngularSpeed_rl, c.localVelocity_z, c.wheelLoad_rl, radii[2]);
        PackedFloat32Array sr_rr = calc_tyre_slip_ratio(c.wheelAngularSpeed_rr, c.localVelocity_z, c.wheelLoad_rr, radii[3]);
        return trim_float_head(calc_peak_slip_ratio(sr_fl, sr_fr, sr_rl, sr_rr, c.speedKmh), (int)emit_offset);
    }

    if (ch == "carDamage_0") FLT(carDamage_0);
    if (ch == "carDamage_1") FLT(carDamage_1);
    if (ch == "carDamage_2") FLT(carDamage_2);
    if (ch == "carDamage_3") FLT(carDamage_3);
    if (ch == "carDamage_4") FLT(carDamage_4);
    if (ch == "numberOfTyresOut") INTV(numberOfTyresOut);
    if (ch == "status") INTV(status);
    if (ch == "session") INTV(session);
    if (ch == "position") INTV(position);
    if (ch == "sessionTimeLeft") FLT(sessionTimeLeft);
    if (ch == "isInPit") INTV(isInPit);
    if (ch == "currentSectorIndex") INTV(currentSectorIndex);
    if (ch == "lastSectorTime") INTV(lastSectorTime);
    if (ch == "carCoordinates_x") FLT(carCoordinates_x);
    if (ch == "carCoordinates_y") FLT(carCoordinates_y);
    if (ch == "carCoordinates_z") FLT(carCoordinates_z);
    if (ch == "penaltyTime") FLT(penaltyTime);
    if (ch == "flag") INTV(flag);
    if (ch == "idealLineOn") INTV(idealLineOn);
    if (ch == "isInPitLane") INTV(isInPitLane);
    if (ch == "surfaceGrip") FLT(surfaceGrip);
    if (ch == "mandatoryPitDone") INTV(mandatoryPitDone);
    if (ch == "windSpeed") FLT(windSpeed);
    if (ch == "windDirection") FLT(windDirection);

    #undef STRV
    #undef INTV
    #undef FLT
    return Variant();
}

Dictionary ACProvider::get_live_lap_delta(int64_t expected_gen, int expected_lap_index, int from_index, const PackedStringArray& channels) {
    Dictionary res;
    if (!is_connected_flag || !is_logging.load()) {
        res["status"] = "idle";
        res["session_gen"] = live_session_gen.load();
        res["lap_index"] = -1;
        res["next_index"] = 0;
        res["overwrite_count"] = 0;
        res["channels"] = Dictionary();
        return res;
    }

    // resolve channel names before locking
    std::vector<String> requested_keys;
    std::vector<String> resolved_names;
    bool has_windowed = channels.is_empty();
    requested_keys.reserve(channels.size());
    resolved_names.reserve(channels.size());
    for (int i = 0; i < channels.size(); ++i) {
        String key = channels[i];
        String internal = get_internal_channel_name(key);
        requested_keys.push_back(key);
        resolved_names.push_back(internal);
        if (_is_windowed_channel(internal)) has_windowed = true;
    }

    double spm = samples_per_meter;
    int deriv_half = std::max(3, (int)(5.0 * spm)) / 2 + 1;
    int slip_half = std::max(1, (int)std::round(0.5 * spm)) + std::max(3, (int)std::round(1.5 * spm)) / 2;
    int us_half = slip_half + std::max(3, (int)std::round(2.0 * spm)) / 2;
    int tail_margin = std::max(deriv_half, us_half) + 1;

    AC_LapDataChannels slice;
    AC_SPageStatic static_copy{};
    int64_t cur_gen = 0;
    int cur_lap_idx = -1;
    int total_samples = 0;
    int overwrite_count = 0;
    size_t emit_offset = 0;
    size_t emit_count = 0;

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        cur_gen = live_session_gen.load();
        cur_lap_idx = (int)sessions_data.size() - 1;

        if (expected_gen >= 0 && cur_gen != expected_gen) {
            res["status"] = "session_reset";
            res["session_gen"] = cur_gen;
            res["lap_index"] = cur_lap_idx;
            res["next_index"] = 0;
            res["overwrite_count"] = 0;
            res["channels"] = Dictionary();
            return res;
        }

        if (cur_lap_idx < 0 || !sessions_data[cur_lap_idx]) {
            res["status"] = "idle";
            res["session_gen"] = cur_gen;
            res["lap_index"] = -1;
            res["next_index"] = 0;
            res["overwrite_count"] = 0;
            res["channels"] = Dictionary();
            return res;
        }

        if (expected_lap_index >= 0 && cur_lap_idx != expected_lap_index) {
            res["status"] = "lap_changed";
            res["session_gen"] = cur_gen;
            res["lap_index"] = cur_lap_idx;
            res["next_index"] = 0;
            res["overwrite_count"] = 0;
            res["channels"] = Dictionary();
            return res;
        }

        const AC_LapDataChannels& lap = *sessions_data[cur_lap_idx];
        total_samples = (int)lap.timestamp.size();
        if (from_index > total_samples) {
            res["status"] = "lap_changed";
            res["session_gen"] = cur_gen;
            res["lap_index"] = cur_lap_idx;
            res["next_index"] = 0;
            res["overwrite_count"] = 0;
            res["channels"] = Dictionary();
            return res;
        }
        int clamped_from = std::max(0, from_index);

        if (total_samples <= clamped_from) {
            res["status"] = "ok";
            res["session_gen"] = cur_gen;
            res["lap_index"] = cur_lap_idx;
            res["next_index"] = total_samples;
            res["overwrite_count"] = 0;
            res["channels"] = Dictionary();
            return res;
        }

        overwrite_count = has_windowed ? std::min(clamped_from, tail_margin) : 0;
        int emit_start = clamped_from - overwrite_count;
        int copy_start = has_windowed ? std::max(0, emit_start - tail_margin) : emit_start;
        size_t copy_count = (size_t)(total_samples - copy_start);
        emit_offset = (size_t)(emit_start - copy_start);
        emit_count = (size_t)(total_samples - emit_start);

        slice = _copy_lap_slice(lap, (size_t)copy_start, copy_count, resolved_names);
        if (dataStatic) static_copy = *dataStatic;
    }
    
    apply_math_conversions_in_place(slice);

    Dictionary out_channels;
    if (resolved_names.empty()) {
        Dictionary full = _lap_to_dict(slice, static_copy, spm);
        if (emit_offset > 0) {
            Array keys = full.keys();
            for (int i = 0; i < keys.size(); ++i) {
                Variant k = keys[i];
                Variant v = full[k];
                if (v.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
                    out_channels[k] = trim_float_head(v, (int)emit_offset);
                } else if (v.get_type() == Variant::PACKED_INT32_ARRAY) {
                    PackedInt32Array src_arr = v;
                    PackedInt32Array dst_arr;
                    if ((int)emit_offset < src_arr.size()) {
                        int n = src_arr.size() - (int)emit_offset;
                        dst_arr.resize(n);
                        std::memcpy(dst_arr.ptrw(), src_arr.ptr() + emit_offset, n * sizeof(int32_t));
                    }
                    out_channels[k] = dst_arr;
                } else if (v.get_type() == Variant::PACKED_STRING_ARRAY) {
                    PackedStringArray src_arr = v;
                    PackedStringArray dst_arr;
                    if ((int)emit_offset < src_arr.size()) {
                        int n = src_arr.size() - (int)emit_offset;
                        dst_arr.resize(n);
                        for (int j = 0; j < n; ++j) dst_arr[j] = src_arr[(int)emit_offset + j];
                    }
                    out_channels[k] = dst_arr;
                }
            }
        } else {
            out_channels = full;
        }
    } else {
        for (size_t i = 0; i < resolved_names.size(); ++i) {
            Variant v = _extract_channel_slice(slice, resolved_names[i], emit_offset, emit_count, static_copy, spm);
            if (v.get_type() != Variant::NIL) {
                out_channels[requested_keys[i]] = v;
            }
        }
    }

    res["status"] = "ok";
    res["session_gen"] = cur_gen;
    res["lap_index"] = cur_lap_idx;
    res["next_index"] = total_samples;
    res["overwrite_count"] = overwrite_count;
    res["channels"] = out_channels;
    return res;
}

Dictionary ACProvider::get_live_session_metadata() {
    if (!is_connected_flag) return Dictionary();

    std::vector<std::shared_ptr<AC_LapDataChannels>> completed_ptrs;
    AC_LapDataChannels active_copy;
    bool has_active = false;
    AC_SPageStatic static_copy{};
    int64_t cur_gen = 0;
    int session_type = -1;

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        cur_gen = live_session_gen.load();
        if (dataStatic) static_copy = *dataStatic;
        if (dataGraphic) session_type = dataGraphic->session;

        if (!sessions_data.empty()) {
            size_t n = sessions_data.size();
            if (n > 1) {
                completed_ptrs.assign(sessions_data.begin(), sessions_data.end() - 1);
            }
            if (sessions_data.back()) {
                const auto& src = *sessions_data.back();
                active_copy.timestamp = src.timestamp;
                active_copy.speedKmh = src.speedKmh;
                active_copy.gas = src.gas;
                active_copy.brake = src.brake;
                active_copy.normalizedCarPosition = src.normalizedCarPosition;
                active_copy.currentSectorIndex = src.currentSectorIndex;
                active_copy.lastSectorTime = src.lastSectorTime;
                active_copy.iCurrentTime = src.iCurrentTime;
                active_copy.iLastTime = src.iLastTime;
                active_copy.iBestTime = src.iBestTime;
                active_copy.fuel = src.fuel;
                active_copy.numberOfTyresOut = src.numberOfTyresOut;
                active_copy.penaltyTime = src.penaltyTime;
                active_copy.flag = src.flag;
                active_copy.isInPitLane = src.isInPitLane;
                active_copy.session = src.session;
                has_active = true;
            }
        }
    }

    std::vector<LapSummary> all_summaries;
    Dictionary sec_norm;
    Dictionary sec_m;

    {
        std::lock_guard<std::mutex> slock(live_summary_mutex);
        if (live_summaries_gen != cur_gen || live_lap_summaries.size() > completed_ptrs.size()) {
            live_summaries_gen = cur_gen;
            live_lap_summaries.clear();
            live_sector_positions_norm = Dictionary();
            live_sector_positions_m = Dictionary();
        }

        for (size_t i = live_lap_summaries.size(); i < completed_ptrs.size(); ++i) {
            if (completed_ptrs[i] && !completed_ptrs[i]->speedKmh.empty()) {
                live_lap_summaries.push_back(_summarize_lap(*completed_ptrs[i], static_copy, live_sector_positions_norm, live_sector_positions_m));
            } else {
                live_lap_summaries.push_back(LapSummary());
            }
        }

        all_summaries = live_lap_summaries;
        sec_norm = live_sector_positions_norm.duplicate();
        sec_m = live_sector_positions_m.duplicate();
    }

    bool pushed_active = false;
    if (has_active && !active_copy.speedKmh.empty()) {
        all_summaries.push_back(_summarize_lap(active_copy, static_copy, sec_norm, sec_m));
        pushed_active = true;
        if (!active_copy.session.empty()) session_type = active_copy.session[0];
    } else if (!completed_ptrs.empty() && completed_ptrs[0] && !completed_ptrs[0]->session.empty()) {
        session_type = completed_ptrs[0]->session[0];
    }

    Dictionary meta = _build_session_metadata(static_copy, all_summaries.size(), session_type, all_summaries, sec_norm, sec_m);
    meta["is_live"] = true;
    meta["session_gen"] = cur_gen;
    meta["active_lap_index"] = pushed_active ? (int)all_summaries.size() - 1 : -1;
    return meta;
}

Dictionary ACProvider::get_live_lap_stats(int lap_index) {
    Dictionary meta = get_live_session_metadata();
    if (!meta.has("laps")) return Dictionary();
    Array laps = meta["laps"];
    if (lap_index < 0 || lap_index >= laps.size()) return Dictionary();
    Dictionary stats = laps[lap_index];
    stats["is_in_progress"] = (lap_index == (int)meta["active_lap_index"]);
    return stats;
}

Dictionary ACProvider::get_lap_data(int lap_index) {
    if (lap_index < 0 || lap_index >= (int)loaded_visible_lap_offsets.size()) {
        return Dictionary();
    }

    if (cached_lap_index != lap_index) {
        TelemetryFile infile;
        if (!infile.open_read(loaded_session_file_path)) {
            return Dictionary();
        }

        cached_lap_index = -1;
        infile.seekg(loaded_visible_lap_offsets[lap_index]);
        cached_lap.read_from_stream(infile);
        bool failed = infile.fail();
        infile.close();

        if (failed || cached_lap.speedKmh.empty()) {
            cached_lap.clear();
            return Dictionary();
        }

        _unwrap_lap_positions(cached_lap);
        apply_math_conversions_in_place(cached_lap);
        cached_lap_index = lap_index;
    }

    return _lap_to_dict(cached_lap, loaded_session_static_data, loaded_session_samples_per_meter);
}

Dictionary ACProvider::get_session_metadata_from_file(const String& file_path) {
    AC_SPageStatic stat{};
    double spm = 0.0;
    uint64_t count = 0;
    int64_t ts = 0;
    std::vector<LapSummary> summaries;
    Dictionary sec_norm;
    Dictionary sec_m;
    double total_driven = 0.0;
    int session_type = -1;

    if (!_scan_session_summaries(file_path, stat, spm, count, ts, summaries, sec_norm, sec_m, total_driven, session_type)) {
        return Dictionary();
    }

    Dictionary ret = _build_session_metadata(stat, count, session_type, summaries, sec_norm, sec_m);
    ret["timestamp"] = ts;
    return ret;
}

Dictionary ACProvider::get_session_metadata() {
    if (!_ensure_summaries_loaded()) return Dictionary();
    return _build_session_metadata(loaded_session_static_data, loaded_session_lap_count, loaded_session_type, loaded_lap_summaries, loaded_sector_positions_norm, loaded_sector_positions_m);
}

void ACProvider::close_session() {
    loaded_session_file_path = "";
    loaded_session_lap_offsets.clear();
    loaded_session_lap_offsets.shrink_to_fit();
    loaded_visible_lap_offsets.clear();
    loaded_visible_lap_offsets.shrink_to_fit();
    loaded_session_samples_per_meter = 0.0;
    loaded_session_lap_count = -1;
    loaded_session_static_data = {};
    
    summaries_loaded = false;
    loaded_lap_summaries.clear();
    loaded_lap_summaries.shrink_to_fit();
    loaded_sector_positions_norm = Dictionary();
    loaded_sector_positions_m = Dictionary();
    loaded_total_driven_laps = 0.0;
    loaded_session_type = -1;

    cached_lap_index = -1;
    cached_lap = AC_LapDataChannels();
}

String ACProvider::get_internal_channel_name(const String& standard_name) {
    if (standard_name == "packet_id_physics") return "packetId_physics";
    if (standard_name == "packet_id_graphic") return "packetId_graphic";
    
    if (standard_name == "speed") return "speedKmh";
    if (standard_name == "rpm") return "rpms";
    if (standard_name == "throttle") return "gas";
    if (standard_name == "brake") return "brake";
    if (standard_name == "clutch") return "clutch";
    if (standard_name == "gear") return "gear";
    if (standard_name == "steer_angle") return "steerAngle";
    if (standard_name == "steer_velocity") return "steerVelo";
    if (standard_name == "combined_pedals") return "gasBrakeCombined";
    if (standard_name == "fuel") return "fuel";
    
    if (standard_name == "lateral_g") return "accG_x";
    if (standard_name == "acc_g_y") return "accG_y";
    if (standard_name == "longitudinal_g") return "accG_z";
    if (standard_name == "velocity_x") return "velocity_x";
    if (standard_name == "velocity_y") return "velocity_y";
    if (standard_name == "velocity_z") return "velocity_z";
    if (standard_name == "lateral_velocity") return "localVelocity_x";
    if (standard_name == "local_velocity_y") return "localVelocity_y";
    if (standard_name == "local_velocity_z") return "localVelocity_z";
    if (standard_name == "local_angular_vel_x") return "localAngularVel_x";
    if (standard_name == "yaw_rate") return "localAngularVel_y";
    if (standard_name == "local_angular_vel_z") return "localAngularVel_z";
    if (standard_name == "chassis_slip_angle") return "chassisSlipAngle";
    if (standard_name == "understeer_angle") return "understeerAngle";
    if (standard_name == "peak_slip_ratio") return "peakSlipRatio";
    if (standard_name == "slip_angle_fl") return "slipAngle_FL";
    if (standard_name == "slip_angle_fr") return "slipAngle_FR";
    if (standard_name == "slip_angle_rl") return "slipAngle_RL";
    if (standard_name == "slip_angle_rr") return "slipAngle_RR";
    if (standard_name == "slip_ratio_fl") return "slipRatio_FL";
    if (standard_name == "slip_ratio_fr") return "slipRatio_FR";
    if (standard_name == "slip_ratio_rl") return "slipRatio_RL";
    if (standard_name == "slip_ratio_rr") return "slipRatio_RR";
    
    if (standard_name == "heading") return "heading";
    if (standard_name == "pitch") return "pitch";
    if (standard_name == "roll") return "roll";
    
    // tyres
    if (standard_name == "wheel_slip_fl") return "wheelSlip_fl";
    if (standard_name == "wheel_slip_fr") return "wheelSlip_fr";
    if (standard_name == "wheel_slip_rl") return "wheelSlip_rl";
    if (standard_name == "wheel_slip_rr") return "wheelSlip_rr";
    
    if (standard_name == "wheel_load_fl") return "wheelLoad_fl";
    if (standard_name == "wheel_load_fr") return "wheelLoad_fr";
    if (standard_name == "wheel_load_rl") return "wheelLoad_rl";
    if (standard_name == "wheel_load_rr") return "wheelLoad_rr";
    
    if (standard_name == "wheel_pressure_fl") return "wheelsPressure_fl";
    if (standard_name == "wheel_pressure_fr") return "wheelsPressure_fr";
    if (standard_name == "wheel_pressure_rl") return "wheelsPressure_rl";
    if (standard_name == "wheel_pressure_rr") return "wheelsPressure_rr";
    
    if (standard_name == "wheel_angular_speed_fl") return "wheelAngularSpeed_fl";
    if (standard_name == "wheel_angular_speed_fr") return "wheelAngularSpeed_fr";
    if (standard_name == "wheel_angular_speed_rl") return "wheelAngularSpeed_rl";
    if (standard_name == "wheel_angular_speed_rr") return "wheelAngularSpeed_rr";
    
    if (standard_name == "tyre_wear_fl") return "tyreWear_fl";
    if (standard_name == "tyre_wear_fr") return "tyreWear_fr";
    if (standard_name == "tyre_wear_rl") return "tyreWear_rl";
    if (standard_name == "tyre_wear_rr") return "tyreWear_rr";
    
    if (standard_name == "tyre_dirty_level_fl") return "tyreDirtyLevel_fl";
    if (standard_name == "tyre_dirty_level_fr") return "tyreDirtyLevel_fr";
    if (standard_name == "tyre_dirty_level_rl") return "tyreDirtyLevel_rl";
    if (standard_name == "tyre_dirty_level_rr") return "tyreDirtyLevel_rr";
    
    if (standard_name == "tyre_core_temp_fl") return "tyreCoreTemperature_fl";
    if (standard_name == "tyre_core_temp_fr") return "tyreCoreTemperature_fr";
    if (standard_name == "tyre_core_temp_rl") return "tyreCoreTemperature_rl";
    if (standard_name == "tyre_core_temp_rr") return "tyreCoreTemperature_rr";
    
    if (standard_name == "tyre_temp_i_fl") return "tyreTempI_fl";
    if (standard_name == "tyre_temp_i_fr") return "tyreTempI_fr";
    if (standard_name == "tyre_temp_i_rl") return "tyreTempI_rl";
    if (standard_name == "tyre_temp_i_rr") return "tyreTempI_rr";
    
    if (standard_name == "tyre_temp_m_fl") return "tyreTempM_fl";
    if (standard_name == "tyre_temp_m_fr") return "tyreTempM_fr";
    if (standard_name == "tyre_temp_m_rl") return "tyreTempM_rl";
    if (standard_name == "tyre_temp_m_rr") return "tyreTempM_rr";
    
    if (standard_name == "tyre_temp_o_fl") return "tyreTempO_fl";
    if (standard_name == "tyre_temp_o_fr") return "tyreTempO_fr";
    if (standard_name == "tyre_temp_o_rl") return "tyreTempO_rl";
    if (standard_name == "tyre_temp_o_rr") return "tyreTempO_rr";
    
    if (standard_name == "brake_temp_fl") return "brakeTemp_fl";
    if (standard_name == "brake_temp_fr") return "brakeTemp_fr";
    if (standard_name == "brake_temp_rl") return "brakeTemp_rl";
    if (standard_name == "brake_temp_rr") return "brakeTemp_rr";
    if (standard_name == "tyre_compound") return "tyreCompound";
    
    if (standard_name == "tyre_contact_point_fl_x") return "tyreContactPoint_fl_x";
    if (standard_name == "tyre_contact_point_fl_y") return "tyreContactPoint_fl_y";
    if (standard_name == "tyre_contact_point_fl_z") return "tyreContactPoint_fl_z";
    
    if (standard_name == "tyre_contact_point_fr_x") return "tyreContactPoint_fr_x";
    if (standard_name == "tyre_contact_point_fr_y") return "tyreContactPoint_fr_y";
    if (standard_name == "tyre_contact_point_fr_z") return "tyreContactPoint_fr_z";
    
    if (standard_name == "tyre_contact_point_rl_x") return "tyreContactPoint_rl_x";
    if (standard_name == "tyre_contact_point_rl_y") return "tyreContactPoint_rl_y";
    if (standard_name == "tyre_contact_point_rl_z") return "tyreContactPoint_rl_z";
    
    if (standard_name == "tyre_contact_point_rr_x") return "tyreContactPoint_rr_x";
    if (standard_name == "tyre_contact_point_rr_y") return "tyreContactPoint_rr_y";
    if (standard_name == "tyre_contact_point_rr_z") return "tyreContactPoint_rr_z";
    
    if (standard_name == "tyre_contact_normal_fl_x") return "tyreContactNormal_fl_x";
    if (standard_name == "tyre_contact_normal_fl_y") return "tyreContactNormal_fl_y";
    if (standard_name == "tyre_contact_normal_fl_z") return "tyreContactNormal_fl_z";
    
    if (standard_name == "tyre_contact_normal_fr_x") return "tyreContactNormal_fr_x";
    if (standard_name == "tyre_contact_normal_fr_y") return "tyreContactNormal_fr_y";
    if (standard_name == "tyre_contact_normal_fr_z") return "tyreContactNormal_fr_z";
    
    if (standard_name == "tyre_contact_normal_rl_x") return "tyreContactNormal_rl_x";
    if (standard_name == "tyre_contact_normal_rl_y") return "tyreContactNormal_rl_y";
    if (standard_name == "tyre_contact_normal_rl_z") return "tyreContactNormal_rl_z";
    
    if (standard_name == "tyre_contact_normal_rr_x") return "tyreContactNormal_rr_x";
    if (standard_name == "tyre_contact_normal_rr_y") return "tyreContactNormal_rr_y";
    if (standard_name == "tyre_contact_normal_rr_z") return "tyreContactNormal_rr_z";
    
    if (standard_name == "tyre_contact_heading_fl_x") return "tyreContactHeading_fl_x";
    if (standard_name == "tyre_contact_heading_fl_y") return "tyreContactHeading_fl_y";
    if (standard_name == "tyre_contact_heading_fl_z") return "tyreContactHeading_fl_z";
    
    if (standard_name == "tyre_contact_heading_fr_x") return "tyreContactHeading_fr_x";
    if (standard_name == "tyre_contact_heading_fr_y") return "tyreContactHeading_fr_y";
    if (standard_name == "tyre_contact_heading_fr_z") return "tyreContactHeading_fr_z";
    
    if (standard_name == "tyre_contact_heading_rl_x") return "tyreContactHeading_rl_x";
    if (standard_name == "tyre_contact_heading_rl_y") return "tyreContactHeading_rl_y";
    if (standard_name == "tyre_contact_heading_rl_z") return "tyreContactHeading_rl_z";
    
    if (standard_name == "tyre_contact_heading_rr_x") return "tyreContactHeading_rr_x";
    if (standard_name == "tyre_contact_heading_rr_y") return "tyreContactHeading_rr_y";
    if (standard_name == "tyre_contact_heading_rr_z") return "tyreContactHeading_rr_z";
    
    if (standard_name == "camber_deg_fl") return "camberDEG_fl";
    if (standard_name == "camber_deg_fr") return "camberDEG_fr";
    if (standard_name == "camber_deg_rl") return "camberDEG_rl";
    if (standard_name == "camber_deg_rr") return "camberDEG_rr";
    
    if (standard_name == "susp_travel_fl") return "suspensionTravel_fl";
    if (standard_name == "susp_travel_fr") return "suspensionTravel_fr";
    if (standard_name == "susp_travel_rl") return "suspensionTravel_rl";
    if (standard_name == "susp_travel_rr") return "suspensionTravel_rr";
    
    if (standard_name == "damper_vel_fl") return "damperVelocity_fl";
    if (standard_name == "damper_vel_fr") return "damperVelocity_fr";
    if (standard_name == "damper_vel_rl") return "damperVelocity_rl";
    if (standard_name == "damper_vel_rr") return "damperVelocity_rr";
    
    if (standard_name == "ride_height_f") return "rideHeight_f";
    if (standard_name == "ride_height_r") return "rideHeight_r";
    if (standard_name == "cg_height") return "cgHeight";
    
    // systems
    if (standard_name == "drs") return "drs";
    if (standard_name == "tc") return "tc";
    if (standard_name == "abs") return "abs";
    if (standard_name == "brake_bias") return "brakeBias";
    if (standard_name == "kers_charge") return "kersCharge";
    if (standard_name == "kers_input") return "kersInput";
    if (standard_name == "auto_shifter_on") return "autoShifterOn";
    if (standard_name == "turbo_boost") return "turboBoost";
    if (standard_name == "engine_brake") return "engineBrake";
    if (standard_name == "ers_recovery_level") return "ersRecoveryLevel";
    if (standard_name == "ers_power_level") return "ersPowerLevel";
    if (standard_name == "ers_heat_charging") return "ersHeatCharging";
    if (standard_name == "ers_is_charging") return "ersIsCharging";
    if (standard_name == "kers_current_kj") return "kersCurrentKJ";
    if (standard_name == "drs_available") return "drsAvailable";
    if (standard_name == "drs_enabled") return "drsEnabled";
    if (standard_name == "pit_limiter_on") return "pitLimiterOn";
    
    // environment & session
    if (standard_name == "air_density") return "airDensity";
    if (standard_name == "air_temp") return "airTemp";
    if (standard_name == "road_temp") return "roadTemp";
    if (standard_name == "surface_grip") return "surfaceGrip";
    if (standard_name == "wind_speed") return "windSpeed";
    if (standard_name == "wind_direction") return "windDirection";
    if (standard_name == "session_time_left") return "sessionTimeLeft";
    if (standard_name == "session_status") return "status";
    if (standard_name == "session_type") return "session";
    if (standard_name == "timestamp") return "timestamp";
    
    if (standard_name == "normalized_car_position") return "normalizedCarPosition";
    if (standard_name == "distance_traveled") return "distanceTraveled";
    if (standard_name == "position") return "position";
    if (standard_name == "is_in_pit") return "isInPit";
    if (standard_name == "is_in_pit_lane") return "isInPitLane";
    if (standard_name == "current_sector") return "currentSectorIndex";
    if (standard_name == "last_sector_time") return "lastSectorTime";
    if (standard_name == "penalty_time") return "penaltyTime";
    if (standard_name == "flag") return "flag";
    if (standard_name == "mandatory_pit_done") return "mandatoryPitDone";
    if (standard_name == "is_ai_controlled") return "isAIControlled";
    
    if (standard_name == "current_time") return "currentTime";
    if (standard_name == "last_time") return "lastTime";
    if (standard_name == "best_time") return "bestTime";
    if (standard_name == "split") return "split";
    if (standard_name == "i_current_time") return "iCurrentTime";
    if (standard_name == "i_last_time") return "iLastTime";
    if (standard_name == "i_best_time") return "iBestTime";
    if (standard_name == "number_of_laps") return "numberOfLaps";
    if (standard_name == "completed_laps") return "completedLaps";
    if (standard_name == "replay_time_multiplier") return "replayTimeMultiplier";
    
    if (standard_name == "car_coords_x") return "carCoordinates_x";
    if (standard_name == "car_coords_y") return "carCoordinates_y";
    if (standard_name == "car_coords_z") return "carCoordinates_z";
    if (standard_name == "car_damage_front") return "carDamage_0";
    if (standard_name == "car_damage_rear") return "carDamage_1";
    if (standard_name == "car_damage_left") return "carDamage_2";
    if (standard_name == "car_damage_right") return "carDamage_3";
    if (standard_name == "car_damage_center") return "carDamage_4";
    if (standard_name == "tyres_out") return "numberOfTyresOut";

    return standard_name; // fallback
}

String ACProvider::_open_session_file(const String& file_path, TelemetryFile& infile, AC_SPageStatic& out_static, double& out_samples_per_meter, uint64_t& out_lap_count, std::vector<uint64_t>& out_lap_offsets, int64_t& out_timestamp) {
    if (file_path.is_empty()) return "file path is empty";

    if (!infile.open_read(file_path)) return "could not open file: " + file_path;

    // check signature
    int sig_len = save_file_signature.utf8().length();
    std::vector<char> sig_buffer(sig_len);
    infile.read(sig_buffer.data(), sig_len);
    
    String read_sig = String::utf8(sig_buffer.data(), sig_len);
    if (read_sig != save_file_signature) {
        infile.close();
        return "invalid signature";
    }

    // read timestamp
    infile.read(&out_timestamp, sizeof(int64_t));
    if (infile.fail()) {
        infile.close(); return "failed reading timestamp";
    }

    // read static data
    infile.read(&out_static, sizeof(AC_SPageStatic));
    if (infile.fail()) {
        infile.close(); return "failed reading static data";
    }
    
    // read samples per meter
    infile.read(&out_samples_per_meter, sizeof(double));
    if (infile.fail()) {
        infile.close(); return "failed reading samples per meter";
    }

    // read total laps count
    infile.read(&out_lap_count, sizeof(uint64_t));
    if (infile.fail()) {
        infile.close(); return "failed reading lap count";
    }
    
    // read lap offsets
    out_lap_offsets.resize(out_lap_count);
    if (out_lap_count > 0) {
        infile.read(out_lap_offsets.data(), out_lap_count * sizeof(uint64_t));
        if (infile.fail()) {
            infile.close(); return "failed reading lap offsets";
        }
    }

    return "";
}

void ACProvider::_unwrap_lap_positions(AC_LapDataChannels& lap) const {
    // compatibility for old telemetry files (before commit 'e35eb69')
    if (!lap.normalizedCarPosition.empty()) {
        float base_offset = 0.0f;
        float prev_pos = lap.normalizedCarPosition[0];
        for (size_t j = 1; j < lap.normalizedCarPosition.size(); ++j) {
            float curr_pos = lap.normalizedCarPosition[j];
            if (curr_pos - prev_pos < -0.5f) {
                base_offset += 1.0f;
            } else if (curr_pos - prev_pos > 0.5f) {
                base_offset -= 1.0f;
            }
            prev_pos = curr_pos;
            lap.normalizedCarPosition[j] = curr_pos + base_offset;
        }
    }
}

ACProvider::LapSummary ACProvider::_summarize_lap(const AC_LapDataChannels& lap, const AC_SPageStatic& stat, Dictionary& out_sec_norm, Dictionary& out_sec_m) const {
    LapSummary sum;
    sum.snapshot_count = (int)lap.speedKmh.size();
    sum.timestamp_count = (int)lap.timestamp.size();

    int current_sec_idx = lap.currentSectorIndex.empty() ? 0 : lap.currentSectorIndex[0];
    struct SecAcc {
        bool used = false;
        float vmax = 0.0f;
        float vmin = 0.0f;
        float speed_sum = 0.0f;
        int count = 0;
        int throttle_cnt = 0;
        int brake_cnt = 0;
    };
    SecAcc fast_sec[16];
    std::map<int, SecAcc> extra_sec;

    const size_t n_speed = lap.speedKmh.size();
    const size_t n_sec = lap.currentSectorIndex.size();
    const size_t n_gas = lap.gas.size();
    const size_t n_brk = lap.brake.size();
    const size_t n_lst = lap.lastSectorTime.size();
    const size_t n_ict = lap.iCurrentTime.size();
    const size_t n_pos = lap.normalizedCarPosition.size();

    for (size_t j = 0; j < n_speed; j++) {
        int loop_sec_idx = j < n_sec ? lap.currentSectorIndex[j] : 0;

        if (j < n_sec && loop_sec_idx != current_sec_idx) {
            if (j < n_lst && j < n_ict &&
                lap.lastSectorTime[j] > 0 && lap.lastSectorTime[j] <= lap.iCurrentTime[j] + 2000) {
                sum.sector_times[current_sec_idx] = lap.lastSectorTime[j];
            }

            if (loop_sec_idx > current_sec_idx) {
                if (!out_sec_norm.has(current_sec_idx) && j < n_pos) {
                    float pos = lap.normalizedCarPosition[j];
                    out_sec_norm[current_sec_idx] = pos;
                    out_sec_m[current_sec_idx] = pos * stat.trackSPlineLength;
                }
            }

            current_sec_idx = loop_sec_idx;
        }

        float speed = lap.speedKmh[j];
        float gas = j < n_gas ? lap.gas[j] : 0.0f;
        float brake = j < n_brk ? lap.brake[j] : 0.0f;

        SecAcc& acc = (loop_sec_idx >= 0 && loop_sec_idx < 16) ? fast_sec[loop_sec_idx] : extra_sec[loop_sec_idx];
        if (!acc.used) {
            acc.used = true;
            acc.vmax = speed;
            acc.vmin = speed;
        } else {
            if (speed > acc.vmax) acc.vmax = speed;
            if (speed < acc.vmin) acc.vmin = speed;
        }
        acc.speed_sum += speed;
        acc.count++;
        if (gas > 0.05f) acc.throttle_cnt++;
        if (brake > 0.05f) acc.brake_cnt++;

        if (speed > sum.top_speed) {
            sum.top_speed = speed;
        }
    }
    sum.end_sec_idx = current_sec_idx;

    auto emit_sec = [&](int s_idx, const SecAcc& acc) {
        if (!acc.used || acc.count == 0) return;
        Dictionary s_dict;
        s_dict["vmax_kmh"] = acc.vmax;
        s_dict["vmin_kmh"] = acc.vmin;
        s_dict["avg_speed_kmh"] = acc.speed_sum / acc.count;
        s_dict["throttle_pct"] = (float)acc.throttle_cnt / acc.count * 100.0f;
        s_dict["brake_pct"] = (float)acc.brake_cnt / acc.count * 100.0f;
        sum.sectors_data[s_idx] = s_dict;
    };
    for (int s = 0; s < 16; ++s) emit_sec(s, fast_sec[s]);
    for (const auto& pair : extra_sec) emit_sec(pair.first, pair.second);

    if (!lap.normalizedCarPosition.empty()) {
        sum.has_positions = true;
        sum.pos_count = lap.normalizedCarPosition.size();
        sum.first_pos = lap.normalizedCarPosition.front();
        sum.last_pos = lap.normalizedCarPosition.back();

        float total_progression = 0.0f;
        for (size_t k = 1; k < lap.normalizedCarPosition.size(); k++) {
            float diff = lap.normalizedCarPosition[k] - lap.normalizedCarPosition[k - 1];
            if (diff < -0.5f) diff += 1.0f;
            if (diff > 0.5f) diff -= 1.0f;
            if (diff > 0.0f && diff < 0.1f) {
                total_progression += diff;
            }
        }
        sum.total_progression = total_progression;
    }

    size_t min_size = std::min({lap.numberOfTyresOut.size(), lap.penaltyTime.size(), lap.flag.size(), lap.isInPitLane.size()});
    for (size_t k = 0; k < min_size; k++) {
        if (lap.numberOfTyresOut[k] >= 4 || lap.penaltyTime[k] > 0.0f || lap.flag[k] == AC_PENALTY_FLAG || lap.isInPitLane[k] == 1) {
            sum.has_penalty_or_offtrack = true;
            break;
        }
    }

    if (!lap.iCurrentTime.empty()) {
        sum.has_iCurrentTime = true;
        sum.back_iCurrentTime = lap.iCurrentTime.back();
        int max_ct = 0;
        for (int t : lap.iCurrentTime) {
            if (t > max_ct && t < INT_MAX) max_ct = t;
        }
        sum.max_iCurrentTime = max_ct;
    }

    if (!lap.iLastTime.empty()) {
        sum.has_iLastTime = true;
        // iLastTime holds 1-2 distinct values per lap
        std::vector<std::pair<int, int>> counts;
        counts.reserve(4);
        int max_cnt = 0;
        int most_freq = 0;
        int max_lt = 0;
        for (int t : lap.iLastTime) {
            if (t > max_lt) max_lt = t;
            if (t > 0 && t < INT_MAX) {
                int c = 1;
                bool found = false;
                for (auto& kv : counts) {
                    if (kv.first == t) {
                        c = ++kv.second;
                        found = true;
                        break;
                    }
                }
                if (!found) counts.push_back({t, 1});
                if (c > max_cnt) {
                    max_cnt = c;
                    most_freq = t;
                }
            }
        }
        sum.most_freq_iLastTime = most_freq;
        sum.max_iLastTime = max_lt;
    }

    if (!lap.iBestTime.empty()) {
        sum.has_iBestTime = true;
        sum.first_iBestTime = lap.iBestTime[0];
    }

    if (!lap.currentSectorIndex.empty() && !lap.lastSectorTime.empty()) {
        size_t n = std::min(lap.currentSectorIndex.size(), lap.lastSectorTime.size());
        for (size_t k = 0; k < n; k++) {
            if (lap.currentSectorIndex[k] == 0 && lap.lastSectorTime[k] > 0) {
                sum.first_sec0_last_sector_time = lap.lastSectorTime[k];
                break;
            }
        }
    }

    if (!lap.fuel.empty()) {
        double consumed = 0.0;
        float prev_fuel = lap.fuel[0];
        for (size_t k = 1; k < lap.fuel.size(); k++) {
            float current_fuel = lap.fuel[k];
            if (current_fuel < prev_fuel) {
                consumed += (prev_fuel - current_fuel);
            }
            prev_fuel = current_fuel;
        }
        sum.fuel_consumed = consumed;
    }

    return sum;
}

bool ACProvider::_scan_session_summaries(const String& file_path, AC_SPageStatic& out_static, double& out_spm, uint64_t& out_lap_count, int64_t& out_timestamp, std::vector<LapSummary>& out_summaries, Dictionary& out_sec_norm, Dictionary& out_sec_m, double& out_total_driven, int& out_session_type) {
    out_summaries.clear();
    out_sec_norm = Dictionary();
    out_sec_m = Dictionary();
    out_total_driven = 0.0;
    out_session_type = -1;

    TelemetryFile infile;
    std::vector<uint64_t> offsets;
    String err = _open_session_file(file_path, infile, out_static, out_spm, out_lap_count, offsets, out_timestamp);
    if (!err.is_empty()) return false;

    out_summaries.reserve(out_lap_count);
    bool found_session_type = false;
    bool has_prev_pos = false;
    double prev_driven_pos = 0.0;

    AC_LapDataChannels lap;
    for (uint64_t i = 0; i < out_lap_count; ++i) {
        infile.seekg(offsets[i]);
        lap.read_from_stream(infile);
        if (infile.fail()) {
            infile.close();
            return false;
        }

        if (lap.speedKmh.empty()) continue;

        _unwrap_lap_positions(lap);

        if (!found_session_type && !lap.session.empty()) {
            out_session_type = lap.session[0];
            found_session_type = true;
        }

        for (size_t j = 0; j < lap.normalizedCarPosition.size(); j++) {
            double curr_pos = lap.normalizedCarPosition[j];
            if (has_prev_pos) {
                double diff = curr_pos - prev_driven_pos;
                if (diff < -0.5 && prev_driven_pos > 0.8 && curr_pos < 0.2) {
                    diff += 1.0;
                } else if (diff > 0.5 && prev_driven_pos < 0.2 && curr_pos > 0.8) {
                    diff -= 1.0;
                }
                if (std::abs(diff) > 0.1) {
                    diff = 0.0; // ignore large jumps
                }
                out_total_driven += diff;
            }
            prev_driven_pos = curr_pos;
            has_prev_pos = true;
        }

        out_summaries.push_back(_summarize_lap(lap, out_static, out_sec_norm, out_sec_m));
    }

    infile.close();
    return true;
}

bool ACProvider::_ensure_summaries_loaded() {
    if (summaries_loaded) return true;
    if (loaded_session_file_path.is_empty()) return false;

    AC_SPageStatic stat{};
    double spm = 0.0;
    uint64_t count = 0;
    int64_t ts = 0;
    if (!_scan_session_summaries(loaded_session_file_path, stat, spm, count, ts, loaded_lap_summaries, loaded_sector_positions_norm, loaded_sector_positions_m, loaded_total_driven_laps, loaded_session_type)) {
        return false;
    }

    summaries_loaded = true;
    return true;
}

Dictionary ACProvider::_build_session_metadata(const AC_SPageStatic& stat, uint64_t count, int session_type, const std::vector<LapSummary>& summaries, const Dictionary& sector_positions_norm, const Dictionary& sector_positions_m) const {
    Dictionary meta;

    meta["sim_id"] = "AC";
    meta["track_name"] = wchar_to_gdstring(stat.track, 33).to_lower();
    meta["track_config"] = wchar_to_gdstring(stat.trackConfiguration, 33);
    meta["car_name"] = wchar_to_gdstring(stat.carModel, 33);
    meta["total_laps"] = (int)count;
    meta["sector_count"] = stat.sectorCount;
    meta["session_type"] = session_type;

    Array laps_arr;
    int best_lap_time = 0;

    for (size_t i = 0; i < summaries.size(); i++) {
        const LapSummary& sum = summaries[i];
        Dictionary lap_stats;
        int lap_time = 0;
        Dictionary sector_times = sum.sector_times.duplicate();

        bool is_completed = false;
        if (sum.pos_count > 1 && sum.total_progression > 0.85f) {
            if (i + 1 < summaries.size() && summaries[i + 1].has_positions) {
                // check if it wrapped around the finish line
                if (sum.last_pos > 0.90f && summaries[i + 1].first_pos < 0.10f) {
                    is_completed = true;
                }
            }
        }

        bool is_valid = is_completed && !sum.has_penalty_or_offtrack;
        int next_lap_best_time = 0;
        int real_lap_time = 0;

        // try getting exact time from next lap if exists
        if (i + 1 < summaries.size()) {
            const LapSummary& next_sum = summaries[i + 1];

            if (next_sum.has_iBestTime) {
                next_lap_best_time = next_sum.first_iBestTime;
            }

            if (next_sum.has_iLastTime) {
                int next_most_frequent = next_sum.most_freq_iLastTime;
                int curr_most_frequent = sum.most_freq_iLastTime;

                if (next_most_frequent > 0) {
                    if (curr_most_frequent > 0 && next_most_frequent == curr_most_frequent) {
                        if (std::abs(next_most_frequent - sum.max_iCurrentTime) > 50) {
                            is_valid = false;
                        } else {
                            real_lap_time = next_most_frequent;
                        }
                    } else {
                        real_lap_time = next_most_frequent;
                    }
                }
            }

            if (is_completed && next_sum.first_sec0_last_sector_time > 0) {
                sector_times[sum.end_sec_idx] = next_sum.first_sec0_last_sector_time;
            }
        }

        if (real_lap_time > 0) {
            lap_time = real_lap_time;
        } else if (sum.has_iCurrentTime) {
            lap_time = sum.max_iCurrentTime;
        } else {
            lap_time = 0;
            is_completed = false;
        }

        if (is_valid) {
            // check if it's best. if it is, next lap's best time will be this lap's time
            if (sum.has_iBestTime && sum.first_iBestTime > 0 && lap_time > 0 && lap_time < sum.first_iBestTime) {
                if (next_lap_best_time > 0 && next_lap_best_time != lap_time) {
                    is_valid = false;
                }
            }
        }

        lap_stats["lap_time_ms"] = lap_time;
        lap_stats["sector_times_ms"] = sector_times;
        lap_stats["top_speed_kmh"] = sum.top_speed;
        lap_stats["snapshot_count"] = sum.snapshot_count;
        lap_stats["is_completed"] = is_completed;
        lap_stats["is_valid"] = is_valid;
        lap_stats["fuel_consumed"] = sum.fuel_consumed;
        lap_stats["sectors_data"] = sum.sectors_data.duplicate(true);

        laps_arr.push_back(lap_stats);

        if (is_valid && lap_time > 0 && (best_lap_time == 0 || lap_time < best_lap_time)) {
            best_lap_time = lap_time;
        }
    }

    Dictionary best_sectors_dict;
    for (int i = 0; i < laps_arr.size(); i++) {
        Dictionary lap_dict = laps_arr[i];
        if (!lap_dict["is_completed"]) continue;

        Dictionary sectors = lap_dict["sector_times_ms"];
        Array keys = sectors.keys();
        for (int k = 0; k < keys.size(); k++) {
            int sec_idx = keys[k];
            int time = sectors[sec_idx];
            if (time <= 0) continue;

            if (!best_sectors_dict.has(sec_idx) || time < (int)best_sectors_dict[sec_idx]) {
                best_sectors_dict[sec_idx] = time;
            }
        }
    }

    meta["best_lap_time"] = best_lap_time;
    meta["best_sectors"] = best_sectors_dict;
    meta["sector_positions_norm"] = sector_positions_norm.duplicate();
    meta["sector_positions_m"] = sector_positions_m.duplicate();
    meta["laps"] = laps_arr;

    return meta;
}

Dictionary ACProvider::_static_to_dict(const AC_SPageStatic &s) {
    Dictionary dict;
    
    // raw ac keys
    dict["smVersion"] = wchar_to_gdstring(s.smVersion, 15);
    dict["acVersion"] = wchar_to_gdstring(s.acVersion, 15);
    dict["numberOfSessions"] = s.numberOfSessions;
    dict["numCars"] = s.numCars;
    dict["playerName"] = wchar_to_gdstring(s.playerName, 33);
    dict["playerSurname"] = wchar_to_gdstring(s.playerSurname, 33);
    dict["playerNick"] = wchar_to_gdstring(s.playerNick, 33);
    dict["maxTorque"] = s.maxTorque;
    dict["maxPower"] = s.maxPower;
    dict["maxFuel"] = s.maxFuel;
    dict["suspensionMaxTravel"] = Vector4(s.suspensionMaxTravel[0], s.suspensionMaxTravel[1], s.suspensionMaxTravel[2], s.suspensionMaxTravel[3]);
    dict["tyreRadius"] = Vector4(s.tyreRadius[0], s.tyreRadius[1], s.tyreRadius[2], s.tyreRadius[3]);
    dict["maxTurboBoost"] = s.maxTurboBoost;
    dict["penaltiesEnabled"] = s.penaltiesEnabled;
    dict["aidFuelRate"] = s.aidFuelRate;
    dict["aidTireRate"] = s.aidTireRate;
    dict["aidMechanicalDamage"] = s.aidMechanicalDamage;
    dict["aidAllowTyreBlankets"] = s.aidAllowTyreBlankets;
    dict["aidStability"] = s.aidStability;
    dict["aidAutoClutch"] = s.aidAutoClutch;
    dict["aidAutoBlip"] = s.aidAutoBlip;
    dict["hasDRS"] = s.hasDRS;
    dict["hasERS"] = s.hasERS;
    dict["hasKERS"] = s.hasKERS;
    dict["kersMaxJ"] = s.kersMaxJ;
    dict["engineBrakeSettingsCount"] = s.engineBrakeSettingsCount;
    dict["ersPowerControllerCount"] = s.ersPowerControllerCount;
    dict["ersMaxJ"] = s.ersMaxJ;
    dict["isTimedRace"] = s.isTimedRace;
    dict["hasExtraLap"] = s.hasExtraLap;
    dict["carSkin"] = wchar_to_gdstring(s.carSkin, 33);
    dict["reversedGridPositions"] = s.reversedGridPositions;
    dict["pitWindowStart"] = s.pitWindowStart;
    dict["pitWindowEnd"] = s.pitWindowEnd;
    dict["isOnline"] = s.isOnline;

    // standard multi-sim keys
    // TODO: it can be expanded later
    dict["car_model"] = wchar_to_gdstring(s.carModel, 33);
    dict["track_name"] = wchar_to_gdstring(s.track, 33).to_lower();
    dict["track_config"] = wchar_to_gdstring(s.trackConfiguration, 33);
    dict["track_length"] = s.trackSPlineLength;
    dict["max_rpm"] = s.maxRpm;
    dict["sector_count"] = s.sectorCount;

    return dict;
}

void ACProvider::logging_loop() {
    auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(0.001));
    auto next_tick = std::chrono::steady_clock::now();

    timeBeginPeriod(1);

    int stale_counter = 0;
    int graphic_stale_counter = 0;
    int local_last_graphic_packet_id = -1;
    int max_stale_ticks = 3000; // 3 secs timeout
    int current_session_type = -1;

    while (is_logging) {
        auto now = std::chrono::steady_clock::now();
        if (next_tick < now) {
            next_tick = now + interval;
        } else {
            next_tick += interval;
        }

        if (dataGraphic && dataPhysics) {
            
            // session auto-split check
            if (current_session_type == -1) {
                current_session_type = dataGraphic->session;
            } else if (dataGraphic->session != AC_UNKNOWN && dataGraphic->session != current_session_type) {
                // session changed
                int64_t new_gen = 0;
                {
                    std::lock_guard<std::mutex> lock(data_mutex);
                    if (!sessions_data.empty()) {
                        if (save_to_disk.load()) {
                            int current_count = ++session_type_counts[current_session_type];
                            String session_suffix = _get_session_suffix(current_session_type);
                            if (current_count > 1) {
                                session_suffix += "_" + String::num_int64(current_count);
                            }

                            String output = session_output_file_path;
                            String extension = output.get_extension();
                            String base_path = output.get_basename();
                            String final_path = base_path + session_suffix + "." + extension;
                            
                            if (auto_save_callback) {
                                auto_save_callback(final_path);
                            }
                            
                            std::vector<std::shared_ptr<AC_LapDataChannels>> data_to_save = std::move(sessions_data);
                            sessions_data.clear();
                            AC_SPageStatic static_copy = *dataStatic;
                            double save_spm = samples_per_meter;
                            
                            std::thread([this, data_to_save = std::move(data_to_save), static_copy, save_spm, final_path]() mutable {
                                this->_flush_sessions_to_disk(std::move(data_to_save), static_copy, save_spm, final_path);
                            }).detach();
                        } else {
                            sessions_data.clear();
                        }
                    }
                    new_gen = live_session_gen.fetch_add(1) + 1;
                }

                if (live_session_reset_callback) {
                    live_session_reset_callback(new_gen);
                }
                
                current_session_type = dataGraphic->session;
                last_lap_count = 0;
                last_recorded_meter = -1.0;
            }

            if (dataGraphic->status == AC_OFF) {
                game_disconnected.store(true);
            }

            // graphics packet updates as long as the game process is alive
            // so we're detecting game crash or close with this
            if (dataGraphic->packetId == local_last_graphic_packet_id) {
                graphic_stale_counter++;
                if (graphic_stale_counter > max_stale_ticks) {
                    game_disconnected.store(true);
                }
            } else {
                graphic_stale_counter = 0;
            }
            local_last_graphic_packet_id = dataGraphic->packetId;
            
            
            if (dataGraphic->status != AC_LIVE) {
                stale_counter = 0;
                std::this_thread::sleep_until(next_tick);
                continue;
            }

            if (dataPhysics->packetId == last_physics_packet_id) {
                std::this_thread::sleep_until(next_tick);
                continue;
            }
            last_physics_packet_id = dataPhysics->packetId;

            int completed_lap_to_notify = -1;
            {
                std::lock_guard<std::mutex> lock(data_mutex);

                bool lap_changed = false;
                if (dataGraphic->iCurrentTime < last_i_current_time) {
                    lap_changed = true;
                }
                last_i_current_time = dataGraphic->iCurrentTime;
                
                if (dataGraphic->completedLaps > last_lap_count) {
                    lap_changed = true;
                    last_lap_count = dataGraphic->completedLaps;
                }

                // detect spatial lap crossing to avoid delayed lap timers
                if (!sessions_data.empty() && sessions_data.back() && !sessions_data.back()->normalizedCarPosition.empty()) {
                    float last_pos = sessions_data.back()->normalizedCarPosition.back();
                    if (last_pos > 0.8f && dataGraphic->normalizedCarPosition < 0.2f) {
                        lap_changed = true;
                    }
                    
                    float diff = dataGraphic->normalizedCarPosition - last_pos;
                    if (diff < -0.5f) diff += 1.0f;
                    if (diff > 0.5f) diff -= 1.0f;
                    
                    float teleport_threshold = 0.1f;
                    if (dataStatic->trackSPlineLength > 0.0) {
                        teleport_threshold = 200.0f / dataStatic->trackSPlineLength; // 200 meters
                    }

                    if (std::abs(diff) > teleport_threshold) {
                        lap_changed = true;
                    }
                }

                if (lap_changed || sessions_data.empty()) {
                    bool should_push = true;
                    if (!sessions_data.empty() && sessions_data.back()) {
                        auto& last_lap = *sessions_data.back();
                        if (last_lap.timestamp.size() < 10) {
                            should_push = false;
                        }
                    }

                    if (should_push) {
                        if (!sessions_data.empty()) {
                            completed_lap_to_notify = (int)sessions_data.size() - 1;
                        }
                        sessions_data.push_back(std::make_shared<AC_LapDataChannels>());
                    } else {
                        sessions_data.back()->clear();
                    }
                    last_recorded_meter = -INFINITY;
                }

                // track continuous spline distance
                // graphic position updates at 60Hz, physics at 333Hz.
                // using graphic pos directly causes staircase artifacts.
                // we integrate physics speed for smooth high-frequency distance
                // and soft-correct it to graphic pos.
                static double internal_meter = -1.0;
                
                if (last_recorded_meter == -INFINITY) {
                    internal_meter = -1.0; // reset on new lap
                }
                
                double graphic_spline_pos = dataGraphic->normalizedCarPosition * dataStatic->trackSPlineLength;
                
                if (internal_meter < 0.0 || dataStatic->trackSPlineLength <= 0.0) {
                    internal_meter = graphic_spline_pos;
                } else {
                    int packet_diff = dataPhysics->packetId - last_physics_packet_id;
                    if (packet_diff > 0 && packet_diff < 100) {
                        double dt = packet_diff / 333.333333333; // 333Hz physics tick
                        internal_meter += (dataPhysics->speedKmh / 3.6) * dt;
                    }
                    
                    // complementary filter: soft-correct towards graphic_spline_pos
                    double diff = graphic_spline_pos - internal_meter;
                    // handle track wrap-around
                    if (diff < -dataStatic->trackSPlineLength / 2.0) diff += dataStatic->trackSPlineLength;
                    if (diff > dataStatic->trackSPlineLength / 2.0) diff -= dataStatic->trackSPlineLength;
                    
                    if (std::abs(diff) < 20.0) {
                        internal_meter += diff * 0.05; // 5% correction per tick
                    } else {
                        internal_meter = graphic_spline_pos; // hard reset on big jump
                    }
                }
                
                if (dataStatic->trackSPlineLength > 0.0) {
                    while (internal_meter >= dataStatic->trackSPlineLength) internal_meter -= dataStatic->trackSPlineLength;
                    while (internal_meter < 0.0) internal_meter += dataStatic->trackSPlineLength;
                }

                double spline_pos = internal_meter;
                double dist_diff = 0.0;
                
                if (last_recorded_meter >= 0.0) {
                    dist_diff = spline_pos - last_recorded_meter;
                    // fix distance jump when track spline loops
                    if (dist_diff < -dataStatic->trackSPlineLength / 2.0) {
                        dist_diff += dataStatic->trackSPlineLength;
                    } else if (dist_diff > dataStatic->trackSPlineLength / 2.0) {
                        dist_diff -= dataStatic->trackSPlineLength;
                    }
                }
                
                double current_meter = (last_recorded_meter < 0.0) ? spline_pos : (last_recorded_meter + dist_diff);
                double distance_threshold = 1.0 / samples_per_meter;

                // check if we moved enough to record a new sample
                if (last_recorded_meter < 0.0 || std::abs(current_meter - last_recorded_meter) >= distance_threshold) {
                    double old_last_recorded_meter = last_recorded_meter;
                    double direction = 1.0;
                    
                    if (last_recorded_meter < 0.0) {
                        last_recorded_meter = current_meter;
                    } else {
                        double jump_size = std::abs(current_meter - last_recorded_meter);
                        
                        // handle teleport jumps (session restart, pit return, etc..)
                        // if the distance jumped is too large in a single frame
                        // we don't try to interpolate all the way back (cuz that jump is impossible)
                        if (jump_size > 20.0 && dataStatic->trackSPlineLength > 0.0 && 
                            jump_size < dataStatic->trackSPlineLength - 20.0) {
                            last_recorded_meter = current_meter;
                        } else {
                            direction = (current_meter > last_recorded_meter) ? 1.0 : -1.0;
                            last_recorded_meter += distance_threshold * direction;
                            
                            if (dataStatic->trackSPlineLength > 0.0) {
                                if (last_recorded_meter >= dataStatic->trackSPlineLength) {
                                    last_recorded_meter -= dataStatic->trackSPlineLength;
                                } else if (last_recorded_meter < 0.0) {
                                    last_recorded_meter += dataStatic->trackSPlineLength;
                                }
                            }
                        }
                    }
                    
                    auto& lap = *sessions_data.back();

                    // time interpolation pass
                    // since we trigger records based on high-frequency distance (complementary filter above),
                    // we must also interpolate the 60hz graphic time to match the exact moment of this sample.
                    // we use the 333hz physics packet difference to smoothly advance the clock.
                    double smoothed_timestamp = dataGraphic->iCurrentTime / 1000.0;
                    int32_t smoothed_iCurrentTime = dataGraphic->iCurrentTime;
                    double smoothed_normalizedCarPosition = dataGraphic->normalizedCarPosition;
                    float smoothed_distanceTraveled = dataGraphic->distanceTraveled;

                    if (dataStatic->trackSPlineLength > 0.0) {
                        smoothed_normalizedCarPosition = last_recorded_meter / dataStatic->trackSPlineLength;
                    }

                    if (!lap.timestamp.empty() && old_last_recorded_meter >= 0.0) {
                        int packet_diff = dataPhysics->packetId - lap.packetId_physics.back();
                        if (packet_diff > 0 && packet_diff < 1000) {
                            double dt = packet_diff * (1.0 / 333.333333333); // ac physics is 333hz
                            smoothed_timestamp = lap.timestamp.back() + dt;
                            smoothed_iCurrentTime = lap.iCurrentTime.back() + static_cast<int32_t>(dt * 1000.0);
                        }
                        smoothed_distanceTraveled = lap.distanceTraveled.back() + distance_threshold * direction;
                    }

                    // graphic basics
                    lap.timestamp.push_back(smoothed_timestamp);
                    lap.packetId_graphic.push_back(dataGraphic->packetId);
                    lap.iCurrentTime.push_back(smoothed_iCurrentTime);
                    lap.iLastTime.push_back(dataGraphic->iLastTime);
                    lap.iBestTime.push_back(dataGraphic->iBestTime);
                    lap.normalizedCarPosition.push_back(smoothed_normalizedCarPosition);
                    lap.distanceTraveled.push_back(smoothed_distanceTraveled);
                    lap.replayTimeMultiplier.push_back(dataGraphic->replayTimeMultiplier);
                    lap.numberOfLaps.push_back(dataGraphic->numberOfLaps);
                    lap.completedLaps.push_back(dataGraphic->completedLaps);
                    
                    // graphic strings
                    auto push_str = [](auto& target_vec, const wchar_t* src, size_t size) {
                        target_vec.emplace_back();
                        std::memcpy(target_vec.back().data(), src, size * sizeof(wchar_t));
                    };
                    push_str(lap.currentTime, dataGraphic->currentTime, 15);
                    push_str(lap.lastTime, dataGraphic->lastTime, 15);
                    push_str(lap.bestTime, dataGraphic->bestTime, 15);
                    push_str(lap.split, dataGraphic->split, 15);
                    push_str(lap.tyreCompound, dataGraphic->tyreCompound, 33);

                    // physics basics
                    lap.packetId_physics.push_back(dataPhysics->packetId);
                    lap.gas.push_back(dataPhysics->gas);
                    lap.brake.push_back(dataPhysics->brake);
                    lap.fuel.push_back(dataPhysics->fuel);
                    lap.gear.push_back(dataPhysics->gear);
                    lap.rpms.push_back(dataPhysics->rpms);
                    lap.steerAngle.push_back(dataPhysics->steerAngle);
                    lap.speedKmh.push_back(dataPhysics->speedKmh);
                    lap.isAIControlled.push_back(dataPhysics->isAIControlled);

                    // vectors
                    lap.velocity_x.push_back(dataPhysics->velocity[0]);
                    lap.velocity_y.push_back(dataPhysics->velocity[1]);
                    lap.velocity_z.push_back(dataPhysics->velocity[2]);
                    
                    lap.accG_x.push_back(dataPhysics->accG[0]);
                    lap.accG_y.push_back(dataPhysics->accG[1]);
                    lap.accG_z.push_back(dataPhysics->accG[2]);

                    // wheels
                    lap.wheelSlip_fl.push_back(dataPhysics->wheelSlip[0]);
                    lap.wheelSlip_fr.push_back(dataPhysics->wheelSlip[1]);
                    lap.wheelSlip_rl.push_back(dataPhysics->wheelSlip[2]);
                    lap.wheelSlip_rr.push_back(dataPhysics->wheelSlip[3]);

                    lap.wheelLoad_fl.push_back(dataPhysics->wheelLoad[0]);
                    lap.wheelLoad_fr.push_back(dataPhysics->wheelLoad[1]);
                    lap.wheelLoad_rl.push_back(dataPhysics->wheelLoad[2]);
                    lap.wheelLoad_rr.push_back(dataPhysics->wheelLoad[3]);

                    lap.wheelsPressure_fl.push_back(dataPhysics->wheelsPressure[0]);
                    lap.wheelsPressure_fr.push_back(dataPhysics->wheelsPressure[1]);
                    lap.wheelsPressure_rl.push_back(dataPhysics->wheelsPressure[2]);
                    lap.wheelsPressure_rr.push_back(dataPhysics->wheelsPressure[3]);

                    lap.wheelAngularSpeed_fl.push_back(dataPhysics->wheelAngularSpeed[0]);
                    lap.wheelAngularSpeed_fr.push_back(dataPhysics->wheelAngularSpeed[1]);
                    lap.wheelAngularSpeed_rl.push_back(dataPhysics->wheelAngularSpeed[2]);
                    lap.wheelAngularSpeed_rr.push_back(dataPhysics->wheelAngularSpeed[3]);

                    lap.tyreWear_fl.push_back(dataPhysics->tyreWear[0]);
                    lap.tyreWear_fr.push_back(dataPhysics->tyreWear[1]);
                    lap.tyreWear_rl.push_back(dataPhysics->tyreWear[2]);
                    lap.tyreWear_rr.push_back(dataPhysics->tyreWear[3]);

                    lap.tyreDirtyLevel_fl.push_back(dataPhysics->tyreDirtyLevel[0]);
                    lap.tyreDirtyLevel_fr.push_back(dataPhysics->tyreDirtyLevel[1]);
                    lap.tyreDirtyLevel_rl.push_back(dataPhysics->tyreDirtyLevel[2]);
                    lap.tyreDirtyLevel_rr.push_back(dataPhysics->tyreDirtyLevel[3]);

                    lap.tyreCoreTemperature_fl.push_back(dataPhysics->tyreCoreTemperature[0]);
                    lap.tyreCoreTemperature_fr.push_back(dataPhysics->tyreCoreTemperature[1]);
                    lap.tyreCoreTemperature_rl.push_back(dataPhysics->tyreCoreTemperature[2]);
                    lap.tyreCoreTemperature_rr.push_back(dataPhysics->tyreCoreTemperature[3]);

                    lap.camberRAD_fl.push_back(dataPhysics->camberRAD[0]);
                    lap.camberRAD_fr.push_back(dataPhysics->camberRAD[1]);
                    lap.camberRAD_rl.push_back(dataPhysics->camberRAD[2]);
                    lap.camberRAD_rr.push_back(dataPhysics->camberRAD[3]);

                    lap.suspensionTravel_fl.push_back(dataPhysics->suspensionTravel[0]);
                    lap.suspensionTravel_fr.push_back(dataPhysics->suspensionTravel[1]);
                    lap.suspensionTravel_rl.push_back(dataPhysics->suspensionTravel[2]);
                    lap.suspensionTravel_rr.push_back(dataPhysics->suspensionTravel[3]);

                    lap.brakeTemp_fl.push_back(dataPhysics->brakeTemp[0]);
                    lap.brakeTemp_fr.push_back(dataPhysics->brakeTemp[1]);
                    lap.brakeTemp_rl.push_back(dataPhysics->brakeTemp[2]);
                    lap.brakeTemp_rr.push_back(dataPhysics->brakeTemp[3]);

                    lap.tyreTempI_fl.push_back(dataPhysics->tyreTempI[0]);
                    lap.tyreTempI_fr.push_back(dataPhysics->tyreTempI[1]);
                    lap.tyreTempI_rl.push_back(dataPhysics->tyreTempI[2]);
                    lap.tyreTempI_rr.push_back(dataPhysics->tyreTempI[3]);

                    lap.tyreTempM_fl.push_back(dataPhysics->tyreTempM[0]);
                    lap.tyreTempM_fr.push_back(dataPhysics->tyreTempM[1]);
                    lap.tyreTempM_rl.push_back(dataPhysics->tyreTempM[2]);
                    lap.tyreTempM_rr.push_back(dataPhysics->tyreTempM[3]);

                    lap.tyreTempO_fl.push_back(dataPhysics->tyreTempO[0]);
                    lap.tyreTempO_fr.push_back(dataPhysics->tyreTempO[1]);
                    lap.tyreTempO_rl.push_back(dataPhysics->tyreTempO[2]);
                    lap.tyreTempO_rr.push_back(dataPhysics->tyreTempO[3]);

                    // tyre contact point
                    lap.tyreContactPoint_fl_x.push_back(dataPhysics->tyreContactPoint[0][0]);
                    lap.tyreContactPoint_fl_y.push_back(dataPhysics->tyreContactPoint[0][1]);
                    lap.tyreContactPoint_fl_z.push_back(dataPhysics->tyreContactPoint[0][2]);
                    lap.tyreContactPoint_fr_x.push_back(dataPhysics->tyreContactPoint[1][0]);
                    lap.tyreContactPoint_fr_y.push_back(dataPhysics->tyreContactPoint[1][1]);
                    lap.tyreContactPoint_fr_z.push_back(dataPhysics->tyreContactPoint[1][2]);
                    lap.tyreContactPoint_rl_x.push_back(dataPhysics->tyreContactPoint[2][0]);
                    lap.tyreContactPoint_rl_y.push_back(dataPhysics->tyreContactPoint[2][1]);
                    lap.tyreContactPoint_rl_z.push_back(dataPhysics->tyreContactPoint[2][2]);
                    lap.tyreContactPoint_rr_x.push_back(dataPhysics->tyreContactPoint[3][0]);
                    lap.tyreContactPoint_rr_y.push_back(dataPhysics->tyreContactPoint[3][1]);
                    lap.tyreContactPoint_rr_z.push_back(dataPhysics->tyreContactPoint[3][2]);

                    // tyre contact normal
                    lap.tyreContactNormal_fl_x.push_back(dataPhysics->tyreContactNormal[0][0]);
                    lap.tyreContactNormal_fl_y.push_back(dataPhysics->tyreContactNormal[0][1]);
                    lap.tyreContactNormal_fl_z.push_back(dataPhysics->tyreContactNormal[0][2]);
                    lap.tyreContactNormal_fr_x.push_back(dataPhysics->tyreContactNormal[1][0]);
                    lap.tyreContactNormal_fr_y.push_back(dataPhysics->tyreContactNormal[1][1]);
                    lap.tyreContactNormal_fr_z.push_back(dataPhysics->tyreContactNormal[1][2]);
                    lap.tyreContactNormal_rl_x.push_back(dataPhysics->tyreContactNormal[2][0]);
                    lap.tyreContactNormal_rl_y.push_back(dataPhysics->tyreContactNormal[2][1]);
                    lap.tyreContactNormal_rl_z.push_back(dataPhysics->tyreContactNormal[2][2]);
                    lap.tyreContactNormal_rr_x.push_back(dataPhysics->tyreContactNormal[3][0]);
                    lap.tyreContactNormal_rr_y.push_back(dataPhysics->tyreContactNormal[3][1]);
                    lap.tyreContactNormal_rr_z.push_back(dataPhysics->tyreContactNormal[3][2]);

                    // tyre contact heading
                    lap.tyreContactHeading_fl_x.push_back(dataPhysics->tyreContactHeading[0][0]);
                    lap.tyreContactHeading_fl_y.push_back(dataPhysics->tyreContactHeading[0][1]);
                    lap.tyreContactHeading_fl_z.push_back(dataPhysics->tyreContactHeading[0][2]);
                    lap.tyreContactHeading_fr_x.push_back(dataPhysics->tyreContactHeading[1][0]);
                    lap.tyreContactHeading_fr_y.push_back(dataPhysics->tyreContactHeading[1][1]);
                    lap.tyreContactHeading_fr_z.push_back(dataPhysics->tyreContactHeading[1][2]);
                    lap.tyreContactHeading_rl_x.push_back(dataPhysics->tyreContactHeading[2][0]);
                    lap.tyreContactHeading_rl_y.push_back(dataPhysics->tyreContactHeading[2][1]);
                    lap.tyreContactHeading_rl_z.push_back(dataPhysics->tyreContactHeading[2][2]);
                    lap.tyreContactHeading_rr_x.push_back(dataPhysics->tyreContactHeading[3][0]);
                    lap.tyreContactHeading_rr_y.push_back(dataPhysics->tyreContactHeading[3][1]);
                    lap.tyreContactHeading_rr_z.push_back(dataPhysics->tyreContactHeading[3][2]);

                    // physics advanced
                    lap.drs.push_back(dataPhysics->drs);
                    lap.tc.push_back(dataPhysics->tc);
                    lap.heading.push_back(dataPhysics->heading);
                    lap.pitch.push_back(dataPhysics->pitch);
                    lap.roll.push_back(dataPhysics->roll);
                    lap.cgHeight.push_back(dataPhysics->cgHeight);
                    lap.pitLimiterOn.push_back(dataPhysics->pitLimiterOn);
                    lap.abs.push_back(dataPhysics->abs);
                    lap.kersCharge.push_back(dataPhysics->kersCharge);
                    lap.kersInput.push_back(dataPhysics->kersInput);
                    lap.autoShifterOn.push_back(dataPhysics->autoShifterOn);
                    lap.rideHeight_f.push_back(dataPhysics->rideHeight[0]);
                    lap.rideHeight_r.push_back(dataPhysics->rideHeight[1]);
                    lap.turboBoost.push_back(dataPhysics->turboBoost);
                    lap.ballast.push_back(dataPhysics->ballast);
                    lap.airDensity.push_back(dataPhysics->airDensity);
                    lap.airTemp.push_back(dataPhysics->airTemp);
                    lap.roadTemp.push_back(dataPhysics->roadTemp);
                    lap.localAngularVel_x.push_back(dataPhysics->localAngularVel[0]);
                    lap.localAngularVel_y.push_back(dataPhysics->localAngularVel[1]);
                    lap.localAngularVel_z.push_back(dataPhysics->localAngularVel[2]);
                    lap.finalFF.push_back(dataPhysics->finalFF);
                    lap.performanceMeter.push_back(dataPhysics->performanceMeter);
                    lap.engineBrake.push_back(dataPhysics->engineBrake);
                    lap.ersRecoveryLevel.push_back(dataPhysics->ersRecoveryLevel);
                    lap.ersPowerLevel.push_back(dataPhysics->ersPowerLevel);
                    lap.ersHeatCharging.push_back(dataPhysics->ersHeatCharging);
                    lap.ersIsCharging.push_back(dataPhysics->ersIsCharging);
                    lap.kersCurrentKJ.push_back(dataPhysics->kersCurrentKJ);
                    lap.drsAvailable.push_back(dataPhysics->drsAvailable);
                    lap.drsEnabled.push_back(dataPhysics->drsEnabled);
                    lap.clutch.push_back(dataPhysics->clutch);
                    lap.brakeBias.push_back(dataPhysics->brakeBias);
                    lap.localVelocity_x.push_back(dataPhysics->localVelocity[0]);
                    lap.localVelocity_y.push_back(dataPhysics->localVelocity[1]);
                    lap.localVelocity_z.push_back(dataPhysics->localVelocity[2]);

                    lap.carDamage_0.push_back(dataPhysics->carDamage[0]);
                    lap.carDamage_1.push_back(dataPhysics->carDamage[1]);
                    lap.carDamage_2.push_back(dataPhysics->carDamage[2]);
                    lap.carDamage_3.push_back(dataPhysics->carDamage[3]);
                    lap.carDamage_4.push_back(dataPhysics->carDamage[4]);
                    lap.numberOfTyresOut.push_back(dataPhysics->numberOfTyresOut);

                    // graphic
                    lap.status.push_back(dataGraphic->status);
                    lap.session.push_back(dataGraphic->session);
                    lap.position.push_back(dataGraphic->position);
                    lap.sessionTimeLeft.push_back(dataGraphic->sessionTimeLeft);
                    lap.isInPit.push_back(dataGraphic->isInPit);
                    lap.currentSectorIndex.push_back(dataGraphic->currentSectorIndex);
                    lap.lastSectorTime.push_back(dataGraphic->lastSectorTime);
                    lap.carCoordinates_x.push_back(dataGraphic->carCoordinates[0]);
                    lap.carCoordinates_y.push_back(dataGraphic->carCoordinates[1]);
                    lap.carCoordinates_z.push_back(dataGraphic->carCoordinates[2]);
                    lap.penaltyTime.push_back(dataGraphic->penaltyTime);
                    lap.flag.push_back(dataGraphic->flag);
                    lap.idealLineOn.push_back(dataGraphic->idealLineOn);
                    lap.isInPitLane.push_back(dataGraphic->isInPitLane);
                    lap.surfaceGrip.push_back(dataGraphic->surfaceGrip);
                    lap.mandatoryPitDone.push_back(dataGraphic->mandatoryPitDone);
                    lap.windSpeed.push_back(dataGraphic->windSpeed);
                    lap.windDirection.push_back(dataGraphic->windDirection);
                }
            }

            if (completed_lap_to_notify >= 0 && live_lap_completed_callback) {
                live_lap_completed_callback(completed_lap_to_notify);
            }
        }

        std::this_thread::sleep_until(next_tick);
    }

    timeEndPeriod(1);
}

#pragma comment(lib, "winmm.lib")

String ACProvider::load_session(const String& file_path) {
    close_session();

    TelemetryFile infile;
    uint64_t count = 0;
    int64_t dummy_ts = 0;
    String err = _open_session_file(file_path, infile, loaded_session_static_data, loaded_session_samples_per_meter, count, loaded_session_lap_offsets, dummy_ts);
    if (!err.is_empty()) {
        close_session();
        return err;
    }

    uint64_t logical_size = infile.get_size();
    infile.close();

    loaded_session_file_path = file_path;
    loaded_session_lap_count = (int)count;

    loaded_visible_lap_offsets.reserve(count);
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t start = loaded_session_lap_offsets[i];
        uint64_t end = (i + 1 < count) ? loaded_session_lap_offsets[i + 1] : logical_size;
        if (end >= start && end - start > sizeof(uint64_t)) {
            loaded_visible_lap_offsets.push_back(start);
        }
    }

    return "";
}

Dictionary ACProvider::get_live_static_data() {
    if (!is_connected_flag || !dataStatic) return Dictionary();
    return _static_to_dict(*dataStatic);
}

Dictionary ACProvider::get_loaded_session_static_data() {
    return _static_to_dict(loaded_session_static_data);
}

double ACProvider::get_loaded_session_lap_fuel_consumption(int lap_index) {
    if (!_ensure_summaries_loaded()) return 0.0;
    if (lap_index < 0 || lap_index >= (int)loaded_lap_summaries.size()) return 0.0;
    return loaded_lap_summaries[lap_index].fuel_consumed;
}

double ACProvider::get_loaded_session_total_fuel_consumption() {
    if (!_ensure_summaries_loaded()) return 0.0;
    double total = 0.0;
    for (size_t i = 0; i < loaded_lap_summaries.size(); i++) {
        total += loaded_lap_summaries[i].fuel_consumed;
    }
    return total;
}

double ACProvider::get_loaded_session_total_laps() {
    if (!_ensure_summaries_loaded()) return 0.0;
    return loaded_total_driven_laps;
}

Dictionary ACProvider::get_loaded_session_lap_stats(int lap_index) {
    Dictionary stats;
    if (!_ensure_summaries_loaded()) return stats;
    if (lap_index < 0 || lap_index >= (int)loaded_lap_summaries.size()) return stats;

    const auto &sum = loaded_lap_summaries[lap_index];
    if (sum.timestamp_count == 0) return stats;

    int lap_time = 0;
    Dictionary sector_times = sum.sector_times.duplicate();
    bool is_completed = sum.pos_count > 1 && sum.total_progression > 0.90f;

    // try to get the exact lap_time and final sector time from the next lap
    if (lap_index + 1 < (int)loaded_lap_summaries.size() && loaded_lap_summaries[lap_index + 1].timestamp_count > 0) {
        const auto &next_sum = loaded_lap_summaries[lap_index + 1];

        lap_time = next_sum.max_iLastTime;
        if (lap_time == 0 && sum.has_iCurrentTime) {
            lap_time = sum.back_iCurrentTime;
        }

        if (is_completed && next_sum.first_sec0_last_sector_time > 0) {
            sector_times[sum.end_sec_idx] = next_sum.first_sec0_last_sector_time;
        }
    } else {
        lap_time = sum.has_iCurrentTime ? sum.back_iCurrentTime : 0;
        is_completed = false;
    }

    stats["lap_time_ms"] = lap_time;
    stats["sector_times_ms"] = sector_times;
    stats["top_speed_kmh"] = sum.top_speed;
    stats["snapshot_count"] = sum.timestamp_count;
    stats["is_completed"] = is_completed;

    return stats;
}

Dictionary ACProvider::calculate_lap_time_delta(const String& target_file_path, int target_lap_index, const String& current_file_path, int current_lap_index, const PackedFloat32Array& reference_positions) {
    Dictionary result;
    result["cumulative_delta"] = PackedFloat32Array();
    result["delta_rate"] = PackedFloat32Array();

    if (target_file_path.is_empty() || target_lap_index < 0 || current_lap_index < 0) return result;
    
    String actual_curr_path = current_file_path.is_empty() ? target_file_path : current_file_path;

    double session_spm = 1.0;

    auto load_lap = [this, &session_spm](String file_path, int lap_index, AC_LapDataChannels &out_lap) -> bool {
        TelemetryFile infile;
        AC_SPageStatic stat;
        double spm;
        uint64_t count;
        std::vector<uint64_t> offsets;

        int64_t timestamp = 0;
        if (!_open_session_file(file_path, infile, stat, spm, count, offsets, timestamp).is_empty()) {
            return false;
        }

        if (lap_index < 0 || lap_index >= count) return false;

        session_spm = spm;

        infile.seekg(offsets[lap_index]);
        out_lap.read_from_stream(infile);
        return true;
    };

    AC_LapDataChannels target_lap, current_lap;
    if (!load_lap(target_file_path, target_lap_index, target_lap)) return result;
    
    if (actual_curr_path == target_file_path && current_lap_index == target_lap_index) {
        current_lap = target_lap;
    } else {
        if (!load_lap(actual_curr_path, current_lap_index, current_lap)) return result;
    }

    return calc_lap_time_delta_arrays(
        to_float_array(target_lap.normalizedCarPosition),
        to_float_array(target_lap.timestamp),
        to_float_array(current_lap.normalizedCarPosition),
        to_float_array(current_lap.timestamp),
        session_spm,
        reference_positions
    );
}
