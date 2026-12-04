# How the library is tested, and what is not

What the test suite shows about libsonde_app and where its evidence ends.
It is for anyone judging how far to trust the library, or a change to it.
How to run the tests is in the [README](../../README.md); the tools are in
[../reference/tools.md](../reference/tools.md).

## The idea: an existing uploader is the specification

The golden vectors in `testdata/golden/sondehub` were exported from the
SondeFox apps' Kotlin uploader, which [`PROVENANCE.md`](../../PROVENANCE.md)
names as the specification of the upload behaviour. The tests therefore do
not ask whether a request looks reasonable. They ask whether this library,
given the same frames, settings, clock readings and server answers, produces
what that uploader produced: the same text for a number, the same entry byte
for byte, the same decision for a frame, the same request at the same flush.

The vectors carry those inputs and outputs: payloads, gate decisions, HTTP
outcomes and whole upload sessions against a scripted server. Floating-point
inputs are stored as bit patterns, so nothing is lost on the way in
([../reference/vector-formats.md](../reference/vector-formats.md)).

## The layers

| Layer | CTest entries | What it establishes |
|---|---|---|
| Vector replay | `app_sondehub_format`, `app_sondehub_payload`, `app_sondehub_response`, `app_sondehub_sync`, `app_improbability`, `app_listener` | parity with the Kotlin uploader in phone-parity mode: formatting, entries and listener documents byte for byte, gate and filter decisions, the response mapping, whole upload sessions request for request |
| Independent checker | `app_sondehub_payload_dump`, `app_sondehub_check` | every entry the C++ builder produced from the vectors, and every request in the vectors, is a well-formed upload document by the rules of a Python program that shares no code with the builder |
| gzip | `app_gzip`, `app_gzip_python` | the member layout of RFC 1952, block boundaries from 0 bytes to 1 MiB, and that zlib and Python's `gzip` inflate what the writer produced |
| Fuzz | `app_sondehub_fuzz`, part of `app_nmea` | pseudo-random frames, settings and answers through the whole pipeline; the NMEA parser on random and mutated sentences |
| Real sockets | `app_sondehub_mock` | the same core driven by a host program over HTTP against the stand-in server on loopback, with faults |
| Geodesy, NMEA | `app_geo`, `app_nmea` | agreement with a Python reference within tolerances; sentence handling |

The vector replay is the strong layer. On the vectors of this repository the
test programs report 3407 formatting rows, 981 telemetry and 140 listener
documents, 5089 Amateur entries, 16603 gate decisions, 6058 filter
decisions, 70 response mappings, 1597 listener ticks and 230 requests in 56
upload scenarios, each with zero mismatches (the numbers are the ones the
test programs print).

The checker exists because parity alone would also reproduce a mistake of
the specification. It looks at the documents from the other side: strict
JSON, required keys, no null, no `dev` key, ranges, one schema per request.
It is a second opinion written by the same project, not the service's own
validation.

The fuzz test is not coverage-guided. It runs 20000 steps from a fixed
seed, so every run sees the same inputs. Its value is in the properties it
asserts at each step: every entry is strict JSON with the required keys,
`sats` never appears below 4 in a radiosonde entry, and a counting
`operator new` sees no allocation after construction. Built with
`SONDE_APP_SANITIZE=ON`, the same run is also a memory-safety and
undefined-behaviour check; the CI workflow is set up to build and test a
release and a sanitizer configuration on Linux (x86-64 and arm64) and macOS
(arm64).

The stand-in server closes a gap the replay leaves open: in the replay the
"server" is a column in a file. `app_sondehub_mock` puts real sockets,
gzip bodies and timeouts between the core and a server process, queues 500,
429, 400 and 202 answers, a dropped connection and a stall, and then
replays the session vectors over HTTP and compares the bodies the server
received with the vectors.

## What is not tested

- **The service.** No test contacts SondeHub, and the base-URL policy stops
  the host driver from doing so. Nothing here shows that the service
  accepts what the library sends. The stand-in server applies this
  repository's own checks.
- **The specification itself.** The vectors cannot be regenerated from this
  repository, because the exporter and the Kotlin uploader are not in it. A
  change in that uploader is not noticed here.
- **The device defaults against a reference.** The `SondeHubApi` retry
  policy, the bounded queue, the refusal of synthetic frames and the
  optional fixed-station refresh are covered by hand-written tests only;
  no vector describes them.
- **Two code paths.** No test calls `replace_pending()`, and none builds an
  entry for `Receiver::Cc1101`.
- **ESP-IDF.** The component branch of `CMakeLists.txt` is not built by any
  test or by the CI workflow.
- **TLS.** The host driver speaks plain HTTP only, and no test starts the
  stand-in server with a certificate. A device's TLS client is outside the
  library.
- **A device's deflater.** The tests deflate with stored blocks and, when
  CMake finds it, the system zlib. Without zlib the zlib round trips and
  `app_gzip_python` are skipped unless `SONDE_APP_REQUIRE_ZLIB` is on.
- **Windows and MSVC.** Untested. The host driver and `app_sondehub_mock`
  are built on UNIX only.
- **Concurrency.** The stateful classes are documented as owned by one task;
  no test uses them from two threads.
- **Real time.** The tests hand the library clock values of their own, and
  the host driver runs on a virtual clock, so nothing waits out a real 15 s
  flush interval or a real 120 s window.
