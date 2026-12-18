// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#pragma once
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/array.hpp>
#include <vector>
#include <array>
#include <windows.h>

godot::String win_error_string(DWORD err);
godot::String wchar_to_gdstring(const wchar_t* wstr, size_t len);

void smooth_float_array(godot::PackedFloat32Array& arr, int window_size = 15);
godot::PackedFloat32Array calc_derivative(const std::vector<float>& values, const std::vector<int32_t>& time_ms, int smoothing_window, float multiplier = 1.0f);
godot::PackedFloat32Array calc_chassis_slip_angle(const std::vector<float>& local_vel_x, const std::vector<float>& local_vel_z);
godot::PackedFloat32Array calc_tyre_slip_angle(
    const std::vector<float>& px, const std::vector<float>& py, const std::vector<float>& pz,
    const std::vector<float>& nx, const std::vector<float>& ny, const std::vector<float>& nz,
    const std::vector<float>& hx, const std::vector<float>& hy, const std::vector<float>& hz,
    const std::vector<float>& speed_kmh, const std::vector<float>& wheel_load,
    double samples_per_meter);
godot::PackedFloat32Array calc_understeer_angle(
    const godot::PackedFloat32Array& slip_fl, const godot::PackedFloat32Array& slip_fr,
    const godot::PackedFloat32Array& slip_rl, const godot::PackedFloat32Array& slip_rr,
    const std::vector<float>& speed_kmh, int smoothing_window);
godot::PackedFloat32Array calc_tyre_slip_ratio(
    const std::vector<float>& wheel_rpm, const std::vector<float>& local_vel_z,
    const std::vector<float>& wheel_load, float tyre_radius_m);
godot::PackedFloat32Array calc_peak_slip_ratio(
    const godot::PackedFloat32Array& sr_fl, const godot::PackedFloat32Array& sr_fr,
    const godot::PackedFloat32Array& sr_rl, const godot::PackedFloat32Array& sr_rr,
    const std::vector<float>& speed_kmh);

// helper functions to build arrays fast
template<typename T>
inline godot::PackedFloat32Array to_float_array(const std::vector<T>& vec) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]);
    }
    return arr;
}

template<size_t N>
inline godot::Array to_vector3_array(const std::vector<std::array<std::array<float, 3>, N>>& vec) {
    godot::Array out_array;
    out_array.resize(vec.size());
    for (size_t i = 0; i < vec.size(); ++i) {
        godot::PackedVector3Array inner_arr;
        inner_arr.resize(N);
        godot::Vector3* ptr = inner_arr.ptrw();
        for (size_t j = 0; j < N; ++j) {
            ptr[j] = godot::Vector3(vec[i][j][0], vec[i][j][1], vec[i][j][2]);
        }
        out_array[i] = inner_arr;
    }
    return out_array;
}

template<typename T>
inline godot::PackedFloat32Array to_float_array_offset(const std::vector<T>& vec, float offset) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) + offset;
    }
    return arr;
}

template<typename T>
inline godot::PackedFloat32Array to_float_array_multiplier(const std::vector<T>& vec, float multiplier) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) * multiplier;
    }
    return arr;
}

template<typename T>
inline godot::PackedInt32Array to_int_array(const std::vector<T>& vec) {
    godot::PackedInt32Array arr;
    arr.resize(vec.size());
    int32_t* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<int32_t>(vec[i]);
    }
    return arr;
}

template<typename T>
inline godot::PackedInt32Array to_int_array_offset(const std::vector<T>& vec, int offset) {
    godot::PackedInt32Array arr;
    arr.resize(vec.size());
    int32_t* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<int32_t>(vec[i]) + offset;
    }
    return arr;
}

template<size_t N>
inline godot::PackedStringArray to_string_array(const std::vector<std::array<wchar_t, N>>& vec) {
    godot::PackedStringArray arr;
    arr.resize(vec.size());
    godot::String* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = godot::String(vec[i].data());
    }
    return arr;
}

template<typename T>
inline godot::PackedFloat32Array to_float_array_deg(const std::vector<T>& vec) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) * 57.29578f;
    }
    return arr;
}

template<typename T>
inline godot::PackedFloat32Array to_float_array_rpm(const std::vector<T>& vec) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) * 9.549297f;
    }
    return arr;
}

template <typename T>
inline godot::PackedFloat32Array to_float_array_pct(const std::vector<T>& vec) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) * 100.0f;
    }
    return arr;
}

template <typename T>
inline godot::PackedFloat32Array to_float_array_mm(const std::vector<T>& vec) {
    godot::PackedFloat32Array arr;
    arr.resize(vec.size());
    float* ptr = arr.ptrw();
    for (size_t i = 0; i < vec.size(); ++i) {
        ptr[i] = static_cast<float>(vec[i]) * 1000.0f;
    }
    return arr;
}
