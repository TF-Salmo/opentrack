/* Copyright (c) 2012-2018 Stanislaw Halik <sthalik@misaki.pl>
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 */

/*
 * this file appeared originally in facetracknoir, was rewritten completely
 * following opentrack fork.
 *
 * originally written by Wim Vriend.
 */

#include "compat/sleep.hpp"
#include "compat/math.hpp"
#include "compat/meta.hpp"
#include "compat/macros.h"
#include "compat/thread-name.hpp"

#include "pipeline.hpp"
#include "input/shortcuts.h"

#include <cmath>
#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#   include <windows.h>
#   include <mmsystem.h>
#endif

//#define DEBUG_TIMINGS
#ifdef DEBUG_TIMINGS
#   include "compat/variance.hpp"
#endif

namespace pipeline_impl {

#ifdef _WIN32
static bool set_power_throttling(ULONG control_mask)
{
    PROCESS_POWER_THROTTLING_STATE state {};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = control_mask;
    state.StateMask = 0; // turn off whatever is in the control mask

    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

// Windows saves power at the expense of processes in the background, which is
// what we are when a game is running. Ask to be left alone.
//
// - The CPU can be made to run slower for us.
// - Starting with Windows 11, timeBeginPeriod() is ignored for a process whose
//   windows are all covered or minimized. Sleep() then takes ~15.6 ms and the
//   update rate falls from 250 Hz to the system timer's 64 Hz.
static void disable_power_throttling()
{
    constexpr ULONG execution_speed = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    // missing from SDKs prior to Windows 11
    constexpr ULONG ignore_timer_resolution = 0x4;

    // Set both in one call so that neither can undo the other. Windows 10
    // doesn't know the second one and then rejects both. It always honors
    // timeBeginPeriod() so the first one is enough there.
    if (!set_power_throttling(execution_speed | ignore_timer_resolution))
        (void)set_power_throttling(execution_speed);
}

static void restore_power_throttling()
{
    // a zero control mask gives the decision back to the system
    (void)set_power_throttling(0);
}
#endif

reltrans::reltrans() = default;

void reltrans::on_center()
{
    blend_valid = false;
}

Pose_ reltrans::rotate(const rmat& R, const Pose_& in, vec3_bool disable) const
{
    enum { tb_Z, tb_X, tb_Y };

    // TY is really yaw axis. need swapping accordingly.
    // sign changes are due to right-vs-left handedness of coordinate system used
    const Pose_ ret = R * Pose_(in(TZ), -in(TX), -in(TY));

    Pose_ output;

    if (disable(TZ))
        output(TZ) = in(TZ);
    else
        output(TZ) = ret(tb_Z);

    if (disable(TY))
        output(TY) = in(TY);
    else
        output(TY) = -ret(tb_Y);

    if (disable(TX))
        output(TX) = in(TX);
    else
        output(TX) = -ret(tb_X);

    return output;
}

Pose reltrans::apply_pipeline(reltrans_state state, const Pose& value,
                              const vec6_bool& disable, bool neck_enable, int neck_z)
{
    const bool enabled = state != reltrans_disabled;
    bool in_zone = enabled;

    if (state == reltrans_non_center)
    {
        // only when looking behind or downward
        const bool looking_down = value(Pitch) < 20;
        in_zone = looking_down ? std::fabs(value(Yaw)) > 35 : std::fabs(value(Yaw)) > 65;
    }

    // Crossing the zone's edge changes what a given head position means, so
    // fade between both meanings. Only the weight is smoothed, never the
    // position itself, hence leaning isn't delayed during the transition.
    {
        constexpr double blend_time = .4; // seconds
        // the timer isn't updated when tracking is lost
        const double step = std::min(blend_timer.elapsed_seconds(), .1) / blend_time;
        blend_timer.start();

        if (!blend_valid)
            blend = in_zone;
        else
            blend = std::clamp(blend + (in_zone ? step : -step), 0., 1.);

        blend_valid = true;
    }

    Pose_ rel((const double*)value);

    if (blend > 0 || neck_enable)
    {
        constexpr double d2r = M_PI / 180;

        // the source axis switches belong to relative translation.
        // ignore them when only the neck is in use.
        const rmat R = euler_to_rmat(
            Pose_(value(Yaw)   * d2r * !(enabled && disable(Yaw)),
                  value(Pitch) * d2r * !(enabled && disable(Pitch)),
                  value(Roll)  * d2r * !(enabled && disable(Roll))));

        if (blend > 0)
        {
            const double w = blend * blend * (3 - 2 * blend); // smoothstep
            rel = rel * (1 - w) + rotate(R, rel, &disable[TX]) * w;
        }

        // The neck only depends on rotation and is zero when looking forward.
        // It needs neither relative translation nor the fading above.
        if (neck_enable)
            rel = rel + apply_neck(R, -neck_z, disable(TZ));
    }

    return {
        rel(TX), rel(TY), rel(TZ),
        value(Yaw), value(Pitch), value(Roll),
    };
}

Pose_ reltrans::apply_neck(const rmat& R, int nz, bool disable_tz) const
{
    Pose_ neck;

    neck = rotate(R, { 0, 0, nz }, {});
    neck(TZ) = neck(TZ) - nz;

    if (disable_tz)
        neck(TZ) = 0;

    return neck;
}

pipeline::pipeline(const Mappings& m, const runtime_libraries& libs, TrackLogger& logger) :
    m(m), libs(libs), logger(logger)
{
}

pipeline::~pipeline()
{
    requestInterruption();
    wait();
}

double pipeline::map(double pos, const Map& axis)
{
    bool altp = (pos < 0) && axis.opts.altp;
    axis.spline_main.set_tracking_active(!altp);
    axis.spline_alt.set_tracking_active(altp);
    auto& fc = altp ? axis.spline_alt : axis.spline_main;
    return fc.get_value(pos);
}

template<int u, int w>
static inline bool is_nan(const dmat<u,w>& r)
{
    for (unsigned i = 0; i < u; i++)
        for (unsigned j = 0; j < w; j++)
        {
            int val = std::fpclassify(r(i, j));
            if (val == FP_NAN || val == FP_INFINITE)
                return true;
        }

    return false;
}

static tr_never_inline
void emit_nan_check_msg(const char* text, const char* fun, int line)
{
    eval_once(
        qDebug()  << "nan check failed"
                  << "for:" << text
                  << "function:" << fun
                  << "line:" << line
    );
}

template<typename... xs>
static tr_never_inline
bool maybe_nan(const char* text, const char* fun, int line, const xs&... vals)
{
    bool ret = (is_nan(vals) || ... || false);

    if (ret)
        emit_nan_check_msg(text, fun, line);

    return ret;
}

#define nan_check(...)                                                                      \
    do                                                                                      \
        if (maybe_nan(#__VA_ARGS__, tr_function_name, __LINE__, __VA_ARGS__)) [[likely]]    \
            goto error;                                                                     \
    while (false)

bool pipeline::maybe_enable_center_on_tracking_started()
{
    if (!tracking_started)
    {
        for (int i = 0; i < 6; i++)
            if (std::fabs(m_newpose(i)) != 0)
            {
                tracking_started = true;
                break;
            }

        if (tracking_started && s.center_at_startup)
        {
            set_center(true);
            return true;
        }
    }

    return false;
}

void pipeline::maybe_set_center_pose(const centering_state mode, const Pose& value, bool own_center_logic)
{
    if (b.get(f_center | f_held_center))
    {
        set_center(false);

        if (libs.pFilter)
            libs.pFilter->center();

        if (own_center_logic)
        {
            center.P  = {};
            center.QC = {};
            center.QR = {};
        }
        else
        {
            if (mode)
            {
                center.P  = value;
                center.QC = dquat::from_euler(value[Pitch], value[Yaw], -value[Roll]).conjugated();
                center.QR = dquat::from_euler(value[Pitch], value[Yaw], 0).conjugated();
            }
            else
            {
                // To reset the centering coordinates
                // just select "Centering method [Disabled]" and then press [Center] button
                center.P  = {};
                center.QC = {};
                center.QR = {};
            }
        }
    }
}

Pose pipeline::apply_center(const centering_state mode, Pose value) const
{
    if (mode != center_disabled)
    {
        for (unsigned k = TX; k <= TZ; k++)
            value(k) -= center.P(k);

        dquat q;
        double v[3];

        switch (mode)
        {
        case center_point:
            for (unsigned k = Yaw; k <= Roll; k++)
            {
                value(k) -= center.P(k);
                if (fabs(value[k]) > 180) value[k] -= copysign(360, value[k]);
            }
            break;
        case center_vr360:
            q = dquat::from_euler(value[Pitch], value[Yaw], -value[Roll]);
            q = center.QC * q;
            q.to_euler(v[0], v[1], v[2]);
            value[Pitch] =  v[0];
            value[Yaw]   =  v[1];
            value[Roll]  = -v[2];
            break;
        case center_roll_compensated:
            q = dquat::from_euler(value[Pitch], value[Yaw], center.P[Roll] - value[Roll]);
            q = center.QR * q;
            q.to_euler(v[0], v[1], v[2]);
            value[Pitch] =  v[0];
            value[Yaw]   =  v[1];
            value[Roll]  = -v[2];
            break;
        case center_disabled: break;
        }
    }

    for (int i = 0; i < 6; i++)
        // don't invert after reltrans
        // inverting here doesn't break centering
        if (m(i).opts.invert_pre)
            value(i) = -value(i);

    return value;
}

Pose pipeline::apply_camera_offset(Pose value) const
{
    auto q = dquat::from_euler(value[Pitch], value[Yaw], -value[Roll]);

    if (!q.is_identity() && s.enable_camera_offset)
    {
        double p = s.camera_offset_pitch;
        double y = s.camera_offset_yaw;
        double r = -s.camera_offset_roll;
        auto inv_offset = dquat::from_euler(p, y, r);

        auto t = inv_offset.rotate_point({value[TX], value[TY], value[TZ]});
        value[TX] = t.x + s.camera_offset_x;
        value[TY] = t.y + s.camera_offset_y;
        value[TZ] = t.z + s.camera_offset_z;

        (inv_offset * q).to_euler(value[Pitch],value[Yaw],value[Roll]);
        value[Roll] = -value[Roll];
    }

    return value;
}


std::tuple<Pose, Pose, vec6_bool>
pipeline::get_selected_axis_values(const Pose& newpose) const
{
    Pose value;
    vec6_bool disabled;

    for (int i = 0; i < 6; i++)
    {
        const Map& axis = m(i);
        const int k = axis.opts.src;

        disabled(i) = k == 6;

        if (k < 0 || k >= 6)
            value(i) = 0;
        else
            value(i) = newpose(k);
    }

    return { newpose, value, disabled };
}

Pose pipeline::maybe_apply_filter(const Pose& value) const
{
    Pose tmp(value);

    // nan/inf values will corrupt filter internal state
    if (libs.pFilter)
        libs.pFilter->filter(value, tmp);

    return tmp;
}

Pose pipeline::apply_zero_pos(Pose value) const
{
    for (int i = 0; i < 6; i++)
        value(i) += m(i).opts.zero * (m(i).opts.invert_pre ? -1 : 1);

    return value;
}

Pose pipeline::apply_reltrans(Pose value, vec6_bool disabled, bool centerp)
{
    if (centerp)
        rel.on_center();

    value = rel.apply_pipeline(s.reltrans_mode, value,
                               { !!s.reltrans_disable_tx,
                                 !!s.reltrans_disable_ty,
                                 !!s.reltrans_disable_tz,
                                 !!s.reltrans_disable_src_yaw,
                                 !!s.reltrans_disable_src_pitch,
                                 !!s.reltrans_disable_src_roll, },
                               s.neck_enable,
                               s.neck_z);

    // reltrans will move it
    for (unsigned k = 0; k < 6; k++)
        if (disabled(k))
            value(k) = 0;

    return value;
}

void pipeline::logic()
{
    using namespace euler;

    logger.write_dt();
    logger.reset_dt();

    // we must center prior to getting data from the tracker
    const bool center_ordered = b.get(f_center | f_held_center) && tracking_started;
    const bool own_center_logic = center_ordered && libs.pTracker->center();
    const bool hold_ordered = b.get(f_enabled_p) ^ b.get(f_enabled_h);

    {
        Pose tmp;
        libs.pTracker->data(tmp);
        m_newpose = tmp;
    }

    auto [raw, value, disabled] = get_selected_axis_values(m_newpose);
    logger.write_pose(raw); // raw

    value = apply_camera_offset(value);

    nan_check(m_newpose, raw, value);

    {
        maybe_enable_center_on_tracking_started();
        nan_check(value);
        // logger.write_pose(value); // TODO camera offset applied
        maybe_set_center_pose(s.centering_mode, value, own_center_logic);
        nan_check(value);

        if (s.auto_center && s.centering_mode != center_disabled && !own_center_logic) {
            const double dt = auto_center_timer.elapsed_seconds();
            const double speed = s.auto_center_speed; 
            
            const double max_step = speed * dt;
            const double deadzone = s.auto_center_deadzone;
            
            bool updated = false;
            for (int i = 0; i < 6; i++) {
                const double diff = value(i) - center.P(i);
                
                // Dead Zone Core
                // If within deadzone, don't update this axis.
                if (std::abs(diff) <= deadzone)
                    continue;

                center.P(i) += std::clamp(diff, -max_step, max_step);
                updated = true;
            }

            if (updated) {
                center.QC = dquat::from_euler(center.P[Pitch], center.P[Yaw], -center.P[Roll]).conjugated();
                center.QR = dquat::from_euler(center.P[Pitch], center.P[Yaw], 0).conjugated();
            }
        }
        auto_center_timer.start();

        {
            nan_check(value);
            auto valueʹ = apply_center(s.centering_mode, value);
            nan_check(valueʹ);
            value = valueʹ;
        }

        // "corrected" - after various transformations to account for camera position
        logger.write_pose(value);
    }

    {
        // we must proceed with all the filtering since the filter
        // needs fresh values to prevent deconvergence
        if (center_ordered)
            (void)maybe_apply_filter(value);
        else
            value = maybe_apply_filter(value);
        nan_check(value);
        logger.write_pose(value); // "filtered"
    }

    if (s.apply_mapping_curves) {
        // CAVEAT rotation only, due to reltrans
        for (int i = 3; i < 6; i++)
            value(i) = map(value(i), m(i));
    }

    value = apply_reltrans(value, disabled, center_ordered);

    if (s.apply_mapping_curves) {
        // CAVEAT translation only, due to tcomp
        for (int i = 0; i < 3; i++)
            value(i) = map(value(i), m(i));
        nan_check(value);
    }

    goto ok;

error:
    {
        QMutexLocker foo(&mtx);

        value = m_last_value;
        raw = m_raw_6dof;

        if (s.apply_mapping_curves)
        {
            // for widget last value display
            for (int i = 0; i < 6; i++)
                (void)map(m_raw_6dof(i), m(i));
        }
    }

ok:

    set_center(false);

    if (b.get(f_zero))
        for (int i = 0; i < 6; i++)
            value(i) = 0;

    if (hold_ordered)
        value = m_last_value;
    m_last_value = value;
    value = apply_zero_pos(value);

    for (int i = 0; i < 6; i++)
        if (m(i).opts.invert_post)
            value(i) = -value(i);

    // Unlike when disabled, send nothing at all. Games that notice there's no
    // new data let the view be controlled by other means.
    if (!b.get(f_paused))
        libs.pProtocol->pose(value, raw);

    {
        QMutexLocker foo(&mtx);
        m_output_pose = value;
        m_raw_6dof = raw;
    }

    logger.write_pose(value); // "mapped"

    logger.reset_dt();
    logger.next_line();
}

#ifdef DEBUG_TIMINGS
static void debug_timings(float backlog_time, int sleep_time)
{
    static variance v, v2;
    static Timer t, t2;
    static unsigned cnt, k;

    if (k > 1000)
    {
        v.input((double)backlog_time);
        v2.input(sleep_time);

        if (t.elapsed_ms() >= 1000)
        {
            t.start();
            qDebug() << cnt << "Hz:"
                     << "backlog"
                     << "avg" << v.avg()
                     << "dev" << v.stddev()
                     << "| sleep" << v2.avg()
                     << "dev" << v2.stddev();

            cnt = 0;
        }

        cnt++;
    }
    else
    {
        k++;
        t.start();
    }

    t2.start();
}
#endif

void pipeline::run()
{
    portable::set_curthread_name("tracking pipeline");

#if defined _WIN32
    disable_power_throttling();
    const MMRESULT mmres = timeBeginPeriod(1);
#endif

    setPriority(QThread::HighPriority);
    setPriority(QThread::HighestPriority);

    {
        static const char* const posechannels[] = { "TX", "TY", "TZ", "Yaw", "Pitch", "Roll" };
        static const char* const datachannels[] = { "dt", "raw", /*"offseted",*/ "corrected", "filtered", "mapped" };

        logger.write(datachannels[0]);
        char buffer[16];
        for (unsigned j = 1; j < std::size(datachannels); ++j) // NOLINT(modernize-loop-convert)
        {
            for (unsigned i = 0; i < 6; ++i) // NOLINT(modernize-loop-convert)
            {
                std::sprintf(buffer, "%s%s", datachannels[j], posechannels[i]);
                logger.write(buffer);
            }
        }
        logger.next_line();
    }

    logger.reset_dt();

    t.start();

    while (!isInterruptionRequested())
    {
        logic();

        constexpr ms interval{4};
        backlog_time += ms{t.elapsed_ms()} - interval;
        t.start();

        if (std::chrono::abs(backlog_time) > secs(3))
        {
            qDebug() << "tracker: backlog interval overflow"
                     << ms{backlog_time}.count() << "ms";
            backlog_time = {};
        }

        const int sleep_ms = (int)std::clamp(interval - backlog_time, ms{0}, ms{10}).count();

#ifdef DEBUG_TIMINGS
        debug_timings(backlog_time.count(), sleep_ms);
#endif
        portable::sleep(sleep_ms);
    }

    // filter may inhibit exact origin
    Pose p;
    libs.pProtocol->pose(p, p);

    for (int i = 0; i < 6; i++)
    {
        m(i).spline_main.set_tracking_active(false);
        m(i).spline_alt.set_tracking_active(false);
    }

#if defined _WIN32
    if (mmres == 0)
        (void) timeEndPeriod(1);
    restore_power_throttling();
#endif
}

void pipeline::raw_and_mapped_pose(double* mapped, double* raw) const
{
    QMutexLocker foo(&mtx);

    for (int i = 0; i < 6; i++)
    {
        raw[i] = m_raw_6dof(i);
        mapped[i] = m_output_pose(i);
    }
}

void pipeline::set_center(bool x) { b.set(f_center, x); }

void pipeline::set_held_center(bool value)
{
    if (value)
        b.set(f_held_center | f_center, true);
    else
        b.set(f_held_center, false);
}

void pipeline::set_enabled(bool value) { b.set(f_enabled_h, value); }
void pipeline::set_zero(bool value) { b.set(f_zero, value); }

void pipeline::toggle_zero() { b.negate(f_zero); }
bool pipeline::is_zero() const { QMutexLocker l(&b.lock); return !!(b.flags & f_zero); }
void pipeline::toggle_paused() { b.negate(f_paused); }
void pipeline::toggle_enabled() { b.negate(f_enabled_p); }
bool pipeline::is_enabled() const { QMutexLocker l(&b.lock); return !!(b.flags & f_enabled_p); }

void bits::set(bit_flags flag, bool val)
{
    QMutexLocker l(&lock);

    flags &= ~flag;
    if (val)
        flags |= flag;
}

void bits::negate(bit_flags flag)
{
    QMutexLocker l(&lock);

    flags ^= flag;
}

bool bits::get(bit_flags flag)
{
    QMutexLocker l(&lock);

    return !!(flags & flag);
}

bits::bits()
{
    set(f_center, false);
    set(f_held_center, false);
    set(f_enabled_p, true);
    set(f_enabled_h, true);
    set(f_zero, false);
    set(f_paused, false);
}

} // ns pipeline_impl
