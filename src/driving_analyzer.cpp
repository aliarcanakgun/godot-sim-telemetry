// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#include "driving_analyzer.h"
#include "sim_telemetry_manager.h"
#include <algorithm>
#include <cmath>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>

namespace godot {

godot::Array DrivingAnalyzer::analyze_lap(SimTelemetryManager* sim, const godot::Dictionary& lap, const godot::Dictionary& reference_lap) {
    godot::Array errors;
    if (!sim || lap.is_empty()) return errors;
    
    auto append_results = [&errors](const godot::Array& arr) {
        for (int i = 0; i < arr.size(); ++i) {
            errors.push_back(arr[i]);
        }
    };

    append_results(check_coasting(sim, lap, reference_lap));
    append_results(check_abs_abuse(sim, lap));
    append_results(check_trail_braking(sim, lap));
    append_results(check_shift_duration_and_downshift(sim, lap));
    append_results(check_over_slowing(sim, lap, reference_lap));
    append_results(check_snap_oversteer(sim, lap));
    append_results(check_throttle_flutter(sim, lap));
    append_results(check_pedal_overlap(sim, lap));
    append_results(check_understeer(sim, lap));
    append_results(check_loss_of_control(sim, lap));
    append_results(check_drs_usage(sim, lap));
    append_results(check_wheel_lockup(sim, lap));
    append_results(check_wheelspin(sim, lap));

    std::vector<godot::Dictionary> error_vec;
    for (int i = 0; i < errors.size(); ++i) {
        error_vec.push_back(errors[i]);
    }

    // sort by start_pos
    std::sort(error_vec.begin(), error_vec.end(), [](const godot::Dictionary& a, const godot::Dictionary& b) {
        return (float)a["start_pos"] < (float)b["start_pos"];
    });

    // filter overlapping related mistakes
    // group 1: oversteer/control loss
    // group 2: understeer
    auto get_mistake_group = [](int type) -> int {
        if (type == MISTAKE_LOSS_OF_CONTROL || type == MISTAKE_DRIFT || type == MISTAKE_SNAP_OVERSTEER || type == MISTAKE_MINOR_OVERSTEER) return 1;
        if (type == MISTAKE_HEAVY_UNDERSTEER || type == MISTAKE_UNDERSTEER) return 2;
        return 0;
    };

    auto get_mistake_priority = [](int type) -> int {
        if (type == MISTAKE_LOSS_OF_CONTROL) return 4;
        if (type == MISTAKE_DRIFT) return 3;
        if (type == MISTAKE_SNAP_OVERSTEER) return 2;
        if (type == MISTAKE_MINOR_OVERSTEER) return 1;
        
        if (type == MISTAKE_HEAVY_UNDERSTEER) return 2;
        if (type == MISTAKE_UNDERSTEER) return 1;
        return 0;
    };

    std::vector<godot::Dictionary> final_errors;
    for (size_t i = 0; i < error_vec.size(); ++i) {
        godot::Dictionary current = error_vec[i];
        int type_curr = current["type"];
        int group_curr = get_mistake_group(type_curr);
        
        bool drop = false;
        if (group_curr != 0) {
            float start_curr = current["start_pos"];
            float end_curr = current["end_pos"];
            int prio_curr = get_mistake_priority(type_curr);
            
            for (size_t j = 0; j < error_vec.size(); ++j) {
                if (i == j) continue;
                godot::Dictionary other = error_vec[j];
                int type_other = other["type"];
                int group_other = get_mistake_group(type_other);
                
                if (group_curr == group_other) {
                    float start_other = other["start_pos"];
                    float end_other = other["end_pos"];
                    int prio_other = get_mistake_priority(type_other);
                    
                    // check overlap
                    // catch closely following errors
                    float margin = 0.002f;
                    bool overlap = (start_curr <= end_other + margin) && (end_curr >= start_other - margin);
                    
                    if (overlap) {
                        if (prio_other > prio_curr) {
                            drop = true;
                            break;
                        } else if (prio_other == prio_curr && j < i) {
                            // tie-breaker: keep the first one evaluated in the loop
                            drop = true;
                            break;
                        }
                    }
                }
            }
        }
        
        if (!drop) {
            final_errors.push_back(current);
        }
    }
    
    godot::Array ret;
    for (const auto& err : final_errors) {
        ret.push_back(err);
    }

    for (int i = 0; i < ret.size(); ++i) {
        godot::Dictionary err = ret[i];
        err["id"] = i;
        ret[i] = err;
    }
    
    return ret;
}

void DrivingAnalyzer::populate_common_metrics(SimTelemetryManager* sim, const godot::Dictionary& lap, godot::Dictionary& err, int start_idx, int end_idx) {
    String pos_ch = sim->get_channel_name("normalized_car_position");
    if (!lap.has(pos_ch)) return;
    PackedFloat32Array pos_data = lap[pos_ch];
    int n = pos_data.size();
    if (n <= 0) return;

    start_idx = std::clamp(start_idx, 0, n - 1);
    end_idx = std::clamp(end_idx, start_idx, n - 1);
    bool is_point = (float)err["end_pos"] < 0.0f;

    if (!err.has("duration_ms")) {
        if (is_point) {
            err["duration_ms"] = 0;
        } else {
            String time_ch = sim->get_channel_name("i_current_time");
            if (lap.has(time_ch)) {
                PackedInt32Array time_data = lap[time_ch];
                if (time_data.size() == n) {
                    int dur = time_data[end_idx] - time_data[start_idx];
                    if (dur >= 0) err["duration_ms"] = dur;
                }
            }
        }
    }

    godot::Dictionary static_data = sim->get_loaded_session_static_data();
    float track_length = static_data.has("track_length") ? (float)static_data["track_length"] : 0.0f;
    if (!is_point && track_length > 0.0f) {
        float d_norm = (float)err["end_pos"] - (float)err["start_pos"];
        if (d_norm < -0.5f) d_norm += 1.0f;
        else if (d_norm < 0.0f) d_norm = 0.0f;
        err["distance_m"] = d_norm * track_length;
    }

    String speed_ch = sim->get_channel_name("speed");
    if (lap.has(speed_ch)) {
        PackedFloat32Array speed_data = lap[speed_ch];
        if (speed_data.size() == n) {
            const float* s_ptr = speed_data.ptr();
            float min_s = s_ptr[start_idx];
            for (int k = start_idx + 1; k <= end_idx; ++k) {
                if (s_ptr[k] < min_s) min_s = s_ptr[k];
            }
            err["entry_speed"] = s_ptr[start_idx];
            err["min_speed"] = min_s;
            err["exit_speed"] = s_ptr[end_idx];
        }
    }

    if (lap.has("delta")) {
        PackedFloat32Array delta_data = lap["delta"];
        if (delta_data.size() == n) {
            int d_start = start_idx;
            int d_end = end_idx;
            if (is_point) {
                double spm = sim->get_loaded_session_samples_per_meter();
                if (spm <= 0.0) spm = sim->get_samples_per_meter();
                spm = std::max(0.1, spm);
                int type = err["type"];
                int pre_m = (type == MISTAKE_OVER_SLOWING) ? 15 : 10;
                int post_m = (type == MISTAKE_OVER_SLOWING) ? 35 : 15;
                d_start = std::max(0, start_idx - (int)(pre_m * spm));
                d_end = std::min(n - 1, end_idx + (int)(post_m * spm));
            }
            if (d_end > d_start) {
                const float* d_ptr = delta_data.ptr();
                float ds = d_ptr[d_start];
                float de = d_ptr[d_end];
                if (std::isfinite(ds) && std::isfinite(de)) {
                    err["delta_loss_s"] = de - ds;
                }
            }
        }
    }
}

godot::Array DrivingAnalyzer::check_pedal_overlap(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String gas_ch = sim->get_channel_name("throttle");
    String brake_ch = sim->get_channel_name("brake");
    String pos_ch = sim->get_channel_name("normalized_car_position"); // spline position

    if (!lap.has(time_ch) || !lap.has(gas_ch) || !lap.has(brake_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array gas_data = lap[gas_ch];
    PackedFloat32Array brake_data = lap[brake_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != gas_data.size() || size != brake_data.size() || size != pos_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* g_ptr = gas_data.ptr();
    const float* b_ptr = brake_data.ptr();
    const float* p_ptr = pos_data.ptr();

    bool in_overlap = false;
    int accumulated_time = 0;
    int overlap_start_idx = 0;
    float overlap_start_pos = 0.0f;
    float peak_gas = 0.0f;
    float peak_brake = 0.0f;
    double sum_gas = 0.0;
    double sum_brake = 0.0;
    int sample_count = 0;

    auto push_overlap = [&](int end_idx) {
        if (accumulated_time > 200) { // > 200ms threshold
            godot::Dictionary err;
            err["type"] = MISTAKE_PEDAL_OVERLAP;
            err["start_pos"] = overlap_start_pos;
            err["end_pos"] = p_ptr[end_idx];
            err["score"] = (float)accumulated_time;
            err["duration_ms"] = accumulated_time;

            godot::Dictionary details;
            details["peak_throttle_pct"] = peak_gas;
            details["peak_brake_pct"] = peak_brake;
            if (sample_count > 0) {
                details["avg_throttle_pct"] = (float)(sum_gas / sample_count);
                details["avg_brake_pct"] = (float)(sum_brake / sample_count);
            }
            err["details"] = details;

            populate_common_metrics(sim, lap, err, overlap_start_idx, end_idx);
            results.push_back(err);
        }
    };

    for (int i = 0; i < size; ++i) {
        if (g_ptr[i] > 5.0f && b_ptr[i] > 5.0f) {
            if (!in_overlap) {
                in_overlap = true;
                accumulated_time = 0;
                overlap_start_idx = i;
                overlap_start_pos = p_ptr[i];
                peak_gas = g_ptr[i];
                peak_brake = b_ptr[i];
                sum_gas = g_ptr[i];
                sum_brake = b_ptr[i];
                sample_count = 1;
            } else if (i > 0) {
                int dt = t_ptr[i] - t_ptr[i - 1];
                if (dt >= 0 && dt < 500) {
                    accumulated_time += dt;
                    if (g_ptr[i] > peak_gas) peak_gas = g_ptr[i];
                    if (b_ptr[i] > peak_brake) peak_brake = b_ptr[i];
                    sum_gas += g_ptr[i];
                    sum_brake += b_ptr[i];
                    sample_count++;
                } else {
                    in_overlap = false; // invalidate on large gap
                }
            }
        } else {
            if (in_overlap) {
                if (i > 0) {
                    int dt = t_ptr[i] - t_ptr[i - 1];
                    if (dt >= 0 && dt < 500) accumulated_time += dt;
                }
                push_overlap(i);
                in_overlap = false;
            }
        }
    }
    
    // check if lap ended while in overlap
    if (in_overlap) {
        push_overlap(size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_coasting(SimTelemetryManager* sim, const godot::Dictionary& lap, const godot::Dictionary& reference_lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String gas_ch = sim->get_channel_name("throttle");
    String brake_ch = sim->get_channel_name("brake");
    String speed_ch = sim->get_channel_name("speed");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(time_ch) || !lap.has(gas_ch) || !lap.has(brake_ch) || !lap.has(speed_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array gas_data = lap[gas_ch];
    PackedFloat32Array brake_data = lap[brake_ch];
    PackedFloat32Array speed_data = lap[speed_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != gas_data.size() || size != brake_data.size() || size != speed_data.size() || size != pos_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* g_ptr = gas_data.ptr();
    const float* b_ptr = brake_data.ptr();
    const float* s_ptr = speed_data.ptr();
    const float* p_ptr = pos_data.ptr();

    bool in_coasting = false;
    int accumulated_time = 0;
    int coasting_start_idx = 0;
    float coasting_start_pos = 0.0f;

    auto push_coasting = [&](int end_idx) {
        if (accumulated_time > 500) {
            godot::Dictionary err;
            err["type"] = MISTAKE_COASTING;
            err["start_pos"] = coasting_start_pos;
            err["end_pos"] = p_ptr[end_idx];
            err["score"] = (float)accumulated_time;
            err["duration_ms"] = accumulated_time;

            godot::Dictionary details;
            details["speed_drop_kmh"] = std::max(0.0f, s_ptr[coasting_start_idx] - s_ptr[end_idx]);
            err["details"] = details;

            populate_common_metrics(sim, lap, err, coasting_start_idx, end_idx);
            results.push_back(err);
        }
    };

    for (int i = 0; i < size; ++i) {
        if (g_ptr[i] < 5.0f && b_ptr[i] < 5.0f && s_ptr[i] > 50.0f) {
            if (!in_coasting) {
                in_coasting = true;
                accumulated_time = 0;
                coasting_start_idx = i;
                coasting_start_pos = p_ptr[i];
            } else if (i > 0) {
                int dt = t_ptr[i] - t_ptr[i - 1];
                if (dt >= 0 && dt < 500) accumulated_time += dt;
                else in_coasting = false;
            }
        } else {
            if (in_coasting) {
                if (i > 0) {
                    int dt = t_ptr[i] - t_ptr[i - 1];
                    if (dt >= 0 && dt < 500) accumulated_time += dt;
                }
                push_coasting(i);
                in_coasting = false;
            }
        }
    }
    
    if (in_coasting) {
        push_coasting(size - 1);
    }
    
    return results;
}

godot::Array DrivingAnalyzer::check_abs_abuse(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String brake_ch = sim->get_channel_name("brake");
    String abs_ch = sim->get_channel_name("abs");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(time_ch) || !lap.has(brake_ch) || !lap.has(abs_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array brake_data = lap[brake_ch];
    PackedFloat32Array abs_data = lap[abs_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != brake_data.size() || size != abs_data.size() || size != pos_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* b_ptr = brake_data.ptr();
    const float* a_ptr = abs_data.ptr();
    const float* p_ptr = pos_data.ptr();

    bool in_braking = false;
    int accumulated_braking_time = 0;
    int braking_start_idx = 0;
    float braking_start_pos = 0.0f;
    int abs_active_time = 0;
    float peak_brake = 0.0f;
    double sum_brake = 0.0;
    int brake_samples = 0;

    auto push_abs_abuse = [&](int end_idx) {
        if (accumulated_braking_time > 200) { // 200ms threshold
            float abs_ratio = (float)abs_active_time / (float)accumulated_braking_time * 100.0f;
            if (abs_ratio > 30.0f) { // 30% abs engagement
                godot::Dictionary err;
                err["type"] = MISTAKE_ABS_ABUSE;
                err["start_pos"] = braking_start_pos;
                err["end_pos"] = p_ptr[end_idx];
                err["score"] = abs_ratio;
                err["duration_ms"] = accumulated_braking_time;

                godot::Dictionary details;
                details["abs_active_ms"] = abs_active_time;
                details["braking_duration_ms"] = accumulated_braking_time;
                details["peak_brake_pct"] = peak_brake;
                if (brake_samples > 0) {
                    details["avg_brake_pct"] = (float)(sum_brake / brake_samples);
                }
                err["details"] = details;

                populate_common_metrics(sim, lap, err, braking_start_idx, end_idx);
                results.push_back(err);
            }
        }
    };

    for (int i = 0; i < size; ++i) {
        if (b_ptr[i] > 5.0f) { // 5% threshold
            if (!in_braking) {
                in_braking = true;
                accumulated_braking_time = 0;
                braking_start_idx = i;
                braking_start_pos = p_ptr[i];
                abs_active_time = 0;
                peak_brake = b_ptr[i];
                sum_brake = b_ptr[i];
                brake_samples = 1;
            } else if (i > 0) {
                int dt = t_ptr[i] - t_ptr[i - 1];
                if (dt >= 0 && dt < 500) {
                    accumulated_braking_time += dt;
                    if (a_ptr[i] > 0.5f) {
                        abs_active_time += dt;
                    }
                    if (b_ptr[i] > peak_brake) peak_brake = b_ptr[i];
                    sum_brake += b_ptr[i];
                    brake_samples++;
                } else {
                    in_braking = false;
                }
            }
        } else {
            if (in_braking) {
                if (i > 0) {
                    int dt = t_ptr[i] - t_ptr[i - 1];
                    if (dt >= 0 && dt < 500) {
                        accumulated_braking_time += dt;
                        if (a_ptr[i] > 0.5f) abs_active_time += dt;
                    }
                }
                push_abs_abuse(i);
                in_braking = false;
            }
        }
    }
    
    // check if lap ended while braking
    if (in_braking) {
        push_abs_abuse(size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_trail_braking(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String brake_ch = sim->get_channel_name("brake");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(time_ch) || !lap.has(brake_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array brake_data = lap[brake_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != brake_data.size() || size != pos_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* b_ptr = brake_data.ptr();
    const float* p_ptr = pos_data.ptr();

    int braking_start_idx = -1;
    bool in_braking = false;

    auto analyze_zone = [&](int start_idx, int end_idx) {
        if (end_idx - start_idx < 5) return; // not enough data

        // find peak brake
        int peak_idx = start_idx;
        float peak_brake = b_ptr[start_idx];
        for (int j = start_idx; j <= end_idx; ++j) {
            if (b_ptr[j] > peak_brake) {
                peak_brake = b_ptr[j];
                peak_idx = j;
            }
        }

        if (peak_brake < 80.0f) return; // not a heavy braking zone

        // advance to the end of the peak
        // plateau where release begins
        int release_start_idx = peak_idx;
        while (release_start_idx < end_idx && b_ptr[release_start_idx + 1] >= peak_brake - 2.0f) {
            release_start_idx++;
        }

        // analyze release phase
        // (80ms rolling window)
        int n_samples = 0;
        float min_deriv = 0.0f;
        double sum_deriv = 0.0;
        double sum_sq_deriv = 0.0;
        int w = release_start_idx;

        for (int j = release_start_idx + 1; j <= end_idx; ++j) {
            if (t_ptr[j] <= t_ptr[j - 1]) continue;

            while (w + 1 < j && (t_ptr[j] - t_ptr[w + 1]) >= 80) {
                w++;
            }

            float win_dt = std::max(0.08f, (t_ptr[j] - t_ptr[w]) / 1000.0f);
            float db = b_ptr[j] - b_ptr[w];
            float deriv = db / win_dt;

            if (n_samples == 0 || deriv < min_deriv) {
                min_deriv = deriv;
            }

            sum_deriv += deriv;
            sum_sq_deriv += (deriv * deriv);
            n_samples++;
        }

        if (n_samples > 1) {
            if (min_deriv < -400.0f) { // > 400%/s release rate means sudden release
                double mean = sum_deriv / n_samples;
                double variance = std::max(0.0, (sum_sq_deriv / n_samples) - (mean * mean));
                double std_dev = std::sqrt(variance);
                
                godot::Dictionary err;
                err["type"] = MISTAKE_TRAIL_BRAKING_SMOOTHNESS;
                err["start_pos"] = p_ptr[release_start_idx];
                err["end_pos"] = p_ptr[end_idx];
                err["score"] = std::abs(min_deriv); // score as the peak release rate

                godot::Dictionary details;
                details["peak_brake_pct"] = peak_brake;
                details["peak_release_rate"] = std::abs(min_deriv);
                details["smoothness_std_dev"] = (float)std_dev;
                details["release_duration_ms"] = std::max(0, t_ptr[end_idx] - t_ptr[release_start_idx]);
                err["details"] = details;

                populate_common_metrics(sim, lap, err, release_start_idx, end_idx);
                results.push_back(err);
            }
        }
    };

    for (int i = 0; i < size; ++i) {
        if (b_ptr[i] > 10.0f) {
            if (!in_braking) {
                in_braking = true;
                braking_start_idx = i;
            }
        } else {
            if (in_braking) {
                analyze_zone(braking_start_idx, i);
                in_braking = false;
            }
        }
    }
    
    // check if lap ended while braking
    if (in_braking) {
        analyze_zone(braking_start_idx, size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_shift_duration_and_downshift(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String gear_ch = sim->get_channel_name("gear");
    String rpm_ch = sim->get_channel_name("rpm");
    String speed_ch = sim->get_channel_name("speed");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(time_ch) || !lap.has(gear_ch) || !lap.has(rpm_ch) || !lap.has(speed_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedInt32Array gear_data = lap[gear_ch];
    PackedInt32Array rpm_data = lap[rpm_ch];
    PackedFloat32Array speed_data = lap[speed_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != gear_data.size() || size != rpm_data.size() || size != speed_data.size() || size != pos_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const int32_t* g_ptr = gear_data.ptr();
    const int32_t* r_ptr = rpm_data.ptr();
    const float* s_ptr = speed_data.ptr();
    const float* p_ptr = pos_data.ptr();

    godot::Dictionary static_data = sim->get_loaded_session_static_data();
    float max_rpm = 8000.0f; // fallback
    if (static_data.has("max_rpm")) max_rpm = static_data["max_rpm"];

    bool in_neutral = false;
    int accumulated_time = 0;
    int neutral_start_idx = 0;
    float neutral_start_pos = 0.0f;

    auto push_slow_shift = [&](int end_idx) {
        if (accumulated_time > 500) { // 500ms threshold
            godot::Dictionary err;
            err["type"] = MISTAKE_SLOW_SHIFT;
            err["start_pos"] = neutral_start_pos;
            err["end_pos"] = p_ptr[end_idx];
            err["score"] = (float)accumulated_time;
            err["duration_ms"] = accumulated_time;

            godot::Dictionary details;
            details["from_gear"] = neutral_start_idx > 0 ? g_ptr[neutral_start_idx - 1] : 0;
            details["to_gear"] = g_ptr[end_idx];
            err["details"] = details;

            populate_common_metrics(sim, lap, err, neutral_start_idx, end_idx);
            results.push_back(err);
        }
    };

    for (int i = 1; i < size; ++i) {
        // slow shift (time spent in neutral)
        // 0 is neutral, -1 is reverse
        if (g_ptr[i] == 0 && s_ptr[i] > 50.0f) {
            if (!in_neutral) {
                in_neutral = true;
                accumulated_time = 0;
                neutral_start_idx = i;
                neutral_start_pos = p_ptr[i];
            } else {
                int dt = t_ptr[i] - t_ptr[i - 1];
                if (dt >= 0 && dt < 500) accumulated_time += dt;
                else in_neutral = false;
            }
        } else {
            if (in_neutral) {
                int dt = t_ptr[i] - t_ptr[i - 1];
                if (dt >= 0 && dt < 500) accumulated_time += dt;
                push_slow_shift(i);
                in_neutral = false;
            }
        }

        // downshift abuse (early downshifting)
        if (g_ptr[i] < g_ptr[i - 1] && g_ptr[i] > 0) { // downshifted (excluding neutral)
            // check rpm right after downshift
            float current_rpm = (float)r_ptr[i];
            float rpm_ratio = current_rpm / max_rpm;
            
            if (rpm_ratio > 0.95f) { // > 95% of max rpm
                godot::Dictionary err;
                err["type"] = MISTAKE_AGGRESSIVE_DOWNSHIFT;
                err["start_pos"] = p_ptr[i];
                err["end_pos"] = -1.0f; // point error
                err["score"] = rpm_ratio * 100.0f; // score as percentage

                godot::Dictionary details;
                details["from_gear"] = g_ptr[i - 1];
                details["to_gear"] = g_ptr[i];
                details["rpm"] = r_ptr[i];
                details["max_rpm"] = (int)max_rpm;
                details["rpm_pct"] = rpm_ratio * 100.0f;
                err["details"] = details;

                populate_common_metrics(sim, lap, err, i, i);
                results.push_back(err);
            }
        }
    }

    if (in_neutral) {
        push_slow_shift(size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_over_slowing(SimTelemetryManager* sim, const godot::Dictionary& lap, const godot::Dictionary& reference_lap) {
    godot::Array results;
    if (reference_lap.is_empty()) return results; // we need a reference lap
    
    float track_length = 0.0f; // fallback for Spa
    godot::Dictionary static_data = sim->get_loaded_session_static_data();
    if (static_data.has("track_length")) {
        track_length = static_data["track_length"];
    }
    if (track_length == 0.0f) return results;

    String speed_ch = sim->get_channel_name("speed");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(speed_ch) || !lap.has(pos_ch) || !reference_lap.has(speed_ch) || !reference_lap.has(pos_ch)) {
        return results;
    }

    PackedFloat32Array s_data = lap[speed_ch];
    PackedFloat32Array p_data = lap[pos_ch];
    PackedFloat32Array ref_s_data = reference_lap[speed_ch];
    PackedFloat32Array ref_p_data = reference_lap[pos_ch];

    int size = s_data.size();
    int ref_size = ref_s_data.size();
    
    if (size == 0 || size != p_data.size() || ref_size == 0 || ref_size != ref_p_data.size()) {
        return results;
    }

    const float* s_ptr = s_data.ptr();
    const float* p_ptr = p_data.ptr();
    const float* ref_s_ptr = ref_s_data.ptr();
    const float* ref_p_ptr = ref_p_data.ptr();

    float last_triggered_pos = -1.0f;
    // ensure window is distance-based
    // (approx 10 meters on each side = 20 meters total)
    double spm = sim->get_loaded_session_samples_per_meter();
    if (spm <= 0.0) spm = sim->get_samples_per_meter();
    int window = std::max(5, (int)(10.0 * spm));
    
    for (int i = window; i < size - window; ++i) {
        // filter out high-speed straights,
        // check only if speed is < 200 km/h
        if (s_ptr[i] < 200.0f) {
            bool is_min = true;
            
            // check if it's the minimum in the window
            for (int j = i - window; j <= i + window; ++j) {
                if (s_ptr[j] < s_ptr[i]) {
                    is_min = false;
                    break;
                }
            }
            
            if (is_min) {
                // to avoid triggering multiple times on a flat bottom,
                // ensure the previous point was strictly greater,
                // or we are dropping into the minimum.
                if (s_ptr[i-1] > s_ptr[i] || (s_ptr[i-1] == s_ptr[i] && s_ptr[i-window] > s_ptr[i])) {
                    
                    float target_pos = p_ptr[i];
                    float ref_min_speed = 999.0f;
                    
                    // fast search for the minimum speed in the
                    // ref lap around the same spline position
                    for (int r = 0; r < ref_size; ++r) {
                        float ref_pos = ref_p_ptr[r];
                        float diff = std::abs(ref_pos - target_pos);
                        if (diff > 0.5f) diff = 1.0f - diff; // wrap around logic
                        
                        // shrink window to 30m
                        // to avoid cross-contaminating chicane apexes
                        float max_diff = 30.0f / track_length;
                        if (diff < max_diff) { 
                            if (ref_s_ptr[r] < ref_min_speed) {
                                ref_min_speed = ref_s_ptr[r];
                            }
                        }
                    }
                    
                    if (ref_min_speed < 999.0f) {
                        float speed_diff = ref_min_speed - s_ptr[i];
                        if (speed_diff > 5.0f) { // 5 km/h threshold
                            // ensure we don't spam errors
                            // for the same corner flat bottom (70m spacing)
                            float min_spacing = 70.0f / track_length;
                            if (last_triggered_pos < 0.0f || std::abs(target_pos - last_triggered_pos) > min_spacing) {
                                godot::Dictionary err;
                                err["type"] = MISTAKE_OVER_SLOWING;
                                err["start_pos"] = target_pos;
                                err["end_pos"] = -1.0f; // point error
                                err["score"] = speed_diff; // score is the km/h difference

                                godot::Dictionary details;
                                details["actual_min_speed"] = s_ptr[i];
                                details["ref_min_speed"] = ref_min_speed;
                                details["speed_diff"] = speed_diff;
                                err["details"] = details;

                                populate_common_metrics(sim, lap, err, i, i);
                                results.push_back(err);
                                
                                last_triggered_pos = target_pos;
                            }
                        }
                    }
                }
            }
        }
    }
    
    return results;
}

godot::Array DrivingAnalyzer::check_snap_oversteer(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String yaw_ch = sim->get_channel_name("yaw_rate");

    if (!lap.has(time_ch) || !lap.has(pos_ch) || !lap.has(yaw_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array pos_data = lap[pos_ch];
    PackedFloat32Array yaw_data = lap[yaw_ch];

    int size = time_data.size();
    if (size == 0 || size != pos_data.size() || size != yaw_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const float* y_ptr = yaw_data.ptr();

    String us_ch = sim->get_channel_name("understeer_angle");
    String speed_ch = sim->get_channel_name("speed");
    if (lap.has(us_ch) && lap.has(speed_ch)) {
        PackedFloat32Array us_data = lap[us_ch];
        PackedFloat32Array speed_data = lap[speed_ch];
        if (us_data.size() == size && speed_data.size() == size) {
            const float* us_ptr = us_data.ptr();
            const float* s_ptr = speed_data.ptr();

            String fl_ch = sim->get_channel_name("slip_angle_fl");
            String fr_ch = sim->get_channel_name("slip_angle_fr");
            String rl_ch = sim->get_channel_name("slip_angle_rl");
            String rr_ch = sim->get_channel_name("slip_angle_rr");
            PackedFloat32Array fl_data, fr_data, rl_data, rr_data;
            const float* fl_ptr = nullptr;
            const float* fr_ptr = nullptr;
            const float* rl_ptr = nullptr;
            const float* rr_ptr = nullptr;
            if (lap.has(fl_ch) && lap.has(fr_ch) && lap.has(rl_ch) && lap.has(rr_ch)) {
                fl_data = lap[fl_ch]; fr_data = lap[fr_ch];
                rl_data = lap[rl_ch]; rr_data = lap[rr_ch];
                if (fl_data.size() == size && fr_data.size() == size && rl_data.size() == size && rr_data.size() == size) {
                    fl_ptr = fl_data.ptr(); fr_ptr = fr_data.ptr();
                    rl_ptr = rl_data.ptr(); rr_ptr = rr_data.ptr();
                }
            }

            bool in_os = false;
            int start_idx = -1;
            float peak_os = 0.0f;
            float peak_os_rate = 0.0f;
            float peak_yaw = 0.0f;
            float peak_front = 0.0f;
            float peak_rear = 0.0f;
            int w = 0;

            auto push_oversteer = [&](int s_i, int e_i) {
                if (peak_os < 3.0f || peak_yaw < 15.0f) return;
                int dur = t_ptr[e_i] - t_ptr[s_i];
                bool is_snap = peak_os_rate >= 12.0f;
                if (!is_snap && dur <= 250) return;

                godot::Dictionary err;
                err["type"] = is_snap ? MISTAKE_SNAP_OVERSTEER : MISTAKE_MINOR_OVERSTEER;
                err["start_pos"] = p_ptr[s_i];
                err["end_pos"] = p_ptr[e_i];
                err["score"] = peak_os;

                godot::Dictionary details;
                details["peak_oversteer_deg"] = peak_os;
                details["peak_oversteer_rate"] = peak_os_rate;
                details["peak_yaw_rate"] = peak_yaw;
                if (fl_ptr) {
                    details["peak_front_slip_deg"] = peak_front;
                    details["peak_rear_slip_deg"] = peak_rear;
                }
                err["details"] = details;

                populate_common_metrics(sim, lap, err, s_i, e_i);
                results.push_back(err);
            };

            for (int i = 0; i < size; ++i) {
                while (w + 1 < i && (t_ptr[i] - t_ptr[w + 1]) >= 80) {
                    w++;
                }

                if (s_ptr[i] < 50.0f) {
                    if (in_os) {
                        push_oversteer(start_idx, i - 1);
                        in_os = false;
                    }
                    continue;
                }

                float os = -us_ptr[i];
                float prev_os = -us_ptr[w];
                float dt_s = (t_ptr[i] - t_ptr[w]) / 1000.0f;
                float os_rate = (dt_s >= 0.04f) ? (os - prev_os) / dt_s : 0.0f;
                float abs_yaw = std::abs(y_ptr[i]);

                if (!in_os) {
                    if (os > 2.0f) {
                        in_os = true;
                        start_idx = i;
                        peak_os = os;
                        peak_os_rate = std::max(0.0f, os_rate);
                        peak_yaw = abs_yaw;
                        if (fl_ptr) {
                            peak_front = (std::abs(fl_ptr[i]) + std::abs(fr_ptr[i])) * 0.5f;
                            peak_rear = (std::abs(rl_ptr[i]) + std::abs(rr_ptr[i])) * 0.5f;
                        }
                    }
                } else {
                    if (os > peak_os) {
                        peak_os = os;
                        if (fl_ptr) {
                            peak_front = (std::abs(fl_ptr[i]) + std::abs(fr_ptr[i])) * 0.5f;
                            peak_rear = (std::abs(rl_ptr[i]) + std::abs(rr_ptr[i])) * 0.5f;
                        }
                    }
                    if (os_rate > peak_os_rate) peak_os_rate = os_rate;
                    if (abs_yaw > peak_yaw) peak_yaw = abs_yaw;

                    if (os < 1.0f) {
                        push_oversteer(start_idx, i);
                        in_os = false;
                    }
                }
            }

            if (in_os) {
                push_oversteer(start_idx, size - 1);
            }
            return results;
        }
    }

    // fallback without slip angle
    String steer_ch = sim->get_channel_name("steer_angle");
    if (!lap.has(steer_ch)) {
        return results;
    }

    PackedFloat32Array steer_data = lap[steer_ch];
    if (size != steer_data.size()) {
        return results;
    }

    const float* st_ptr = steer_data.ptr();

    // snap oversteer / jerk analysis
    bool in_snap = false;
    int snap_start_idx = -1;
    float peak_jerk = 0.0f;
    float peak_steer_rate = 0.0f;
    float peak_yaw = 0.0f;
    int snap_end_time = 0;
    float prev_steer_rate = 0.0f;
    int w = 0;

    auto push_snap = [&](int end_idx) {
        godot::Dictionary err;
        err["type"] = MISTAKE_SNAP_OVERSTEER;
        err["start_pos"] = p_ptr[snap_start_idx];
        err["end_pos"] = p_ptr[end_idx];
        err["score"] = peak_jerk;

        godot::Dictionary details;
        details["peak_jerk"] = peak_jerk;
        details["peak_steer_rate"] = peak_steer_rate;
        details["peak_yaw_rate"] = peak_yaw;
        err["details"] = details;

        populate_common_metrics(sim, lap, err, snap_start_idx, end_idx);
        results.push_back(err);
    };

    for (int i = 1; i < size; ++i) {
        int raw_dt = t_ptr[i] - t_ptr[i - 1];
        if (raw_dt <= 1) continue;

        while (w + 1 < i && (t_ptr[i] - t_ptr[w + 1]) >= 45) {
            w++;
        }

        float dt_sec = std::max(0.012f, raw_dt / 1000.0f);
        float d_steer = st_ptr[i] - st_ptr[i - 1];
        float steer_rate = d_steer / dt_sec;

        if (i > 1) {
            float d_rate = steer_rate - prev_steer_rate;
            float jerk = std::abs(d_rate / dt_sec);
            float abs_steer_rate = std::abs(steer_rate);
            float window_d_steer = std::abs(st_ptr[i] - st_ptr[w]);
            float current_yaw = std::abs(y_ptr[i]);

            if (!in_snap) {
                // for a real snap oversteer, we need high jerk,
                // noticeable steering movement, and actual car rotation
                if (jerk > 10000.0f && abs_steer_rate > 150.0f && window_d_steer >= 5.0f && current_yaw > 15.0f) {
                    in_snap = true;
                    snap_start_idx = i - 1;
                    peak_jerk = jerk;
                    peak_steer_rate = abs_steer_rate;
                    peak_yaw = current_yaw;
                    snap_end_time = t_ptr[i] + 500; // 500ms duration for the region
                }
            } else {
                if (jerk > peak_jerk) peak_jerk = jerk;
                if (abs_steer_rate > peak_steer_rate) peak_steer_rate = abs_steer_rate;
                if (current_yaw > peak_yaw) peak_yaw = current_yaw;

                if (t_ptr[i] >= snap_end_time) {
                    push_snap(i);
                    in_snap = false;
                }
            }
        }
        prev_steer_rate = steer_rate;
    }

    if (in_snap) {
        push_snap(size - 1);
    }
    return results;
}

godot::Array DrivingAnalyzer::check_throttle_flutter(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String gas_ch = sim->get_channel_name("throttle");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String gear_ch = sim->get_channel_name("gear");

    if (!lap.has(time_ch) || !lap.has(gas_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array gas_data = lap[gas_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != gas_data.size() || size != pos_data.size()) {
        return results;
    }

    bool has_gear = lap.has(gear_ch);
    PackedInt32Array gear_data;
    if (has_gear) {
        gear_data = lap[gear_ch];
        if (gear_data.size() != size) {
            has_gear = false;
        }
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* g_ptr = gas_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const int32_t* gr_ptr = has_gear ? gear_data.ptr() : nullptr;

    int zone_start_idx = -1;
    bool in_zone = false;

    auto analyze_zone = [&](int start_idx, int end_idx) {
        if (end_idx - start_idx < 10) return; // not enough data

        if (has_gear && (t_ptr[end_idx] - t_ptr[start_idx] < 1500)) {
            bool downshift_found = false;
            int search_start = start_idx;
            int search_end = end_idx;
            while (search_start > 0 && (t_ptr[start_idx] - t_ptr[search_start]) < 300) search_start--;
            while (search_end < size - 1 && (t_ptr[search_end] - t_ptr[end_idx]) < 300) search_end++;
            
            int prev_gear = -1;
            for (int k = search_start; k <= search_end; ++k) {
                if (gr_ptr[k] > 0) { // ignore neutral/reverse
                    if (prev_gear != -1 && gr_ptr[k] < prev_gear) {
                        downshift_found = true;
                        break;
                    }
                    prev_gear = gr_ptr[k];
                }
            }
            if (downshift_found) {
                return; // likely a downshift auto-blip or manual heel-and-toe
            }
        }

        int n_samples = 0;
        double sum_deriv = 0.0;
        double sum_sq_deriv = 0.0;
        float max_gas = g_ptr[start_idx];
        float total_abs_movement = 0.0f;

        for (int j = start_idx + 1; j <= end_idx; ++j) {
            float dt_sec = (t_ptr[j] - t_ptr[j - 1]) / 1000.0f;
            if (dt_sec <= 0.001f) continue;

            float db = g_ptr[j] - g_ptr[j - 1];
            float deriv = db / dt_sec;

            sum_deriv += deriv;
            sum_sq_deriv += (deriv * deriv);
            n_samples++;
            
            total_abs_movement += std::abs(db);
            if (g_ptr[j] > max_gas) max_gas = g_ptr[j];
        }

        if (n_samples > 1 && max_gas > 40.0f) { // only care if gas went above 40%
            float net_movement = std::abs(g_ptr[end_idx] - g_ptr[start_idx]);
            
            // flutter implies the pedal is moving back and forth.
            // if you just slowly or jaggedly release/apply,
            // total movement is close to net movement.
            // we require total movement to be significantly
            // higher than net movement to call it flutter.
            if (total_abs_movement > (net_movement * 1.5f + 20.0f)) {
                double mean = sum_deriv / n_samples;
                double variance = std::max(0.0, (sum_sq_deriv / n_samples) - (mean * mean));
                double std_dev = std::sqrt(variance);
                
                // if standard deviation of throttle
                // rate is very high, it means flutter
                if (std_dev > 250.0f) { // 250 %/s fluctuation
                    godot::Dictionary err;
                    err["type"] = MISTAKE_THROTTLE_FLUTTER;
                    err["start_pos"] = p_ptr[start_idx];
                    err["end_pos"] = p_ptr[end_idx];
                    err["score"] = (float)std_dev; // standard deviation as flutter score
                    godot::Dictionary details;
                    details["max_throttle_pct"] = max_gas;
                    details["fluctuation_std_dev"] = (float)std_dev;
                    details["pedal_travel_pct"] = total_abs_movement;
                    err["details"] = details;
                    populate_common_metrics(sim, lap, err, start_idx, end_idx);
                    results.push_back(err);
                }
            }
        }
    };

    for (int i = 0; i < size; ++i) {
        if (g_ptr[i] > 5.0f && g_ptr[i] < 95.0f) { // partially on throttle
            if (!in_zone) {
                in_zone = true;
                zone_start_idx = i;
            }
        } else {
            if (in_zone) {
                analyze_zone(zone_start_idx, i);
                in_zone = false;
            }
        }
    }
    
    // check if lap ended while in zone
    if (in_zone) {
        analyze_zone(zone_start_idx, size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_loss_of_control(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String vel_x_ch = sim->get_channel_name("lateral_velocity");
    String vel_z_ch = sim->get_channel_name("local_velocity_z");
    String yaw_ch = sim->get_channel_name("yaw_rate");
    String pos_ch = sim->get_channel_name("normalized_car_position");

    if (!lap.has(time_ch) || !lap.has(vel_x_ch) || !lap.has(vel_z_ch) || !lap.has(yaw_ch) || !lap.has(pos_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array vel_x_data = lap[vel_x_ch];
    PackedFloat32Array vel_z_data = lap[vel_z_ch];
    PackedFloat32Array yaw_data = lap[yaw_ch];
    PackedFloat32Array pos_data = lap[pos_ch];

    int size = time_data.size();
    if (size == 0 || size != vel_x_data.size() || size != vel_z_data.size() || size != yaw_data.size() || size != pos_data.size()) {
        return results;
    }

    const float* vx_ptr = vel_x_data.ptr();
    const float* vz_ptr = vel_z_data.ptr();
    const float* yaw_ptr = yaw_data.ptr();
    const float* p_ptr = pos_data.ptr();

    bool in_slide = false;
    int slide_start_idx = -1;
    float peak_slip = 0.0f;
    float peak_yaw = 0.0f;

    auto analyze_slide = [&](int start_idx, int end_idx) {
        if (peak_slip > 8.0f && peak_yaw > 30.0f) {
            godot::Dictionary err;
            if (peak_slip > 35.0f) {
                err["type"] = MISTAKE_LOSS_OF_CONTROL;
            } else if (peak_slip > 15.0f) {
                err["type"] = MISTAKE_DRIFT;
            } else {
                err["type"] = MISTAKE_MINOR_OVERSTEER;
            }
            err["start_pos"] = p_ptr[start_idx];
            err["end_pos"] = p_ptr[end_idx];
            err["score"] = peak_slip; // max slip angle reached
            godot::Dictionary details;
            details["peak_slip_deg"] = peak_slip;
            details["peak_yaw_rate"] = peak_yaw;
            err["details"] = details;
            populate_common_metrics(sim, lap, err, start_idx, end_idx);
            results.push_back(err);
        }
    };

    for (int i = 0; i < size; ++i) {
        float vx = vx_ptr[i];
        float vz = vz_ptr[i];
        
        // ignore if car is too slow
        // using ~18kmh threshold which is roughly 5.0 m/s for Vz
        if (std::abs(vz) < 5.0f && std::abs(vx) < 5.0f) {
            if (in_slide) {
                analyze_slide(slide_start_idx, i - 1);
                in_slide = false;
            }
            continue;
        }

        // slip angle = atan2(lateral_velocity, longitudinal_velocity)
        float slip_angle = std::abs(std::atan2(vx, vz) * 180.0f / 3.14159265f);
        float current_yaw = std::abs(yaw_ptr[i]);
        
        // if car is going backwards, slip angle approaches 180 deg
        if (!in_slide) {
            // trigger threshold: significant slip and rotation
            if (slip_angle > 8.0f && current_yaw > 20.0f) {
                in_slide = true;
                slide_start_idx = i;
                peak_slip = slip_angle;
                peak_yaw = current_yaw;
            }
        } else {
            if (slip_angle > peak_slip) peak_slip = slip_angle;
            if (current_yaw > peak_yaw) peak_yaw = current_yaw;
            
            // end slide when car recovers grip
            if (slip_angle < 5.0f) {
                analyze_slide(slide_start_idx, i);
                in_slide = false;
            }
        }
    }
    
    if (in_slide) {
        analyze_slide(slide_start_idx, size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_understeer(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    
    String time_ch = sim->get_channel_name("i_current_time");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String speed_ch = sim->get_channel_name("speed");

    if (!lap.has(time_ch) || !lap.has(pos_ch) || !lap.has(speed_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array pos_data = lap[pos_ch];
    PackedFloat32Array speed_data = lap[speed_ch];

    int size = time_data.size();
    if (size == 0 || size != pos_data.size() || size != speed_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const float* s_ptr = speed_data.ptr();

    String us_ch = sim->get_channel_name("understeer_angle");
    if (lap.has(us_ch)) {
        PackedFloat32Array us_data = lap[us_ch];
        if (us_data.size() == size) {
            const float* us_ptr = us_data.ptr();

            String latg_ch = sim->get_channel_name("lateral_g");
            PackedFloat32Array latg_data;
            const float* latg_ptr = nullptr;
            if (lap.has(latg_ch)) {
                latg_data = lap[latg_ch];
                if (latg_data.size() == size) latg_ptr = latg_data.ptr();
            }

            String fl_ch = sim->get_channel_name("slip_angle_fl");
            String fr_ch = sim->get_channel_name("slip_angle_fr");
            String rl_ch = sim->get_channel_name("slip_angle_rl");
            String rr_ch = sim->get_channel_name("slip_angle_rr");
            PackedFloat32Array fl_data, fr_data, rl_data, rr_data;
            const float* fl_ptr = nullptr;
            const float* fr_ptr = nullptr;
            const float* rl_ptr = nullptr;
            const float* rr_ptr = nullptr;
            if (lap.has(fl_ch) && lap.has(fr_ch) && lap.has(rl_ch) && lap.has(rr_ch)) {
                fl_data = lap[fl_ch]; fr_data = lap[fr_ch];
                rl_data = lap[rl_ch]; rr_data = lap[rr_ch];
                if (fl_data.size() == size && fr_data.size() == size && rl_data.size() == size && rr_data.size() == size) {
                    fl_ptr = fl_data.ptr(); fr_ptr = fr_data.ptr();
                    rl_ptr = rl_data.ptr(); rr_ptr = rr_data.ptr();
                }
            }

            bool in_understeer = false;
            int start_idx = -1;
            float peak_us = 0.0f;
            float peak_front = 0.0f;
            float peak_rear = 0.0f;

            auto push_understeer = [&](int s_i, int e_i) {
                int duration = t_ptr[e_i] - t_ptr[s_i];
                if (duration <= 300) return;
                godot::Dictionary err;
                err["type"] = (peak_us >= 4.5f) ? MISTAKE_HEAVY_UNDERSTEER : MISTAKE_UNDERSTEER;
                err["start_pos"] = p_ptr[s_i];
                err["end_pos"] = p_ptr[e_i];
                err["score"] = peak_us;

                godot::Dictionary details;
                details["peak_understeer_deg"] = peak_us;
                if (fl_ptr) {
                    details["peak_front_slip_deg"] = peak_front;
                    details["peak_rear_slip_deg"] = peak_rear;
                }
                err["details"] = details;
                populate_common_metrics(sim, lap, err, s_i, e_i);
                results.push_back(err);
            };

            for (int i = 0; i < size; ++i) {
                if (s_ptr[i] < 50.0f) {
                    if (in_understeer) {
                        push_understeer(start_idx, i - 1);
                        in_understeer = false;
                    }
                    continue;
                }

                float us = us_ptr[i];
                bool cornering = !latg_ptr || std::abs(latg_ptr[i]) > 0.5f;

                if (!in_understeer) {
                    if (us > 2.5f && cornering) {
                        in_understeer = true;
                        start_idx = i;
                        peak_us = us;
                        if (fl_ptr) {
                            peak_front = (std::abs(fl_ptr[i]) + std::abs(fr_ptr[i])) * 0.5f;
                            peak_rear = (std::abs(rl_ptr[i]) + std::abs(rr_ptr[i])) * 0.5f;
                        }
                    }
                } else {
                    if (us > peak_us) {
                        peak_us = us;
                        if (fl_ptr) {
                            peak_front = (std::abs(fl_ptr[i]) + std::abs(fr_ptr[i])) * 0.5f;
                            peak_rear = (std::abs(rl_ptr[i]) + std::abs(rr_ptr[i])) * 0.5f;
                        }
                    }
                    if (us < 1.5f) {
                        push_understeer(start_idx, i);
                        in_understeer = false;
                    }
                }
            }

            if (in_understeer) {
                push_understeer(start_idx, size - 1);
            }
            return results;
        }
    }

    // fallback to old method
    String steer_ch = sim->get_channel_name("steer_angle");
    String yaw_ch = sim->get_channel_name("yaw_rate");
    if (!lap.has(steer_ch) || !lap.has(yaw_ch)) {
        return results;
    }

    PackedFloat32Array steer_data = lap[steer_ch];
    PackedFloat32Array yaw_data = lap[yaw_ch];
    if (size != steer_data.size() || size != yaw_data.size()) {
        return results;
    }

    const float* st_ptr = steer_data.ptr();
    const float* y_ptr = yaw_data.ptr();

    bool in_understeer = false;
    int understeer_start_idx = -1;
    float peak_steer_ratio = 0.0f;
    float peak_steer_diff = 0.0f;
    float peak_steer = 0.0f;

    auto analyze_understeer = [&](int start_idx, int end_idx) {
        int duration = t_ptr[end_idx] - t_ptr[start_idx];
        if (duration > 300) { // must be plowing for at least 300ms
            godot::Dictionary err;
            if (peak_steer_diff > 35.0f) {
                err["type"] = MISTAKE_HEAVY_UNDERSTEER;
            } else {
                err["type"] = MISTAKE_UNDERSTEER;
            }
            err["start_pos"] = p_ptr[start_idx];
            err["end_pos"] = p_ptr[end_idx];
            err["score"] = peak_steer_ratio; // steer ratio
            godot::Dictionary details;
            details["peak_steer_ratio"] = peak_steer_ratio;
            details["peak_steer_diff"] = peak_steer_diff;
            details["peak_steer_pct"] = peak_steer;
            err["details"] = details;
            populate_common_metrics(sim, lap, err, start_idx, end_idx);
            results.push_back(err);
        }
    };

    for (int i = 0; i < size; ++i) {
        float speed = s_ptr[i];
        
        // understeer at low speeds is often geometrical, ignore < 50 km/h
        if (speed < 50.0f) {
            if (in_understeer) {
                analyze_understeer(understeer_start_idx, i - 1);
                in_understeer = false;
            }
            continue;
        }
        
        float current_steer_raw = st_ptr[i];
        float current_yaw_raw = y_ptr[i];
        
        // if signs are opposite; it's counter-steering, NOT understeering
        if (current_steer_raw * current_yaw_raw < 0.0f) {
            if (in_understeer) {
                analyze_understeer(understeer_start_idx, i);
                in_understeer = false;
            }
            continue;
        }
        
        float current_steer = std::abs(current_steer_raw);
        float current_yaw = std::abs(current_yaw_raw);
        
        // steering pct should not exceed (yaw_rate * 1.2 + 15)
        // if the driver exceeds this, they are scrubbing the front tires
        float steer_threshold = current_yaw * 1.2f + 15.0f;
        
        // prevent straights or gentle corners from triggering it
        if (current_steer > 30.0f && current_steer > steer_threshold) {
            float steer_diff = current_steer - steer_threshold;
            
            if (!in_understeer) {
                in_understeer = true;
                understeer_start_idx = i;
                peak_steer_ratio = current_steer / (current_yaw > 1.0f ? current_yaw : 1.0f);
                peak_steer_diff = steer_diff;
                peak_steer = current_steer;
            } else {
                float current_ratio = current_steer / (current_yaw > 1.0f ? current_yaw : 1.0f);
                if (current_ratio > peak_steer_ratio) peak_steer_ratio = current_ratio;
                if (steer_diff > peak_steer_diff) peak_steer_diff = steer_diff;
                if (current_steer > peak_steer) peak_steer = current_steer;
            }
        } else {
            if (in_understeer) {
                analyze_understeer(understeer_start_idx, i);
                in_understeer = false;
            }
        }
    }
    
    if (in_understeer) {
        analyze_understeer(understeer_start_idx, size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_drs_usage(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;
    if (!sim->supports_drs()) return results;

    godot::Dictionary static_data = sim->get_loaded_session_static_data();
    if (static_data.has("hasDRS") && (int)static_data["hasDRS"] == 0) {
        return results;
    }

    String time_ch = sim->get_channel_name("i_current_time");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String gas_ch = sim->get_channel_name("throttle");
    String avail_ch = sim->get_channel_name("drs_available");
    String enabled_ch = sim->get_channel_name("drs_enabled");
    String drs_ch = sim->get_channel_name("drs");

    if (!lap.has(time_ch) || !lap.has(pos_ch) || !lap.has(gas_ch) || !lap.has(avail_ch) || !lap.has(enabled_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array pos_data = lap[pos_ch];
    PackedFloat32Array gas_data = lap[gas_ch];
    PackedInt32Array avail_data = lap[avail_ch];
    PackedInt32Array enabled_data = lap[enabled_ch];

    int size = time_data.size();
    if (size == 0 || size != pos_data.size() || size != gas_data.size() || size != avail_data.size() || size != enabled_data.size()) {
        return results;
    }

    PackedFloat32Array drs_data;
    const float* drs_ptr = nullptr;
    if (lap.has(drs_ch)) {
        drs_data = lap[drs_ch];
        if (drs_data.size() == size) {
            drs_ptr = drs_data.ptr();
        }
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const float* g_ptr = gas_data.ptr();
    const int32_t* avail_ptr = avail_data.ptr();
    const int32_t* en_ptr = enabled_data.ptr();

    constexpr int LATE_DRS_MIN_MS = 200;
    constexpr int MISSED_DRS_MIN_MS = 500;
    constexpr float MISSED_DRS_MIN_THROTTLE = 80.0f;

    bool prev_avail = avail_ptr[0] > 0;
    bool in_zone = false;
    bool activated = false;
    int zone_start_idx = 0;
    float zone_start_pos = 0.0f;
    int zone_time_ms = 0;
    float max_throttle = 0.0f;

    auto push_missed = [&](int end_idx) {
        if (zone_time_ms < MISSED_DRS_MIN_MS || max_throttle < MISSED_DRS_MIN_THROTTLE) {
            return;
        }
        godot::Dictionary err;
        err["type"] = MISTAKE_MISSED_DRS;
        err["start_pos"] = zone_start_pos;
        err["end_pos"] = p_ptr[end_idx];
        err["score"] = (float)zone_time_ms;
        err["duration_ms"] = zone_time_ms;

        godot::Dictionary details;
        details["zone_duration_ms"] = zone_time_ms;
        err["details"] = details;

        populate_common_metrics(sim, lap, err, zone_start_idx, end_idx);
        results.push_back(err);
    };

    for (int i = 1; i < size; ++i) {
        bool avail = avail_ptr[i] > 0;
        bool enabled = (en_ptr[i] > 0) || (drs_ptr && drs_ptr[i] > 0.5f);

        if (avail && !prev_avail) {
            if (!enabled) {
                in_zone = true;
                activated = false;
                zone_start_idx = i;
                zone_start_pos = p_ptr[i];
                zone_time_ms = 0;
                max_throttle = g_ptr[i];
            }
        } else if (in_zone && avail) {
            int dt = t_ptr[i] - t_ptr[i - 1];
            if (dt >= 0 && dt < 500) {
                zone_time_ms += dt;
                if (g_ptr[i] > max_throttle) max_throttle = g_ptr[i];
            } else {
                in_zone = false;
            }

            if (in_zone && !activated && enabled) {
                activated = true;
                if (zone_time_ms >= LATE_DRS_MIN_MS) {
                    godot::Dictionary err;
                    err["type"] = MISTAKE_LATE_DRS;
                    err["start_pos"] = zone_start_pos;
                    err["end_pos"] = p_ptr[i];
                    err["score"] = (float)zone_time_ms;
                    err["duration_ms"] = zone_time_ms;

                    godot::Dictionary details;
                    details["delay_ms"] = zone_time_ms;
                    err["details"] = details;

                    populate_common_metrics(sim, lap, err, zone_start_idx, i);
                    results.push_back(err);
                }
            }
        } else if (in_zone && !avail) {
            if (!activated) {
                push_missed(i - 1);
            }
            in_zone = false;
        }

        prev_avail = avail;
    }

    if (in_zone && !activated) {
        push_missed(size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_wheel_lockup(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;

    String time_ch = sim->get_channel_name("i_current_time");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String speed_ch = sim->get_channel_name("speed");
    String brake_ch = sim->get_channel_name("brake");
    String fl_ch = sim->get_channel_name("slip_ratio_fl");
    String fr_ch = sim->get_channel_name("slip_ratio_fr");
    String rl_ch = sim->get_channel_name("slip_ratio_rl");
    String rr_ch = sim->get_channel_name("slip_ratio_rr");

    if (!lap.has(time_ch) || !lap.has(pos_ch) || !lap.has(speed_ch) || !lap.has(brake_ch) ||
        !lap.has(fl_ch) || !lap.has(fr_ch) || !lap.has(rl_ch) || !lap.has(rr_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array pos_data = lap[pos_ch];
    PackedFloat32Array speed_data = lap[speed_ch];
    PackedFloat32Array brake_data = lap[brake_ch];
    PackedFloat32Array fl_data = lap[fl_ch];
    PackedFloat32Array fr_data = lap[fr_ch];
    PackedFloat32Array rl_data = lap[rl_ch];
    PackedFloat32Array rr_data = lap[rr_ch];

    int size = time_data.size();
    if (size == 0 || size != pos_data.size() || size != speed_data.size() || size != brake_data.size() ||
        size != fl_data.size() || size != fr_data.size() || size != rl_data.size() || size != rr_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const float* s_ptr = speed_data.ptr();
    const float* b_ptr = brake_data.ptr();
    const float* sr[4] = {fl_data.ptr(), fr_data.ptr(), rl_data.ptr(), rr_data.ptr()};

    bool in_lock = false;
    int start_idx = -1;
    float peak_lock_pct = 0.0f;
    float peak_brake = 0.0f;
    int worst_wheel = 0;

    auto push_lockup = [&](int s_i, int e_i) {
        int dur = t_ptr[e_i] - t_ptr[s_i];
        if (dur < 150) return;

        godot::Dictionary err;
        err["type"] = MISTAKE_WHEEL_LOCKUP;
        err["start_pos"] = p_ptr[s_i];
        err["end_pos"] = p_ptr[e_i];
        err["score"] = peak_lock_pct;

        godot::Dictionary details;
        details["peak_lockup_pct"] = peak_lock_pct;
        details["worst_wheel"] = worst_wheel;
        details["peak_brake_pct"] = peak_brake;
        err["details"] = details;

        populate_common_metrics(sim, lap, err, s_i, e_i);
        results.push_back(err);
    };

    for (int i = 0; i < size; ++i) {
        if (s_ptr[i] < 40.0f || b_ptr[i] < 10.0f) {
            if (in_lock) {
                push_lockup(start_idx, i - 1);
                in_lock = false;
            }
            continue;
        }

        float min_sr = sr[0][i];
        int wheel_idx = 0;
        for (int w = 1; w < 4; ++w) {
            if (sr[w][i] < min_sr) {
                min_sr = sr[w][i];
                wheel_idx = w;
            }
        }

        if (!in_lock) {
            if (min_sr < -0.25f) {
                in_lock = true;
                start_idx = i;
                peak_lock_pct = std::min(100.0f, std::abs(min_sr) * 100.0f);
                peak_brake = b_ptr[i];
                worst_wheel = wheel_idx;
            }
        } else {
            float lock_pct = std::min(100.0f, std::abs(min_sr) * 100.0f);
            if (lock_pct > peak_lock_pct) {
                peak_lock_pct = lock_pct;
                worst_wheel = wheel_idx;
            }
            if (b_ptr[i] > peak_brake) peak_brake = b_ptr[i];

            if (min_sr > -0.15f) {
                push_lockup(start_idx, i);
                in_lock = false;
            }
        }
    }

    if (in_lock) {
        push_lockup(start_idx, size - 1);
    }

    return results;
}

godot::Array DrivingAnalyzer::check_wheelspin(SimTelemetryManager* sim, const godot::Dictionary& lap) {
    godot::Array results;

    String time_ch = sim->get_channel_name("i_current_time");
    String pos_ch = sim->get_channel_name("normalized_car_position");
    String speed_ch = sim->get_channel_name("speed");
    String gas_ch = sim->get_channel_name("throttle");
    String fl_ch = sim->get_channel_name("slip_ratio_fl");
    String fr_ch = sim->get_channel_name("slip_ratio_fr");
    String rl_ch = sim->get_channel_name("slip_ratio_rl");
    String rr_ch = sim->get_channel_name("slip_ratio_rr");

    if (!lap.has(time_ch) || !lap.has(pos_ch) || !lap.has(speed_ch) || !lap.has(gas_ch) ||
        !lap.has(fl_ch) || !lap.has(fr_ch) || !lap.has(rl_ch) || !lap.has(rr_ch)) {
        return results;
    }

    PackedInt32Array time_data = lap[time_ch];
    PackedFloat32Array pos_data = lap[pos_ch];
    PackedFloat32Array speed_data = lap[speed_ch];
    PackedFloat32Array gas_data = lap[gas_ch];
    PackedFloat32Array fl_data = lap[fl_ch];
    PackedFloat32Array fr_data = lap[fr_ch];
    PackedFloat32Array rl_data = lap[rl_ch];
    PackedFloat32Array rr_data = lap[rr_ch];

    int size = time_data.size();
    if (size == 0 || size != pos_data.size() || size != speed_data.size() || size != gas_data.size() ||
        size != fl_data.size() || size != fr_data.size() || size != rl_data.size() || size != rr_data.size()) {
        return results;
    }

    const int32_t* t_ptr = time_data.ptr();
    const float* p_ptr = pos_data.ptr();
    const float* s_ptr = speed_data.ptr();
    const float* g_ptr = gas_data.ptr();
    const float* sr[4] = {fl_data.ptr(), fr_data.ptr(), rl_data.ptr(), rr_data.ptr()};

    bool in_spin = false;
    int start_idx = -1;
    float peak_spin_pct = 0.0f;
    float peak_gas = 0.0f;
    int worst_wheel = 0;

    auto push_wheelspin = [&](int s_i, int e_i) {
        int dur = t_ptr[e_i] - t_ptr[s_i];
        if (dur < 200) return;

        godot::Dictionary err;
        err["type"] = MISTAKE_WHEELSPIN;
        err["start_pos"] = p_ptr[s_i];
        err["end_pos"] = p_ptr[e_i];
        err["score"] = peak_spin_pct;

        godot::Dictionary details;
        details["peak_wheelspin_pct"] = peak_spin_pct;
        details["worst_wheel"] = worst_wheel;
        details["peak_throttle_pct"] = peak_gas;
        err["details"] = details;

        populate_common_metrics(sim, lap, err, s_i, e_i);
        results.push_back(err);
    };

    for (int i = 0; i < size; ++i) {
        if (s_ptr[i] < 30.0f || g_ptr[i] < 20.0f) {
            if (in_spin) {
                push_wheelspin(start_idx, i - 1);
                in_spin = false;
            }
            continue;
        }

        float max_sr = sr[0][i];
        int wheel_idx = 0;
        for (int w = 1; w < 4; ++w) {
            if (sr[w][i] > max_sr) {
                max_sr = sr[w][i];
                wheel_idx = w;
            }
        }

        if (!in_spin) {
            if (max_sr > 0.25f) {
                in_spin = true;
                start_idx = i;
                peak_spin_pct = std::min(100.0f, max_sr * 100.0f);
                peak_gas = g_ptr[i];
                worst_wheel = wheel_idx;
            }
        } else {
            float spin_pct = std::min(100.0f, max_sr * 100.0f);
            if (spin_pct > peak_spin_pct) {
                peak_spin_pct = spin_pct;
                worst_wheel = wheel_idx;
            }
            if (g_ptr[i] > peak_gas) peak_gas = g_ptr[i];

            if (max_sr < 0.15f) {
                push_wheelspin(start_idx, i);
                in_spin = false;
            }
        }
    }

    if (in_spin) {
        push_wheelspin(start_idx, size - 1);
    }

    return results;
}

} // namespace godot
