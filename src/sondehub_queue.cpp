// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin SondeHubSync
// (onTelemetry, flushBatch, requeueFresh) and SondeHubClient.uploadBatch; the
// retry policy follows the SondeHub API retry guidance.
#include "sonde_app/sondehub_queue.h"

#include "sondehub_detail.h"

#include <string.h>

namespace sonde_app::sondehub {

namespace {

bool same_group(const Frame& a, const Frame& b) {
    return a.type == b.type && strncmp(a.serial, b.serial, kSerialMax) == 0;
}

}  // namespace

void UploadSync::init(const Storage& storage, ImprobabilityDrive* drive, const QueueConfig& cfg) {
    st_ = storage;
    drive_ = drive;
    cfg_ = cfg;
    pending_n_ = 0;
    inflight_n_ = 0;
    for (int e = 0; e < kEndpointCount; ++e) {
        throttle_until_[e] = 0;
        retry_until_[e] = 0;
        consecutive_failures_[e] = 0;
    }
    clock_ = 0;
    status_ = UploadStatus{};
    for (size_t i = 0; i < st_.dedup_cap; ++i) st_.dedup[i] = DedupSlot{};
}

void UploadSync::clear() {
    pending_n_ = 0;
    inflight_n_ = 0;
    for (int e = 0; e < kEndpointCount; ++e) {
        throttle_until_[e] = 0;
        retry_until_[e] = 0;
        consecutive_failures_[e] = 0;
    }
    for (size_t i = 0; i < st_.dedup_cap; ++i) st_.dedup[i] = DedupSlot{};
    if (drive_) drive_->reset();
}

UploadSync::DedupSlot* UploadSync::dedup_find(Endpoint endpoint, const char* serial) {
    for (size_t i = 0; i < st_.dedup_cap; ++i) {
        DedupSlot& d = st_.dedup[i];
        if (d.used && d.endpoint == endpoint && strncmp(d.serial, serial, kSerialMax) == 0) {
            return &d;
        }
    }
    return nullptr;
}

void UploadSync::dedup_set(Endpoint endpoint, const char* serial, int64_t key) {
    DedupSlot* slot = dedup_find(endpoint, serial);
    if (!slot) {
        for (size_t i = 0; i < st_.dedup_cap; ++i) {
            DedupSlot& d = st_.dedup[i];
            if (!d.used) {
                slot = &d;
                break;
            }
            if (!slot || d.touched < slot->touched) slot = &d;
        }
        if (!slot) return;
        *slot = DedupSlot{};
        slot->used = true;
        slot->endpoint = endpoint;
        set_text(slot->serial, serial);
    }
    slot->key = key;
    slot->touched = ++clock_;
}

void UploadSync::push_pending(const Frame& f, uint8_t attempts) {
    if (st_.pending_cap == 0) return;
    if (pending_n_ == st_.pending_cap) {
        // Full: drop the oldest frame (the Kotlin list is unbounded).
        memmove(st_.pending, st_.pending + 1, (pending_n_ - 1) * sizeof(PendingFrame));
        --pending_n_;
        ++status_.queue_overflow;
    }
    st_.pending[pending_n_].frame = f;
    st_.pending[pending_n_].attempts = attempts;
    ++pending_n_;
}

Decision UploadSync::on_telemetry(const Station& s, const Frame& f, int64_t now_ms) {
    Decision d;
    const char* reason = nullptr;
    if (f.synthetic && !cfg_.allow_synthetic) reason = kReasonSyntheticFrame;
    if (!reason) reason = skip_reason(s, f, now_ms);
    int64_t key = 0;
    if (!reason) {
        key = upload_dedup_key(f);
        const DedupSlot* slot = dedup_find(telemetry_endpoint(f.type), f.serial);
        if (slot && slot->key == key) reason = kReasonDuplicateFrame;
    }
    // The drive runs after dedup, so its rate checks see about one frame a second.
    if (!reason && drive_) reason = drive_->reason_for(f, now_ms);
    if (!reason) {
        // A frame we would transmit advances the dedup key and the drive's
        // reference, before the (narrowing-only) client policy.
        dedup_set(telemetry_endpoint(f.type), f.serial, key);
        if (drive_) drive_->record_admitted(f, now_ms);
    }
    if (!reason && !can_transmit(f.type)) reason = kReasonClientPolicyBlocked;
    d.reason = reason;
    d.dedup_key = key;
    if (reason) {
        ++status_.skipped;
        return d;
    }
    ++status_.admitted;
    push_pending(f, 0);
    return d;
}

bool UploadSync::replace_pending(const Frame& f) {
    for (size_t i = pending_n_; i-- > 0;) {
        Frame& p = st_.pending[i].frame;
        if (!same_group(p, f) || p.receiver == f.receiver || p.frame_counter != f.frame_counter ||
            p.sonde_utc_ms != f.sonde_utc_ms || p.lat_deg != f.lat_deg || p.lon_deg != f.lon_deg ||
            p.alt_m != f.alt_m) {
            continue;
        }
        p = f;  // the retry count stays with the slot
        return true;
    }
    return false;
}

bool UploadSync::held(Endpoint e, int64_t now_ms) const {
    const int i = static_cast<int>(e);
    return throttle_until_[i] > now_ms || retry_until_[i] > now_ms;
}

bool UploadSync::any_throttled(int64_t now_ms) const {
    for (int e = 0; e < kEndpointCount; ++e) {
        if (throttle_until_[e] > now_ms) return true;
    }
    return false;
}

// SondeHubClient.canTransmit: each destination has its own narrowing policy.
bool UploadSync::can_transmit(SondeType t) const {
    if (static_cast<uint8_t>(t) >= kSondeTypeCount) return false;
    const uint32_t mask = is_amateur(t) ? (cfg_.transmittable_amateur & transmittable_amateur_mask())
                                        : (cfg_.transmittable & transmittable_mask());
    return (mask & type_bit(t)) != 0;
}

Endpoint UploadSync::inflight_endpoint() const {
    return inflight_n_ ? telemetry_endpoint(st_.inflight[0].frame.type) : Endpoint::Sondes;
}

// The leading in-flight frames that share the first frame's destination.
size_t UploadSync::head_count() const {
    if (!inflight_n_) return 0;
    const Endpoint e = telemetry_endpoint(st_.inflight[0].frame.type);
    size_t n = 1;
    while (n < inflight_n_ && telemetry_endpoint(st_.inflight[n].frame.type) == e) ++n;
    return n;
}

void UploadSync::drop_head(size_t head) {
    if (head >= inflight_n_) {
        inflight_n_ = 0;
        return;
    }
    memmove(st_.inflight, st_.inflight + head, (inflight_n_ - head) * sizeof(PendingFrame));
    inflight_n_ -= head;
}

size_t UploadSync::begin_flush(int64_t now_ms) {
    if (inflight_n_) return inflight_n_;
    // Expire first, even while throttled, so nothing old is ever replayed.
    size_t w = 0;
    for (size_t i = 0; i < pending_n_; ++i) {
        if (is_recent_observation(st_.pending[i].frame.rx_utc_ms, now_ms)) {
            if (w != i) st_.pending[w] = st_.pending[i];
            ++w;
        } else {
            ++status_.expired;
        }
    }
    pending_n_ = w;
    if (pending_n_ == 0) return 0;

    // Group by (type, serial) in first-appearance order; each group is ready
    // or held as a whole. Ready groups move to the in-flight batch; held
    // groups are compacted back (grouped, as the Kotlin re-adds them).
    bool ready_any = false;
    // The destination of the first ready group: its request goes first.
    Endpoint first_ready = Endpoint::Sondes;
    size_t ready_n = 0;
    size_t held_n = 0;
    // Pass 1: count ready frames to know whether anything moves.
    for (size_t i = 0; i < pending_n_; ++i) {
        bool first = true;
        for (size_t j = 0; j < i; ++j) {
            if (same_group(st_.pending[j].frame, st_.pending[i].frame)) {
                first = false;
                break;
            }
        }
        if (!first) continue;
        size_t count = 0;
        bool above = false;
        for (size_t j = i; j < pending_n_; ++j) {
            const Frame& g = st_.pending[j].frame;
            if (!same_group(g, st_.pending[i].frame)) continue;
            ++count;
            if (g.alt_m > kDfmAltTrapMeters) above = true;
        }
        const bool dfm = is_dfm_family(st_.pending[i].frame.type);
        const bool safe = !dfm || count >= static_cast<size_t>(kDfmMinFramesPerPut) || !above;
        const Endpoint endpoint = telemetry_endpoint(st_.pending[i].frame.type);
        if (!held(endpoint, now_ms) && safe) {
            ready_n += count;
            if (!ready_any) first_ready = endpoint;
            ready_any = true;
        } else {
            held_n += count;
        }
    }
    if (!ready_any) return 0;
    if (ready_n > st_.inflight_cap) return 0;  // cannot happen with equal capacities

    // Pass 2: move ready groups to in-flight and held groups to a compacted
    // pending, both in grouped order. The in-flight batch is ordered by
    // destination (the Kotlin sends batch.groupBy { endpoint }): first every
    // ready group of the first ready destination, then the other's. The held
    // frames are staged at the end of the in-flight array, which has room
    // for every pending frame.
    size_t in = 0;
    size_t hold = 0;
    PendingFrame* stage = st_.inflight + ready_n;  // held_n <= inflight_cap - ready_n
    if (ready_n + held_n > st_.inflight_cap) return 0;
    for (int pass = 0; pass < kEndpointCount; ++pass) {
        for (size_t i = 0; i < pending_n_; ++i) {
            bool first = true;
            for (size_t j = 0; j < i; ++j) {
                if (same_group(st_.pending[j].frame, st_.pending[i].frame)) {
                    first = false;
                    break;
                }
            }
            if (!first) continue;
            size_t count = 0;
            bool above = false;
            for (size_t j = i; j < pending_n_; ++j) {
                const Frame& g = st_.pending[j].frame;
                if (!same_group(g, st_.pending[i].frame)) continue;
                ++count;
                if (g.alt_m > kDfmAltTrapMeters) above = true;
            }
            const bool dfm = is_dfm_family(st_.pending[i].frame.type);
            const bool safe = !dfm || count >= static_cast<size_t>(kDfmMinFramesPerPut) || !above;
            const Endpoint endpoint = telemetry_endpoint(st_.pending[i].frame.type);
            const bool ready = !held(endpoint, now_ms) && safe;
            // Ready groups: this pass's destination only. Held groups: once.
            if (ready ? (endpoint == first_ready) != (pass == 0) : pass != 0) continue;
            for (size_t j = i; j < pending_n_; ++j) {
                if (!same_group(st_.pending[j].frame, st_.pending[i].frame)) continue;
                if (ready) {
                    st_.inflight[in++] = st_.pending[j];
                } else {
                    stage[hold++] = st_.pending[j];
                }
            }
        }
    }
    for (size_t i = 0; i < hold; ++i) st_.pending[i] = stage[i];
    pending_n_ = hold;
    inflight_n_ = in;
    return inflight_n_;
}

bool UploadSync::keep_for_send(const Frame& f, int64_t now_ms) const {
    if (!can_transmit(f.type)) return false;
    if (f.synthetic && !cfg_.allow_synthetic) return false;
    return telemetry_upload_issue(f, now_ms) == Issue::None;
}

size_t UploadSync::write_batch(const Identity& id, const Station& s, const ReceiverFix* rx,
                               int64_t now_ms, Sink& out) {
    // One request holds one destination's frames: the leading run.
    const size_t head_n = head_count();
    if (!head_n) return 0;
    if (!s.upload_enabled || is_blank(s.callsign)) return 0;
    // Filter, then DFM safety per (type, serial) AFTER filtering: a group of
    // 11 that lost one frame to expiry is removed whole.
    size_t entries = 0;
    double pos[3];
    const double* rx_pos = nullptr;
    if (rx && is_recent_observation(rx->observed_ms, now_ms)) {
        pos[0] = rx->lat_deg;
        pos[1] = rx->lon_deg;
        pos[2] = rx->alt_m;
        rx_pos = pos;
    }
    for (size_t i = 0; i < head_n; ++i) {
        st_.inflight[i].send = keep_for_send(st_.inflight[i].frame, now_ms);
    }
    for (size_t i = 0; i < head_n; ++i) {
        if (!st_.inflight[i].send) continue;
        const Frame& head = st_.inflight[i].frame;
        bool first = true;
        for (size_t j = 0; j < i && first; ++j) {
            if (st_.inflight[j].send && same_group(st_.inflight[j].frame, head)) first = false;
        }
        if (!first) continue;
        size_t count = 0;
        bool above = false;
        for (size_t j = i; j < head_n; ++j) {
            const Frame& g = st_.inflight[j].frame;
            if (!st_.inflight[j].send || !same_group(g, head)) continue;
            ++count;
            if (g.alt_m > kDfmAltTrapMeters) above = true;
        }
        if (is_dfm_family(head.type) && count < static_cast<size_t>(kDfmMinFramesPerPut) && above) {
            continue;
        }
        for (size_t j = i; j < head_n; ++j) {
            const Frame& g = st_.inflight[j].frame;
            if (!st_.inflight[j].send || !same_group(g, head)) continue;
            out.put_char(entries == 0 ? '[' : ',');
            build_telemetry_entry(id, s, g, rx_pos, now_ms, out);
            ++entries;
        }
    }
    if (entries) {
        out.put_char(']');
        ++status_.requests;
    }
    return entries;
}

void UploadSync::set_error(const char* msg) {
    status_.has_error = msg != nullptr;
    set_text(status_.last_error, msg ? msg : "");
}

void UploadSync::requeue_fresh(size_t head, int64_t now_ms, bool count_attempt) {
    // Fresh frames of the failed request go back AHEAD of newer frames (and
    // ahead of an earlier request's frames requeued in this flush). The
    // other destination's frames stay in flight behind them.
    PendingFrame* const rest = st_.inflight + head;
    const size_t rest_n = inflight_n_ - head;
    size_t fresh = 0;
    for (size_t i = 0; i < head; ++i) {
        PendingFrame pf = st_.inflight[i];
        if (!is_recent_observation(pf.frame.rx_utc_ms, now_ms)) {
            ++status_.expired;
            continue;
        }
        if (count_attempt) {
            if (pf.attempts >= cfg_.max_retries) {
                ++status_.retry_exhausted;
                continue;
            }
            ++pf.attempts;
        }
        st_.inflight[fresh++] = pf;
    }
    if (!fresh) {
        drop_head(head);
        return;
    }
    size_t keep_tail = pending_n_;
    if (fresh + keep_tail > st_.pending_cap) {
        // Overflow: the oldest frames (the head of the requeued batch) go first.
        const size_t over = fresh + keep_tail - st_.pending_cap;
        const size_t drop_fresh = over < fresh ? over : fresh;
        memmove(st_.inflight, st_.inflight + drop_fresh, (fresh - drop_fresh) * sizeof(PendingFrame));
        fresh -= drop_fresh;
        status_.queue_overflow += static_cast<uint32_t>(drop_fresh);
        if (fresh + keep_tail > st_.pending_cap) {
            const size_t drop_old = fresh + keep_tail - st_.pending_cap;
            memmove(st_.pending, st_.pending + drop_old, (keep_tail - drop_old) * sizeof(PendingFrame));
            keep_tail -= drop_old;
            status_.queue_overflow += static_cast<uint32_t>(drop_old);
        }
    }
    memmove(st_.pending + fresh, st_.pending, keep_tail * sizeof(PendingFrame));
    memcpy(st_.pending, st_.inflight, fresh * sizeof(PendingFrame));
    pending_n_ = fresh + keep_tail;
    memmove(st_.inflight, rest, rest_n * sizeof(PendingFrame));
    inflight_n_ = rest_n;
}

void UploadSync::complete(const Outcome& o, int64_t now_ms) {
    const size_t head = head_count();
    const int e = static_cast<int>(inflight_endpoint());
    switch (o.kind) {
        case Outcome::Kind::Success:
            status_.telemetry_uploaded += o.count;
            status_.last_attempt_ms = now_ms;
            status_.last_success_ms = now_ms;
            set_error(nullptr);
            status_.throttled = any_throttled(now_ms);
            drop_head(head);
            consecutive_failures_[e] = 0;
            retry_until_[e] = 0;
            break;
        case Outcome::Kind::Accepted:
            // Terminal for this bundle: entries may have been stored; never resend.
            status_.last_attempt_ms = now_ms;
            set_error(o.message);
            status_.throttled = any_throttled(now_ms);
            ++status_.accepted_with_issues;
            drop_head(head);
            consecutive_failures_[e] = 0;
            retry_until_[e] = 0;
            break;
        case Outcome::Kind::Throttled:
            throttle_until_[e] = detail::wadd(now_ms, o.retry_after_ms);
            status_.throttled = true;
            set_error("rate-limited");
            requeue_fresh(head, now_ms, false);
            break;
        case Outcome::Kind::Error: {
            status_.last_attempt_ms = now_ms;
            set_error(o.message);
            if (cfg_.retry == RetryPolicy::PhoneParity) {
                requeue_fresh(head, now_ms, false);
                break;
            }
            const bool retryable = o.code == 0 || (o.code >= 500 && o.code <= 599);
            if (!retryable) {
                // 4xx (and anything else that is not a server/transport
                // failure): the request itself is wrong; resending cannot help.
                status_.rejected += static_cast<uint32_t>(head);
                drop_head(head);
                break;
            }
            ++consecutive_failures_[e];
            int64_t backoff = cfg_.retry_backoff_base_ms;
            for (int i = 1; i < consecutive_failures_[e] && backoff < cfg_.retry_backoff_cap_ms; ++i) {
                backoff *= 2;
            }
            if (backoff > cfg_.retry_backoff_cap_ms) backoff = cfg_.retry_backoff_cap_ms;
            retry_until_[e] = detail::wadd(now_ms, backoff);
            requeue_fresh(head, now_ms, true);
            break;
        }
        case Outcome::Kind::Skipped:
            drop_head(head);
            break;
    }
}

}  // namespace sonde_app::sondehub
