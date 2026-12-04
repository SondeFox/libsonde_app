// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// ImprobabilityDrive. Expression order follows the Kotlin so boundary cases
// agree bit-for-bit where the platform libm does.
#include "sonde_app/improbability.h"

#include "sondehub_detail.h"

#include <math.h>
#include <string.h>

namespace sonde_app::sondehub {

const char kReasonImplausibleAltitude[] = "implausible_altitude";
const char kReasonImplausiblePosition[] = "implausible_position";
const char kReasonImplausibleSpeed[] = "implausible_speed";
const char kReasonImplausibleTemperature[] = "implausible_temperature";
const char kReasonStalePosition[] = "stale_position";
const char kReasonStaleAltitude[] = "stale_altitude";
const char kReasonSerialResumedUnverified[] = "serial_resumed_unverified";

namespace {

constexpr double kPi = 3.14159265358979323846;

double to_radians(double deg) { return deg / 180.0 * kPi; }

int64_t receive_ms(const Frame& f, int64_t now_ms) { return f.rx_utc_ms > 0 ? f.rx_utc_ms : now_ms; }

double seconds_between(int64_t later, int64_t earlier) {
    return static_cast<double>(detail::wsub(later, earlier)) / 1000.0;
}

bool all_finite(double a, double b, double c, double d) {
    return isfinite(a) && isfinite(b) && isfinite(c) && isfinite(d);
}

}  // namespace

double drive_haversine_m(double lat1, double lon1, double lat2, double lon2) {
    const double r = 6371000.0;
    const double p1 = to_radians(lat1);
    const double p2 = to_radians(lat2);
    const double dp = to_radians(lat2 - lat1);
    const double dl = to_radians(lon2 - lon1);
    const double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    return 2 * r * asin(sqrt(a));
}

ImprobabilityDrive::ImprobabilityDrive(Entry* table, size_t capacity, const DriveConfig& cfg)
    : table_(table), cap_(capacity), cfg_(cfg) {}

size_t ImprobabilityDrive::size() const {
    size_t n = 0;
    for (size_t i = 0; i < cap_; ++i) n += table_[i].used ? 1 : 0;
    return n;
}

void ImprobabilityDrive::reset() {
    for (size_t i = 0; i < cap_; ++i) table_[i] = Entry{};
    clock_ = 0;
}

ImprobabilityDrive::Entry* ImprobabilityDrive::find(const Frame& f) {
    const bool amateur = is_amateur(f.type);
    for (size_t i = 0; i < cap_; ++i) {
        Entry& e = table_[i];
        if (e.used && e.amateur == amateur && strncmp(e.serial, f.serial, kSerialMax) == 0) {
            return &e;
        }
    }
    return nullptr;
}

ImprobabilityDrive::Entry* ImprobabilityDrive::claim(const Frame& f) {
    if (Entry* e = find(f)) return e;
    Entry* victim = nullptr;
    for (size_t i = 0; i < cap_; ++i) {
        if (!table_[i].used) {
            victim = &table_[i];
            break;
        }
        if (!victim || table_[i].touched < victim->touched) victim = &table_[i];
    }
    if (!victim) return nullptr;
    if (victim->used) ++evictions_;
    *victim = Entry{};
    victim->used = true;
    victim->amateur = is_amateur(f.type);
    set_text(victim->serial, f.serial);
    return victim;
}

const char* ImprobabilityDrive::reason_for(const Frame& f, int64_t now_ms) {
    // Absolute bounds need no history: they protect a sonde's first frame too.
    if (isfinite(f.speed_mps) && fabs(f.speed_mps) > cfg_.max_horizontal_speed_mps) {
        return kReasonImplausibleSpeed;
    }
    if (isfinite(f.climb_mps) && fabs(f.climb_mps) > cfg_.max_vertical_speed_mps) {
        return kReasonImplausibleSpeed;
    }
    Entry* e = find(f);
    if (!e) return nullptr;  // nothing to compare against yet
    e->touched = ++clock_;
    const Sample& prev = e->ref;
    const int64_t t = receive_ms(f, now_ms);
    const double alt = f.alt_m;
    const double lat = f.lat_deg;
    const double lon = f.lon_deg;

    // Staleness first: an accumulator echo asserts a fix we have not heard.
    // Amateur payloads repeat complete checksum-protected fixes, so repeats are fresh.
    if (!is_amateur(f.type) && lat == prev.lat_deg && lon == prev.lon_deg &&
        seconds_between(t, prev.pos_changed_ms) > cfg_.max_stale_sec) {
        return kReasonStalePosition;
    }
    if (!is_amateur(f.type) && alt == prev.alt_m &&
        seconds_between(t, prev.alt_changed_ms) > cfg_.max_stale_sec) {
        return kReasonStaleAltitude;
    }

    const double dt = seconds_between(t, prev.at_ms);
    if (dt <= 0.0) return nullptr;  // out of order

    if (dt <= cfg_.max_gap_sec) {
        if (isfinite(alt) && fabs(alt - prev.alt_m) / dt > cfg_.max_vert_rate_mps) {
            return jump_verdict(*e, f, t, kReasonImplausibleAltitude);
        }
        if (all_finite(lat, lon, prev.lat_deg, prev.lon_deg) &&
            drive_haversine_m(prev.lat_deg, prev.lon_deg, lat, lon) / dt >
                cfg_.max_ground_speed_mps) {
            return jump_verdict(*e, f, t, kReasonImplausiblePosition);
        }
    } else if (dt > cfg_.resume_gap_sec && all_finite(lat, lon, prev.lat_deg, prev.lon_deg) &&
               drive_haversine_m(prev.lat_deg, prev.lon_deg, lat, lon) > cfg_.resume_jump_m) {
        // Gap-and-jump quarantine: a serial reappearing after a long silence
        // far from its last fix is a claim needing corroboration.
        return jump_verdict(*e, f, t, kReasonSerialResumedUnverified);
    }

    // Temperature is bounded by the lapse rate over the altitude change, at any dt.
    const double temp = static_cast<double>(f.temp_c);
    if (isfinite(temp) && isfinite(prev.temp_c) && isfinite(alt)) {
        const double allowed = cfg_.max_lapse_k_per_km * fabs(alt - prev.alt_m) / 1000.0 +
                               cfg_.temp_drift_k_per_s * dt + cfg_.temp_margin_k;
        if (fabs(temp - prev.temp_c) > allowed) return kReasonImplausibleTemperature;
    }
    return nullptr;
}

const char* ImprobabilityDrive::jump_verdict(Entry& e, const Frame& f, int64_t t_ms,
                                             const char* reason) {
    if (e.has_candidate && corroborates(e, f, t_ms, reason)) {
        e.has_candidate = false;
        return nullptr;
    }
    e.has_candidate = true;
    e.candidate = Sample{f.alt_m, static_cast<double>(f.temp_c), f.lat_deg, f.lon_deg,
                         t_ms, t_ms, t_ms};
    return reason;
}

bool ImprobabilityDrive::corroborates(const Entry& e, const Frame& f, int64_t t_ms,
                                      const char* reason) const {
    const Sample& c = e.candidate;
    const double cdt = seconds_between(t_ms, c.at_ms);
    if (cdt <= 0.0) return false;
    if (reason == kReasonSerialResumedUnverified && cdt > cfg_.max_gap_sec) return false;
    const bool independent = (reason == kReasonImplausibleAltitude)
                                 ? f.alt_m != c.alt_m
                                 : (f.lat_deg != c.lat_deg && f.lon_deg != c.lon_deg);
    if (!independent) return false;
    if (isfinite(f.alt_m) && isfinite(c.alt_m) &&
        fabs(f.alt_m - c.alt_m) / cdt > cfg_.max_vert_rate_mps) {
        return false;
    }
    if (all_finite(f.lat_deg, f.lon_deg, c.lat_deg, c.lon_deg) &&
        drive_haversine_m(c.lat_deg, c.lon_deg, f.lat_deg, f.lon_deg) / cdt >
            cfg_.max_ground_speed_mps) {
        return false;
    }
    return true;
}

void ImprobabilityDrive::record_admitted(const Frame& f, int64_t now_ms) {
    const int64_t t = receive_ms(f, now_ms);
    Entry* existing = find(f);
    const bool had = existing != nullptr;
    const Sample prev = had ? existing->ref : Sample{};
    Entry* e = had ? existing : claim(f);
    if (!e) return;
    Sample s;
    s.alt_m = f.alt_m;
    s.temp_c = static_cast<double>(f.temp_c);
    s.lat_deg = f.lat_deg;
    s.lon_deg = f.lon_deg;
    s.at_ms = t;
    // Carry the "last changed" stamps while a value repeats, so a frozen
    // accumulator stays visible however long it lasts.
    s.alt_changed_ms = (had && f.alt_m == prev.alt_m) ? prev.alt_changed_ms : t;
    s.pos_changed_ms =
        (had && f.lat_deg == prev.lat_deg && f.lon_deg == prev.lon_deg) ? prev.pos_changed_ms : t;
    e->ref = s;
    e->has_candidate = false;  // an admission proves the trajectory
    e->touched = ++clock_;
}

}  // namespace sonde_app::sondehub
