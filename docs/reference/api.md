# API reference, by header

The types, functions and contract constants a caller uses, per header under
`include/sonde_app/`, in declaration order. It is for someone writing code
against the library; the comments in the headers are the contract and say
more than this page. Times are Unix milliseconds (UTC) unless a name says
otherwise. Private members are left out.

## `sonde_app/sondehub.h` (namespace `sonde_app::sondehub`)

### Types of sonde and destinations

| Name | What it is |
|---|---|
| `SondeType` | enum of 25 types (`kSondeTypeCount`), `Unknown` to `OPENSTRATOKIT` |
| `type_name()` | the enum name (`"RS41"`, `"HORUS_V3"`); `"Unknown"` when out of range |
| `type_from_name()` | inverse of `type_name()`; false for an unknown name |
| `type_from_libsonde()` | libsonde's `sonde_type` value to `SondeType`; `Unknown` for anything not mapped |
| `type_bit()` | the bit of a type in a policy mask |
| `is_horus()` | `HORUS_V1`, `HORUS_V2` or `HORUS_V3` |
| `is_amateur()` | Horus or openSTRATOkit RTTY |
| `is_dfm_family()` | `DFM`, `DFM06`, `DFM09`, `DFM17`: the types subject to the 11-frame hold |
| `frame_is_gps_seconds()` | DFM family, `M10`, `M20`: `frame` and the dedup key are GPS-epoch seconds |
| `uploadable_type()` | a genuine radiosonde type |
| `transmittable_mask()` | mask of the radiosonde types that are sent; a client policy may only narrow it |
| `transmittable_amateur_mask()` | mask of the Amateur types that are sent |
| `Endpoint` | `Sondes` or `Amateur` (`kEndpointCount` = 2); a request never mixes them |
| `telemetry_endpoint()` | the endpoint of a type |
| `endpoint_name()` | `"sondes"` or `"amateur"` |
| `amateur_modulation()` | `"Horus Binary"` or `"RTTY"`; `nullptr` for every other type |
| `manufacturer()`, `type_tag()` | the manufacturer and type strings an entry carries |
| `short_name()` | short display name (`"DFM17"`, `"iMet-1"`) |

### Constants

| Name | Value | Meaning |
|---|---|---|
| `kMaxLiveUploadAgeMs` | 120000 | oldest receive time that is still sent (inclusive) |
| `kMaxObservationLeadMs` | 5000 | how far a receive or observation time may lead the clock |
| `kMaxSondeClockLeadMs`, `kMaxSondeClockLagMs` | 25000, 30000 | sonde time ahead of, behind the receive time |
| `kGpsEpochUnixSeconds` | 315964800 | GPS epoch in Unix seconds |
| `kDfmMinFramesPerPut`, `kDfmAltTrapMeters` | 11, 2500.0 | the DFM hold: group size and altitude |
| `kMinSatsToSend` | 4 | a radiosonde entry omits `sats` below this |
| `kMinRttySatellites` | 4 | satellites an RTTY sentence must report |
| `kBatchWindowMs` | 15000 | flush interval |
| `kSoftwareNameP4`, `kSoftwareNamePhones` | `"SondeFox-P4"`, `"SondeFox"` | the SondeFox receivers' own software names |
| `kListenerContactEmail` | `"none@none.com"` | sent when the contact e-mail is blank |
| `kDefaultAntenna`, `kDefaultRadio`, `kRadioCc1101` | strings | `defaults_p4()` station strings; `uploader_radio` of a `Receiver::Cc1101` entry |
| `kSerialMax`, `kAmateurSourceMax`, `kSubtypeMax` | 24, 256, 16 | sizes of `Frame::serial`, `source`, `subtype` |
| `kReceiverCount` | 2 | number of `Receiver` values |
| `kCallsignMax`, `kRadioMax`, `kAntennaMax`, `kEmailMax` | 32, 48, 48, 64 | sizes of the `Station` strings |
| `kVersionMax`, `kSoftwareNameMax` | 24, 24 | sizes of the `Identity` strings |
| `kFmt7Max`, `kIsoMax`, `kHttpDateMax` | 340, 32, 40 | buffer sizes for `fmt7()`, `iso_utc()`, `http_date()` |

Skip reasons (`extern const char[]`): `kReasonCrcFailed`,
`kReasonNonSondeType`, `kReasonBlankSerial`, `kReasonSerialUnconfirmed`,
`kReasonInvalidNetworkSerial`, `kReasonNoGpsFix`, `kReasonPositionEpochTorn`,
`kReasonNoReceiveTime`, `kReasonFutureReceiveTime`,
`kReasonStaleReceiveTime`, `kReasonNoSondeTime`, `kReasonUploadDisabled`,
`kReasonBlankCallsign`, `kReasonDuplicateFrame`,
`kReasonClientPolicyBlocked`, `kReasonSyntheticFrame`. Each holds its name
in lower snake case without the prefix (`"crc_failed"`).

### Input

| Name | What it is |
|---|---|
| `Receiver` | `Station` (the station's own radio) or `Cc1101` |
| `receiver_name()` | `"station"`, `"cc1101"`; `"?"` when out of range |
| `Frame` | one decoded frame as the uploader sees it; NaN marks a float or double never decoded, `sats` -1 likewise |
| `set_amateur_source_hex()` | stores the original packet or sentence of an Amateur frame from hex; false leaves the frame without a source |
| `set_amateur_fields()` | fills the Amateur half of a `Frame` from libsonde's `payload_callsign`, `payload_id`, `baud_rate`, `raw_frame_hex` |
| `amateur_payload_callsign()` | the payload callsign that may be sent, or false |
| `set_text()` | copies a string into a fixed field, truncating at capacity less one |
| `ReceiverFix` | the receiver's own position and `observed_ms` (0 never uploads) |
| `ListenerSource` | `Gps` or `Manual` |
| `Station` | the upload settings: three toggles, callsign, radio, antenna, contact e-mail, listener source, manual coordinates; everything off by default |
| `defaults_p4()` | the device defaults: toggles off, blank callsign, `kDefaultRadio`, `kDefaultAntenna`, manual coordinates NaN |
| `entry_radio()`, `entry_antenna()` | `uploader_radio` and `uploader_antenna` of an entry decoded by a given `Receiver` |
| `callsign_valid()` | non-blank printable ASCII that fits the field |
| `set_upload_enabled()` | sets `upload_enabled`; refuses while the callsign is invalid |
| `enforce_callsign_rule()` | switches every upload toggle off when the callsign is invalid |
| `Identity` | `software_name` and `software_version` |
| `make_identity_p4()` | `Identity{"SondeFox-P4", version}`; false unless `version` is a release semver |
| `semver_valid()` | `MAJOR.MINOR.PATCH`, decimal, no suffix |
| `semver_from_describe()` | the semver of a string that is exactly a `tdp4-vX.Y.Z` tag; false otherwise |

### The gate

| Name | What it is |
|---|---|
| `Issue` | `None`, `CrcFailed`, `NonSondeType`, `BlankSerial`, `SerialUnconfirmed`, `InvalidNetworkSerial`, `NoGpsFix`, `PositionEpochTorn`, `NoReceiveTime`, `FutureReceiveTime`, `StaleReceiveTime`, `NoSondeTime` |
| `telemetry_upload_issue()` | the frame-quality gate at a given clock; first failing check |
| `issue_reason()` | the reason string of an `Issue`; `nullptr` for `None` |
| `skip_reason()` | frame quality, then `upload_enabled`, then the callsign; `nullptr` when the frame may proceed |
| `is_plausible_sonde_time()` | sonde time above 0 and receive minus sonde within -25 s to +30 s |
| `is_recent_observation()` | above 0, at most 5 s ahead of the clock, at most 120 s old |
| `gps_frame_seconds()` | GPS-epoch seconds of a time, rounded half up |
| `upload_dedup_key()` | GPS-epoch seconds for the DFM family, M10 and M20; the frame counter otherwise |
| `position_valid()` | finite, in range, not exactly (0, 0) |
| `is_blank()` | empty or whitespace only, over UTF-8 |
| `network_serial()` | the serial as sent; false when the type has none |

### Output

| Name | What it is |
|---|---|
| `Sink` | byte sink interface: `write()`, `put()`, `put_char()` |
| `BufferSink` | writes into a caller buffer, always NUL-terminated: `size()`, `overflow()`, `c_str()`, `clear()` |
| `CountingSink` | counts bytes: `count()` |
| `fmt7()` | a double with up to seven decimals, trailing zeros trimmed; non-finite gives `"0"` |
| `iso_utc()` | `2025-06-27T04:53:20Z`, with `.mmm` only when the millisecond is not zero |
| `http_date()` | RFC 1123 `Date` header value |
| `json_string()` | a JSON string literal with quotes; controls below U+0020 escaped |
| `build_telemetry_entry()` | one telemetry entry; the Amateur schema for an Amateur type |
| `build_listener_entry()` | the listener document; false without a valid position and finite altitude |
| `listener_upload_allowed()` | a toggle on, callsign set, valid position, finite altitude, recent observation |

## `sonde_app/sondehub_queue.h` (namespace `sonde_app::sondehub`)

| Name | What it is |
|---|---|
| `RetryPolicy` | `PhoneParity` (requeue every failure while fresh) or `SondeHubApi` (the default) |
| `QueueConfig` | `retry`, `max_retries` (5), `retry_backoff_base_ms` (15000), `retry_backoff_cap_ms` (60000), `transmittable` (all bits), `transmittable_amateur` (0), `allow_synthetic` (false) |
| `UploadStatus` | last attempt and success, `has_error` and `last_error`, `telemetry_uploaded`, `throttled`, and the counters `admitted`, `skipped`, `requests`, `queue_overflow`, `expired`, `retry_exhausted`, `rejected`, `accepted_with_issues` |
| `Decision` | `reason` (`nullptr` = admitted and queued) and `dedup_key` |
| `UploadSync` | the queue; one owning task; constructed through `StaticUploadSync` |
| `UploadSync::PendingFrame`, `DedupSlot`, `Storage` | element types and the storage handed to `init()` |
| `init()` | binds storage, the plausibility filter and the configuration |
| `on_telemetry()` | admission of one frame; returns a `Decision` |
| `replace_pending()` | replaces the pending copy of a frame by a better copy from another receiver; false when none is pending |
| `begin_flush()` | expires, groups, applies the holds; returns the number of frames in flight |
| `inflight_endpoint()` | the destination of the next request |
| `write_batch()` | writes `[entry,...]` for that destination after the send-time re-check; returns the number of entries |
| `complete()` | applies an `Outcome` to the frames `write_batch()` addressed |
| `pending_count()`, `inflight_count()` | queue sizes |
| `status()` | the `UploadStatus` |
| `held()` | true while an endpoint is held by a 429 or a retry backoff |
| `throttle_until_ms()`, `retry_until_ms()` | end of those holds, per endpoint |
| `config()` | the `QueueConfig` in use |
| `clear()` | drops frames, dedup keys, filter state and backoffs; keeps the counters |
| `StaticUploadSync<QueueCap, DriveCap, DedupCap>` | owns its storage; defaults 1024, 16, 32; `drive()` gives the filter |

## `sonde_app/sondehub_http.h` (namespace `sonde_app::sondehub`)

| Name | What it is |
|---|---|
| `kPathTelemetry`, `kPathAmateurTelemetry`, `kPathListeners` | `"/sondes/telemetry"`, `"/amateur/telemetry"`, `"/listeners"` |
| `telemetry_path()` | the telemetry path of an `Endpoint` |
| `kProductionHost`, `kProductionBaseUrl` | `"api.v2.sondehub.org"`, `"https://api.v2.sondehub.org"` |
| `kDefaultRetryAfterMs` | 30000: hold after a 429 without a usable `Retry-After` |
| `kMaxResponseBodyBytes` | 65536: a longer 202 body is not read |
| `kConnectTimeoutMs`, `kTotalTimeoutMs` | 10000, 15000: timeouts for the host's client; the library applies none |
| `kOutcomeMessageMax` | 600: size of `Outcome::message` |
| `Outcome` | `kind` (`Skipped`, `Success`, `Accepted`, `Throttled`, `Error`), `code`, `count`, `retry_after_ms`, `message` |
| `outcome_skipped()`, `outcome_success()` | ready-made outcomes |
| `map_http_response()` | status, `Retry-After`, body to `Outcome`: 202 `Accepted`, 429 `Throttled`, other 2xx `Success`, the rest `Error` |
| `map_transport_error()` | `Error` with code 0 for a request that got no status |
| `parse_kotlin_long()` | decimal integer with optional sign; false otherwise |
| `accepted_with_issues_message()` | the bounded 202 text: `"HTTP 202: "` and up to four distinct messages; never reads `payload` |
| `user_agent()` | `"<software_name>/<version> (<platform>)"` |
| `kUrlHostMax`, `kUrlPathMax` | 64, 64: sizes of the `UrlParts` strings |
| `UrlParts` | `https`, `host`, `port`, `base_path` of a checked base URL |
| `UrlPolicy` | `allow_insecure_dev` (false) and `insecure_host` (`nullptr`) |
| `UrlVerdict` | `Ok`, `Malformed`, `BadScheme`, `InsecureDisabled`, `InsecureToSondeHub`, `InsecureHostMismatch` |
| `check_base_url()` | parses a base URL and applies the policy |
| `url_verdict_name()` | a name for a verdict |
| `is_sondehub_host()` | true for `sondehub.org` and any subdomain, case-insensitive |

## `sonde_app/improbability.h` (namespace `sonde_app::sondehub`)

| Name | What it is |
|---|---|
| `DriveConfig` | bounds: `max_horizontal_speed_mps` (200), `max_vertical_speed_mps` (300), `max_vert_rate_mps` (300), `max_ground_speed_mps` (200), `max_lapse_k_per_km` (12), `temp_drift_k_per_s` (0.1), `temp_margin_k` (8), `max_gap_sec` (30), `resume_gap_sec` (300), `resume_jump_m` (40000), `max_stale_sec` (12) |
| `kReasonImplausibleAltitude`, `kReasonImplausiblePosition`, `kReasonImplausibleSpeed`, `kReasonImplausibleTemperature`, `kReasonStalePosition`, `kReasonStaleAltitude`, `kReasonSerialResumedUnverified` | reason strings, named like the skip reasons |
| `ImprobabilityDrive` | the plausibility filter over a caller-supplied table; one owning task |
| `ImprobabilityDrive::Sample`, `Entry` | table element types |
| `reason_for()` | why a frame is too improbable to upload, or `nullptr`; does not advance the reference |
| `record_admitted()` | adopts a frame as the reference of its identity |
| `reset()` | forgets every identity |
| `capacity()`, `size()`, `evictions()` | table size, entries in use, identities evicted |
| `StaticImprobabilityDrive<N>` | owns a table of `N` entries (default 16) |
| `drive_haversine_m()` | the distance the filter computes (sphere of 6,371,000 m) |

## `sonde_app/listener.h` (namespace `sonde_app::sondehub`)

| Name | What it is |
|---|---|
| `StationPositionUploader` | decides when to PUT the listener document; one owning task |
| `StationPositionUploader::Config` | `min_trigger_interval_ms` (30000), `chase_interval_ms` (30000), `callsign_settle_ms` (5000), `move_threshold_m` (30.48), `fixed_refresh_ms` (0 = off) |
| `StationPositionUploader::Send` | position, `mobile` and `observed_ms` of a document to send |
| `on_sonde_seen()` | reports a decoded serial; genuine radiosonde types only |
| `tick()` | one trigger evaluation; true and a filled `Send` when a PUT is due |
| `on_result()` | the `Outcome` of that PUT; call before the next `tick()` |
| `reset()` | returns to the initial state |
| `kSeenMax` | 64: serials remembered, oldest forgotten |

## Smaller headers

| Header, namespace | Names |
|---|---|
| `sonde_app/gzip.h`, `sonde_app::sondehub` | `Deflater` (`begin()`, `feed()`, `finish()`): raw-deflate encoder interface. `StoredDeflater`, `StaticStoredDeflater<BlockCap>` (default 4096, at most 65535): stored blocks. `GzipWriter`: a `Sink` writing one gzip member; `begin()`, `write()`, `finish()`, `ok()`, `crc32()`, `input_size()` |
| `sonde_app/crc32.h`, `sonde_app` | `crc32_ieee()` one-shot; `crc32_ieee_update()` incremental, starting from 0 |
| `sonde_app/nmea.h`, `sonde_app::nmea` | `Talker`, `SentenceBit` (`kGGA`, `kRMC`, `kGSA`, `kVTG`, `kGSV`), `Fix` (`total_in_view()`), `Stats`, `Parser` (`feed()`, `feed_byte()`, `parse_sentence()`, `fix()`, `stats()`, `reset()`, `invalidate()`; `kMaxLine` = 120), `talker_from()`, `days_from_civil()` |
| `sonde_app/geo.h`, `sonde_app::geo` | constants `kEarthRadiusM` (6371000.0), `kWgs84A`, `kWgs84InvF`; `to_radians()`, `to_degrees()`, `position_valid()`, `distance_m()`, `bearing_deg()`, `normalize180()`, `normalize360()`, `normalize_lon()`, `relative_bearing_deg()`, `LatLon`, `destination()`, `LandingEstimate`, `predict_landing_linear()`, `Ecef`, `Enu`, `geodetic_to_ecef()`, `ecef_to_geodetic()`, `enu_offset()`, `LookAngles`, `look_angles()`, `elevation_deg_spherical()`, `radio_horizon_m()`, `vincenty_distance_m()` (NaN when it does not converge), `LocalProjection` (`set_origin()`, `origin_lat()`, `origin_lon()`, `project()`, `projectf()`, `unproject()`) |
