// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// ImprobabilityDrive; the bounds, their measured margins and the
// corroborated-resync rules are that class's. Parity is proven trace for trace
// against drive.tsv exported from the real Kotlin.
//
// The upload-side physical plausibility gate: rejects a frame describing a
// sonde that could not exist (a DFM frame has no CRC, so one miscorrected
// FEC nibble can corrupt exactly one field of a clean-looking frame). State is
// per identity (endpoint + serial), measured against the last ADMITTED frame;
// a disputed jump is held as a resync candidate and admitted once a second,
// independent, rate-consistent frame corroborates it.
//
// Deviation: a bounded identity table (no heap). When it is full the least
// recently used identity is evicted, which behaves like a first sighting.
// Size it at >= 2x the target table. Not thread-safe (one owning task).
#pragma once

#include "sonde_app/sondehub.h"

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::sondehub {

struct DriveConfig {
    double max_horizontal_speed_mps = 200.0;  // absolute vel_h
    double max_vertical_speed_mps = 300.0;    // absolute vel_v
    double max_vert_rate_mps = 300.0;         // altitude step vs the reference
    double max_ground_speed_mps = 200.0;      // position step vs the reference
    double max_lapse_k_per_km = 12.0;
    double temp_drift_k_per_s = 0.1;
    double temp_margin_k = 8.0;
    double max_gap_sec = 30.0;                // rate checks need a recent reference
    double resume_gap_sec = 300.0;            // beyond this a reappearance is a claim
    double resume_jump_m = 40000.0;
    double max_stale_sec = 12.0;              // an unchanged value older than this is an echo
};

extern const char kReasonImplausibleAltitude[];
extern const char kReasonImplausiblePosition[];
extern const char kReasonImplausibleSpeed[];
extern const char kReasonImplausibleTemperature[];
extern const char kReasonStalePosition[];
extern const char kReasonStaleAltitude[];
extern const char kReasonSerialResumedUnverified[];

class ImprobabilityDrive {
public:
    struct Sample {
        double alt_m = 0, temp_c = 0, lat_deg = 0, lon_deg = 0;
        int64_t at_ms = 0, alt_changed_ms = 0, pos_changed_ms = 0;
    };
    struct Entry {
        bool used = false;
        bool amateur = false;      // the endpoint half of the identity key
        char serial[kSerialMax] = {0};
        Sample ref{};              // last admitted (always present once used)
        bool has_candidate = false;
        Sample candidate{};
        uint64_t touched = 0;      // LRU stamp
    };

    ImprobabilityDrive(Entry* table, size_t capacity, const DriveConfig& cfg = DriveConfig{});

    // Why this frame is too improbable to upload, or nullptr. Never advances
    // the reference (maintains the resync candidate). `now_ms` stands in for
    // an unset receive time only.
    const char* reason_for(const Frame& f, int64_t now_ms);
    // Adopt this frame as the identity's reference and drop any candidate.
    // Call only for frames admitted for upload.
    void record_admitted(const Frame& f, int64_t now_ms);
    void reset();

    size_t capacity() const { return cap_; }
    size_t size() const;
    uint32_t evictions() const { return evictions_; }

private:
    Entry* find(const Frame& f);
    Entry* claim(const Frame& f);
    const char* jump_verdict(Entry& e, const Frame& f, int64_t t_ms, const char* reason);
    bool corroborates(const Entry& e, const Frame& f, int64_t t_ms, const char* reason) const;

    Entry* table_;
    size_t cap_;
    DriveConfig cfg_;
    uint64_t clock_ = 0;
    uint32_t evictions_ = 0;
};

template <size_t N = 16>
class StaticImprobabilityDrive : public ImprobabilityDrive {
public:
    explicit StaticImprobabilityDrive(const DriveConfig& cfg = DriveConfig{})
        : ImprobabilityDrive(storage_, N, cfg) {}

private:
    Entry storage_[N];
};

// Haversine distance exactly as ImprobabilityDrive computes it
// (R = 6,371,000 m, asin form).
double drive_haversine_m(double lat1, double lon1, double lat2, double lon2);

}  // namespace sonde_app::sondehub
