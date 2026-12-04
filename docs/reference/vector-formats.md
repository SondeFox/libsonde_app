# Golden vector formats

The line formats of the nine files in `testdata/golden/sondehub/*.tsv.gz` and
of `testdata/golden/app/geo_vectors.csv`, for someone reading a test failure
or writing another reader. The definition is the comment at the top of
[`tests/sondehub_vectors.h`](../../tests/sondehub_vectors.h). Which values in
the files are not synthetic is in [`PROVENANCE.md`](../../PROVENANCE.md).

## Common rules of the `.tsv.gz` files

Each file is one gzip member holding ASCII text with LF line ends. A line is
one record: tab-separated columns, the first a record letter. Lines that
start with `#` are comments; every file starts with three, the first being
`# SondeHub golden vectors v1:` and a title. `tools/gunzip.py` unpacks the
files into `build/sondehub_vectors/` when the tests run.

| Encoding | Form |
|---|---|
| bool | `0` or `1` |
| f64 | 16 hex digits: the IEEE-754 bit pattern of a double |
| f32 | 8 hex digits: the bit pattern of a float |
| long | decimal integer |
| text | UTF-8 with `%`, `~`, control characters, DEL and non-ASCII bytes as `%XX`; `~` alone is the empty string |

Three column groups recur:

| Group | Columns |
|---|---|
| FRAME (23) | type (the enum name, as `type_name()`), serial (text), subtype (text), crc, serial_confirmed, epoch_complete (bool), sonde_ms, rx_ms (long), lat, lon, alt, vel_h, heading, vel_v (f64), temp, hum, press, batt (f32), sats, frame counter, freq_hz (long), snr (f32), burst_timer (f64, or `-` when absent) |
| FRAMEX (29) | FRAME, then has_payload_id (bool), payload_id (long), has_payload_callsign (bool), payload_callsign (text), baud_rate (long, 0 = none), raw_frame_hex (text; not necessarily hex, empty = none) |
| STATION (11) | upload, listener, chase (bool), callsign, radio, antenna, email (text), source (`G` or `M`), manual_lat, manual_lon, manual_alt (f64) |

`now_ms` below is the clock handed to the call, a long.

## Records per file

The record counts were taken from the unpacked files with `grep -vc '^#'`.

| File (records) | Record | Columns after the letter | Replayed call |
|---|---|---|---|
| `format.tsv` (3407) | `F` | f64, expected text | `fmt7()` |
| | `I` | ms, expected text | `iso_utc()` |
| | `H` | ms, expected text | `http_date()` |
| | `S` | ms, expected seconds | `gps_frame_seconds()` |
| `payload.tsv` (1122) | `V` | software name, version | the `Identity` of the rows that follow |
| | `P` | STATION, rx_has (bool), rx_lat, rx_lon, rx_alt (f64), now_ms, FRAME, entry (text) | `build_telemetry_entry()` |
| | `L` | STATION, lat, lon, alt (f64), mobile (bool), document (text) | `build_listener_entry()` |
| `gates.tsv` (1336) | `G` | STATION, now_ms, FRAME, reason (`-` = admitted) | `skip_reason()` |
| `drive.tsv` (6151) | `N` | scenario name | a fresh `ImprobabilityDrive` |
| | `A` | FRAME | `record_admitted()` |
| | `R` | FRAME, reason | `reason_for()` only |
| | `X` | FRAME, reason | `reason_for()`, then `record_admitted()` when it passed |
| `response.tsv` (70) | `R` | status, drop (`drop` or `-`), retry_after (text or `-`), body (text), kind, value, message (text or `-`) | `map_http_response()`, or `map_transport_error()` for a drop |
| `sync.tsv` (3145) | `N` | scenario name, client policy (`*`, `none` or a comma list of type names) | a fresh `UploadSync` in `PhoneParity` |
| | `C` | STATION | the station settings from here on |
| | `U` | has (bool), lat, lon, alt (f64), observed_ms | the `ReceiverFix` from here on |
| | `T` | now_ms, FRAME, reason (`-` = admitted) | `on_telemetry()` |
| | `F` | now_ms | `begin_flush()` |
| | `Q` | path, `Date` value, content encoding, user agent (text), JSON body (text) | a request of that flush: `write_batch()` |
| | `A` | status, drop, retry_after (text or `-`), body (text) | the scripted answer: `complete()` |
| | `Z` | uploaded, last_success (long), throttled (bool), error (text or `-`) | `status()` after the flush |
| `sync_amateur.tsv` (1903) | as `sync.tsv` | `T` holds a FRAMEX; `N` has a third column, the Amateur policy; an `F` is followed by up to two `Q`/`A` pairs, one per destination | |
| `amateur.tsv` (25446) | `V` | software name, version | as in `payload.tsv` |
| | `A` | FRAMEX, has (bool), callsign (text) | `amateur_payload_callsign()` |
| | `P` | STATION, rx_has, rx_lat, rx_lon, rx_alt, now_ms, FRAMEX, entry (text) | `build_telemetry_entry()` |
| | `G` | STATION, now_ms, FRAMEX, reason | `skip_reason()` |
| `listener.tsv` (2489) | `N` | scenario name | a fresh `StationPositionUploader` |
| | `C` | STATION | the station settings from here on |
| | `X` | has (bool), lat, lon, alt (f64), observed_ms | the GNSS fix from here on |
| | `S` | serial (text), type | `on_sonde_seen()` |
| | `K` | now_ms, outcome, then `-` or lat, lon, alt (f64), mobile (bool), observed_ms | `tick()`; `-` means no PUT is due; the outcome is reported with `on_result()` when one is |
| | `D` | STATION, now_ms, lat, lon, alt (f64), mobile (bool), observed_ms, document (text, `-` = no request) | `listener_upload_allowed()`, then `build_listener_entry()` |

Letter codes: the `kind` of `response.tsv` is `S` (success; value = count),
`W` (accepted with issues; value = status), `T` (throttled; value = hold in
milliseconds), `E` (error; value = status, 0 for a drop) or `K` (skipped).
The outcome of a `K` record in `listener.tsv` is `S`, `T:<ms>`, `E`, `W` or
`K` with the same meanings.

## Who reads which file

| File | Reader | CTest entry |
|---|---|---|
| `format.tsv` | `tests/test_sondehub_format.cpp` | `app_sondehub_format` |
| `payload.tsv`, `gates.tsv`, `amateur.tsv` | `tests/test_sondehub_payload.cpp` | `app_sondehub_payload`, `app_sondehub_payload_dump` |
| `response.tsv` | `tests/test_sondehub_response.cpp` | `app_sondehub_response` |
| `drive.tsv` | `tests/test_improbability.cpp` | `app_improbability` |
| `listener.tsv` | `tests/test_listener.cpp` | `app_listener` |
| `sync.tsv`, `sync_amateur.tsv` | `tests/test_sondehub_sync.cpp`; `tools/sondehub_host_driver.cpp` (replay) | `app_sondehub_sync`; `app_sondehub_mock` |
| `payload.tsv`, `amateur.tsv`, `sync.tsv`, `sync_amateur.tsv`, `listener.tsv` | `tools/sondehub_check.py --vectors` | `app_sondehub_check` |

Expected text, entries, documents and bodies are compared byte for byte;
reasons and letter codes as strings.

## `testdata/golden/app/geo_vectors.csv`

Written by `tools/gen_geo_vectors.py`: one `#` comment line, then 71 rows of
comma-separated fields. The first field is the kind; the numbers are
Python's shortest round-trip decimal form of a double. `tests/test_geo.cpp`
(`app_geo`) compares within the tolerances set there, not byte for byte.
Angles are degrees, lengths metres.

| Kind (rows) | Inputs | Expected | Function |
|---|---|---|---|
| `dist` (14) | lat1, lon1, lat2, lon2 | distance | `distance_m()` |
| `brg` (14) | lat1, lon1, lat2, lon2 | initial bearing | `bearing_deg()` |
| `dest` (7) | lat, lon, bearing, distance | lat, lon | `destination()` |
| `ecef` (5) | lat, lon, height | x, y, z | `geodetic_to_ecef()` |
| `enu` (6) | origin lat, lon, height; point lat, lon, height | east, north, up | `enu_offset()` |
| `look` (6) | user lat, lon, height; target lat, lon, height | elevation, azimuth, slant range | `look_angles()` |
| `elsph` (4) | ground distance, h1, h2 | elevation | `elevation_deg_spherical()` |
| `vinc` (12) | lat1, lon1, lat2, lon2 | distance, initial azimuth, final azimuth | `vincenty_distance_m()` |
| `land` (3) | lat, lon, altitude, speed, heading, climb rate, landing altitude | lat, lon, seconds | `predict_landing_linear()` |
