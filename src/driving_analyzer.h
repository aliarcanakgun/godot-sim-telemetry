// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Ali Arcan Akgün

#pragma once

#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>

namespace godot {

class SimTelemetryManager; // forward declaration

class DrivingAnalyzer {
public:
    static godot::Array analyze_lap(SimTelemetryManager* sim, const godot::Dictionary& lap, const godot::Dictionary& reference_lap = godot::Dictionary(), bool is_live = false, bool is_in_progress = false);

private:
    SimTelemetryManager* sim = nullptr;
    bool is_live = false;

    DrivingAnalyzer(SimTelemetryManager* p_sim, bool p_is_live) : sim(p_sim), is_live(p_is_live) {}

    godot::String _ch(const godot::String& standard_name) const;
    godot::Dictionary _static_data() const;
    double _spm() const;
    bool _supports_drs() const;

    void populate_common_metrics(const godot::Dictionary& lap, godot::Dictionary& err, int start_idx, int end_idx);
    godot::Array check_coasting(const godot::Dictionary& lap, const godot::Dictionary& reference_lap);
    godot::Array check_abs_abuse(const godot::Dictionary& lap);
    godot::Array check_trail_braking(const godot::Dictionary& lap);
    godot::Array check_shift_duration_and_downshift(const godot::Dictionary& lap);
    godot::Array check_over_slowing(const godot::Dictionary& lap, const godot::Dictionary& reference_lap);
    godot::Array check_snap_oversteer(const godot::Dictionary& lap);
    godot::Array check_throttle_flutter(const godot::Dictionary& lap);
    godot::Array check_pedal_overlap(const godot::Dictionary& lap);
    godot::Array check_understeer(const godot::Dictionary& lap);
    godot::Array check_loss_of_control(const godot::Dictionary& lap);
    godot::Array check_drs_usage(const godot::Dictionary& lap);
    godot::Array check_wheel_lockup(const godot::Dictionary& lap);
    godot::Array check_wheelspin(const godot::Dictionary& lap);
};

} // namespace godot
