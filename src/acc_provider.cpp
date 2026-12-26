// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#include "acc_provider.h"
#include "helper.h"
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <cmath>
#include <algorithm>
#include <climits>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cstdio>
#include <map>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace godot;

ACCProvider::ACCProvider() {
    hMapPhysics = NULL;
    hMapGraphic = NULL;
    hMapStatic = NULL;
    dataPhysics = nullptr;
    dataGraphic = nullptr;
    dataStatic = nullptr;
}

ACCProvider::~ACCProvider() {
    is_logging = false;
    if (logging_thread.joinable()) {
        logging_thread.join();
    }
    disconnect_provider();
}

bool ACCProvider::check_is_active() {
#ifdef _WIN32
    HANDLE hMapStatic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_static");
    if (hMapStatic) {
        void* map_data = MapViewOfFile(hMapStatic, FILE_MAP_READ, 0, 0, 60);
        if (map_data) {
            String smVersion = wchar_to_gdstring((const wchar_t*)map_data, 15);
            UnmapViewOfFile(map_data);
            CloseHandle(hMapStatic);
            if (smVersion.begins_with("1.7")) return false; // can be improved
            
            HANDLE hMapGraphic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_graphics");
            if (hMapGraphic) {
                void* graphic_data = MapViewOfFile(hMapGraphic, FILE_MAP_READ, 0, 0, sizeof(ACC_SPageGraphic));
                if (graphic_data) {
                    ACC_STATUS status = ((ACC_SPageGraphic*)graphic_data)->status;
                    UnmapViewOfFile(graphic_data);
                    CloseHandle(hMapGraphic);
                    return status != ACC_OFF;
                }
                CloseHandle(hMapGraphic);
            }
            return false;
        }
        CloseHandle(hMapStatic);
    }
#endif
    return false;
}

String ACCProvider::connect_provider() {
    is_connected_flag = false;

    if (dataPhysics) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; }
    if (dataGraphic) { UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; }
    if (hMapPhysics) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; }
    if (hMapGraphic) { CloseHandle(hMapGraphic); hMapGraphic = nullptr; }

    hMapPhysics = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_physics");
    if (hMapPhysics == NULL) return "Physics Map Error";

    dataPhysics = (ACC_SPagePhysics*)MapViewOfFile(hMapPhysics, FILE_MAP_READ, 0, 0, sizeof(ACC_SPagePhysics));
    if (dataPhysics == nullptr) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; return "Physics MapViewOfFile failed"; }

    hMapGraphic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_graphics");
    if (hMapGraphic == NULL) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr; return "Graphic Map Error"; }
    
    dataGraphic = (ACC_SPageGraphic*)MapViewOfFile(hMapGraphic, FILE_MAP_READ, 0, 0, sizeof(ACC_SPageGraphic));
    if (dataGraphic == nullptr) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        CloseHandle(hMapGraphic); hMapGraphic = nullptr; return "Graphic MapViewOfFile failed";
    }

    hMapStatic = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\acpmf_static");
    if (hMapStatic == NULL) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; CloseHandle(hMapGraphic); hMapGraphic = nullptr; return "Static Map Error";
    }
    
    dataStatic = (ACC_SPageStatic*)MapViewOfFile(hMapStatic, FILE_MAP_READ, 0, 0, sizeof(ACC_SPageStatic));
    if (dataStatic == nullptr) {
        UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; CloseHandle(hMapPhysics); hMapPhysics = nullptr;
        UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; CloseHandle(hMapGraphic); hMapGraphic = nullptr;
        CloseHandle(hMapStatic); hMapStatic = nullptr; return "Static MapViewOfFile failed";
    }

    is_connected_flag = true;
    return "";
}

void ACCProvider::disconnect_provider() {
    stop_capture();
    is_connected_flag = false;
    if (dataPhysics) { UnmapViewOfFile(dataPhysics); dataPhysics = nullptr; }
    if (dataGraphic) { UnmapViewOfFile(dataGraphic); dataGraphic = nullptr; }
    if (dataStatic) { UnmapViewOfFile(dataStatic); dataStatic = nullptr; }
    if (hMapPhysics) { CloseHandle(hMapPhysics); hMapPhysics = nullptr; }
    if (hMapGraphic) { CloseHandle(hMapGraphic); hMapGraphic = nullptr; }
    if (hMapStatic) { CloseHandle(hMapStatic); hMapStatic = nullptr; }
}

void ACCProvider::update() {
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

void ACCProvider::set_auto_save_callback(std::function<void(godot::String)> callback) {
    auto_save_callback = callback;
}

void ACCProvider::set_live_lap_completed_callback(std::function<void(int)> callback) {
    live_lap_completed_callback = callback;
}

void ACCProvider::set_live_session_reset_callback(std::function<void(int64_t)> callback) {
    live_session_reset_callback = callback;
}

String ACCProvider::start_capture(const String& output_file_path, bool p_save_to_disk) {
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
    }

    last_lap_count = 0;
    last_physics_packet_id = -1;
    last_i_current_time = 0;
    last_recorded_meter = -1.0;
    game_disconnected.store(false);
    is_logging = true;

    logging_thread = std::thread(&ACCProvider::logging_loop, this);
    return "";
}

String ACCProvider::promote_to_disk(const String& output_file_path) {
    if (!is_connected_flag) return "ACC is not connected.";
    if (!is_logging) return "Telemetry is not working.";
    if (output_file_path.is_empty()) return "Output file path is empty.";

    std::lock_guard<std::mutex> lock(data_mutex);
    if (save_to_disk.load()) return "";
    session_output_file_path = output_file_path;
    save_to_disk.store(true);
    return "";
}

String ACCProvider::stop_capture(const String& output_file_path) {
    if (!is_connected_flag) return "ACC is not connected.";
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

    if (sessions_data.empty()) return "No valid telemetry data was recorded.";
    if (!dataStatic || !dataGraphic) return "Data pointer is null";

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

    std::vector<std::shared_ptr<ACC_LapDataChannels>> data_to_save = std::move(sessions_data);
    sessions_data.clear();
    live_session_gen.fetch_add(1);
    
    ACC_SPageStatic static_copy = *dataStatic;

    double s_spm = samples_per_meter;
    
    std::thread([this, data_to_save = std::move(data_to_save), static_copy, s_spm, final_path]() mutable {
        this->_flush_sessions_to_disk(std::move(data_to_save), static_copy, s_spm, final_path);
    }).detach();

    return final_path;
}

String ACCProvider::_get_session_suffix(int session_enum) {
    switch (session_enum) {
        case ACC_UNKNOWN: return "";
        case ACC_PRACTICE: return ".prac";
        case ACC_QUALIFY: return ".quali";
        case ACC_RACE: return ".race";
        case ACC_HOTLAP: return ".hl";
        case ACC_TIMEATTACK: return ".ta";
        case ACC_DRIFT: return ".drift";
        case ACC_DRAG: return ".drag";
        case ACC_HOTSTINT: return ".hs";
        case ACC_HOTSTINTSUPERPOLE: return ".sp";
        default: return "";
    }
}

void ACCProvider::_flush_sessions_to_disk(std::vector<std::shared_ptr<ACC_LapDataChannels>> data_to_save, ACC_SPageStatic static_data_copy, double save_spm, String path) {
    if (data_to_save.empty()) return;

    std::vector<float> boundaries = get_acc_sectors(wchar_to_gdstring(static_data_copy.track, 33).to_lower());
    for (auto& lap_ptr : data_to_save) {
        if (!lap_ptr || lap_ptr->speedKmh.empty()) continue;
        auto& lap = *lap_ptr;
        int current_sector = 0;
        
        // initialize correct sector for the starting position of the lap
        if (!lap.normalizedCarPosition.empty()) {
            float start_pos = lap.normalizedCarPosition[0];
            while (current_sector < (int)boundaries.size() && start_pos >= boundaries[current_sector]) {
                current_sector++;
            }
        }

        for (size_t j = 0; j < lap.normalizedCarPosition.size(); j++) {
            float pos = lap.normalizedCarPosition[j];
            while (current_sector < (int)boundaries.size() && pos >= boundaries[current_sector]) {
                current_sector++;
            }
            if (j < lap.currentSectorIndex.size()) {
                lap.currentSectorIndex[j] = current_sector;
            }
        }
    }
    
    String os_path = path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }

    CharString cs = os_path.utf8();
    std::string filepath(cs.get_data(), cs.length());

    TelemetryFile outfile;
    if (!outfile.open_write()) return;

    CharString utf8_signature = save_file_signature.utf8();
    outfile.write(utf8_signature.get_data(), utf8_signature.length());
    if (outfile.fail()) { outfile.close(); return; }

    int64_t session_timestamp = Time::get_singleton()->get_unix_time_from_system();
    outfile.write(&session_timestamp, sizeof(int64_t));
    if (outfile.fail()) { outfile.close(); return; }

    outfile.write(&static_data_copy, sizeof(ACC_SPageStatic));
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
    std::vector<std::shared_ptr<ACC_LapDataChannels>>().swap(data_to_save);

    outfile.seekp(offsets_pos);
    outfile.write(lap_offsets.data(), total_laps * sizeof(uint64_t));

    outfile.close_and_save(os_path, compression_method == COMPRESSION_ZSTD);
}

bool ACCProvider::is_logging_active() const {
    return is_logging.load();
}

int ACCProvider::get_provider_status() const {
    if (!dataGraphic) return 0;
    return dataGraphic->status;
}

void ACCProvider::apply_math_conversions_in_place(ACC_LapDataChannels& lap) {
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
    to_deg(lap.slipAngle_FL); to_deg(lap.slipAngle_FR); to_deg(lap.slipAngle_RL); to_deg(lap.slipAngle_RR);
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

Dictionary ACCProvider::_lap_to_dict(const ACC_LapDataChannels& c, const ACC_SPageStatic& stat, double spm) {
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
    d["brakeBias_raw"] = to_float_array(c.brakeBias);

    String car_model = wchar_to_gdstring(stat.carModel, 33);
    d["brakeBias"] = to_float_array_offset(c.brakeBias, get_acc_bbias_offset(car_model));
    
    d["localVelocity_x"] = to_float_array(c.localVelocity_x);
    d["localVelocity_y"] = to_float_array(c.localVelocity_y);
    d["localVelocity_z"] = to_float_array(c.localVelocity_z);
    d["chassisSlipAngle"] = calc_chassis_slip_angle(c.localVelocity_x, c.localVelocity_z);
    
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
    d["carCoordinates"] = to_vector3_array(c.carCoordinates);
    d["penaltyTime"] = to_float_array(c.penaltyTime);
    d["flag"] = to_int_array(c.flag);
    d["idealLineOn"] = to_int_array(c.idealLineOn);
    d["isInPitLane"] = to_int_array(c.isInPitLane);
    d["surfaceGrip"] = to_float_array(c.surfaceGrip);
    d["mandatoryPitDone"] = to_int_array(c.mandatoryPitDone);
    d["windSpeed"] = to_float_array(c.windSpeed);
    d["windDirection"] = to_float_array(c.windDirection);

    // acc physics
    d["mz_FL"] = to_float_array(c.mz_FL); d["mz_FR"] = to_float_array(c.mz_FR); d["mz_RL"] = to_float_array(c.mz_RL); d["mz_RR"] = to_float_array(c.mz_RR);
    d["fx_FL"] = to_float_array(c.fx_FL); d["fx_FR"] = to_float_array(c.fx_FR); d["fx_RL"] = to_float_array(c.fx_RL); d["fx_RR"] = to_float_array(c.fx_RR);
    d["fy_FL"] = to_float_array(c.fy_FL); d["fy_FR"] = to_float_array(c.fy_FR); d["fy_RL"] = to_float_array(c.fy_RL); d["fy_RR"] = to_float_array(c.fy_RR);
    PackedFloat32Array sr_fl = to_float_array(c.slipRatio_FL);
    PackedFloat32Array sr_fr = to_float_array(c.slipRatio_FR);
    PackedFloat32Array sr_rl = to_float_array(c.slipRatio_RL);
    PackedFloat32Array sr_rr = to_float_array(c.slipRatio_RR);
    d["slipRatio_FL"] = sr_fl; d["slipRatio_FR"] = sr_fr; d["slipRatio_RL"] = sr_rl; d["slipRatio_RR"] = sr_rr;
    d["peakSlipRatio"] = calc_peak_slip_ratio(sr_fl, sr_fr, sr_rl, sr_rr, c.speedKmh);
    PackedFloat32Array slip_fl = to_float_array(c.slipAngle_FL);
    PackedFloat32Array slip_fr = to_float_array(c.slipAngle_FR);
    PackedFloat32Array slip_rl = to_float_array(c.slipAngle_RL);
    PackedFloat32Array slip_rr = to_float_array(c.slipAngle_RR);
    d["slipAngle_FL"] = slip_fl; d["slipAngle_FR"] = slip_fr; d["slipAngle_RL"] = slip_rl; d["slipAngle_RR"] = slip_rr;

    int balance_smooth_win = std::max(3, (int)std::round(2.0 * spm));
    if (balance_smooth_win % 2 == 0) balance_smooth_win += 1;
    d["understeerAngle"] = calc_understeer_angle(slip_fl, slip_fr, slip_rl, slip_rr, c.speedKmh, balance_smooth_win);
    
    d["tcinAction"] = to_int_array(c.tcinAction);
    d["absInAction"] = to_int_array(c.absInAction);
    
    d["suspensionDamage_FL"] = to_float_array(c.suspensionDamage_FL); d["suspensionDamage_FR"] = to_float_array(c.suspensionDamage_FR); d["suspensionDamage_RL"] = to_float_array(c.suspensionDamage_RL); d["suspensionDamage_RR"] = to_float_array(c.suspensionDamage_RR);
    d["tyreTemp_FL"] = to_float_array(c.tyreTemp_FL); d["tyreTemp_FR"] = to_float_array(c.tyreTemp_FR); d["tyreTemp_RL"] = to_float_array(c.tyreTemp_RL); d["tyreTemp_RR"] = to_float_array(c.tyreTemp_RR);
    d["waterTemp"] = to_float_array(c.waterTemp);
    
    float front_bpressure_mult = get_acc_bpressure_multiplier(car_model, true) * 10.0f; // multiply by 10 to
    float rear_bpressure_mult = get_acc_bpressure_multiplier(car_model, false) * 10.0f; // convert it to bar
    d["brakePressure_FL"] = to_float_array_multiplier(c.brakePressure_FL, front_bpressure_mult);
    d["brakePressure_FR"] = to_float_array_multiplier(c.brakePressure_FR, front_bpressure_mult);
    d["brakePressure_RL"] = to_float_array_multiplier(c.brakePressure_RL, rear_bpressure_mult);
    d["brakePressure_RR"] = to_float_array_multiplier(c.brakePressure_RR, rear_bpressure_mult);

    d["padLife_FL"] = to_float_array(c.padLife_FL); d["padLife_FR"] = to_float_array(c.padLife_FR); d["padLife_RL"] = to_float_array(c.padLife_RL); d["padLife_RR"] = to_float_array(c.padLife_RR);
    d["discLife_FL"] = to_float_array(c.discLife_FL); d["discLife_FR"] = to_float_array(c.discLife_FR); d["discLife_RL"] = to_float_array(c.discLife_RL); d["discLife_RR"] = to_float_array(c.discLife_RR);
    
    d["kerbVibration"] = to_float_array(c.kerbVibration);
    d["slipVibrations"] = to_float_array(c.slipVibrations);
    d["gVibrations"] = to_float_array(c.gVibrations);
    d["absVibrations"] = to_float_array(c.absVibrations);

    // acc graphic
    d["packetId"] = to_int_array(c.packetId_graphic);
    d["activeCars"] = to_int_array(c.activeCars);
    d["playerCarID"] = to_int_array(c.playerCarID);
    d["penalty"] = to_int_array(c.penalty);
    
    d["TC"] = to_int_array(c.TC);
    d["TCCUT"] = to_int_array(c.TCCUT);
    d["EngineMap"] = to_int_array(c.EngineMap);
    d["ABS"] = to_int_array(c.ABS);
    d["exhaustTemperature"] = to_float_array(c.exhaustTemperature);
    d["isSetupMenuVisible"] = to_int_array(c.isSetupMenuVisible);
    d["mainDisplayIndex"] = to_int_array(c.mainDisplayIndex);
    d["secondaryDisplyIndex"] = to_int_array(c.secondaryDisplyIndex);
    d["fuelXLap"] = to_float_array(c.fuelXLap);
    d["rainLights"] = to_int_array(c.rainLights);
    d["flashingLights"] = to_int_array(c.flashingLights);
    d["lightsStage"] = to_int_array(c.lightsStage);
    d["wiperLV"] = to_int_array(c.wiperLV);
    d["driverStintTotalTimeLeft"] = to_int_array(c.driverStintTotalTimeLeft);
    d["driverStintTimeLeft"] = to_int_array(c.driverStintTimeLeft);
    d["rainTyres"] = to_int_array(c.rainTyres);
    d["sessionIndex"] = to_int_array(c.sessionIndex);
    d["usedFuel"] = to_float_array(c.usedFuel);
    d["deltaLapTime"] = to_string_array(c.deltaLapTime);
    d["iDeltaLapTime"] = to_int_array(c.iDeltaLapTime);
    d["estimatedLapTime"] = to_string_array(c.estimatedLapTime);
    d["iEstimatedLapTime"] = to_int_array(c.iEstimatedLapTime);
    d["isDeltaPositive"] = to_int_array(c.isDeltaPositive);
    d["iSplit"] = to_int_array(c.iSplit);
    d["isValidLap"] = to_int_array(c.isValidLap);
    d["fuelEstimatedLaps"] = to_float_array(c.fuelEstimatedLaps);
    d["trackStatus"] = to_string_array(c.trackStatus);
    d["missingMandatoryPits"] = to_int_array(c.missingMandatoryPits);
    d["Clock"] = to_float_array(c.Clock);
    d["directionLightsLeft"] = to_int_array(c.directionLightsLeft);
    d["directionLightsRight"] = to_int_array(c.directionLightsRight);
    d["GlobalYellow"] = to_int_array(c.GlobalYellow);
    d["GlobalYellow1"] = to_int_array(c.GlobalYellow1);
    d["GlobalYellow2"] = to_int_array(c.GlobalYellow2);
    d["GlobalYellow3"] = to_int_array(c.GlobalYellow3);
    d["GlobalWhite"] = to_int_array(c.GlobalWhite);
    d["GlobalGreen"] = to_int_array(c.GlobalGreen);
    d["GlobalChequered"] = to_int_array(c.GlobalChequered);
    d["GlobalRed"] = to_int_array(c.GlobalRed);
    d["mfdTyreSet"] = to_int_array(c.mfdTyreSet);
    d["mfdFuelToAdd"] = to_float_array(c.mfdFuelToAdd);
    d["mfdTyrePressureLF"] = to_float_array(c.mfdTyrePressureLF);
    d["mfdTyrePressureRF"] = to_float_array(c.mfdTyrePressureRF);
    d["mfdTyrePressureLR"] = to_float_array(c.mfdTyrePressureLR);
    d["mfdTyrePressureRR"] = to_float_array(c.mfdTyrePressureRR);
    d["trackGripStatus"] = to_int_array(c.trackGripStatus);
    d["rainIntensity"] = to_int_array(c.rainIntensity);
    d["rainIntensityIn10min"] = to_int_array(c.rainIntensityIn10min);
    d["rainIntensityIn30min"] = to_int_array(c.rainIntensityIn30min);
    d["currentTyreSet"] = to_int_array(c.currentTyreSet);
    d["strategyTyreSet"] = to_int_array(c.strategyTyreSet);
    d["gapAhead"] = to_int_array(c.gapAhead);
    d["gapBehind"] = to_int_array(c.gapBehind);

    return d;
}

Dictionary ACCProvider::get_live_snapshot() {
    if (!is_connected_flag || !dataPhysics || !dataGraphic) {
        return Dictionary();
    }
    // copy last lap to prevent modification
    ACC_LapDataChannels lap_copy;
    ACC_SPageStatic static_copy{};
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

Dictionary ACCProvider::get_live_frame() {
    if (!is_connected_flag || !dataPhysics || !dataGraphic) {
        return Dictionary();
    }

    ACC_SPagePhysics phys = *dataPhysics;
    ACC_SPageGraphic gfx = *dataGraphic;
    String car_model = dataStatic ? wchar_to_gdstring(dataStatic->carModel, 33) : String("");

    int player_id = gfx.playerCarID;
    int found_index = 0;
    if (player_id >= 0 && player_id < 60 && gfx.carID[player_id] == player_id) {
        found_index = player_id;
    } else if (player_id >= 0) {
        for (int i = 0; i < 60; ++i) {
            if (gfx.carID[i] == player_id) {
                found_index = i;
                break;
            }
        }
    }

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
    d["car_position"] = Vector3(gfx.carCoordinates[found_index][0], gfx.carCoordinates[found_index][1], gfx.carCoordinates[found_index][2]);
    d["position"] = gfx.position;

    d["speed"] = phys.speedKmh;
    d["rpm"] = phys.rpms;
    d["gear"] = phys.gear - 1;
    d["throttle"] = phys.gas * 100.0f;
    d["brake"] = phys.brake * 100.0f;
    d["clutch"] = (1.0f - phys.clutch) * 100.0f;
    d["steer_angle"] = phys.steerAngle * 100.0f;
    d["fuel"] = phys.fuel;
    d["brake_bias"] = phys.brakeBias * 100.0f + get_acc_bbias_offset(car_model);
    d["tc"] = gfx.TC;
    d["tc_cut"] = gfx.TCCUT;
    d["abs"] = gfx.ABS;
    d["engine_map"] = gfx.EngineMap;
    d["tc_in_action"] = phys.tcinAction != 0;
    d["abs_in_action"] = phys.absInAction != 0;

    d["tyre_temp_core"] = Vector4(phys.tyreCoreTemperature[0], phys.tyreCoreTemperature[1], phys.tyreCoreTemperature[2], phys.tyreCoreTemperature[3]);
    d["tyre_temp_i"] = Vector4(phys.tyreTempI[0], phys.tyreTempI[1], phys.tyreTempI[2], phys.tyreTempI[3]);
    d["tyre_temp_m"] = Vector4(phys.tyreTempM[0], phys.tyreTempM[1], phys.tyreTempM[2], phys.tyreTempM[3]);
    d["tyre_temp_o"] = Vector4(phys.tyreTempO[0], phys.tyreTempO[1], phys.tyreTempO[2], phys.tyreTempO[3]);
    d["tyre_pressure"] = Vector4(phys.wheelsPressure[0], phys.wheelsPressure[1], phys.wheelsPressure[2], phys.wheelsPressure[3]);
    d["tyre_wear"] = Vector4(phys.tyreWear[0], phys.tyreWear[1], phys.tyreWear[2], phys.tyreWear[3]);
    d["brake_temp"] = Vector4(phys.brakeTemp[0], phys.brakeTemp[1], phys.brakeTemp[2], phys.brakeTemp[3]);
    float f_bp = get_acc_bpressure_multiplier(car_model, true) * 10.0f;
    float r_bp = get_acc_bpressure_multiplier(car_model, false) * 10.0f;
    d["brake_pressure"] = Vector4(phys.brakePressure[0] * f_bp, phys.brakePressure[1] * f_bp, phys.brakePressure[2] * r_bp, phys.brakePressure[3] * r_bp);
    d["tyre_compound"] = wchar_to_gdstring(gfx.tyreCompound, 33);

    d["air_temp"] = phys.airTemp;
    d["road_temp"] = phys.roadTemp;
    d["water_temp"] = phys.waterTemp;
    d["wind_speed"] = gfx.windSpeed;
    d["wind_direction"] = gfx.windDirection;
    d["surface_grip"] = gfx.surfaceGrip;
    d["performance_meter"] = phys.performanceMeter;
    d["number_of_tyres_out"] = phys.numberOfTyresOut;
    d["penalty_time"] = gfx.penaltyTime;

    d["is_valid_lap"] = gfx.isValidLap != 0;
    d["fuel_x_lap"] = gfx.fuelXLap;
    d["fuel_estimated_laps"] = gfx.fuelEstimatedLaps;
    d["used_fuel"] = gfx.usedFuel;
    d["i_delta_lap_time"] = gfx.iDeltaLapTime;
    d["i_estimated_lap_time"] = gfx.iEstimatedLapTime;
    d["track_grip_status"] = (int)gfx.trackGripStatus;
    d["rain_intensity"] = (int)gfx.rainIntensity;

    return d;
}

int ACCProvider::get_live_lap_count() {
    std::lock_guard<std::mutex> lock(data_mutex);
    return (int)sessions_data.size();
}

Dictionary ACCProvider::get_live_lap_data(int lap_index) {
    if (!is_connected_flag) return Dictionary();

    std::shared_ptr<ACC_LapDataChannels> lap_ptr;
    ACC_LapDataChannels active_copy;
    bool is_active_lap = false;
    ACC_SPageStatic static_copy{};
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

    ACC_LapDataChannels work = is_active_lap ? std::move(active_copy) : *lap_ptr;
    if (work.speedKmh.empty()) return Dictionary();

    _unwrap_lap_positions(work);
    apply_math_conversions_in_place(work);
    return _lap_to_dict(work, static_copy, spm);
}

bool ACCProvider::_is_windowed_channel(const String& ch) {
    return ch == "steerVelo" ||
           ch == "damperVelocity_fl" || ch == "damperVelocity_fr" || ch == "damperVelocity_rl" || ch == "damperVelocity_rr" ||
           ch == "understeerAngle";
}

ACC_LapDataChannels ACCProvider::_copy_lap_slice(const ACC_LapDataChannels& src, size_t start, size_t count, const std::vector<String>& channels) const {
    ACC_LapDataChannels out;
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
        COPY_ALL(carCoordinates); COPY_ALL(carID); COPY_ALL(activeCars); COPY_ALL(playerCarID);
        COPY_ALL(penaltyTime); COPY_ALL(flag); COPY_ALL(penalty); COPY_ALL(idealLineOn); COPY_ALL(isInPitLane);
        COPY_ALL(surfaceGrip); COPY_ALL(mandatoryPitDone); COPY_ALL(windSpeed); COPY_ALL(windDirection);
        COPY_ALL(mz_FL); COPY_ALL(mz_FR); COPY_ALL(mz_RL); COPY_ALL(mz_RR);
        COPY_ALL(fx_FL); COPY_ALL(fx_FR); COPY_ALL(fx_RL); COPY_ALL(fx_RR);
        COPY_ALL(fy_FL); COPY_ALL(fy_FR); COPY_ALL(fy_RL); COPY_ALL(fy_RR);
        COPY_ALL(slipRatio_FL); COPY_ALL(slipRatio_FR); COPY_ALL(slipRatio_RL); COPY_ALL(slipRatio_RR);
        COPY_ALL(slipAngle_FL); COPY_ALL(slipAngle_FR); COPY_ALL(slipAngle_RL); COPY_ALL(slipAngle_RR);
        COPY_ALL(tcinAction); COPY_ALL(absInAction);
        COPY_ALL(suspensionDamage_FL); COPY_ALL(suspensionDamage_FR); COPY_ALL(suspensionDamage_RL); COPY_ALL(suspensionDamage_RR);
        COPY_ALL(tyreTemp_FL); COPY_ALL(tyreTemp_FR); COPY_ALL(tyreTemp_RL); COPY_ALL(tyreTemp_RR);
        COPY_ALL(waterTemp);
        COPY_ALL(brakePressure_FL); COPY_ALL(brakePressure_FR); COPY_ALL(brakePressure_RL); COPY_ALL(brakePressure_RR);
        COPY_ALL(padLife_FL); COPY_ALL(padLife_FR); COPY_ALL(padLife_RL); COPY_ALL(padLife_RR);
        COPY_ALL(discLife_FL); COPY_ALL(discLife_FR); COPY_ALL(discLife_RL); COPY_ALL(discLife_RR);
        COPY_ALL(kerbVibration); COPY_ALL(slipVibrations); COPY_ALL(gVibrations); COPY_ALL(absVibrations);
        COPY_ALL(TC); COPY_ALL(TCCUT); COPY_ALL(EngineMap); COPY_ALL(ABS); COPY_ALL(exhaustTemperature);
        COPY_ALL(isSetupMenuVisible); COPY_ALL(mainDisplayIndex); COPY_ALL(secondaryDisplyIndex);
        COPY_ALL(fuelXLap); COPY_ALL(rainLights); COPY_ALL(flashingLights); COPY_ALL(lightsStage);
        COPY_ALL(wiperLV); COPY_ALL(driverStintTotalTimeLeft); COPY_ALL(driverStintTimeLeft); COPY_ALL(rainTyres);
        COPY_ALL(sessionIndex); COPY_ALL(usedFuel); COPY_ALL(deltaLapTime); COPY_ALL(iDeltaLapTime);
        COPY_ALL(estimatedLapTime); COPY_ALL(iEstimatedLapTime); COPY_ALL(isDeltaPositive); COPY_ALL(iSplit);
        COPY_ALL(isValidLap); COPY_ALL(fuelEstimatedLaps); COPY_ALL(trackStatus); COPY_ALL(missingMandatoryPits);
        COPY_ALL(Clock); COPY_ALL(directionLightsLeft); COPY_ALL(directionLightsRight);
        COPY_ALL(GlobalYellow); COPY_ALL(GlobalYellow1); COPY_ALL(GlobalYellow2); COPY_ALL(GlobalYellow3);
        COPY_ALL(GlobalWhite); COPY_ALL(GlobalGreen); COPY_ALL(GlobalChequered); COPY_ALL(GlobalRed);
        COPY_ALL(mfdTyreSet); COPY_ALL(mfdFuelToAdd); COPY_ALL(mfdTyrePressureLF); COPY_ALL(mfdTyrePressureRF);
        COPY_ALL(mfdTyrePressureLR); COPY_ALL(mfdTyrePressureRR); COPY_ALL(trackGripStatus);
        COPY_ALL(rainIntensity); COPY_ALL(rainIntensityIn10min); COPY_ALL(rainIntensityIn30min);
        COPY_ALL(currentTyreSet); COPY_ALL(strategyTyreSet); COPY_ALL(gapAhead); COPY_ALL(gapBehind);
        #undef COPY_ALL
        return out;
    }

    #define ENSURE(vec) if (out.vec.empty()) out.vec = copy_vec_slice(src.vec, start, count)

    for (const String& ch : channels) {
        if (ch == "timestamp") { ENSURE(timestamp); continue; }
        if (ch == "packetId_graphic" || ch == "packetId") { ENSURE(packetId_graphic); continue; }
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
        if (ch == "brakeBias" || ch == "brakeBias_raw") { ENSURE(brakeBias); continue; }
        if (ch == "localVelocity_x") { ENSURE(localVelocity_x); continue; }
        if (ch == "localVelocity_y") { ENSURE(localVelocity_y); continue; }
        if (ch == "localVelocity_z") { ENSURE(localVelocity_z); continue; }
        if (ch == "chassisSlipAngle") { ENSURE(localVelocity_x); ENSURE(localVelocity_z); continue; }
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
        if (ch == "mz_FL") { ENSURE(mz_FL); continue; }
        if (ch == "mz_FR") { ENSURE(mz_FR); continue; }
        if (ch == "mz_RL") { ENSURE(mz_RL); continue; }
        if (ch == "mz_RR") { ENSURE(mz_RR); continue; }
        if (ch == "fx_FL") { ENSURE(fx_FL); continue; }
        if (ch == "fx_FR") { ENSURE(fx_FR); continue; }
        if (ch == "fx_RL") { ENSURE(fx_RL); continue; }
        if (ch == "fx_RR") { ENSURE(fx_RR); continue; }
        if (ch == "fy_FL") { ENSURE(fy_FL); continue; }
        if (ch == "fy_FR") { ENSURE(fy_FR); continue; }
        if (ch == "fy_RL") { ENSURE(fy_RL); continue; }
        if (ch == "fy_RR") { ENSURE(fy_RR); continue; }
        if (ch == "slipRatio_FL") { ENSURE(slipRatio_FL); continue; }
        if (ch == "slipRatio_FR") { ENSURE(slipRatio_FR); continue; }
        if (ch == "slipRatio_RL") { ENSURE(slipRatio_RL); continue; }
        if (ch == "slipRatio_RR") { ENSURE(slipRatio_RR); continue; }
        if (ch == "peakSlipRatio") { ENSURE(slipRatio_FL); ENSURE(slipRatio_FR); ENSURE(slipRatio_RL); ENSURE(slipRatio_RR); ENSURE(speedKmh); continue; }
        if (ch == "slipAngle_FL") { ENSURE(slipAngle_FL); continue; }
        if (ch == "slipAngle_FR") { ENSURE(slipAngle_FR); continue; }
        if (ch == "slipAngle_RL") { ENSURE(slipAngle_RL); continue; }
        if (ch == "slipAngle_RR") { ENSURE(slipAngle_RR); continue; }
        if (ch == "understeerAngle") { ENSURE(slipAngle_FL); ENSURE(slipAngle_FR); ENSURE(slipAngle_RL); ENSURE(slipAngle_RR); ENSURE(speedKmh); continue; }
        if (ch == "tcinAction") { ENSURE(tcinAction); continue; }
        if (ch == "absInAction") { ENSURE(absInAction); continue; }
        if (ch == "suspensionDamage_FL") { ENSURE(suspensionDamage_FL); continue; }
        if (ch == "suspensionDamage_FR") { ENSURE(suspensionDamage_FR); continue; }
        if (ch == "suspensionDamage_RL") { ENSURE(suspensionDamage_RL); continue; }
        if (ch == "suspensionDamage_RR") { ENSURE(suspensionDamage_RR); continue; }
        if (ch == "tyreTemp_FL") { ENSURE(tyreTemp_FL); continue; }
        if (ch == "tyreTemp_FR") { ENSURE(tyreTemp_FR); continue; }
        if (ch == "tyreTemp_RL") { ENSURE(tyreTemp_RL); continue; }
        if (ch == "tyreTemp_RR") { ENSURE(tyreTemp_RR); continue; }
        if (ch == "waterTemp") { ENSURE(waterTemp); continue; }
        if (ch == "brakePressure_FL") { ENSURE(brakePressure_FL); continue; }
        if (ch == "brakePressure_FR") { ENSURE(brakePressure_FR); continue; }
        if (ch == "brakePressure_RL") { ENSURE(brakePressure_RL); continue; }
        if (ch == "brakePressure_RR") { ENSURE(brakePressure_RR); continue; }
        if (ch == "padLife_FL") { ENSURE(padLife_FL); continue; }
        if (ch == "padLife_FR") { ENSURE(padLife_FR); continue; }
        if (ch == "padLife_RL") { ENSURE(padLife_RL); continue; }
        if (ch == "padLife_RR") { ENSURE(padLife_RR); continue; }
        if (ch == "discLife_FL") { ENSURE(discLife_FL); continue; }
        if (ch == "discLife_FR") { ENSURE(discLife_FR); continue; }
        if (ch == "discLife_RL") { ENSURE(discLife_RL); continue; }
        if (ch == "discLife_RR") { ENSURE(discLife_RR); continue; }
        if (ch == "kerbVibration") { ENSURE(kerbVibration); continue; }
        if (ch == "slipVibrations") { ENSURE(slipVibrations); continue; }
        if (ch == "gVibrations") { ENSURE(gVibrations); continue; }
        if (ch == "absVibrations") { ENSURE(absVibrations); continue; }
        if (ch == "TC") { ENSURE(TC); continue; }
        if (ch == "TCCUT") { ENSURE(TCCUT); continue; }
        if (ch == "EngineMap") { ENSURE(EngineMap); continue; }
        if (ch == "ABS") { ENSURE(ABS); continue; }
        if (ch == "exhaustTemperature") { ENSURE(exhaustTemperature); continue; }
        if (ch == "fuelXLap") { ENSURE(fuelXLap); continue; }
        if (ch == "usedFuel") { ENSURE(usedFuel); continue; }
        if (ch == "iDeltaLapTime") { ENSURE(iDeltaLapTime); continue; }
        if (ch == "iEstimatedLapTime") { ENSURE(iEstimatedLapTime); continue; }
        if (ch == "isDeltaPositive") { ENSURE(isDeltaPositive); continue; }
        if (ch == "isValidLap") { ENSURE(isValidLap); continue; }
        if (ch == "fuelEstimatedLaps") { ENSURE(fuelEstimatedLaps); continue; }
        if (ch == "rainIntensity") { ENSURE(rainIntensity); continue; }
        if (ch == "trackGripStatus") { ENSURE(trackGripStatus); continue; }
    }

    #undef ENSURE
    return out;
}

Variant ACCProvider::_extract_channel_slice(const ACC_LapDataChannels& c, const String& ch, size_t emit_offset, size_t emit_count, const ACC_SPageStatic& stat, double spm) const {
    if (spm <= 0.0) spm = samples_per_meter;
    int deriv_win = std::max(3, (int)(5.0 * spm));
    if (deriv_win % 2 == 0) deriv_win += 1;

    #define FLT(vec) return to_float_array_slice(c.vec, emit_offset, emit_count)
    #define INTV(vec) return to_int_array_slice(c.vec, emit_offset, emit_count)
    #define STRV(vec) return to_string_array_slice(c.vec, emit_offset, emit_count)

    if (ch == "timestamp") FLT(timestamp);
    if (ch == "packetId_graphic" || ch == "packetId") INTV(packetId_graphic);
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
    if (ch == "brakeBias_raw") FLT(brakeBias);
    if (ch == "brakeBias") {
        String car_model = wchar_to_gdstring(stat.carModel, 33);
        return to_float_array_slice(c.brakeBias, emit_offset, emit_count, 1.0f, get_acc_bbias_offset(car_model));
    }
    if (ch == "localVelocity_x") FLT(localVelocity_x);
    if (ch == "localVelocity_y") FLT(localVelocity_y);
    if (ch == "localVelocity_z") FLT(localVelocity_z);
    if (ch == "chassisSlipAngle") return trim_float_head(calc_chassis_slip_angle(c.localVelocity_x, c.localVelocity_z), (int)emit_offset);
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

    if (ch == "mz_FL") FLT(mz_FL);
    if (ch == "mz_FR") FLT(mz_FR);
    if (ch == "mz_RL") FLT(mz_RL);
    if (ch == "mz_RR") FLT(mz_RR);
    if (ch == "fx_FL") FLT(fx_FL);
    if (ch == "fx_FR") FLT(fx_FR);
    if (ch == "fx_RL") FLT(fx_RL);
    if (ch == "fx_RR") FLT(fx_RR);
    if (ch == "fy_FL") FLT(fy_FL);
    if (ch == "fy_FR") FLT(fy_FR);
    if (ch == "fy_RL") FLT(fy_RL);
    if (ch == "fy_RR") FLT(fy_RR);
    if (ch == "slipRatio_FL") FLT(slipRatio_FL);
    if (ch == "slipRatio_FR") FLT(slipRatio_FR);
    if (ch == "slipRatio_RL") FLT(slipRatio_RL);
    if (ch == "slipRatio_RR") FLT(slipRatio_RR);
    if (ch == "peakSlipRatio") {
        PackedFloat32Array sr_fl = to_float_array(c.slipRatio_FL);
        PackedFloat32Array sr_fr = to_float_array(c.slipRatio_FR);
        PackedFloat32Array sr_rl = to_float_array(c.slipRatio_RL);
        PackedFloat32Array sr_rr = to_float_array(c.slipRatio_RR);
        return trim_float_head(calc_peak_slip_ratio(sr_fl, sr_fr, sr_rl, sr_rr, c.speedKmh), (int)emit_offset);
    }
    if (ch == "slipAngle_FL") FLT(slipAngle_FL);
    if (ch == "slipAngle_FR") FLT(slipAngle_FR);
    if (ch == "slipAngle_RL") FLT(slipAngle_RL);
    if (ch == "slipAngle_RR") FLT(slipAngle_RR);
    if (ch == "understeerAngle") {
        int balance_win = std::max(3, (int)std::round(2.0 * spm));
        if (balance_win % 2 == 0) balance_win += 1;
        PackedFloat32Array sfl = to_float_array(c.slipAngle_FL);
        PackedFloat32Array sfr = to_float_array(c.slipAngle_FR);
        PackedFloat32Array srl = to_float_array(c.slipAngle_RL);
        PackedFloat32Array srr = to_float_array(c.slipAngle_RR);
        return trim_float_head(calc_understeer_angle(sfl, sfr, srl, srr, c.speedKmh, balance_win), (int)emit_offset);
    }
    if (ch == "tcinAction") INTV(tcinAction);
    if (ch == "absInAction") INTV(absInAction);
    if (ch == "suspensionDamage_FL") FLT(suspensionDamage_FL);
    if (ch == "suspensionDamage_FR") FLT(suspensionDamage_FR);
    if (ch == "suspensionDamage_RL") FLT(suspensionDamage_RL);
    if (ch == "suspensionDamage_RR") FLT(suspensionDamage_RR);
    if (ch == "tyreTemp_FL") FLT(tyreTemp_FL);
    if (ch == "tyreTemp_FR") FLT(tyreTemp_FR);
    if (ch == "tyreTemp_RL") FLT(tyreTemp_RL);
    if (ch == "tyreTemp_RR") FLT(tyreTemp_RR);
    if (ch == "waterTemp") FLT(waterTemp);
    if (ch == "brakePressure_FL" || ch == "brakePressure_FR" || ch == "brakePressure_RL" || ch == "brakePressure_RR") {
        String car_model = wchar_to_gdstring(stat.carModel, 33);
        bool is_front = (ch == "brakePressure_FL" || ch == "brakePressure_FR");
        float mult = get_acc_bpressure_multiplier(car_model, is_front) * 10.0f;
        if (ch == "brakePressure_FL") return to_float_array_slice(c.brakePressure_FL, emit_offset, emit_count, mult);
        if (ch == "brakePressure_FR") return to_float_array_slice(c.brakePressure_FR, emit_offset, emit_count, mult);
        if (ch == "brakePressure_RL") return to_float_array_slice(c.brakePressure_RL, emit_offset, emit_count, mult);
        return to_float_array_slice(c.brakePressure_RR, emit_offset, emit_count, mult);
    }
    if (ch == "padLife_FL") FLT(padLife_FL);
    if (ch == "padLife_FR") FLT(padLife_FR);
    if (ch == "padLife_RL") FLT(padLife_RL);
    if (ch == "padLife_RR") FLT(padLife_RR);
    if (ch == "discLife_FL") FLT(discLife_FL);
    if (ch == "discLife_FR") FLT(discLife_FR);
    if (ch == "discLife_RL") FLT(discLife_RL);
    if (ch == "discLife_RR") FLT(discLife_RR);
    if (ch == "kerbVibration") FLT(kerbVibration);
    if (ch == "slipVibrations") FLT(slipVibrations);
    if (ch == "gVibrations") FLT(gVibrations);
    if (ch == "absVibrations") FLT(absVibrations);
    if (ch == "TC") INTV(TC);
    if (ch == "TCCUT") INTV(TCCUT);
    if (ch == "EngineMap") INTV(EngineMap);
    if (ch == "ABS") INTV(ABS);
    if (ch == "exhaustTemperature") FLT(exhaustTemperature);
    if (ch == "fuelXLap") FLT(fuelXLap);
    if (ch == "usedFuel") FLT(usedFuel);
    if (ch == "iDeltaLapTime") INTV(iDeltaLapTime);
    if (ch == "iEstimatedLapTime") INTV(iEstimatedLapTime);
    if (ch == "isDeltaPositive") INTV(isDeltaPositive);
    if (ch == "isValidLap") INTV(isValidLap);
    if (ch == "fuelEstimatedLaps") FLT(fuelEstimatedLaps);
    if (ch == "rainIntensity") INTV(rainIntensity);
    if (ch == "trackGripStatus") INTV(trackGripStatus);

    #undef STRV
    #undef INTV
    #undef FLT
    return Variant();
}

Dictionary ACCProvider::get_live_lap_delta(int64_t expected_gen, int expected_lap_index, int from_index, const PackedStringArray& channels) {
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
    int balance_half = std::max(3, (int)std::round(2.0 * spm)) / 2;
    int tail_margin = std::max(deriv_half, balance_half) + 1;

    ACC_LapDataChannels slice;
    ACC_SPageStatic static_copy{};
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

        const ACC_LapDataChannels& lap = *sessions_data[cur_lap_idx];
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
                } else if (v.get_type() == Variant::ARRAY) {
                    Array src_arr = v;
                    Array dst_arr;
                    for (int j = (int)emit_offset; j < src_arr.size(); ++j) dst_arr.push_back(src_arr[j]);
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

Dictionary ACCProvider::get_live_session_metadata() {
    if (!is_connected_flag) return Dictionary();

    std::vector<std::shared_ptr<ACC_LapDataChannels>> completed_ptrs;
    ACC_LapDataChannels active_copy;
    bool has_active = false;
    ACC_SPageStatic static_copy{};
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
                active_copy.fuel = src.fuel;
                active_copy.isValidLap = src.isValidLap;
                active_copy.penaltyTime = src.penaltyTime;
                active_copy.flag = src.flag;
                active_copy.isInPitLane = src.isInPitLane;
                active_copy.session = src.session;
                has_active = true;
            }
        }
    }

    std::vector<LapSummary> all_summaries;
    {
        std::lock_guard<std::mutex> slock(live_summary_mutex);
        if (live_summaries_gen != cur_gen || live_lap_summaries.size() > completed_ptrs.size()) {
            live_summaries_gen = cur_gen;
            live_lap_summaries.clear();
        }

        for (size_t i = live_lap_summaries.size(); i < completed_ptrs.size(); ++i) {
            if (completed_ptrs[i] && !completed_ptrs[i]->speedKmh.empty()) {
                live_lap_summaries.push_back(_summarize_lap(*completed_ptrs[i]));
            } else {
                live_lap_summaries.push_back(LapSummary());
            }
        }

        all_summaries = live_lap_summaries;
    }

    bool pushed_active = false;
    if (has_active && !active_copy.speedKmh.empty()) {
        all_summaries.push_back(_summarize_lap(active_copy));
        pushed_active = true;
        if (!active_copy.session.empty()) session_type = active_copy.session[0];
    } else if (!completed_ptrs.empty() && completed_ptrs[0] && !completed_ptrs[0]->session.empty()) {
        session_type = completed_ptrs[0]->session[0];
    }

    Dictionary meta = _build_session_metadata(static_copy, all_summaries.size(), session_type, all_summaries);
    meta["is_live"] = true;
    meta["session_gen"] = cur_gen;
    meta["active_lap_index"] = pushed_active ? (int)all_summaries.size() - 1 : -1;
    return meta;
}

Dictionary ACCProvider::get_live_lap_stats(int lap_index) {
    Dictionary meta = get_live_session_metadata();
    if (!meta.has("laps")) return Dictionary();
    Array laps = meta["laps"];
    if (lap_index < 0 || lap_index >= laps.size()) return Dictionary();
    Dictionary stats = laps[lap_index];
    stats["is_in_progress"] = (lap_index == (int)meta["active_lap_index"]);
    return stats;
}

Dictionary ACCProvider::get_lap_data(int lap_index) {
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

Dictionary ACCProvider::get_session_metadata_from_file(const String& file_path) {
    ACC_SPageStatic stat{};
    double spm = 0.0;
    uint64_t count = 0;
    int64_t ts = 0;
    std::vector<LapSummary> summaries;
    double total_driven = 0.0;
    int session_type = -1;

    if (!_scan_session_summaries(file_path, stat, spm, count, ts, summaries, total_driven, session_type)) {
        return Dictionary();
    }

    Dictionary ret = _build_session_metadata(stat, count, session_type, summaries);
    ret["timestamp"] = ts;
    return ret;
}

Dictionary ACCProvider::get_session_metadata() {
    if (!_ensure_summaries_loaded()) return Dictionary();
    return _build_session_metadata(loaded_session_static_data, loaded_session_lap_count, loaded_session_type, loaded_lap_summaries);
}

void ACCProvider::close_session() {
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
    loaded_total_driven_laps = 0.0;
    loaded_session_type = -1;

    cached_lap_index = -1;
    cached_lap = ACC_LapDataChannels();
}

String ACCProvider::get_internal_channel_name(const String& standard_name) {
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
    if (standard_name == "brake_bias_raw") return "brakeBias_raw";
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
    if (standard_name == "car_coordinates") return "carCoordinates";
    if (standard_name == "car_damage_front") return "carDamage_0";
    if (standard_name == "car_damage_rear") return "carDamage_1";
    if (standard_name == "car_damage_left") return "carDamage_2";
    if (standard_name == "car_damage_right") return "carDamage_3";
    if (standard_name == "car_damage_center") return "carDamage_4";
    if (standard_name == "tyres_out") return "numberOfTyresOut";

    // acc mapping
    if (standard_name == "tc_in_action") return "tcinAction";
    if (standard_name == "abs_in_action") return "absInAction";
    if (standard_name == "water_temp") return "waterTemp";
    if (standard_name == "engine_map") return "EngineMap";
    if (standard_name == "tc_cut") return "TCCUT";
    if (standard_name == "exhaust_temp") return "exhaustTemperature";
    if (standard_name == "active_cars") return "activeCars";
    if (standard_name == "player_car_id") return "playerCarID";
    if (standard_name == "penalty") return "penalty";
    if (standard_name == "is_setup_menu_visible") return "isSetupMenuVisible";
    if (standard_name == "main_display_index") return "mainDisplayIndex";
    if (standard_name == "secondary_display_index") return "secondaryDisplyIndex";
    if (standard_name == "fuel_x_lap") return "fuelXLap";
    if (standard_name == "rain_lights") return "rainLights";
    if (standard_name == "flashing_lights") return "flashingLights";
    if (standard_name == "lights_stage") return "lightsStage";
    if (standard_name == "wiper_lv") return "wiperLV";
    if (standard_name == "driver_stint_total_time_left") return "driverStintTotalTimeLeft";
    if (standard_name == "driver_stint_time_left") return "driverStintTimeLeft";
    if (standard_name == "rain_tyres") return "rainTyres";
    if (standard_name == "session_index") return "sessionIndex";
    if (standard_name == "used_fuel") return "usedFuel";
    if (standard_name == "delta_lap_time") return "deltaLapTime";
    if (standard_name == "i_delta_lap_time") return "iDeltaLapTime";
    if (standard_name == "estimated_lap_time") return "estimatedLapTime";
    if (standard_name == "i_estimated_lap_time") return "iEstimatedLapTime";
    if (standard_name == "is_delta_positive") return "isDeltaPositive";
    if (standard_name == "i_split") return "iSplit";
    if (standard_name == "is_valid_lap") return "isValidLap";
    if (standard_name == "fuel_estimated_laps") return "fuelEstimatedLaps";
    if (standard_name == "track_status") return "trackStatus";
    if (standard_name == "missing_mandatory_pits") return "missingMandatoryPits";
    if (standard_name == "clock") return "Clock";
    if (standard_name == "direction_lights_left") return "directionLightsLeft";
    if (standard_name == "direction_lights_right") return "directionLightsRight";
    if (standard_name == "global_yellow") return "GlobalYellow";
    if (standard_name == "global_yellow1") return "GlobalYellow1";
    if (standard_name == "global_yellow2") return "GlobalYellow2";
    if (standard_name == "global_yellow3") return "GlobalYellow3";
    if (standard_name == "global_white") return "GlobalWhite";
    if (standard_name == "global_green") return "GlobalGreen";
    if (standard_name == "global_chequered") return "GlobalChequered";
    if (standard_name == "global_red") return "GlobalRed";
    if (standard_name == "mfd_tyre_set") return "mfdTyreSet";
    if (standard_name == "mfd_fuel_to_add") return "mfdFuelToAdd";
    if (standard_name == "mfd_tyre_pressure_lf") return "mfdTyrePressureLF";
    if (standard_name == "mfd_tyre_pressure_rf") return "mfdTyrePressureRF";
    if (standard_name == "mfd_tyre_pressure_lr") return "mfdTyrePressureLR";
    if (standard_name == "mfd_tyre_pressure_rr") return "mfdTyrePressureRR";
    if (standard_name == "track_grip_status") return "trackGripStatus";
    if (standard_name == "rain_intensity") return "rainIntensity";
    if (standard_name == "rain_intensity_in_10min") return "rainIntensityIn10min";
    if (standard_name == "rain_intensity_in_30min") return "rainIntensityIn30min";
    if (standard_name == "current_tyre_set") return "currentTyreSet";
    if (standard_name == "strategy_tyre_set") return "strategyTyreSet";
    if (standard_name == "gap_ahead") return "gapAhead";
    if (standard_name == "gap_behind") return "gapBehind";

    if (standard_name == "mz_fl") return "mz_FL";
    if (standard_name == "mz_fr") return "mz_FR";
    if (standard_name == "mz_rl") return "mz_RL";
    if (standard_name == "mz_rr") return "mz_RR";

    if (standard_name == "fx_fl") return "fx_FL";
    if (standard_name == "fx_fr") return "fx_FR";
    if (standard_name == "fx_rl") return "fx_RL";
    if (standard_name == "fx_rr") return "fx_RR";

    if (standard_name == "fy_fl") return "fy_FL";
    if (standard_name == "fy_fr") return "fy_FR";
    if (standard_name == "fy_rl") return "fy_RL";
    if (standard_name == "fy_rr") return "fy_RR";

    if (standard_name == "slip_ratio_fl") return "slipRatio_FL";
    if (standard_name == "slip_ratio_fr") return "slipRatio_FR";
    if (standard_name == "slip_ratio_rl") return "slipRatio_RL";
    if (standard_name == "slip_ratio_rr") return "slipRatio_RR";

    if (standard_name == "slip_angle_fl") return "slipAngle_FL";
    if (standard_name == "slip_angle_fr") return "slipAngle_FR";
    if (standard_name == "slip_angle_rl") return "slipAngle_RL";
    if (standard_name == "slip_angle_rr") return "slipAngle_RR";

    if (standard_name == "susp_damage_fl") return "suspensionDamage_FL";
    if (standard_name == "susp_damage_fr") return "suspensionDamage_FR";
    if (standard_name == "susp_damage_rl") return "suspensionDamage_RL";
    if (standard_name == "susp_damage_rr") return "suspensionDamage_RR";

    if (standard_name == "tyre_temp_fl") return "tyreTemp_FL";
    if (standard_name == "tyre_temp_fr") return "tyreTemp_FR";
    if (standard_name == "tyre_temp_rl") return "tyreTemp_RL";
    if (standard_name == "tyre_temp_rr") return "tyreTemp_RR";

    if (standard_name == "brake_pressure_fl") return "brakePressure_FL";
    if (standard_name == "brake_pressure_fr") return "brakePressure_FR";
    if (standard_name == "brake_pressure_rl") return "brakePressure_RL";
    if (standard_name == "brake_pressure_rr") return "brakePressure_RR";

    if (standard_name == "pad_life_fl") return "padLife_FL";
    if (standard_name == "pad_life_fr") return "padLife_FR";
    if (standard_name == "pad_life_rl") return "padLife_RL";
    if (standard_name == "pad_life_rr") return "padLife_RR";

    if (standard_name == "disc_life_fl") return "discLife_FL";
    if (standard_name == "disc_life_fr") return "discLife_FR";
    if (standard_name == "disc_life_rl") return "discLife_RL";
    if (standard_name == "disc_life_rr") return "discLife_RR";

    if (standard_name == "kerb_vibration") return "kerbVibration";
    if (standard_name == "slip_vibrations") return "slipVibrations";
    if (standard_name == "g_vibrations") return "gVibrations";
    if (standard_name == "abs_vibrations") return "absVibrations";

    return standard_name; // fallback
}

String ACCProvider::_open_session_file(const String& file_path, TelemetryFile& infile, ACC_SPageStatic& out_static, double& out_samples_per_meter, uint64_t& out_lap_count, std::vector<uint64_t>& out_lap_offsets, int64_t& out_timestamp) {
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
    infile.read(&out_static, sizeof(ACC_SPageStatic));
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

void ACCProvider::_unwrap_lap_positions(ACC_LapDataChannels& lap) const {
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

ACCProvider::LapSummary ACCProvider::_summarize_lap(const ACC_LapDataChannels& lap) const {
    LapSummary sum;
    sum.snapshot_count = (int)lap.speedKmh.size();
    sum.timestamp_count = (int)lap.timestamp.size();

    int current_sector = 0;
    int last_boundary_time = 0;
    size_t sec_n = std::min(lap.currentSectorIndex.size(), lap.iCurrentTime.size());
    for (size_t j = 0; j < sec_n; j++) {
        if (lap.currentSectorIndex[j] > current_sector) {
            int sector_time = lap.iCurrentTime[j] - last_boundary_time;
            if (sector_time > 0) {
                sum.meta_sector_times[current_sector] = sector_time;
            }
            last_boundary_time = lap.iCurrentTime[j];
            current_sector = lap.currentSectorIndex[j];
        }
    }

    int stats_sec_idx = lap.currentSectorIndex.empty() ? 0 : lap.currentSectorIndex[0];
    size_t stats_n = std::min({lap.timestamp.size(), lap.currentSectorIndex.size(), lap.lastSectorTime.size(), lap.iCurrentTime.size()});
    for (size_t j = 0; j < stats_n; j++) {
        if (lap.currentSectorIndex[j] != stats_sec_idx) {
            if (lap.lastSectorTime[j] > 0 && lap.lastSectorTime[j] <= lap.iCurrentTime[j] + 2000) {
                sum.stats_sector_times[stats_sec_idx] = lap.lastSectorTime[j];
            }
            stats_sec_idx = lap.currentSectorIndex[j];
        }
    }
    sum.stats_end_sec_idx = stats_sec_idx;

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

    for (size_t j = 0; j < n_speed; j++) {
        int loop_sec_idx = j < n_sec ? lap.currentSectorIndex[j] : 0;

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

    if (!lap.isValidLap.empty() && !lap.iCurrentTime.empty()) {
        for (size_t k = 0; k < lap.isValidLap.size(); k++) {
            if (lap.isValidLap[k] == 0) {
                sum.has_invalid_flag = true;
                break;
            }
        }
        if (!sum.has_invalid_flag) {
            size_t min_size = std::min({lap.penaltyTime.size(), lap.flag.size(), lap.isInPitLane.size()});
            for (size_t k = 0; k < min_size; k++) {
                if (lap.penaltyTime[k] > 0.0f || lap.flag[k] == ACC_PENALTY_FLAG || lap.isInPitLane[k] == 1) {
                    sum.has_invalid_flag = true;
                    break;
                }
            }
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

bool ACCProvider::_scan_session_summaries(const String& file_path, ACC_SPageStatic& out_static, double& out_spm, uint64_t& out_lap_count, int64_t& out_timestamp, std::vector<LapSummary>& out_summaries, double& out_total_driven, int& out_session_type) {
    out_summaries.clear();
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

    ACC_LapDataChannels lap;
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

        out_summaries.push_back(_summarize_lap(lap));
    }

    infile.close();
    return true;
}

bool ACCProvider::_ensure_summaries_loaded() {
    if (summaries_loaded) return true;
    if (loaded_session_file_path.is_empty()) return false;

    ACC_SPageStatic stat{};
    double spm = 0.0;
    uint64_t count = 0;
    int64_t ts = 0;
    if (!_scan_session_summaries(loaded_session_file_path, stat, spm, count, ts, loaded_lap_summaries, loaded_total_driven_laps, loaded_session_type)) {
        return false;
    }

    summaries_loaded = true;
    return true;
}

Dictionary ACCProvider::_build_session_metadata(const ACC_SPageStatic& stat, uint64_t count, int session_type, const std::vector<LapSummary>& summaries) const {
    Dictionary meta;
    double track_length = get_acc_track_length(wchar_to_gdstring(stat.track, 33).to_lower());

    meta["sim_id"] = "ACC";
    meta["track_name"] = wchar_to_gdstring(stat.track, 33).to_lower();
    meta["track_config"] = ""; // NOTE: 'trackConfiguration' is not used by acc
    meta["car_name"] = wchar_to_gdstring(stat.carModel, 33);
    meta["total_laps"] = (int)count;
    meta["sector_count"] = stat.sectorCount;
    meta["session_type"] = session_type;

    Array laps_arr;
    int best_lap_time = 0;
    Dictionary sector_positions_norm;
    Dictionary sector_positions_m;

    std::vector<float> boundaries = get_acc_sectors(wchar_to_gdstring(stat.track, 33).to_lower());
    for (size_t s = 0; s < boundaries.size(); s++) {
        sector_positions_norm[s] = boundaries[s];
        sector_positions_m[s] = boundaries[s] * track_length;
    }

    for (size_t i = 0; i < summaries.size(); i++) {
        const LapSummary& sum = summaries[i];
        Dictionary lap_stats;
        int lap_time = 0;
        Dictionary sector_times = sum.meta_sector_times.duplicate();

        bool is_completed = false;
        if (sum.pos_count > 1 && sum.total_progression > 0.85f) {
            if (i + 1 < summaries.size() && summaries[i + 1].has_positions) {
                // check if it wrapped around the finish line
                if (sum.last_pos > 0.90f && summaries[i + 1].first_pos < 0.10f) {
                    is_completed = true;
                }
            }
        }

        bool is_valid = is_completed && !sum.has_invalid_flag;

        // try getting exact time from next lap if exists
        int real_lap_time = 0;
        if (i + 1 < summaries.size()) {
            const LapSummary& next_sum = summaries[i + 1];

            // timing line and position wrap are often slightly offset.
            // the very first samples of next_lap might still hold the previous lap's time,
            // and the very last samples might hold next_lap's time.
            // however, the vast majority of next_lap's samples will hold this lap's true time.
            // we extract it by finding the most frequent valid iLastTime in next_lap.
            if (next_sum.has_iLastTime) {
                int next_most_frequent = next_sum.most_freq_iLastTime;
                int curr_most_frequent = sum.most_freq_iLastTime;

                if (next_most_frequent > 0) {
                    // if the game didn't update iLastTime across the finish line,
                    // it usually means telemetry is stuck or lap was secretly rejected.
                    // however, we cross-reference with the physical elapsed time to ensure
                    // they didn't just drive the exact same millisecond.
                    if (curr_most_frequent > 0 && next_most_frequent == curr_most_frequent) {
                        // if the stuck time is vastly different
                        // from the true elapsed time, it's a bug.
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
        }

        if (real_lap_time > 0) {
            lap_time = real_lap_time;
        } else if (sum.has_iCurrentTime) {
            // fallback to max iCurrentTime value in this lap's data.
            // we can't use .back() because acc resets iCurrentTime ~25m before
            // our lap boundary (position wrap), so the last samples are near-zero.
            // max() safely captures the elapsed time before acc's internal reset.
            lap_time = sum.max_iCurrentTime;
        } else {
            lap_time = 0; // Invalid lap
            is_completed = false;
        }

        // calculate final sector time geometrically
        int last_sec_idx = (stat.sectorCount > 0) ? stat.sectorCount - 1 : 2;
        if (lap_time > 0 && !sector_times.has(last_sec_idx)) {
            int accumulated_time = 0;
            bool all_prev_exist = true;
            for (int s = 0; s < last_sec_idx; s++) {
                if (sector_times.has(s)) {
                    accumulated_time += (int)sector_times[s];
                } else {
                    all_prev_exist = false;
                }
            }
            if (all_prev_exist && accumulated_time > 0 && lap_time > accumulated_time) {
                sector_times[last_sec_idx] = lap_time - accumulated_time;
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
    meta["sector_positions_norm"] = sector_positions_norm;
    meta["sector_positions_m"] = sector_positions_m;
    meta["laps"] = laps_arr;

    return meta;
}

Dictionary ACCProvider::_static_to_dict(const ACC_SPageStatic &s) {
    Dictionary dict;
    
    // raw acc keys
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
    dict["carSkin"] = ""; // NOTE: 'carSkin' is not used by acc
    dict["reversedGridPositions"] = s.reversedGridPositions;
    dict["pitWindowStart"] = s.pitWindowStart;
    dict["pitWindowEnd"] = s.pitWindowEnd;
    dict["isOnline"] = s.isOnline;
    dict["dryTyresName"] = wchar_to_gdstring(s.dryTyresName, 33);
    dict["wetTyresName"] = wchar_to_gdstring(s.wetTyresName, 33);

    // standard multi-sim keys
    // TODO: it can be expanded later
    dict["car_model"] = wchar_to_gdstring(s.carModel, 33);
    dict["track_name"] = wchar_to_gdstring(s.track, 33).to_lower();
    dict["track_config"] = ""; // NOTE: 'trackConfiguration' is not used by acc
    dict["track_length"] = get_acc_track_length(dict["track_name"]);
    dict["max_rpm"] = s.maxRpm;
    dict["sector_count"] = s.sectorCount;
    
    return dict;
}

float ACCProvider::get_acc_bbias_offset(const String& car_model) const {
    // gt3 - 2018
    if (car_model == "amr_v12_vantage_gt3") return -7.0f;
    else if (car_model == "audi_r8_lms") return -14.0f;
    else if (car_model == "bentley_continental_gt3_2016") return -7.0f;
    else if (car_model == "bentley_continental_gt3_2018") return -7.0f;
    else if (car_model == "bmw_m6_gt3") return -15.0f;
    else if (car_model == "jaguar_g3") return -7.0f;
    else if (car_model == "ferrari_488_gt3") return -17.0f;
    else if (car_model == "honda_nsx_gt3") return -14.0f;
    else if (car_model == "lamborghini_gallardo_rex") return -14.0f;
    else if (car_model == "lamborghini_huracan_gt3") return -14.0f;
    else if (car_model == "lamborghini_huracan_st") return -14.0f;
    else if (car_model == "lexus_rc_f_gt3") return -14.0f;
    else if (car_model == "mclaren_650s_gt3") return -17.0f;
    else if (car_model == "mercedes_amg_gt3") return -14.0f;
    else if (car_model == "nissan_gt_r_gt3_2017") return -15.0f;
    else if (car_model == "nissan_gt_r_gt3_2018") return -15.0f;
    else if (car_model == "porsche_991_gt3_r") return -21.0f;
    else if (car_model == "porsche_991ii_gt3_cup") return -5.0f;
    
    // gt3 - 2019
    else if (car_model == "amr_v8_vantage_gt3") return -7.0f;
    else if (car_model == "audi_r8_lms_evo") return -14.0f;
    else if (car_model == "honda_nsx_gt3_evo") return -14.0f;
    else if (car_model == "lamborghini_huracan_gt3_evo") return -14.0f;
    else if (car_model == "mclaren_720s_gt3") return -17.0f;
    else if (car_model == "porsche_991ii_gt3_r") return -21.0f;
    
    // gt4
    else if (car_model == "alpine_a110_gt4") return -15.0f;
    else if (car_model == "amr_v8_vantage_gt4") return -20.0f;
    else if (car_model == "audi_r8_gt4") return -15.0f;
    else if (car_model == "bmw_m4_gt4") return -22.0f;
    else if (car_model == "chevrolet_camaro_gt4r") return -18.0f;
    else if (car_model == "ginetta_g55_gt4") return -18.0f;
    else if (car_model == "ktm_xbow_gt4") return -20.0f;
    else if (car_model == "maserati_mc_gt4") return -15.0f;
    else if (car_model == "mclaren_570s_gt4") return -9.0f;
    else if (car_model == "mercedes_amg_gt4") return -20.0f;
    else if (car_model == "porsche_718_cayman_gt4_mr") return -20.0f;
    
    // gt3 - 2020
    else if (car_model == "ferrari_488_gt3_evo") return -17.0f;
    else if (car_model == "mercedes_amg_gt3_evo") return -14.0f;
    
    // gt3- 2021
    else if (car_model == "bmw_m4_gt3") return -14.0f;

    // gt3 - 2023
    else if (car_model == "mclaren_720s_gt3_evo") return -17.0f;
    else if (car_model == "porsche_992_gt3_r") return -21.0f;
    else if (car_model == "lamborghini_huracan_gt3_evo2") return -14.0f;
    else if (car_model == "ferrari_296_gt3") return -17.0f;
    
    // gt3 - 2024
    else if (car_model == "ford_mustang_gt3") return -14.0f;
    
    // challengers pack - 2022
    else if (car_model == "audi_r8_lms_evo_ii") return -14.0f;
    else if (car_model == "bmw_m2_cs_racing") return -17.0f;
    else if (car_model == "ferrari_488_challenge_evo") return -13.0f;
    else if (car_model == "lamborghini_huracan_st_evo2") return -14.0f;
    else if (car_model == "porsche_992_gt3_cup") return -5.0f;

    // gt2 pack - 2024
    else if (car_model == "audi_r8_lms_gt2") return -14.0f;
    else if (car_model == "ktm_xbow_gt2") return -20.0f;
    else if (car_model == "maserati_mc20_gt2") return -14.0f;
    else if (car_model == "mercedes_amg_gt2") return -14.0f;
    else if (car_model == "brabham_bt62_gt2") return -14.0f; // not in-game but sits in pak
    else if (car_model == "porsche_935") return -21.0f;
    else if (car_model == "porsche_991ii_gt2_rs_cs_evo") return -21.0f;
    
    return 0.0f;
}

float ACCProvider::get_acc_bpressure_multiplier(const String& car_model, const bool is_front) const {
    // gt3 - 2018
    if (car_model == "amr_v12_vantage_gt3") return 7.9585f;
    else if (car_model == "audi_r8_lms") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "bentley_continental_gt3_2016") return 7.9585f;
    else if (car_model == "bentley_continental_gt3_2018") return 7.9585f;
    else if (car_model == "bmw_m6_gt3") return 7.9585f;
    else if (car_model == "jaguar_g3") return 7.9585f;
    else if (car_model == "ferrari_488_gt3") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "honda_nsx_gt3") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_gallardo_rex") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_huracan_gt3") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_huracan_st") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lexus_rc_f_gt3") return 7.9585f;
    else if (car_model == "mclaren_650s_gt3") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "mercedes_amg_gt3") return 7.9585f;
    else if (car_model == "nissan_gt_r_gt3_2017") return 7.9585f;
    else if (car_model == "nissan_gt_r_gt3_2018") return 7.9585f;
    else if (car_model == "porsche_991_gt3_r") return is_front ? 7.1497f : 6.7715f;
    else if (car_model == "porsche_991ii_gt3_cup") return is_front ? 7.1497f : 6.7715f;
    
    // gt3 - 2019
    else if (car_model == "amr_v8_vantage_gt3") return 7.9585f;
    else if (car_model == "audi_r8_lms_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "honda_nsx_gt3_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_huracan_gt3_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "mclaren_720s_gt3") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "porsche_991ii_gt3_r") return is_front ? 7.1497f : 6.7715f;
    
    // gt4
    else if (car_model == "alpine_a110_gt4") return 10.0f;
    else if (car_model == "amr_v8_vantage_gt4") return 10.0f;
    else if (car_model == "audi_r8_gt4") return 10.0f;
    else if (car_model == "bmw_m4_gt4") return is_front ? 7.2886f : 10.0f;
    else if (car_model == "chevrolet_camaro_gt4r") return 10.0f;
    else if (car_model == "ginetta_g55_gt4") return 10.0f;
    else if (car_model == "ktm_xbow_gt4") return 10.0f;
    else if (car_model == "maserati_mc_gt4") return is_front ? 7.7768f : 7.6142f;
    else if (car_model == "mclaren_570s_gt4") return 10.0f;
    else if (car_model == "mercedes_amg_gt4") return 10.0f;
    else if (car_model == "porsche_718_cayman_gt4_mr") return 10.0f;
    
    // gt3 - 2020
    else if (car_model == "ferrari_488_gt3_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "mercedes_amg_gt3_evo") return 7.9585f;
    
    // gt3- 2021
    else if (car_model == "bmw_m4_gt3") return 7.9585f;

    // gt3 - 2023
    else if (car_model == "mclaren_720s_gt3_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_huracan_gt3_evo2") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "porsche_992_gt3_r") return is_front ? 7.1497f : 6.7715f;
    else if (car_model == "ferrari_296_gt3") return is_front ? 7.5980f : 7.4855f;

    // gt3 - 2024
    else if (car_model == "ford_mustang_gt3") return 7.9585f;
    
    // challengers pack - 2022
    else if (car_model == "audi_r8_lms_evo_ii") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "bmw_m2_cs_racing") return is_front ? 7.2886f : 10.0f;
    else if (car_model == "ferrari_488_challenge_evo") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "lamborghini_huracan_st_evo2") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "porsche_992_gt3_cup") return is_front ? 7.1497f : 6.7715f;

    // gt2 pack - 2024
    else if (car_model == "audi_r8_lms_gt2") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "ktm_xbow_gt2") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "maserati_mc20_gt2") return is_front ? 7.5980f : 7.4855f;
    else if (car_model == "mercedes_amg_gt2") return 7.9585f;
    else if (car_model == "brabham_bt62_gt2") return is_front ? 7.5980f : 7.4855f; // not in-game but sits in pak
    else if (car_model == "porsche_935") return is_front ? 7.1497f : 6.7715f;
    else if (car_model == "porsche_991ii_gt2_rs_cs_evo") return is_front ? 7.1497f : 6.7715f;
    
    return 7.9585f;
}

float ACCProvider::get_acc_track_length(const String& track_name) const {
    if (track_name == "barcelona") return 4655.0f;
    if (track_name == "brands_hatch") return 3908.0f;
    if (track_name == "hungaroring") return 4381.0f;
    if (track_name == "misano") return 4226.0f;
    if (track_name == "monza") return 5793.0f;
    if (track_name == "nurburgring") return 5137.0f;
    if (track_name == "paul_ricard") return 5770.0f;
    if (track_name == "silverstone") return 5891.0f;
    if (track_name == "spa") return 7004.0f;
    if (track_name == "zandvoort") return 4252.0f;
    if (track_name == "zolder") return 4011.0f;

    if (track_name == "imola") return 4909.0f;
    if (track_name == "donington") return 4020.0f;
    if (track_name == "oulton_park") return 4307.0f;
    if (track_name == "snetterton") return 4779.0f;
    if (track_name == "kyalami") return 4522.0f;
    if (track_name == "laguna_seca") return 3602.0f;
    if (track_name == "mount_panorama") return 6213.0f;
    if (track_name == "suzuka") return 5807.0f;
    if (track_name == "cota") return 5513.0f;
    if (track_name == "indianapolis") return 4167.0f;
    if (track_name == "watkins_glen") return 5552.0f;
    if (track_name == "valencia") return 4005.0f;
    if (track_name == "red_bull_ring") return 4318.0f;
    if (track_name == "nurburgring_24h") return 25378.0f;

    // fallback if somehow acc provides it
    if (dataStatic && dataStatic->trackSPlineLength > 0.0f) {
        return dataStatic->trackSPlineLength;
    }
    
    return 0.0f;
}

std::vector<float> ACCProvider::get_acc_sectors(const String& track_name) const {
    // real world sector distances in meters
    // (approximate to fia timing loops, acc spline might vary slightly)
    float track_len = get_acc_track_length(track_name);

    if (track_name == "barcelona") return {1528.0f / track_len, 3105.0f / track_len};
    if (track_name == "brands_hatch") return {1260.0f / track_len, 2595.0f / track_len};
    if (track_name == "hungaroring") return {1405.0f / track_len, 2871.0f / track_len};
    if (track_name == "misano") return {1425.0f / track_len, 2850.0f / track_len};
    if (track_name == "monza") return {1724.0f / track_len, 3877.0f / track_len};
    if (track_name == "nurburgring") return {1625.0f / track_len, 3355.0f / track_len};
    if (track_name == "paul_ricard") return {1875.0f / track_len, 3825.0f / track_len};
    if (track_name == "silverstone") return {1968.0f / track_len, 4165.0f / track_len};
    if (track_name == "spa") return {2225.0f / track_len, 5283.0f / track_len};
    if (track_name == "zandvoort") return {1440.0f / track_len, 2880.0f / track_len};
    if (track_name == "zolder") return {1333.0f / track_len, 2666.0f / track_len};

    if (track_name == "imola") return {1636.0f / track_len, 3272.0f / track_len};
    if (track_name == "donington") return {1340.0f / track_len, 2680.0f / track_len};
    if (track_name == "oulton_park") return {1435.0f / track_len, 2870.0f / track_len};
    if (track_name == "snetterton") return {1593.0f / track_len, 3186.0f / track_len};
    if (track_name == "kyalami") return {1507.0f / track_len, 3014.0f / track_len};
    if (track_name == "laguna_seca") return {1200.0f / track_len, 2400.0f / track_len};
    if (track_name == "mount_panorama") return {2071.0f / track_len, 4142.0f / track_len};
    if (track_name == "suzuka") return {1935.0f / track_len, 3870.0f / track_len};
    if (track_name == "cota") return {1837.0f / track_len, 3674.0f / track_len};
    if (track_name == "indianapolis") return {1397.0f / track_len, 2794.0f / track_len};
    if (track_name == "watkins_glen") return {1810.0f / track_len, 3620.0f / track_len};
    if (track_name == "valencia") return {1335.0f / track_len, 2670.0f / track_len};
    if (track_name == "red_bull_ring") return {1439.0f / track_len, 2878.0f / track_len};
    if (track_name == "nurburgring_24h") return {8459.0f / track_len, 16918.0f / track_len};
    
    return {1.0f/3.0f, 2.0f/3.0f}; // fallback for 3 sectors
}

void ACCProvider::logging_loop() {
    auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(0.001));
    auto next_tick = std::chrono::steady_clock::now();

    timeBeginPeriod(1);

    int stale_counter = 0;
    int graphic_stale_counter = 0;
    int local_last_graphic_packet_id = -1;
    int max_stale_ticks = 3000; // 3 secs timeout

    wchar_t cached_track[33] = {0};
    double current_track_length = 0.0;
    std::vector<float> cached_sector_boundaries;
    int live_current_sector = 0;
    
    // session tracking
    int current_session_type = -1;
    int current_session_index = -1;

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
                current_session_index = dataGraphic->sessionIndex;
            } else if (dataGraphic->session != ACC_UNKNOWN && (dataGraphic->session != current_session_type || dataGraphic->sessionIndex != current_session_index)) {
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
                            
                            std::vector<std::shared_ptr<ACC_LapDataChannels>> data_to_save = std::move(sessions_data);
                            sessions_data.clear();
                            ACC_SPageStatic static_copy = *dataStatic;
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
                current_session_index = dataGraphic->sessionIndex;
                last_lap_count = 0;
                last_recorded_meter = -1.0;
                live_current_sector = 0;
            }

            if (dataGraphic->status == ACC_OFF) {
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
            
            if (dataStatic) {
                if (wcsncmp(dataStatic->track, cached_track, 33) != 0) {
                    for (int i = 0; i < 33; ++i) cached_track[i] = dataStatic->track[i];
                    String track_lower = wchar_to_gdstring(cached_track, 33).to_lower();
                    current_track_length = get_acc_track_length(track_lower);
                    cached_sector_boundaries = get_acc_sectors(track_lower);
                }
            }

            // physics stale check         
            if (dataGraphic->status != ACC_LIVE && dataGraphic->status != ACC_REPLAY) {
                stale_counter = 0;
                std::this_thread::sleep_until(next_tick);
                continue;
            }

            if (dataPhysics->packetId == last_physics_packet_id) {
                std::this_thread::sleep_until(next_tick);
                continue;
            }
            int packet_diff_global = dataPhysics->packetId - last_physics_packet_id;
            last_physics_packet_id = dataPhysics->packetId;

            static int pause_recovery_counter = 0;
            
            // if resumed from pause or heavy lag, graphic and physics memory become desynced.
            if (packet_diff_global > 100 && !sessions_data.empty()) {
                pause_recovery_counter = 50; // ignore the next 50ms of data to allow them to resync
            }
            
            if (pause_recovery_counter > 0) {
                pause_recovery_counter--;
                continue;
            }
            
            // detect the exact moment of pausing where Physics instantly zeroes out but Graphic is still LIVE
            if (dataPhysics->rpms == 0 && dataPhysics->speedKmh == 0.0f && dataPhysics->gas == 0.0f) {
                continue;
            }

            int completed_lap_to_notify = -1;
            {
                std::lock_guard<std::mutex> lock(data_mutex);

                bool lap_changed = false;
                
                // prevent garage-to-pit teleportation jumps from ruining the out-lap chart
                // wait until the car actually moves before recording the first lap's samples
                if (sessions_data.empty() || !sessions_data.back() || sessions_data.back()->timestamp.empty()) {
                    if (dataPhysics->speedKmh < 1.0f) {
                        continue;
                    }
                }
                
                
                static float last_graphic_norm_pos = 0.0f;
                float current_graphic_norm_pos = dataGraphic->normalizedCarPosition;

                // primary trigger: spline position wrap-around (1.0 -> 0.0)
                // we previously used completedLaps, but acc drops the out-lap count,
                // causing the out-lap and lap 1 to merge. the spline wrap-around
                // perfectly coincides with iCurrentTime reset and position wrap,
                // making it the most mathematically stable boundary for ui rendering.
                if (current_graphic_norm_pos < 0.05f && last_graphic_norm_pos > 0.95f) {
                    lap_changed = true;
                } else {
                    float diff = current_graphic_norm_pos - last_graphic_norm_pos;
                    if (diff < -0.5f) diff += 1.0f;
                    if (diff > 0.5f) diff -= 1.0f;
                    
                    float teleport_threshold = 0.2f;
                    if (current_track_length > 0) {
                        teleport_threshold = 200.0f / current_track_length; // 200 meters
                    }
                    
                    if (std::abs(diff) > teleport_threshold) {
                        lap_changed = true; // teleport detected
                    }
                }
                last_graphic_norm_pos = current_graphic_norm_pos;
                
                // still track completedLaps for metadata reference
                // even though it's not the trigger
                if (dataGraphic->completedLaps > last_lap_count) {
                    last_lap_count = dataGraphic->completedLaps;
                }

                // track iCurrentTime for metadata use
                last_i_current_time = dataGraphic->iCurrentTime;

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
                        sessions_data.push_back(std::make_shared<ACC_LapDataChannels>());
                    } else {
                        sessions_data.back()->clear();
                    }
                    last_recorded_meter = -INFINITY;
                    live_current_sector = 0;
                }

                // track continuous spline distance
                // graphic position updates at 60Hz, physics at 400.
                // using graphic pos directly causes staircase artifacts.
                // we integrate physics speed for smooth high-frequency distance
                // and soft-correct it to graphic pos.
                static double internal_meter = -1.0;
                
                if (last_recorded_meter == -INFINITY) {
                    internal_meter = -1.0; // reset on new lap
                }
                
                double graphic_spline_pos = dataGraphic->normalizedCarPosition * current_track_length;
                
                if (internal_meter < 0.0 || current_track_length <= 0.0) {
                    internal_meter = graphic_spline_pos;
                } else {
                    int packet_diff = dataPhysics->packetId - last_physics_packet_id;
                    if (packet_diff > 0 && packet_diff < 100) {
                        double dt = packet_diff / 400.0; // 400Hz physics tick
                        internal_meter += (dataPhysics->speedKmh / 3.6) * dt;
                    }
                    
                    // complementary filter: soft-correct towards graphic_spline_pos
                    double diff = graphic_spline_pos - internal_meter;
                    // handle track wrap-around
                    if (diff < -current_track_length / 2.0) diff += current_track_length;
                    if (diff > current_track_length / 2.0) diff -= current_track_length;
                    
                    if (std::abs(diff) < 20.0) {
                        internal_meter += diff * 0.05; // 5% correction per tick
                    } else {
                        internal_meter = graphic_spline_pos; // hard reset on big jump
                    }
                }
                
                if (current_track_length > 0.0) {
                    while (internal_meter >= current_track_length) internal_meter -= current_track_length;
                    while (internal_meter < 0.0) internal_meter += current_track_length;
                }

                double spline_pos = internal_meter;
                double dist_diff = 0.0;
                
                if (last_recorded_meter >= 0.0) {
                    dist_diff = spline_pos - last_recorded_meter;
                    // fix distance jump when track spline loops
                    if (dist_diff < -current_track_length / 2.0) {
                        dist_diff += current_track_length;
                    } else if (dist_diff > current_track_length / 2.0) {
                        dist_diff -= current_track_length;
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
                        if (jump_size > 20.0 && current_track_length > 0.0 && 
                            jump_size < current_track_length - 20.0) {
                            last_recorded_meter = current_meter;
                        } else {
                            direction = (current_meter > last_recorded_meter) ? 1.0 : -1.0;
                            last_recorded_meter += distance_threshold * direction;
                            
                            if (current_track_length > 0.0) {
                                if (last_recorded_meter >= current_track_length) {
                                    last_recorded_meter -= current_track_length;
                                } else if (last_recorded_meter < 0.0) {
                                    last_recorded_meter += current_track_length;
                                }
                            }
                        }
                    }
                    
                    auto& lap = *sessions_data.back();

                    // time interpolation pass
                    // since we trigger records based on high-frequency distance (complementary filter above),
                    // we must also interpolate the 60hz graphic time to match the exact moment of this sample.
                    // we use the 400hz physics packet difference to smoothly advance the clock.
                    double smoothed_timestamp = dataGraphic->iCurrentTime / 1000.0;
                    int32_t smoothed_iCurrentTime = dataGraphic->iCurrentTime;
                    double smoothed_normalizedCarPosition = dataGraphic->normalizedCarPosition;
                    float smoothed_distanceTraveled = dataGraphic->distanceTraveled;

                    if (current_track_length > 0.0) {
                        smoothed_normalizedCarPosition = last_recorded_meter / current_track_length;
                    }

                    if (!lap.timestamp.empty() && old_last_recorded_meter >= 0.0) {
                        int packet_diff = dataPhysics->packetId - lap.packetId_physics.back();
                        if (packet_diff > 0 && packet_diff < 1000) {
                            double dt = packet_diff * (1.0 / 400.0); // acc physics is 400hz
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
                    
                    while (live_current_sector < (int)cached_sector_boundaries.size() && smoothed_normalizedCarPosition >= cached_sector_boundaries[live_current_sector]) {
                        live_current_sector++;
                    }
                    lap.status.push_back(dataGraphic->status);
                    lap.session.push_back(dataGraphic->session);
                    lap.position.push_back(dataGraphic->position);
                    lap.sessionTimeLeft.push_back(dataGraphic->sessionTimeLeft);
                    lap.isInPit.push_back(dataGraphic->isInPit);
                    lap.currentSectorIndex.push_back(live_current_sector);
                    lap.lastSectorTime.push_back(dataGraphic->lastSectorTime);
                    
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

                    // acc physics
                    lap.mz_FL.push_back(dataPhysics->mz[0]);
                    lap.mz_FR.push_back(dataPhysics->mz[1]);
                    lap.mz_RL.push_back(dataPhysics->mz[2]);
                    lap.mz_RR.push_back(dataPhysics->mz[3]);

                    lap.fx_FL.push_back(dataPhysics->fx[0]);
                    lap.fx_FR.push_back(dataPhysics->fx[1]);
                    lap.fx_RL.push_back(dataPhysics->fx[2]);
                    lap.fx_RR.push_back(dataPhysics->fx[3]);

                    lap.fy_FL.push_back(dataPhysics->fy[0]);
                    lap.fy_FR.push_back(dataPhysics->fy[1]);
                    lap.fy_RL.push_back(dataPhysics->fy[2]);
                    lap.fy_RR.push_back(dataPhysics->fy[3]);

                    lap.slipRatio_FL.push_back(dataPhysics->slipRatio[0]);
                    lap.slipRatio_FR.push_back(dataPhysics->slipRatio[1]);
                    lap.slipRatio_RL.push_back(dataPhysics->slipRatio[2]);
                    lap.slipRatio_RR.push_back(dataPhysics->slipRatio[3]);

                    lap.slipAngle_FL.push_back(dataPhysics->slipAngle[0]);
                    lap.slipAngle_FR.push_back(dataPhysics->slipAngle[1]);
                    lap.slipAngle_RL.push_back(dataPhysics->slipAngle[2]);
                    lap.slipAngle_RR.push_back(dataPhysics->slipAngle[3]);

                    lap.tcinAction.push_back(dataPhysics->tcinAction);
                    lap.absInAction.push_back(dataPhysics->absInAction);

                    lap.suspensionDamage_FL.push_back(dataPhysics->suspensionDamage[0]);
                    lap.suspensionDamage_FR.push_back(dataPhysics->suspensionDamage[1]);
                    lap.suspensionDamage_RL.push_back(dataPhysics->suspensionDamage[2]);
                    lap.suspensionDamage_RR.push_back(dataPhysics->suspensionDamage[3]);

                    lap.tyreTemp_FL.push_back(dataPhysics->tyreTemp[0]);
                    lap.tyreTemp_FR.push_back(dataPhysics->tyreTemp[1]);
                    lap.tyreTemp_RL.push_back(dataPhysics->tyreTemp[2]);
                    lap.tyreTemp_RR.push_back(dataPhysics->tyreTemp[3]);

                    lap.waterTemp.push_back(dataPhysics->waterTemp);

                    lap.brakePressure_FL.push_back(dataPhysics->brakePressure[0]);
                    lap.brakePressure_FR.push_back(dataPhysics->brakePressure[1]);
                    lap.brakePressure_RL.push_back(dataPhysics->brakePressure[2]);
                    lap.brakePressure_RR.push_back(dataPhysics->brakePressure[3]);

                    lap.padLife_FL.push_back(dataPhysics->padLife[0]);
                    lap.padLife_FR.push_back(dataPhysics->padLife[1]);
                    lap.padLife_RL.push_back(dataPhysics->padLife[2]);
                    lap.padLife_RR.push_back(dataPhysics->padLife[3]);

                    lap.discLife_FL.push_back(dataPhysics->discLife[0]);
                    lap.discLife_FR.push_back(dataPhysics->discLife[1]);
                    lap.discLife_RL.push_back(dataPhysics->discLife[2]);
                    lap.discLife_RR.push_back(dataPhysics->discLife[3]);

                    lap.kerbVibration.push_back(dataPhysics->kerbVibration);
                    lap.slipVibrations.push_back(dataPhysics->slipVibrations);
                    lap.gVibrations.push_back(dataPhysics->gVibrations);
                    lap.absVibrations.push_back(dataPhysics->absVibrations);

                    // dynamic car coordinate tracking
                    // acc assigns unique connection ids (e.g. 1046) that easily exceed the 60 slot map limit.
                    // to find our exact coordinate index without slowing down the 400Hz tick, we use a 3-step search:
                    int player_id = dataGraphic->playerCarID;
                    int found_index = 0;
                    
                    if (player_id >= 0 && player_id < 60 && dataGraphic->carID[player_id] == player_id) {
                        // step 1 (offline/fast path): if id is small, it usually matches the index perfectly
                        found_index = player_id;
                    } else if (player_id >= 0) {
                        if (last_player_car_index >= 0 && last_player_car_index < 60 && dataGraphic->carID[last_player_car_index] == player_id) {
                            // step 2 (cache path): check if we are still at the same index as the last tick.
                            // this hits 99.9% of the time, resulting in zero loop overhead.
                            found_index = last_player_car_index;
                        } else {
                            // step 3 (fallback path): only runs when we first join or if the server shuffles the array.
                            // we scan all 60 slots to find our id, and cache the index for the next tick.
                            for (int i = 0; i < 60; ++i) {
                                if (dataGraphic->carID[i] == player_id) {
                                    found_index = i;
                                    last_player_car_index = i;
                                    break;
                                }
                            }
                        }
                    }

                    lap.carCoordinates_x.push_back(dataGraphic->carCoordinates[found_index][0]);
                    lap.carCoordinates_y.push_back(dataGraphic->carCoordinates[found_index][1]);
                    lap.carCoordinates_z.push_back(dataGraphic->carCoordinates[found_index][2]);

                    std::array<std::array<float, 3>, 60> coords_arr;
                    std::memcpy(coords_arr.data(), dataGraphic->carCoordinates, sizeof(coords_arr));
                    lap.carCoordinates.push_back(coords_arr);

                    std::array<int, 60> car_id_arr;
                    std::memcpy(car_id_arr.data(), dataGraphic->carID, sizeof(car_id_arr));
                    lap.carID.push_back(car_id_arr);

                    lap.activeCars.push_back(dataGraphic->activeCars);
                    lap.playerCarID.push_back(dataGraphic->playerCarID);
                    lap.penaltyTime.push_back(dataGraphic->penaltyTime);
                    lap.flag.push_back(dataGraphic->flag);
                    lap.penalty.push_back(dataGraphic->penalty);
                    lap.idealLineOn.push_back(dataGraphic->idealLineOn);
                    lap.isInPitLane.push_back(dataGraphic->isInPitLane);
                    lap.surfaceGrip.push_back(dataGraphic->surfaceGrip);
                    lap.mandatoryPitDone.push_back(dataGraphic->mandatoryPitDone);
                    lap.windSpeed.push_back(dataGraphic->windSpeed);
                    lap.windDirection.push_back(dataGraphic->windDirection);

                    lap.TC.push_back(dataGraphic->TC);
                    lap.TCCUT.push_back(dataGraphic->TCCUT);
                    lap.EngineMap.push_back(dataGraphic->EngineMap);
                    lap.ABS.push_back(dataGraphic->ABS);
                    lap.exhaustTemperature.push_back(dataGraphic->exhaustTemperature);

                    lap.isSetupMenuVisible.push_back(dataGraphic->isSetupMenuVisible);
                    lap.mainDisplayIndex.push_back(dataGraphic->mainDisplayIndex);
                    lap.secondaryDisplyIndex.push_back(dataGraphic->secondaryDisplyIndex);
                    lap.fuelXLap.push_back(dataGraphic->fuelXLap);
                    lap.rainLights.push_back(dataGraphic->rainLights);
                    lap.flashingLights.push_back(dataGraphic->flashingLights);
                    lap.lightsStage.push_back(dataGraphic->lightsStage);
                    lap.wiperLV.push_back(dataGraphic->wiperLV);
                    lap.driverStintTotalTimeLeft.push_back(dataGraphic->driverStintTotalTimeLeft);
                    lap.driverStintTimeLeft.push_back(dataGraphic->driverStintTimeLeft);
                    lap.rainTyres.push_back(dataGraphic->rainTyres);
                    lap.sessionIndex.push_back(dataGraphic->sessionIndex);
                    lap.usedFuel.push_back(dataGraphic->usedFuel);

                    push_str(lap.deltaLapTime, dataGraphic->deltaLapTime, 15);
                    lap.iDeltaLapTime.push_back(dataGraphic->iDeltaLapTime);
                    push_str(lap.estimatedLapTime, dataGraphic->estimatedLapTime, 15);
                    lap.iEstimatedLapTime.push_back(dataGraphic->iEstimatedLapTime);
                    lap.isDeltaPositive.push_back(dataGraphic->isDeltaPositive);
                    lap.iSplit.push_back(dataGraphic->iSplit);
                    lap.isValidLap.push_back(dataGraphic->isValidLap);
                    lap.fuelEstimatedLaps.push_back(dataGraphic->fuelEstimatedLaps);
                    push_str(lap.trackStatus, dataGraphic->trackStatus, 33);
                    lap.missingMandatoryPits.push_back(dataGraphic->missingMandatoryPits);
                    lap.Clock.push_back(dataGraphic->Clock);
                    lap.directionLightsLeft.push_back(dataGraphic->directionLightsLeft);
                    lap.directionLightsRight.push_back(dataGraphic->directionLightsRight);
                    lap.GlobalYellow.push_back(dataGraphic->GlobalYellow);
                    lap.GlobalYellow1.push_back(dataGraphic->GlobalYellow1);
                    lap.GlobalYellow2.push_back(dataGraphic->GlobalYellow2);
                    lap.GlobalYellow3.push_back(dataGraphic->GlobalYellow3);
                    lap.GlobalWhite.push_back(dataGraphic->GlobalWhite);
                    lap.GlobalGreen.push_back(dataGraphic->GlobalGreen);
                    lap.GlobalChequered.push_back(dataGraphic->GlobalChequered);
                    lap.GlobalRed.push_back(dataGraphic->GlobalRed);
                    lap.mfdTyreSet.push_back(dataGraphic->mfdTyreSet);
                    lap.mfdFuelToAdd.push_back(dataGraphic->mfdFuelToAdd);
                    lap.mfdTyrePressureLF.push_back(dataGraphic->mfdTyrePressureLF);
                    lap.mfdTyrePressureRF.push_back(dataGraphic->mfdTyrePressureRF);
                    lap.mfdTyrePressureLR.push_back(dataGraphic->mfdTyrePressureLR);
                    lap.mfdTyrePressureRR.push_back(dataGraphic->mfdTyrePressureRR);
                    lap.trackGripStatus.push_back(dataGraphic->trackGripStatus);
                    lap.rainIntensity.push_back(dataGraphic->rainIntensity);
                    lap.rainIntensityIn10min.push_back(dataGraphic->rainIntensityIn10min);
                    lap.rainIntensityIn30min.push_back(dataGraphic->rainIntensityIn30min);
                    lap.currentTyreSet.push_back(dataGraphic->currentTyreSet);
                    lap.strategyTyreSet.push_back(dataGraphic->strategyTyreSet);
                    lap.gapAhead.push_back(dataGraphic->gapAhead);
                    lap.gapBehind.push_back(dataGraphic->gapBehind);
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

String ACCProvider::load_session(const String& file_path) {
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

Dictionary ACCProvider::get_live_static_data() {
    if (!is_connected_flag || !dataStatic) return Dictionary();
    return _static_to_dict(*dataStatic);
}

Dictionary ACCProvider::get_loaded_session_static_data() {
    return _static_to_dict(loaded_session_static_data);
}

double ACCProvider::get_loaded_session_lap_fuel_consumption(int lap_index) {
    if (!_ensure_summaries_loaded()) return 0.0;
    if (lap_index < 0 || lap_index >= (int)loaded_lap_summaries.size()) return 0.0;
    return loaded_lap_summaries[lap_index].fuel_consumed;
}

double ACCProvider::get_loaded_session_total_fuel_consumption() {
    if (!_ensure_summaries_loaded()) return 0.0;
    double total = 0.0;
    for (size_t i = 0; i < loaded_lap_summaries.size(); i++) {
        total += loaded_lap_summaries[i].fuel_consumed;
    }
    return total;
}

double ACCProvider::get_loaded_session_total_laps() {
    if (!_ensure_summaries_loaded()) return 0.0;
    return loaded_total_driven_laps;
}

Dictionary ACCProvider::get_loaded_session_lap_stats(int lap_index) {
    Dictionary stats;
    if (!_ensure_summaries_loaded()) return stats;
    if (lap_index < 0 || lap_index >= (int)loaded_lap_summaries.size()) return stats;

    const auto &sum = loaded_lap_summaries[lap_index];
    if (sum.timestamp_count == 0) return stats;

    int lap_time = 0;
    Dictionary sector_times = sum.stats_sector_times.duplicate();
    bool is_completed = sum.pos_count > 1 && sum.total_progression > 0.90f;

    // try to get the exact lap_time and final sector time from the next lap
    if (is_completed && lap_index + 1 < (int)loaded_lap_summaries.size() && loaded_lap_summaries[lap_index + 1].timestamp_count > 0) {
        const auto &next_sum = loaded_lap_summaries[lap_index + 1];

        lap_time = next_sum.max_iLastTime;
        if (lap_time == 0 && sum.has_iCurrentTime) {
            lap_time = sum.back_iCurrentTime;
        }

        if (next_sum.first_sec0_last_sector_time > 0) {
            sector_times[sum.stats_end_sec_idx] = next_sum.first_sec0_last_sector_time;
        }
    } else {
        lap_time = sum.has_iCurrentTime ? sum.back_iCurrentTime : 0;
    }

    stats["lap_time_ms"] = lap_time;
    stats["sector_times_ms"] = sector_times;
    stats["top_speed_kmh"] = sum.top_speed;
    stats["snapshot_count"] = sum.timestamp_count;
    stats["is_completed"] = is_completed;

    return stats;
}

Dictionary ACCProvider::calculate_lap_time_delta(const String& target_file_path, int target_lap_index, const String& current_file_path, int current_lap_index, const PackedFloat32Array& reference_positions) {
    Dictionary result;
    result["cumulative_delta"] = PackedFloat32Array();
    result["delta_rate"] = PackedFloat32Array();

    if (target_file_path.is_empty() || target_lap_index < 0 || current_lap_index < 0) return result;
    
    String actual_curr_path = current_file_path.is_empty() ? target_file_path : current_file_path;

    double session_spm = 1.0;

    auto load_lap = [this, &session_spm](String file_path, int lap_index, ACC_LapDataChannels &out_lap) -> bool {
        TelemetryFile infile;
        ACC_SPageStatic stat;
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

    ACC_LapDataChannels target_lap, current_lap;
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
