// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#include "helper.h"
#include <godot_cpp/variant/variant.hpp>
#include <string>
#include <vector>
#include <cmath>
#include <algorithm>
#include <limits>

using namespace godot;

String win_error_string(DWORD err) {
    char *msg = nullptr;

    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER |
        FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        0,
        (LPSTR)&msg,
        0,
        nullptr
    );

    String s = msg ? String(msg).strip_edges() : "Unknown error";
    if (msg) LocalFree(msg);
    return s;
}

String wchar_to_gdstring(const wchar_t* wstr, size_t len) {
    if (!wstr || len == 0) return String("");
    return String::utf16((const char16_t*)wstr, (int64_t)wcsnlen(wstr, len)).strip_edges();
}

void smooth_float_array(godot::PackedFloat32Array& arr, int window_size) {
    int n = arr.size();
    if (n < 2) return;

    std::vector<float> smoothed_result(n);
    const float* ptr = arr.ptr();
    
    int half_window = window_size / 2;
    for (int i = 0; i < n; ++i) {
        if (std::isnan(ptr[i])) {
            smoothed_result[i] = ptr[i];
            continue;
        }
        
        float sum = 0.0f;
        int count = 0;
        
        for (int j = std::max(0, i - half_window); j <= std::min(n - 1, i + half_window); ++j) {
            if (!std::isnan(ptr[j])) {
                sum += ptr[j];
                count++;
            }
        }
        
        smoothed_result[i] = count > 0 ? (sum / count) : ptr[i];
    }
    
    float* out_ptr = arr.ptrw();
    for (int i = 0; i < n; ++i) {
        out_ptr[i] = smoothed_result[i];
    }
}

Dictionary calc_lap_time_delta_arrays(
    const PackedFloat32Array& target_pos_in, const PackedFloat32Array& target_time_in,
    const PackedFloat32Array& current_pos_in, const PackedFloat32Array& current_time_in,
    double session_spm, const PackedFloat32Array& reference_positions) {

    Dictionary result;
    result["cumulative_delta"] = PackedFloat32Array();
    result["delta_rate"] = PackedFloat32Array();

    int target_n = std::min((int)target_pos_in.size(), (int)target_time_in.size());
    int current_n = std::min((int)current_pos_in.size(), (int)current_time_in.size());
    if (target_n < 2 || current_n < 2) return result;

    const float* raw_target_pos = target_pos_in.ptr();
    const float* target_time = target_time_in.ptr();
    const float* raw_current_pos = current_pos_in.ptr();
    const float* current_time = current_time_in.ptr();

    const float* ref_data = nullptr;
    int ref_n = 0;
    if (reference_positions.size() > 0) {
        ref_data = reference_positions.ptr();
        ref_n = reference_positions.size();
    } else {
        ref_data = raw_current_pos;
        ref_n = current_n;
    }
    if (ref_n == 0) return result;

    auto unwrap = [](const float* raw, int n) {
        std::vector<float> out(n);
        float last = raw[0];
        float offset = 0.0f;
        for (int i = 0; i < n; ++i) {
            float p = raw[i];
            if (i > 0 && p < last - 0.5f) offset += 1.0f;
            last = p;
            out[i] = p + offset;
        }
        return out;
    };

    std::vector<float> target_pos = unwrap(raw_target_pos, target_n);
    std::vector<float> curr_pos = unwrap(raw_current_pos, current_n);

    PackedFloat32Array cumulative_delta;
    cumulative_delta.resize(ref_n);
    float* ptr = cumulative_delta.ptrw();

    int target_idx = 0;
    int curr_idx = 0;
    float last_ref_raw_p = ref_data[0];
    float ref_p_offset = 0.0f;

    auto interp_time = [](const std::vector<float>& pos, const float* time, int n, int& idx, float ref_p, float& out_time) -> bool {
        while (idx < n - 1 && pos[idx + 1] < ref_p) {
            idx++;
        }
        if (idx >= n - 1) {
            if (ref_p > pos[n - 1]) return false;
            out_time = time[n - 1];
            return true;
        }
        if (ref_p < pos[0]) return false;

        float p1 = pos[idx];
        float p2 = pos[idx + 1];
        float t1 = time[idx];
        float t2 = time[idx + 1];
        if (p2 - p1 > 0.000001f) {
            float t = (ref_p - p1) / (p2 - p1);
            out_time = t1 + t * (t2 - t1);
        } else {
            out_time = t1;
        }
        return true;
    };

    for (int i = 0; i < ref_n; ++i) {
        float raw_p = ref_data[i];
        if (i > 0 && raw_p < last_ref_raw_p - 0.5f) ref_p_offset += 1.0f;
        last_ref_raw_p = raw_p;
        float ref_p = raw_p + ref_p_offset;

        float t_time = 0.0f;
        float c_time = 0.0f;
        bool t_valid = interp_time(target_pos, target_time, target_n, target_idx, ref_p, t_time);
        bool c_valid = interp_time(curr_pos, current_time, current_n, curr_idx, ref_p, c_time);

        ptr[i] = (!t_valid || !c_valid) ? std::numeric_limits<float>::quiet_NaN() : (c_time - t_time);
    }

    // calculated math channels suffer from high freq noise.
    // we apply a centered moving average to smooth the delta without introducing phase shift.
    // dynamic window size targeting 25 meters of physical track distance.
    if (session_spm <= 0.0) session_spm = 1.0;
    int window_size = std::max(3, (int)(25.0 * session_spm));
    if (window_size % 2 == 0) window_size += 1; // ensure odd number
    smooth_float_array(cumulative_delta, window_size);

    result["cumulative_delta"] = cumulative_delta;

    PackedFloat32Array delta_rate;
    delta_rate.resize(cumulative_delta.size());
    float* delta_rate_ptr = delta_rate.ptrw();
    if (cumulative_delta.size() > 0) delta_rate_ptr[0] = 0.0f;
    for (int i = 1; i < cumulative_delta.size(); i++) {
        delta_rate_ptr[i] = cumulative_delta[i] - cumulative_delta[i - 1];
    }
    result["delta_rate"] = delta_rate;

    return result;
}

PackedFloat32Array calc_derivative(const std::vector<float>& values, const std::vector<int32_t>& time_ms, int smoothing_window, float multiplier) {
    PackedFloat32Array arr;
    if (values.empty() || time_ms.empty() || values.size() != time_ms.size()) return arr;
    arr.resize(values.size());
    float* ptr = arr.ptrw();
    
    // forward difference for the first point
    if (values.size() > 1) {
        float dt = (float)(time_ms[1] - time_ms[0]) / 1000.0f;
        ptr[0] = (dt > 0.0001f) ? ((values[1] - values[0]) / dt) * multiplier : 0.0f;
    } else {
        ptr[0] = 0.0f;
    }

    // central difference for the middle
    for (size_t i = 1; i < values.size() - 1; ++i) {
        float dt = (float)(time_ms[i + 1] - time_ms[i - 1]) / 1000.0f;
        if (dt > 0.0001f) {
            ptr[i] = ((values[i + 1] - values[i - 1]) / dt) * multiplier;
        } else {
            ptr[i] = 0.0f;
        }
    }

    // backward difference for the last point
    size_t last = values.size() - 1;
    if (last > 0) {
        float dt = (float)(time_ms[last] - time_ms[last - 1]) / 1000.0f;
        ptr[last] = (dt > 0.0001f) ? ((values[last] - values[last - 1]) / dt) * multiplier : 0.0f;
    } else if (last > 0) {
        ptr[last] = 0.0f;
    }
    
    smooth_float_array(arr, smoothing_window);
    return arr;
}

PackedFloat32Array calc_chassis_slip_angle(const std::vector<float>& local_vel_x, const std::vector<float>& local_vel_z) {
    PackedFloat32Array arr;
    size_t n = std::min(local_vel_x.size(), local_vel_z.size());
    if (n == 0) return arr;

    arr.resize(n);
    float* ptr = arr.ptrw();
    constexpr float RAD_TO_DEG = 57.2957795f;

    for (size_t i = 0; i < n; ++i) {
        float vx = local_vel_x[i];
        float vz = local_vel_z[i];
        if ((vx * vx + vz * vz) < 25.0f) {
            ptr[i] = 0.0f;
            continue;
        }
        ptr[i] = std::atan2(vx, vz) * RAD_TO_DEG;
    }

    return arr;
}

PackedFloat32Array calc_tyre_slip_angle(
    const std::vector<float>& px, const std::vector<float>& py, const std::vector<float>& pz,
    const std::vector<float>& nx, const std::vector<float>& ny, const std::vector<float>& nz,
    const std::vector<float>& hx, const std::vector<float>& hy, const std::vector<float>& hz,
    const std::vector<float>& speed_kmh, const std::vector<float>& wheel_load,
    double samples_per_meter) {

    PackedFloat32Array arr;
    size_t n = std::min({
        px.size(), py.size(), pz.size(),
        nx.size(), ny.size(), nz.size(),
        hx.size(), hy.size(), hz.size(),
        speed_kmh.size(), wheel_load.size()
    });
    if (n == 0) return arr;
    if (n == 1) {
        arr.resize(1);
        arr.set(0, 0.0f);
        return arr;
    }

    if (samples_per_meter <= 0.0) samples_per_meter = 1.0;
    int step = std::max(1, static_cast<int>(std::round(0.5 * samples_per_meter)));

    arr.resize(n);
    float* ptr = arr.ptrw();
    constexpr float RAD_TO_DEG = 57.2957795f;

    auto is_valid_point = [&](size_t idx) -> bool {
        if (wheel_load[idx] <= 1.0f) return false;
        float x = px[idx], y = py[idx], z = pz[idx];
        return (x * x + y * y + z * z) > 1e-4f;
    };

    for (size_t i = 0; i < n; ++i) {
        if (speed_kmh[i] < 18.0f || !is_valid_point(i)) {
            ptr[i] = 0.0f;
            continue;
        }

        float cnx = nx[i], cny = ny[i], cnz = nz[i];
        float n_len = std::sqrt(cnx * cnx + cny * cny + cnz * cnz);
        if (n_len < 0.5f) {
            cnx = 0.0f; cny = 1.0f; cnz = 0.0f;
        } else {
            float inv = 1.0f / n_len;
            cnx *= inv; cny *= inv; cnz *= inv;
        }

        // ac heading points backwards
        float chx = -hx[i], chy = -hy[i], chz = -hz[i];
        float h_dot_n = chx * cnx + chy * cny + chz * cnz;
        chx -= h_dot_n * cnx;
        chy -= h_dot_n * cny;
        chz -= h_dot_n * cnz;
        float h_len = std::sqrt(chx * chx + chy * chy + chz * chz);
        if (h_len < 0.5f) {
            ptr[i] = 0.0f;
            continue;
        }
        float inv_h = 1.0f / h_len;
        chx *= inv_h; chy *= inv_h; chz *= inv_h;

        size_t i1 = (i >= static_cast<size_t>(step)) ? (i - step) : 0;
        size_t i2 = std::min(n - 1, i + step);
        if (!is_valid_point(i1)) i1 = i;
        if (!is_valid_point(i2)) i2 = i;
        if (i1 == i2) {
            ptr[i] = 0.0f;
            continue;
        }

        float dx = px[i2] - px[i1];
        float dy = py[i2] - py[i1];
        float dz = pz[i2] - pz[i1];
        float d_sq = dx * dx + dy * dy + dz * dz;
        if (d_sq < 1e-4f || d_sq > 400.0f) {
            ptr[i] = 0.0f;
            continue;
        }

        float d_dot_n = dx * cnx + dy * cny + dz * cnz;
        float vx = dx - d_dot_n * cnx;
        float vy = dy - d_dot_n * cny;
        float vz = dz - d_dot_n * cnz;
        if ((vx * vx + vy * vy + vz * vz) < 1e-4f) {
            ptr[i] = 0.0f;
            continue;
        }

        float rx = cny * chz - cnz * chy;
        float ry = cnz * chx - cnx * chz;
        float rz = cnx * chy - cny * chx;

        float v_long = vx * chx + vy * chy + vz * chz;
        float v_lat = vx * rx + vy * ry + vz * rz;
        // match acc sign convention
        ptr[i] = std::atan2(-v_lat, v_long) * RAD_TO_DEG;
    }

    int smooth_win = std::max(3, static_cast<int>(std::round(1.5 * samples_per_meter)));
    if (smooth_win % 2 == 0) smooth_win += 1;
    smooth_float_array(arr, smooth_win);
    return arr;
}

PackedFloat32Array calc_understeer_angle(
    const PackedFloat32Array& slip_fl, const PackedFloat32Array& slip_fr,
    const PackedFloat32Array& slip_rl, const PackedFloat32Array& slip_rr,
    const std::vector<float>& speed_kmh, int smoothing_window) {

    PackedFloat32Array arr;
    size_t n = std::min({
        (size_t)slip_fl.size(), (size_t)slip_fr.size(),
        (size_t)slip_rl.size(), (size_t)slip_rr.size(),
        speed_kmh.size()
    });
    if (n == 0) return arr;

    arr.resize(n);
    float* ptr = arr.ptrw();
    const float* fl = slip_fl.ptr();
    const float* fr = slip_fr.ptr();
    const float* rl = slip_rl.ptr();
    const float* rr = slip_rr.ptr();

    // + understeer, - oversteer
    for (size_t i = 0; i < n; ++i) {
        if (speed_kmh[i] < 25.0f) {
            ptr[i] = 0.0f;
            continue;
        }
        float front_slip = (std::abs(fl[i]) + std::abs(fr[i])) * 0.5f;
        float rear_slip = (std::abs(rl[i]) + std::abs(rr[i])) * 0.5f;
        ptr[i] = front_slip - rear_slip;
    }

    if (smoothing_window >= 3) {
        smooth_float_array(arr, smoothing_window);
    }
    return arr;
}

PackedFloat32Array calc_tyre_slip_ratio(
    const std::vector<float>& wheel_rpm, const std::vector<float>& local_vel_z,
    const std::vector<float>& wheel_load, float tyre_radius_m) {

    PackedFloat32Array arr;
    size_t n = std::min({wheel_rpm.size(), local_vel_z.size(), wheel_load.size()});
    if (n == 0) return arr;

    arr.resize(n);
    float* ptr = arr.ptrw();
    if (tyre_radius_m <= 0.05f) {
        std::fill(ptr, ptr + n, 0.0f);
        return arr;
    }

    constexpr float RPM_TO_RAD_S = 0.104719755f;
    for (size_t i = 0; i < n; ++i) {
        float vz = local_vel_z[i];
        if (vz < 5.0f || wheel_load[i] <= 1.0f) {
            ptr[i] = 0.0f;
            continue;
        }
        float v_wheel = wheel_rpm[i] * RPM_TO_RAD_S * tyre_radius_m;
        float denom = std::max(std::abs(v_wheel), vz);
        ptr[i] = std::clamp((v_wheel - vz) / denom, -1.0f, 1.0f);
    }

    return arr;
}

PackedFloat32Array calc_peak_slip_ratio(
    const PackedFloat32Array& sr_fl, const PackedFloat32Array& sr_fr,
    const PackedFloat32Array& sr_rl, const PackedFloat32Array& sr_rr,
    const std::vector<float>& speed_kmh) {

    PackedFloat32Array arr;
    size_t n = std::min({
        (size_t)sr_fl.size(), (size_t)sr_fr.size(),
        (size_t)sr_rl.size(), (size_t)sr_rr.size(),
        speed_kmh.size()
    });
    if (n == 0) return arr;

    arr.resize(n);
    float* ptr = arr.ptrw();
    const float* fl = sr_fl.ptr();
    const float* fr = sr_fr.ptr();
    const float* rl = sr_rl.ptr();
    const float* rr = sr_rr.ptr();

    // - lock-up, + wheelspin
    for (size_t i = 0; i < n; ++i) {
        if (speed_kmh[i] < 25.0f) {
            ptr[i] = 0.0f;
            continue;
        }
        float vals[4] = {fl[i], fr[i], rl[i], rr[i]};
        float worst = vals[0];
        for (int k = 1; k < 4; ++k) {
            if (std::abs(vals[k]) > std::abs(worst)) worst = vals[k];
        }
        ptr[i] = std::clamp(worst, -1.0f, 1.0f);
    }

    return arr;
}
