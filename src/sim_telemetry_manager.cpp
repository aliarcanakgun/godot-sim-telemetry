// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#include "sim_telemetry_manager.h"
#include "ac_provider.h"
#include "acc_provider.h"
#include "driving_analyzer.h"
#include "helper.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include "telemetry_file.h"
#include <cmath>
#include <windows.h>

using namespace godot;

SimTelemetryManager::SimTelemetryManager() {
    set_process(true);
}

SimTelemetryManager::~SimTelemetryManager() {
    disconnect_from_sim();
}

void SimTelemetryManager::_bind_methods() {
    BIND_ENUM_CONSTANT(STATUS_OFF);
    BIND_ENUM_CONSTANT(STATUS_REPLAY);
    BIND_ENUM_CONSTANT(STATUS_LIVE);
    BIND_ENUM_CONSTANT(STATUS_PAUSE);

    BIND_ENUM_CONSTANT(SESSION_UNKNOWN);
    BIND_ENUM_CONSTANT(SESSION_PRACTICE);
    BIND_ENUM_CONSTANT(SESSION_QUALIFY);
    BIND_ENUM_CONSTANT(SESSION_RACE);
    BIND_ENUM_CONSTANT(SESSION_HOTLAP);
    BIND_ENUM_CONSTANT(SESSION_TIME_ATTACK);
    BIND_ENUM_CONSTANT(SESSION_DRIFT);
    BIND_ENUM_CONSTANT(SESSION_DRAG);
    BIND_ENUM_CONSTANT(SESSION_HOTSTINT);
    BIND_ENUM_CONSTANT(SESSION_HOTSTINT_SUPERPOLE);

    BIND_ENUM_CONSTANT(FLAG_NONE);
    BIND_ENUM_CONSTANT(FLAG_BLUE);
    BIND_ENUM_CONSTANT(FLAG_YELLOW);
    BIND_ENUM_CONSTANT(FLAG_BLACK);
    BIND_ENUM_CONSTANT(FLAG_WHITE);
    BIND_ENUM_CONSTANT(FLAG_CHECKERED);
    BIND_ENUM_CONSTANT(FLAG_PENALTY);
    BIND_ENUM_CONSTANT(FLAG_GREEN);
    BIND_ENUM_CONSTANT(FLAG_ORANGE);

    BIND_ENUM_CONSTANT(MISTAKE_NONE);
    BIND_ENUM_CONSTANT(MISTAKE_PEDAL_OVERLAP);
    BIND_ENUM_CONSTANT(MISTAKE_COASTING);
    BIND_ENUM_CONSTANT(MISTAKE_ABS_ABUSE);
    BIND_ENUM_CONSTANT(MISTAKE_TRAIL_BRAKING_SMOOTHNESS);
    BIND_ENUM_CONSTANT(MISTAKE_SLOW_SHIFT);
    BIND_ENUM_CONSTANT(MISTAKE_AGGRESSIVE_DOWNSHIFT);
    BIND_ENUM_CONSTANT(MISTAKE_OVER_SLOWING);
    BIND_ENUM_CONSTANT(MISTAKE_SNAP_OVERSTEER);
    BIND_ENUM_CONSTANT(MISTAKE_THROTTLE_FLUTTER);
    BIND_ENUM_CONSTANT(MISTAKE_LOSS_OF_CONTROL);
    BIND_ENUM_CONSTANT(MISTAKE_DRIFT);
    BIND_ENUM_CONSTANT(MISTAKE_MINOR_OVERSTEER);
    BIND_ENUM_CONSTANT(MISTAKE_UNDERSTEER);
    BIND_ENUM_CONSTANT(MISTAKE_HEAVY_UNDERSTEER);
    BIND_ENUM_CONSTANT(MISTAKE_LATE_DRS);
    BIND_ENUM_CONSTANT(MISTAKE_MISSED_DRS);
    BIND_ENUM_CONSTANT(MISTAKE_WHEEL_LOCKUP);
    BIND_ENUM_CONSTANT(MISTAKE_WHEELSPIN);

    BIND_ENUM_CONSTANT(COMPRESSION_NONE);
    BIND_ENUM_CONSTANT(COMPRESSION_ZSTD);

    ClassDB::bind_method(D_METHOD("connect_to_sim", "sim_id"), &SimTelemetryManager::connect_to_sim);
    ClassDB::bind_method(D_METHOD("detect_active_sim"), &SimTelemetryManager::detect_active_sim);
    ClassDB::bind_method(D_METHOD("disconnect_from_sim"), &SimTelemetryManager::disconnect_from_sim);
    ClassDB::bind_method(D_METHOD("is_connected_to_sim"), &SimTelemetryManager::is_connected_to_sim);
    ClassDB::bind_method(D_METHOD("get_current_sim_id"), &SimTelemetryManager::get_current_sim_id);
    ClassDB::bind_method(D_METHOD("get_sim_status"), &SimTelemetryManager::get_sim_status);

    ClassDB::bind_method(D_METHOD("start_logging", "output_file_path", "save_to_disk"), &SimTelemetryManager::start_logging, DEFVAL(""), DEFVAL(true));
    ClassDB::bind_method(D_METHOD("promote_logging_to_disk", "output_file_path"), &SimTelemetryManager::promote_logging_to_disk);
    ClassDB::bind_method(D_METHOD("finish_logging", "output_file_path"), &SimTelemetryManager::finish_logging, DEFVAL(""));
    ClassDB::bind_method(D_METHOD("is_currently_logging"), &SimTelemetryManager::is_currently_logging);

    ClassDB::bind_method(D_METHOD("get_live_static_data"), &SimTelemetryManager::get_live_static_data);
    ClassDB::bind_method(D_METHOD("get_live_snapshot"), &SimTelemetryManager::get_live_snapshot);
    ClassDB::bind_method(D_METHOD("get_live_frame"), &SimTelemetryManager::get_live_frame);
    ClassDB::bind_method(D_METHOD("get_live_session_generation"), &SimTelemetryManager::get_live_session_generation);
    ClassDB::bind_method(D_METHOD("get_live_lap_count"), &SimTelemetryManager::get_live_lap_count);
    ClassDB::bind_method(D_METHOD("get_live_session_metadata"), &SimTelemetryManager::get_live_session_metadata);
    ClassDB::bind_method(D_METHOD("get_live_lap_stats", "lap_index"), &SimTelemetryManager::get_live_lap_stats);
    ClassDB::bind_method(D_METHOD("get_live_lap_data", "lap_index"), &SimTelemetryManager::get_live_lap_data);
    ClassDB::bind_method(D_METHOD("get_live_lap_delta", "expected_gen", "expected_lap_index", "from_index", "channels"), &SimTelemetryManager::get_live_lap_delta, DEFVAL(PackedStringArray()));

    ClassDB::bind_method(D_METHOD("load_session_data", "file_path"), &SimTelemetryManager::load_session_data);
    ClassDB::bind_method(D_METHOD("get_session_metadata", "file_path"), &SimTelemetryManager::get_session_metadata);
    ClassDB::bind_method(D_METHOD("get_loaded_session_metadata"), &SimTelemetryManager::get_loaded_session_metadata);
    ClassDB::bind_method(D_METHOD("close_loaded_session"), &SimTelemetryManager::close_loaded_session);
    
    ClassDB::bind_method(D_METHOD("get_loaded_session_lap_count"), &SimTelemetryManager::get_loaded_session_lap_count);
    ClassDB::bind_method(D_METHOD("get_loaded_session_samples_per_meter"), &SimTelemetryManager::get_loaded_session_samples_per_meter);
    ClassDB::bind_method(D_METHOD("get_loaded_session_lap_data", "lap_index"), &SimTelemetryManager::get_loaded_session_lap_data);
    ClassDB::bind_method(D_METHOD("get_loaded_session_static_data"), &SimTelemetryManager::get_loaded_session_static_data);
    ClassDB::bind_method(D_METHOD("get_loaded_session_total_fuel_consumption"), &SimTelemetryManager::get_loaded_session_total_fuel_consumption);
    ClassDB::bind_method(D_METHOD("get_loaded_session_lap_fuel_consumption", "lap_index"), &SimTelemetryManager::get_loaded_session_lap_fuel_consumption);
    ClassDB::bind_method(D_METHOD("get_loaded_session_total_laps"), &SimTelemetryManager::get_loaded_session_total_laps);
    ClassDB::bind_method(D_METHOD("get_loaded_session_lap_stats", "lap_index"), &SimTelemetryManager::get_loaded_session_lap_stats);
    ClassDB::bind_method(D_METHOD("calculate_lap_time_delta", "target_file_path", "target_lap_index", "current_file_path", "current_lap_index", "reference_positions"), &SimTelemetryManager::calculate_lap_time_delta, DEFVAL(0), DEFVAL(""), DEFVAL(0), DEFVAL(PackedFloat32Array()));
    ClassDB::bind_method(D_METHOD("calculate_lap_time_delta_from_data", "target_lap", "current_lap", "spm", "reference_positions"), &SimTelemetryManager::calculate_lap_time_delta_from_data, DEFVAL(1.0), DEFVAL(PackedFloat32Array()));
    ClassDB::bind_method(D_METHOD("analyze_lap", "lap_data", "reference_lap_data"), &SimTelemetryManager::analyze_lap, DEFVAL(Dictionary()));
    ClassDB::bind_method(D_METHOD("analyze_live_lap", "lap_data", "reference_lap_data", "is_in_progress"), &SimTelemetryManager::analyze_live_lap, DEFVAL(Dictionary()), DEFVAL(false));
    ClassDB::bind_method(D_METHOD("get_array_min_max", "array"), &SimTelemetryManager::get_array_min_max);
    ClassDB::bind_method(D_METHOD("get_channel_name", "standard_name"), &SimTelemetryManager::get_channel_name);
    ClassDB::bind_method(D_METHOD("get_live_channel_name", "standard_name"), &SimTelemetryManager::get_live_channel_name);
    ClassDB::bind_method(D_METHOD("supports_drs"), &SimTelemetryManager::supports_drs);
    ClassDB::bind_method(D_METHOD("live_supports_drs"), &SimTelemetryManager::live_supports_drs);

    ClassDB::add_signal("SimTelemetryManager", MethodInfo("connection_lost"));
    ClassDB::add_signal("SimTelemetryManager", MethodInfo("session_auto_saved", PropertyInfo(Variant::STRING, "file_path")));
    ClassDB::add_signal("SimTelemetryManager", MethodInfo("live_lap_completed", PropertyInfo(Variant::INT, "lap_index")));
    ClassDB::add_signal("SimTelemetryManager", MethodInfo("live_session_reset", PropertyInfo(Variant::INT, "session_gen")));
    ClassDB::add_signal("SimTelemetryManager", MethodInfo("compression_finished", PropertyInfo(Variant::STRING, "file_path"), PropertyInfo(Variant::BOOL, "success")));
    ClassDB::add_signal("SimTelemetryManager", MethodInfo("uncompression_finished", PropertyInfo(Variant::STRING, "file_path"), PropertyInfo(Variant::BOOL, "success")));

    ClassDB::bind_method(D_METHOD("get_samples_per_meter"), &SimTelemetryManager::get_samples_per_meter);
    ClassDB::bind_method(D_METHOD("set_samples_per_meter", "spm"), &SimTelemetryManager::set_samples_per_meter);
    ClassDB::bind_method(D_METHOD("get_save_file_signature"), &SimTelemetryManager::get_save_file_signature);
    
    ClassDB::bind_method(D_METHOD("set_default_compression_method", "method"), &SimTelemetryManager::set_default_compression_method);
    ClassDB::bind_method(D_METHOD("get_default_compression_method"), &SimTelemetryManager::get_default_compression_method);
    ClassDB::bind_method(D_METHOD("get_compression_format", "file_path"), &SimTelemetryManager::get_compression_format);
    ClassDB::bind_method(D_METHOD("compress_file", "file_path", "method"), &SimTelemetryManager::compress_file, DEFVAL(1));
    ClassDB::bind_method(D_METHOD("compress_file_async", "file_path", "method"), &SimTelemetryManager::compress_file_async, DEFVAL(1));
    ClassDB::bind_method(D_METHOD("uncompress_file", "file_path"), &SimTelemetryManager::uncompress_file);
    ClassDB::bind_method(D_METHOD("uncompress_file_async", "file_path"), &SimTelemetryManager::uncompress_file_async);

    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "samples_per_meter"), "set_samples_per_meter", "get_samples_per_meter");
    ADD_PROPERTY(PropertyInfo(Variant::INT, "default_compression_method", PROPERTY_HINT_ENUM, "None,ZSTD"), "set_default_compression_method", "get_default_compression_method");
}

ISimProvider* SimTelemetryManager::_create_provider(const String& sim_id) {
    ISimProvider* provider = nullptr;
    if (sim_id == "AC") {
        provider = new ACProvider();
    } else if (sim_id == "ACC") {
        provider = new ACCProvider();
    }
    
    if (provider) {
        provider->set_auto_save_callback([this](String path) {
            this->call_deferred("emit_signal", "session_auto_saved", path);
        });
        provider->set_live_lap_completed_callback([this](int lap_idx) {
            this->call_deferred("emit_signal", "live_lap_completed", lap_idx);
        });
        provider->set_live_session_reset_callback([this](int64_t gen) {
            this->call_deferred("emit_signal", "live_session_reset", gen);
        });
        provider->set_compression_method(default_compression_method);
    }
    
    return provider;
}

String SimTelemetryManager::_detect_file_signature(const String& file_path) {
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    TelemetryFile infile;
    if (!infile.open_read(os_path)) return "";

    char sig[5] = {0};
    infile.read(sig, 4);
    
    for (int i = 0; i < 4; i++) {
        if (sig[i] < 32 || sig[i] > 126) return "";
    }
    return String(sig);
}

ISimProvider* SimTelemetryManager::_get_provider_for_signature(const String& sig) {
    if (sig == "ACTL") {
        return new ACProvider();
    }
    else if (sig == "ACCT") {
        return new ACCProvider();
    }
    return nullptr;
}

void SimTelemetryManager::_process(double delta) {
    if (live_provider) {
        bool was_connected = live_provider->is_connected();
        live_provider->update();
        if (was_connected && !live_provider->is_connected()) {
            emit_signal("connection_lost");
        }
    }
}

String SimTelemetryManager::connect_to_sim(const String& sim_id) {
    disconnect_from_sim();
    
    ISimProvider* new_prov = _create_provider(sim_id);
    if (!new_prov) return "Unsupported sim ID: " + sim_id;

    new_prov->set_samples_per_meter(samples_per_meter);

    live_provider.reset(new_prov);
    current_sim_id = sim_id;

    return live_provider->connect_provider();
}

String SimTelemetryManager::detect_active_sim() const {
    if (ACCProvider::check_is_active()) {
        return "ACC";
    }

    if (ACProvider::check_is_active()) {
        return "AC";
    }
    
    return "";
}

void SimTelemetryManager::disconnect_from_sim() {
    if (live_provider) {
        live_provider->disconnect_provider();
        live_provider.reset();
        current_sim_id = "";
    }
}

bool SimTelemetryManager::is_connected_to_sim() const {
    if (live_provider) {
        return live_provider->is_connected();
    }
    return false;
}

String SimTelemetryManager::get_current_sim_id() const {
    return current_sim_id;
}

int SimTelemetryManager::get_sim_status() {
    if (!live_provider) return 0;
    return live_provider->get_provider_status();
}

String SimTelemetryManager::start_logging(const String& output_file_path, bool save_to_disk) {
    if (!live_provider) return "No active provider.";
    return live_provider->start_capture(output_file_path, save_to_disk);
}

String SimTelemetryManager::promote_logging_to_disk(const String& output_file_path) {
    if (!live_provider) return "No active provider.";
    return live_provider->promote_to_disk(output_file_path);
}

String SimTelemetryManager::finish_logging(const String& output_file_path) {
    if (!live_provider) return "No active provider.";
    return live_provider->stop_capture(output_file_path);
}

bool SimTelemetryManager::is_currently_logging() const {
    if (live_provider) {
        return live_provider->is_logging_active();
    }
    return false;
}

Dictionary SimTelemetryManager::get_live_static_data() {
    if (!live_provider) return Dictionary();
    return live_provider->get_live_static_data();
}

Ref<GDLapTelemetry> SimTelemetryManager::get_live_snapshot() {
    Ref<GDLapTelemetry> snapshot;
    snapshot.instantiate();
    
    if (live_provider) {
        Dictionary dict = live_provider->get_live_snapshot();
        if (!dict.is_empty()) {
            snapshot->set_channels(dict);
        }
    }
    return snapshot;
}

Dictionary SimTelemetryManager::get_live_frame() {
    if (!live_provider) return Dictionary();
    return live_provider->get_live_frame();
}

int64_t SimTelemetryManager::get_live_session_generation() const {
    if (!live_provider) return 0;
    return live_provider->get_live_session_generation();
}

int SimTelemetryManager::get_live_lap_count() {
    if (!live_provider) return 0;
    return live_provider->get_live_lap_count();
}

Dictionary SimTelemetryManager::get_live_session_metadata() {
    if (!live_provider) return Dictionary();
    return live_provider->get_live_session_metadata();
}

Dictionary SimTelemetryManager::get_live_lap_stats(int lap_index) {
    if (!live_provider) return Dictionary();
    return live_provider->get_live_lap_stats(lap_index);
}

Ref<GDLapTelemetry> SimTelemetryManager::get_live_lap_data(int lap_index) {
    if (!live_provider) return Ref<GDLapTelemetry>();
    Dictionary lap_dict = live_provider->get_live_lap_data(lap_index);
    if (lap_dict.is_empty()) return Ref<GDLapTelemetry>();

    Ref<GDLapTelemetry> lap_obj;
    lap_obj.instantiate();
    lap_obj->set_channels(lap_dict);
    return lap_obj;
}

Dictionary SimTelemetryManager::get_live_lap_delta(int64_t expected_gen, int expected_lap_index, int from_index, const PackedStringArray& channels) {
    if (!live_provider) {
        Dictionary res;
        res["status"] = "idle";
        res["session_gen"] = (int64_t)0;
        res["lap_index"] = -1;
        res["next_index"] = 0;
        res["overwrite_count"] = 0;
        res["channels"] = Dictionary();
        return res;
    }
    return live_provider->get_live_lap_delta(expected_gen, expected_lap_index, from_index, channels);
}

String SimTelemetryManager::load_session_data(const String& file_path) {
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    TelemetryFile infile;
    if (!infile.open_read(os_path)) return "could not open file: " + os_path;
    
    char sig[4];
    infile.read(sig, 4);
    infile.close();
    
    String signature = String::utf8(sig, 4);
    
    ISimProvider* new_prov = _get_provider_for_signature(signature);
    if (!new_prov) {
        return "Unknown or unsupported file signature: " + signature;
    }
    
    new_prov->set_samples_per_meter(samples_per_meter);
    
    loaded_provider.reset(new_prov);
    return loaded_provider->load_session(file_path);
}

Dictionary SimTelemetryManager::get_session_metadata(const String& file_path) {
    String signature = _detect_file_signature(file_path);
    ISimProvider* temp_prov = _get_provider_for_signature(signature);
    if (!temp_prov) {
        Dictionary err; err["error"] = "Unknown or unsupported file signature"; return err;
    }
    
    Dictionary meta = temp_prov->get_session_metadata_from_file(file_path);
    delete temp_prov;
    return meta;
}

Dictionary SimTelemetryManager::get_loaded_session_metadata() {
    if (loaded_provider) {
        return loaded_provider->get_session_metadata();
    }
    return Dictionary();
}

void SimTelemetryManager::close_loaded_session() {
    if (loaded_provider) {
        loaded_provider->close_session();
        loaded_provider.reset();
    }
}

int SimTelemetryManager::get_loaded_session_lap_count() {
    if (!loaded_provider) return 0;
    return loaded_provider->get_loaded_session_lap_count();
}




void SimTelemetryManager::set_default_compression_method(CompressionMethod method) {
    default_compression_method = method;
    if (live_provider) {
        live_provider->set_compression_method(method);
    }
}

CompressionMethod SimTelemetryManager::get_default_compression_method() const {
    return default_compression_method;
}

String SimTelemetryManager::get_compression_format(const String& file_path) {
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    std::ifstream check(os_path.utf8().get_data(), std::ios::binary);
    if (check.is_open()) {
        check.seekg(4, std::ios::beg);
        char sig[4];
        check.read(sig, 4);
        if (std::strncmp(sig, "ZST2", 4) == 0) return "ZSTD";
    }
    return "";
}

bool SimTelemetryManager::compress_file(const String& file_path, CompressionMethod method) {
    if (method != COMPRESSION_ZSTD) return false; // currently only ZSTD supported
    
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    // check if it's already compressed
    {
        std::ifstream check(os_path.utf8().get_data(), std::ios::binary);
        if (check.is_open()) {
            check.seekg(4, std::ios::beg);
            char sig[4];
            check.read(sig, 4);
            if (std::strncmp(sig, "ZST2", 4) == 0) return true;
        }
    }
    
    return TelemetryFile::compress_existing_file(os_path);
}

void SimTelemetryManager::compress_file_async(const String& file_path, CompressionMethod method) {
    if (method != COMPRESSION_ZSTD) {
        call_deferred("emit_signal", "compression_finished", file_path, false);
        return;
    }
    
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    std::thread([this, os_path]() {
        bool res = false;
        
        // check if it's already compressed
        bool already_compressed = false;
        {
            std::ifstream check(os_path.utf8().get_data(), std::ios::binary);
            if (check.is_open()) {
                check.seekg(4, std::ios::beg);
                char sig[4];
                check.read(sig, 4);
                if (std::strncmp(sig, "ZST2", 4) == 0) already_compressed = true;
            }
        }
        
        if (already_compressed) {
            res = true;
        } else {
            res = TelemetryFile::compress_existing_file(os_path);
        }
        
        this->call_deferred("emit_signal", "compression_finished", os_path, res);
    }).detach();
}

bool SimTelemetryManager::uncompress_file(const String& file_path) {
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    // check if it's already uncompressed
    {
        std::ifstream check(os_path.utf8().get_data(), std::ios::binary);
        if (check.is_open()) {
            check.seekg(4, std::ios::beg);
            char sig[4];
            check.read(sig, 4);
            if (std::strncmp(sig, "ZST2", 4) != 0) return true;
        }
    }
    
    return TelemetryFile::uncompress_existing_file(os_path);
}

void SimTelemetryManager::uncompress_file_async(const String& file_path) {
    String os_path = file_path;
    if (os_path.begins_with("res://") || os_path.begins_with("user://")) {
        os_path = ProjectSettings::get_singleton()->globalize_path(os_path);
    }
    
    std::thread([this, os_path]() {
        bool res = false;
        
        // check if it's already uncompressed
        bool already_uncompressed = false;
        {
            std::ifstream check(os_path.utf8().get_data(), std::ios::binary);
            if (check.is_open()) {
                check.seekg(4, std::ios::beg);
                char sig[4];
                check.read(sig, 4);
                if (std::strncmp(sig, "ZST2", 4) != 0) already_uncompressed = true;
            }
        }
        
        if (already_uncompressed) {
            res = true;
        } else {
            res = TelemetryFile::uncompress_existing_file(os_path);
        }
        
        this->call_deferred("emit_signal", "uncompression_finished", os_path, res);
    }).detach();
}

double SimTelemetryManager::get_loaded_session_samples_per_meter() {
    if (loaded_provider) {
        return loaded_provider->get_loaded_session_samples_per_meter();
    }
    return 0.0;
}

Ref<GDLapTelemetry> SimTelemetryManager::get_loaded_session_lap_data(int lap_index) {
    if (!loaded_provider) return Ref<GDLapTelemetry>();
    Dictionary lap_dict = loaded_provider->get_lap_data(lap_index);
    if (lap_dict.is_empty()) return Ref<GDLapTelemetry>();
    
    Ref<GDLapTelemetry> lap_obj;
    lap_obj.instantiate();
    lap_obj->set_channels(lap_dict);
    return lap_obj;
}

Dictionary SimTelemetryManager::get_loaded_session_static_data() {
    if (!loaded_provider) return Dictionary();
    return loaded_provider->get_loaded_session_static_data();
}

double SimTelemetryManager::get_loaded_session_total_fuel_consumption() {
    if (!loaded_provider) return 0.0;
    return loaded_provider->get_loaded_session_total_fuel_consumption();
}

double SimTelemetryManager::get_loaded_session_lap_fuel_consumption(int lap_index) {
    if (!loaded_provider) return 0.0;
    return loaded_provider->get_loaded_session_lap_fuel_consumption(lap_index);
}

double SimTelemetryManager::get_loaded_session_total_laps() {
    if (!loaded_provider) return 0.0;
    return loaded_provider->get_loaded_session_total_laps();
}

Dictionary SimTelemetryManager::get_loaded_session_lap_stats(int lap_index) {
    if (!loaded_provider) return Dictionary();
    return loaded_provider->get_loaded_session_lap_stats(lap_index);
}

Dictionary SimTelemetryManager::calculate_lap_time_delta(const String& target_file_path, int target_lap_index, const String& current_file_path, int current_lap_index, const PackedFloat32Array& reference_positions) {
    if (!loaded_provider) {
        String sig = _detect_file_signature(target_file_path);
        ISimProvider* prov = _get_provider_for_signature(sig);
        if (!prov) return Dictionary();
        loaded_provider.reset(prov);
    }
    return loaded_provider->calculate_lap_time_delta(target_file_path, target_lap_index, current_file_path, current_lap_index, reference_positions);
}

Dictionary SimTelemetryManager::calculate_lap_time_delta_from_data(const Dictionary& target_lap, const Dictionary& current_lap, double spm, const PackedFloat32Array& reference_positions) {
    Dictionary empty;
    empty["cumulative_delta"] = PackedFloat32Array();
    empty["delta_rate"] = PackedFloat32Array();

    auto resolve_pos = [](const Dictionary& d) -> PackedFloat32Array {
        if (d.has("normalizedCarPosition")) return d["normalizedCarPosition"];
        if (d.has("normalized_car_position")) return d["normalized_car_position"];
        return PackedFloat32Array();
    };
    auto resolve_time = [](const Dictionary& d) -> PackedFloat32Array {
        if (d.has("timestamp")) return d["timestamp"];
        return PackedFloat32Array();
    };

    PackedFloat32Array t_pos = resolve_pos(target_lap);
    PackedFloat32Array t_time = resolve_time(target_lap);
    PackedFloat32Array c_pos = resolve_pos(current_lap);
    PackedFloat32Array c_time = resolve_time(current_lap);
    if (t_pos.size() < 2 || t_time.size() < 2 || c_pos.size() < 2 || c_time.size() < 2) return empty;

    return calc_lap_time_delta_arrays(t_pos, t_time, c_pos, c_time, spm, reference_positions);
}

String SimTelemetryManager::get_channel_name(const String& standard_name) {
    if (loaded_provider) {
        return loaded_provider->get_internal_channel_name(standard_name);
    }
    if (live_provider) {
        return live_provider->get_internal_channel_name(standard_name);
    }
    return standard_name;
}

String SimTelemetryManager::get_live_channel_name(const String& standard_name) {
    if (live_provider) {
        return live_provider->get_internal_channel_name(standard_name);
    }
    return standard_name;
}

Array SimTelemetryManager::analyze_lap(const Dictionary& lap_data, const Dictionary& reference_lap_data) {
    return DrivingAnalyzer::analyze_lap(this, lap_data, reference_lap_data, false, false);
}

Array SimTelemetryManager::analyze_live_lap(const Dictionary& lap_data, const Dictionary& reference_lap_data, bool is_in_progress) {
    return DrivingAnalyzer::analyze_lap(this, lap_data, reference_lap_data, true, is_in_progress);
}

Vector2 SimTelemetryManager::get_array_min_max(const Variant& arr) {
    if (arr.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
        PackedFloat32Array f_arr = arr;
        if (f_arr.is_empty()) return Vector2(0, 0);
        const float* ptr = f_arr.ptr();
        float min_val = 0.0f;
        float max_val = 0.0f;
        bool initialized = false;
        for (int i = 0; i < f_arr.size(); i++) {
            if (std::isnan(ptr[i]) || std::isinf(ptr[i])) continue;
            if (!initialized) {
                min_val = ptr[i];
                max_val = ptr[i];
                initialized = true;
            } else {
                if (ptr[i] < min_val) min_val = ptr[i];
                if (ptr[i] > max_val) max_val = ptr[i];
            }
        }
        return Vector2(min_val, max_val);
    } 
    else if (arr.get_type() == Variant::PACKED_INT32_ARRAY) {
        PackedInt32Array i_arr = arr;
        if (i_arr.is_empty()) return Vector2(0, 0);
        const int32_t* ptr = i_arr.ptr();
        float min_val = (float)ptr[0];
        float max_val = (float)ptr[0];
        for (int i = 1; i < i_arr.size(); i++) {
            if (ptr[i] < min_val) min_val = (float)ptr[i];
            if (ptr[i] > max_val) max_val = (float)ptr[i];
        }
        return Vector2(min_val, max_val);
    }
    return Vector2(0, 0);
}
