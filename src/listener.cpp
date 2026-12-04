// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// StationPositionUploader.tick / onSondeSeen and its Fingerprint data class.
// Distances use geo::distance_m, the same expression as the Kotlin
// Geo.distanceMeters.
#include "sonde_app/listener.h"

#include "sonde_app/geo.h"
#include "sondehub_detail.h"

#include <math.h>
#include <string.h>

namespace sonde_app::sondehub {

namespace {

// Kotlin data-class equality for Double properties (Double.compare): NaN
// equals NaN, 0.0 differs from -0.0.
bool same_double(double a, double b) {
    if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
    uint64_t ua = 0, ub = 0;
    memcpy(&ua, &a, sizeof a);
    memcpy(&ub, &b, sizeof b);
    return ua == ub;
}

}  // namespace

bool StationPositionUploader::Fingerprint::equals(const Fingerprint& o) const {
    if (valid != o.valid) return false;
    if (!valid) return true;
    return strcmp(callsign, o.callsign) == 0 && manual == o.manual && same_double(lat, o.lat) &&
           same_double(lon, o.lon) && same_double(alt, o.alt) && mobile == o.mobile;
}

void StationPositionUploader::reset() { *this = StationPositionUploader(cfg_); }

void StationPositionUploader::on_sonde_seen(const char* serial, SondeType type) {
    if (!serial || is_blank(serial)) return;
    if (!uploadable_type(type)) return;
    for (size_t i = 0; i < seen_n_; ++i) {
        if (strncmp(seen_[i], serial, kSerialMax) == 0) return;
    }
    set_text(seen_[seen_next_], kSerialMax, serial);
    seen_next_ = (seen_next_ + 1) % kSeenMax;
    if (seen_n_ < kSeenMax) ++seen_n_;
    new_sonde_pending_ = true;
}

bool StationPositionUploader::tick(const Station& s, const ReceiverFix* fix, int64_t now_ms,
                                   Send* out) {
    awaiting_ = false;
    // Observe the callsign before the blank/inactive guard: a blank must
    // still establish the baseline so the first keystroke counts as an edit.
    if (!have_seen_callsign_) {
        have_seen_callsign_ = true;
        set_text(last_seen_callsign_, s.callsign);
    } else if (strncmp(s.callsign, last_seen_callsign_, kCallsignMax) != 0) {
        set_text(last_seen_callsign_, s.callsign);
        callsign_changed_ = true;
        callsign_changed_at_ms_ = now_ms;
    }

    const bool active = s.listener_enabled || s.chase_enabled;
    if (!active || is_blank(s.callsign)) {
        // Off: forget what was sent so a re-enable uploads afresh. The burst
        // clock and the seen serials survive, so toggling cannot amplify.
        have_sent_ = false;
        last_fp_ = Fingerprint{};
        return false;
    }

    // The manual source belongs to the listener feature only.
    const bool manual = s.listener_enabled && s.listener_source == ListenerSource::Manual;
    const int64_t t = now_ms;
    double lat = 0, lon = 0, alt = 0;
    int64_t observed = 0;
    if (manual) {
        lat = s.manual_lat;
        lon = s.manual_lon;
        alt = isfinite(s.manual_alt) ? s.manual_alt : 0.0;
        observed = t;  // configured state: reading it now is the observation
    } else {
        if (!fix) return false;
        if (!is_recent_observation(fix->observed_ms, t)) return false;
        lat = fix->lat_deg;
        lon = fix->lon_deg;
        alt = isfinite(fix->alt_m) ? fix->alt_m : 0.0;
        observed = fix->observed_ms;
    }
    if (!position_valid(lat, lon)) return false;

    const bool mobile = s.chase_enabled;
    Fingerprint fp;
    fp.valid = true;
    set_text(fp.callsign, s.callsign);
    fp.manual = manual;
    fp.lat = manual ? s.manual_lat : NAN;
    fp.lon = manual ? s.manual_lon : NAN;
    fp.alt = manual ? s.manual_alt : NAN;
    fp.mobile = mobile;

    // Callsign settle window: hold every send while it is being typed.
    if (callsign_changed_) {
        if (detail::wsub(t, callsign_changed_at_ms_) < cfg_.callsign_settle_ms) return false;
        callsign_changed_ = false;
    }
    if (t < throttled_until_ms_) return false;  // server-requested backoff

    const bool guard_ok =
        !ever_succeeded_ || detail::wsub(t, last_success_ms_) >= cfg_.min_trigger_interval_ms;
    const bool initial = !have_sent_;
    const bool moved = s.listener_enabled && !manual && have_sent_ &&
                       geo::distance_m(last_sent_lat_, last_sent_lon_, lat, lon) >=
                           cfg_.move_threshold_m;
    const bool settings_changed = have_sent_ && !fp.equals(last_fp_);
    const bool periodic =
        s.chase_enabled && detail::wsub(t, last_success_ms_) >= cfg_.chase_interval_ms;
    const bool refresh = cfg_.fixed_refresh_ms > 0 && have_sent_ &&
                         detail::wsub(t, last_success_ms_) >= cfg_.fixed_refresh_ms;
    const bool should_send = moved || periodic || refresh ||
                             ((initial || new_sonde_pending_ || settings_changed) && guard_ok);
    if (!should_send) return false;

    pending_send_ = Send{lat, lon, alt, mobile, observed};
    pending_t_ = t;
    pending_fp_ = fp;
    awaiting_ = true;
    if (out) *out = pending_send_;
    return true;
}

void StationPositionUploader::on_result(const Outcome& o) {
    if (!awaiting_) return;
    awaiting_ = false;
    switch (o.kind) {
        case Outcome::Kind::Success:
            last_sent_lat_ = pending_send_.lat;
            last_sent_lon_ = pending_send_.lon;
            have_sent_ = true;
            last_success_ms_ = pending_t_;
            ever_succeeded_ = true;
            last_fp_ = pending_fp_;
            new_sonde_pending_ = false;
            break;
        case Outcome::Kind::Throttled:
            throttled_until_ms_ = detail::wadd(pending_t_, o.retry_after_ms);
            break;
        default:
            break;  // failure or skip: state untouched, the next tick retries
    }
}

}  // namespace sonde_app::sondehub
