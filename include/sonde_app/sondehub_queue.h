// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin SondeHubSync
// (onTelemetry / flushBatch / requeueFresh) and SondeHubClient.uploadBatch,
// plus the SondeHub API retry guidance (40x: do not retry; 50x: retry up to 5
// times) as the device default. Phone-parity mode replays sync.tsv exported
// from the real Kotlin request for request.
//
// The upload queue, owned by ONE task (the device uplink task):
//
//   on_telemetry()  admission: skip_reason -> dedup (equality with the last
//                   admitted key per serial) -> ImprobabilityDrive -> client
//                   policy; admitted frames join the pending queue
//   every 15 s:
//   begin_flush()   expire (> 120 s, even while throttled), group by
//                   (type, serial), hold the groups of a throttled endpoint
//                   and DFM groups of < 11 frames with any frame above
//                   2500 m, move the ready frames into the in-flight batch
//   then, while inflight_count() > 0 (one request per destination):
//   inflight_endpoint()  where the next request goes (telemetry_path())
//   write_batch()   the socket-boundary re-check at send time, then the JSON
//                   array (stream it through GzipWriter)
//   complete()      apply the HTTP outcome to that request's frames: success
//                   counts, 202 is terminal, 429 backs off and requeues,
//                   errors per RetryPolicy
//
// Two destinations. Radiosondes go to
// /sondes/telemetry, Horus Binary and openSTRATOkit RTTY to
// /amateur/telemetry, never in one request. As in SondeHubSync, the dedup
// key, the 429 hold and (device policy) the retry backoff are kept per
// endpoint, and one flush makes up to two requests, in the order the
// destinations first appear in the queue. Amateur frames are admitted only
// when QueueConfig::transmittable_amateur asks for them, so a caller written
// for one destination (begin_flush, write_batch, complete, once) never has
// an Amateur frame in flight.
//
// Live data only: nothing older than 120 s is ever sent, so there is no
// persistent backlog. No allocation, no IDF.
#pragma once

#include "sonde_app/improbability.h"
#include "sonde_app/sondehub.h"
#include "sonde_app/sondehub_http.h"

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::sondehub {

enum class RetryPolicy : uint8_t {
    // SondeHubSync: every non-202/429 failure requeues until the frames leave
    // the 120 s live window (the phones; used to replay the Kotlin vectors).
    PhoneParity = 0,
    // The SondeHub API guidance (device default): 4xx other than 429 is
    // terminal (the batch is dropped); 5xx and transport failures retry at
    // most max_retries times per frame, with an exponential endpoint backoff,
    // and never beyond the 120 s window.
    SondeHubApi = 1,
};

struct QueueConfig {
    RetryPolicy retry = RetryPolicy::SondeHubApi;
    int max_retries = 5;                      // SondeHubApi: re-sends per frame
    int64_t retry_backoff_base_ms = 15000;    // 1st retry on the next 15 s flush
    int64_t retry_backoff_cap_ms = 60000;     // 15, 30, 60, 60 ... s
    // Client transmission policy, ANDed with transmittable_mask(): it can
    // only narrow the production set (client_policy_blocked).
    uint32_t transmittable = 0xFFFFFFFFu;
    // The Amateur half of that policy, ANDed with transmittable_amateur_mask().
    // Off by default: setting it is the caller's statement that it sends each
    // request to telemetry_path(inflight_endpoint()). The phones' value is
    // transmittable_amateur_mask() (every Amateur type).
    uint32_t transmittable_amateur = 0;
    // Synthetic (replay/synth) frames are refused unless explicitly allowed
    // (mock-server builds only; the device enforces the base-URL rule).
    bool allow_synthetic = false;
};

struct UploadStatus {
    int64_t last_attempt_ms = 0;
    int64_t last_success_ms = 0;
    bool has_error = false;
    char last_error[kOutcomeMessageMax] = {0};
    int64_t telemetry_uploaded = 0;
    bool throttled = false;
    // Counters (C++ only).
    uint32_t admitted = 0;
    uint32_t skipped = 0;
    uint32_t requests = 0;
    uint32_t queue_overflow = 0;     // oldest pending frame dropped for a new one
    uint32_t expired = 0;            // aged out of the 120 s window while queued
    uint32_t retry_exhausted = 0;    // SondeHubApi: dropped after max_retries
    uint32_t rejected = 0;           // SondeHubApi: frames dropped on a 4xx
    uint32_t accepted_with_issues = 0;  // 202 responses
};

struct Decision {
    const char* reason = nullptr;    // nullptr = admitted and queued
    int64_t dedup_key = 0;
};

class UploadSync {
public:
    struct PendingFrame {
        Frame frame{};
        uint8_t attempts = 0;        // sends that failed retryably (SondeHubApi)
        bool send = false;           // write_batch scratch: passed the send-time gate
    };
    struct DedupSlot {
        bool used = false;
        Endpoint endpoint = Endpoint::Sondes;   // the destination half of the key
        char serial[kSerialMax] = {0};
        int64_t key = 0;
        uint64_t touched = 0;
    };
    struct Storage {
        PendingFrame* pending = nullptr;
        size_t pending_cap = 0;
        PendingFrame* inflight = nullptr;
        size_t inflight_cap = 0;
        DedupSlot* dedup = nullptr;
        size_t dedup_cap = 0;
    };

    void init(const Storage& storage, ImprobabilityDrive* drive, const QueueConfig& cfg);

    Decision on_telemetry(const Station& s, const Frame& f, int64_t now_ms);

    // C++-only (two receivers on the T-Display-P4): `f` is a better
    // copy, from another receiver, of a frame already admitted. Replaces the
    // newest pending copy of exactly that frame (same type, serial, frame
    // counter, sonde time and position, another receiver), keeping its
    // retry count. False, changing nothing, when no pending copy matches (it
    // is in flight, sent, expired or was never admitted): the caller drops
    // `f`, so a frame is never sent twice. Not part of the Kotlin replay.
    bool replace_pending(const Frame& f);

    // Returns the number of frames in flight (0: nothing to send this tick).
    // Every in-flight frame must be completed before the next flush: loop
    // write_batch() / complete() while inflight_count() > 0.
    size_t begin_flush(int64_t now_ms);
    // The destination of the next write_batch() / complete() pair: that of
    // the first frame in flight (the in-flight batch is ordered by
    // destination). Endpoint::Sondes while nothing is in flight.
    Endpoint inflight_endpoint() const;
    // Writes "[entry,...]" for the in-flight frames of inflight_endpoint()
    // that still pass the gate at now_ms (DFM groups re-checked after
    // filtering). Returns the number of entries; 0 means send nothing and
    // complete(outcome_skipped()). `rx` (nullable) is embedded as
    // uploader_position only while recent.
    size_t write_batch(const Identity& id, const Station& s, const ReceiverFix* rx,
                       int64_t now_ms, Sink& out);
    // Applies the outcome to the frames write_batch() addressed. Frames for
    // the other destination stay in flight (inflight_count() > 0).
    void complete(const Outcome& o, int64_t now_ms);

    size_t pending_count() const { return pending_n_; }
    size_t inflight_count() const { return inflight_n_; }
    const UploadStatus& status() const { return status_; }
    // True while the endpoint is held by a 429 or (SondeHubApi) a retry
    // backoff. The one-argument forms are the radiosonde endpoint.
    bool held(Endpoint e, int64_t now_ms) const;
    bool held(int64_t now_ms) const { return held(Endpoint::Sondes, now_ms); }
    int64_t throttle_until_ms(Endpoint e = Endpoint::Sondes) const {
        return throttle_until_[static_cast<int>(e)];
    }
    int64_t retry_until_ms(Endpoint e = Endpoint::Sondes) const {
        return retry_until_[static_cast<int>(e)];
    }
    const QueueConfig& config() const { return cfg_; }
    // Drops every queued frame, the dedup keys, the drive state and backoffs;
    // keeps the status counters.
    void clear();

protected:
    UploadSync() = default;

private:
    DedupSlot* dedup_find(Endpoint endpoint, const char* serial);
    void dedup_set(Endpoint endpoint, const char* serial, int64_t key);
    void push_pending(const Frame& f, uint8_t attempts);
    void requeue_fresh(size_t head, int64_t now_ms, bool count_attempt);
    void drop_head(size_t head);
    size_t head_count() const;
    bool any_throttled(int64_t now_ms) const;
    bool can_transmit(SondeType t) const;
    void set_error(const char* msg);
    bool keep_for_send(const Frame& f, int64_t now_ms) const;

    Storage st_{};
    ImprobabilityDrive* drive_ = nullptr;
    QueueConfig cfg_{};
    size_t pending_n_ = 0;
    size_t inflight_n_ = 0;
    int64_t throttle_until_[kEndpointCount] = {0, 0};
    int64_t retry_until_[kEndpointCount] = {0, 0};
    int consecutive_failures_[kEndpointCount] = {0, 0};
    uint64_t clock_ = 0;
    UploadStatus status_{};
};

// Owns its storage. Memory: QueueCap x 2 x sizeof(PendingFrame) plus the
// drive; place it in PSRAM on the device (one per uplink task). A
// PendingFrame is about 480 B: a Frame carries the original of an Amateur
// frame.
template <size_t QueueCap = 1024, size_t DriveCap = 16, size_t DedupCap = 32>
class StaticUploadSync : public UploadSync {
public:
    explicit StaticUploadSync(const QueueConfig& cfg = QueueConfig{}) : drive_() {
        Storage s;
        s.pending = pending_;
        s.pending_cap = QueueCap;
        s.inflight = inflight_;
        s.inflight_cap = QueueCap;
        s.dedup = dedup_;
        s.dedup_cap = DedupCap;
        init(s, &drive_, cfg);
    }
    ImprobabilityDrive& drive() { return drive_; }

private:
    StaticImprobabilityDrive<DriveCap> drive_;
    PendingFrame pending_[QueueCap];
    PendingFrame inflight_[QueueCap];
    DedupSlot dedup_[DedupCap];
};

}  // namespace sonde_app::sondehub
