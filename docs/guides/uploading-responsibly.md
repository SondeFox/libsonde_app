# Upload to SondeHub responsibly

How to make a receiver built on libsonde upload to SondeHub with this
library without putting wrong data into a shared database. It is for the
author of new uploader software and assumes the build from the
[README](../../README.md).

## 1. What SondeHub asks of new uploader software

SondeHub blocks new uploader software by default. Its operators ask
developers to contact them and to have each radiosonde type checked before
uploads are allowed:
<https://github.com/projecthorus/sondehub-infra/wiki/Sonde-Telemetry-Validation>.

## 2. Use your own software name and version

Every entry and the `User-Agent` carry an `Identity`. `kSoftwareNameP4`,
`kSoftwareNamePhones`, `make_identity_p4()` and `defaults_p4()` are the
SondeFox receivers' own; `semver_from_describe()` reads their release tags.
Fill the struct yourself (both fields hold 23 bytes, `kSoftwareNameMax` and
`kVersionMax` less the terminator):

```cpp
sonde_app::sondehub::Identity id;
sonde_app::sondehub::set_text(id.software_name, "my-receiver");
sonde_app::sondehub::set_text(id.software_version, "0.0.1");
```

## 3. Develop against the stand-in server, never against the service

Send requests to [the stand-in server](stand-in-server.md) until every gate
below behaves as intended. Pass the configured base URL through
`check_base_url()` and connect only when it returns `UrlVerdict::Ok` (the
fragments from here on assume `using namespace sonde_app::sondehub;`):

```cpp
UrlPolicy policy;
policy.allow_insecure_dev = true;      // development builds only
policy.insecure_host = "127.0.0.1";    // the stand-in server and nothing else
UrlParts url;
const UrlVerdict verdict = check_base_url("http://127.0.0.1:8080", policy, &url);
```

A default `UrlPolicy` refuses every `http://` URL (`InsecureDisabled`). With
the flag set, plain HTTP is accepted only for the one host named in
`insecure_host` (`InsecureHostMismatch` otherwise), and never for
`sondehub.org` or a subdomain of it (`InsecureToSondeHub`), whatever the
policy says. `https://` URLs pass for any host. The library opens no
connection, so the policy holds only if the host code obeys the verdict.
Start the stand-in server with `--expect-software my-receiver`: it then
accepts only that name and answers an entry under another with a 202.
Without the option it accepts any name.

## 4. Feed decoded frames and let the gates decide

Copy each decoded `sonde_telemetry` (libsonde's `sonde.h`) into a `Frame`
and give it to the queue. `rx_utc_ms` is the host's UTC clock at decode.

<!-- include: examples/feed_from_libsonde.cpp -->
```cpp
Decision feed(UploadSync& queue, const Station& station, const sonde_telemetry& t,
              int64_t now_ms, bool off_the_air) {
    Frame f;
    f.type = type_from_libsonde(static_cast<uint8_t>(t.type));
    set_text(f.serial, t.serial);
    set_text(f.subtype, t.subtype);
    f.crc_ok = t.crc_ok;
    f.serial_confirmed = t.serial_confirmed;
    f.position_epoch_complete = t.position_epoch_complete;
    f.sonde_utc_ms = t.timestamp_utc_ms;
    f.rx_utc_ms = now_ms;
    f.synthetic = !off_the_air;      // a replayed or generated frame is not an observation
    f.lat_deg = t.latitude_deg;  f.lon_deg = t.longitude_deg;  f.alt_m = t.altitude_meters;
    f.speed_mps = t.speed_mps;  f.heading_deg = t.heading_deg;  f.climb_mps = t.climb_rate_mps;
    f.temp_c = t.temperature_c;  f.humidity_pct = t.humidity_pct;
    f.pressure_hpa = t.pressure_hpa;  f.battery_v = t.battery_v;
    f.sats = t.sats;  f.frame_counter = t.frame_counter;  f.snr_db = t.snr_db;
    f.freq_hz = static_cast<int64_t>(t.frequency_hz);
    if (is_amateur(f.type)) {
        set_amateur_fields(&f, t.payload_callsign, t.payload_id, t.baud_rate, t.raw_frame_hex);
    }
    return queue.on_telemetry(station, f, now_ms);   // reason == nullptr: queued
}
```

That is [`examples/feed_from_libsonde.cpp`](../../examples/feed_from_libsonde.cpp),
which the build compiles against both libraries' headers.

`f.synthetic` must be true for every frame that did not come off the air
just now: a recorded IQ or audio file, `sonde_replay`, a signal generator, a
unit test. The library cannot tell; this flag is how you tell it, and the queue
then refuses the frame (`synthetic_frame`) unless
`QueueConfig::allow_synthetic` is set, which is for runs against the stand-in
server only.

`Decision::reason` names the gate that refused the frame. Do not bypass a
gate to see data arrive; the reasoning is in
[../explanation/gates.md](../explanation/gates.md). `on_telemetry()` applies
the synthetic check, the admission gate (rows two to five, then the opt-in),
de-duplication, the plausibility filter and the client policy, in that order.

| Gate | Reason strings | Why it exists |
|---|---|---|
| Synthetic source | `synthetic_frame` | a replayed or synthesised frame is not an observation (`QueueConfig::allow_synthetic` is off) |
| Admission gate: `telemetry_upload_issue()` | `crc_failed`, `non_sonde_type`, `blank_serial`, `invalid_network_serial`, `no_gps_fix`, `no_sonde_time` | only a checksum-clean frame of an uploadable type with an identity, a valid position and a sonde time within -25 s to +30 s of the receive time is a record worth sharing |
| `serial_confirmed` | `serial_unconfirmed` | libsonde's `sonde.h`: a wrong serial pollutes a shared record |
| `position_epoch_complete` | `position_epoch_torn` | the position and the time must belong to one fix; DFM spreads one fix over several frames |
| Age of live data | `no_receive_time`, `future_receive_time`, `stale_receive_time` | only frames received at most 120 s ago (`kMaxLiveUploadAgeMs`) and at most 5 s ahead of the clock are sent |
| Opt-in | `upload_disabled`, `blank_callsign` | the station owner switched upload on and named the station; `set_upload_enabled()` refuses without a valid callsign |
| De-duplication | `duplicate_frame` | the key (`upload_dedup_key()`) equals that of the last admitted frame of this serial |
| Plausibility filter | `implausible_altitude`, `implausible_position`, `implausible_speed`, `implausible_temperature`, `stale_position`, `stale_altitude`, `serial_resumed_unverified` | a frame describing a sonde that could not exist; a DFM frame has no CRC |
| Client policy | `client_policy_blocked` | `QueueConfig::transmittable` can only narrow the set of types; Amateur types are off until `transmittable_amateur` is set |

Queued frames are checked again. `begin_flush()` drops what has aged past
120 s, holds a DFM group of fewer than 11 frames (`kDfmMinFramesPerPut`)
while any of them is above 2500 m, and holds every group of an endpoint that
answered 429 until its `Retry-After` has passed. `write_batch()` repeats the
admission gate at send time and writes nothing when upload was switched off
in between.

The station position goes out in two ways. `write_batch()` embeds the
`ReceiverFix` as `uploader_position` only while the fix is recent.
`StationPositionUploader::tick()`, called every 10 s, says when to PUT the
listener document: first, after a move of 100 ft, every 30 s in chase mode,
and at most every 30 s for a new sonde or a changed setting; not within 5 s
of a callsign edit and not while a 429 hold lasts.

Both are published by SondeHub. To upload telemetry without saying where the
receiver stands, pass `nullptr` as the `ReceiverFix` to `write_batch()` and
leave `Station::listener_enabled` off. `Station::contact_email` goes into
the listener document; leave it blank (a placeholder is sent) unless the
operator wants to be contacted.

## 5. What the host provides

| The host brings | For |
|---|---|
| a socket and TLS | every request; the library builds bodies and reads results only |
| a UTC clock in Unix milliseconds | `now_ms` in every call and `Frame::rx_utc_ms`; the age gates are judged against it |
| a `Deflater` | the gzip body of a telemetry request; `StaticStoredDeflater` is a valid, uncompressed fallback |
| one task | `UploadSync`, `ImprobabilityDrive` and `StationPositionUploader` are not thread-safe |

Flush every 15 s (`kBatchWindowMs`): call `begin_flush()`, then, while
`inflight_count()` is above zero, stream `write_batch()` through a
`GzipWriter`, `PUT` the result to `telemetry_path(inflight_endpoint())` and
hand the answer to `complete()`. When `write_batch()` returns 0, send nothing
and call `complete(outcome_skipped(), now_ms)`. `run_live()` in
[`tools/sondehub_host_driver.cpp`](../../tools/sondehub_host_driver.cpp) is a
worked example. A telemetry request carries the gzip body, a `Date` header
from `http_date()`, a `User-Agent` from `user_agent()` and, as the host
driver sends them, `Content-Type: application/json` and
`Content-Encoding: gzip`. The listener document goes to `kPathListeners`
without gzip and without `Date`.

Map each answer with `map_http_response()`: the status, the raw
`Retry-After` value, and at most `kMaxResponseBodyBytes` of the body, with
`body_complete = false` when it was longer. When no status arrived, use
`map_transport_error()`. What `complete()` then does:

| Response | `Outcome::Kind` | Effect with the default `RetryPolicy::SondeHubApi` |
|---|---|---|
| 2xx other than 202 | `Success` | the frames leave the queue and are counted |
| 202 | `Accepted` | terminal, never resent; `message` holds the bounded issue text |
| 429 | `Throttled` | the endpoint is held for `Retry-After` (30 s when absent or unusable); fresh frames are requeued |
| 5xx, or no status (`map_transport_error()`) | `Error` | resent at most 5 times per frame after 15, 30, 60, 60 s, never beyond 120 s of age |
| 4xx other than 429, and any other status | `Error` | the batch is dropped, not resent |

Report the listener PUT the same way through
`StationPositionUploader::on_result()`.
