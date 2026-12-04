// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// StationPositionUploader. Parity is proven tick for tick against listener.tsv
// exported from the real Kotlin.
//
// The PUT /listeners trigger state machine (this station's own position),
// as a pure object the uplink task drives every 10 s:
//
//   StationPositionUploader up;
//   up.on_sonde_seen(serial, type);                 // every decoded frame
//   StationPositionUploader::Send send;
//   if (up.tick(station, gnss_fix_or_null, now, &send)) {
//       ... build_listener_entry(..., send.lat, send.lon, send.alt, send.mobile)
//       ... PUT /listeners (no gzip, no Date) ...
//       up.on_result(outcome);
//   }
//
// Triggers: initial, a 100 ft GNSS move (listener toggle + GNSS source),
// chase-car 30 s cadence, and burst-guarded (30 s) new-sonde and
// settings-change re-uploads; a callsign edit opens a 5 s settle window that
// blocks every send; 429 suppresses sends until Retry-After passes.
//
// Deviations: a bounded seen-serial set (64, oldest forgotten); an optional
// fixed-station refresh (Config::fixed_refresh_ms, default 0 = off, as the
// phones). Not thread-safe (one owning task).
#pragma once

#include "sonde_app/sondehub.h"
#include "sonde_app/sondehub_http.h"

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::sondehub {

class StationPositionUploader {
public:
    struct Config {
        int64_t min_trigger_interval_ms = 30000;   // burst guard
        int64_t chase_interval_ms = 30000;         // chase-car cadence
        int64_t callsign_settle_ms = 5000;
        double move_threshold_m = 30.48;           // 100 ft
        // Deviation (off by default): re-send a stationary listener after
        // this long without a successful upload (the SondeHub wiki suggests
        // a few hours for fixed stations).
        int64_t fixed_refresh_ms = 0;
    };

    struct Send {
        double lat = 0, lon = 0, alt = 0;
        bool mobile = false;
        int64_t observed_ms = 0;
    };

    StationPositionUploader() = default;
    explicit StationPositionUploader(const Config& cfg) : cfg_(cfg) {}

    // A decoded sonde serial: genuine radiosonde types only; idempotent.
    void on_sonde_seen(const char* serial, SondeType type);
    // One trigger evaluation. `fix` is the receiver's latest GNSS fix
    // (nullptr = none yet). Returns true and fills *out when a PUT should be
    // made now; report its outcome with on_result() before the next tick.
    bool tick(const Station& s, const ReceiverFix* fix, int64_t now_ms, Send* out);
    void on_result(const Outcome& o);
    void reset();

    static constexpr size_t kSeenMax = 64;

private:
    struct Fingerprint {
        bool valid = false;
        char callsign[kCallsignMax] = {0};
        bool manual = false;
        double lat = 0, lon = 0, alt = 0;
        bool mobile = false;
        bool equals(const Fingerprint& o) const;
    };

    Config cfg_;
    double last_sent_lat_ = 0, last_sent_lon_ = 0;
    bool have_sent_ = false;
    int64_t last_success_ms_ = 0;
    bool ever_succeeded_ = false;
    int64_t throttled_until_ms_ = 0;
    Fingerprint last_fp_{};
    bool have_seen_callsign_ = false;
    char last_seen_callsign_[kCallsignMax] = {0};
    bool callsign_changed_ = false;
    int64_t callsign_changed_at_ms_ = 0;
    char seen_[kSeenMax][kSerialMax] = {};
    size_t seen_n_ = 0;
    size_t seen_next_ = 0;
    bool new_sonde_pending_ = false;
    // Context of the send handed out by tick(), applied by on_result().
    bool awaiting_ = false;
    Send pending_send_{};
    int64_t pending_t_ = 0;
    Fingerprint pending_fp_{};
};

}  // namespace sonde_app::sondehub
