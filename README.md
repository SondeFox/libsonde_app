# libsonde_app

[![ci](https://github.com/SondeFox/libsonde_app/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/SondeFox/libsonde_app/actions/workflows/ci.yml)

The SondeHub upload core for receivers built on the
[`libsonde`](https://github.com/SondeFox/libsonde) radiosonde decoder:
portable C++17 that decides what may be uploaded and builds the requests. It
does no networking itself: the host owns the socket and TLS and hands
requests and responses across.

It has no ESP-IDF headers, no exceptions or RTTI, and no allocation after
construction. It is the uploader of the SondeFox embedded receivers (the
LilyGO T-Display-P4 and M5Stack Tab5 builds that comments in the sources
refer to). The experimental tracker mode of
[`sdr-fox-node`](https://github.com/SondeFox/sdr-fox-node/tree/tracker)
(branch `tracker`) uses it to upload what it decodes and to read its GPS.

## What is in it

| Header | What it does |
|---|---|
| `sonde_app/sondehub.h` | the per-frame admission gate, number and time formatting, and the JSON builders for a telemetry entry and for the listener (station) document; radiosondes and Amateur payloads (Horus Binary, openSTRATOkit RTTY) |
| `sonde_app/sondehub_queue.h` | `UploadSync`: de-duplication, batching, the two destinations, rate-limit holds and retry policy; live data only, nothing older than 120 s is sent |
| `sonde_app/sondehub_http.h` | request constants, the mapping from an HTTP response to an upload outcome, and the base-URL policy (plain HTTP only to a configured stand-in host, never to SondeHub) |
| `sonde_app/improbability.h` | a plausibility filter that keeps a decoder's rare false frames from being uploaded |
| `sonde_app/listener.h` | when to upload the station's own position |
| `sonde_app/gzip.h`, `crc32.h` | a gzip writer over an injected deflater (stored blocks built in) |
| `sonde_app/nmea.h` | incremental NMEA 0183 parser (GGA / RMC / GSA / VTG / GSV) |
| `sonde_app/geo.h` | distance, bearing, WGS84 conversions, Vincenty inverse, look angles, radio horizon, a linear landing estimate and a local map projection |

`tools/` holds a stand-in for the SondeHub upload API that runs on your own
machine, an independent checker of what the library builds, and a host
program that drives the library against the stand-in over real sockets.
`examples/feed_from_libsonde.cpp` is the glue between the two libraries: one
decoded record of libsonde becomes one frame offered to the upload queue.

## Before you upload to SondeHub

SondeHub blocks new uploader software by default. Its operators ask
developers to contact them and to have each radiosonde type checked before
uploads are allowed:
<https://github.com/projecthorus/sondehub-infra/wiki/Sonde-Telemetry-Validation>.

- **Use your own software name.** `kSoftwareNameP4`, `kSoftwareNamePhones`,
  `make_identity_p4()` and `defaults_p4()` in `sondehub.h` are the SondeFox
  receivers' own identity. Fill an `Identity` yourself.
- **Do not test against the production service.** Develop against the
  stand-in server in `tools/`: the base-URL policy in `sondehub_http.h`
  allows plain HTTP only to a host you configure, never to SondeHub.

[Uploading responsibly](docs/guides/uploading-responsibly.md) is the guide
to both.

## Quick start

It needs a checkout of libsonde beside it (two headers and the test harness
are read from there; libsonde is not built or linked), CMake 3.16 or newer, a
C++17 compiler (Clang or GCC) and Python 3.

```text
somewhere/libsonde
somewhere/libsonde_app      <- you are here
```

<!-- verify: run -->
```sh
cmake -S . -B build
cmake --build build -j 4
ctest --test-dir build --output-on-failure -j 4
```

`ctest --test-dir` needs CMake 3.20; with an older CMake run `ctest` inside
`build/`.

Then run the upload core against the stand-in server, on loopback: the host
driver simulates three sondes for a minute of virtual time and sends what a
device would send.

<!-- verify: run; expect 1 lines /"transport_errors":0/ -->
```sh
rm -f build/requests.jsonl
python3 tools/sondehub_mock.py --port 18089 --log build/requests.jsonl > build/mock.log 2>&1 &
server=$!
trap 'kill $server 2>/dev/null' EXIT
sleep 1
build/sondehub_host_driver --base-url http://127.0.0.1:18089 --scenario live --seconds 60
kill $server
```

The first line removes an earlier log, because the server appends to it;
the `trap` line stops the server if the driver fails. The driver prints a
summary of what it sent, and `build/requests.jsonl` has one line per request
the server received.

## Documentation

| | |
|---|---|
| [Getting started](docs/getting-started.md) | build beside libsonde, run the tests, send a first upload to the stand-in server |
| [Guides](docs/README.md#guides) | uploading responsibly, the stand-in server, the side-by-side checkout |
| [Reference](docs/README.md#reference) | the API by header, build options, the tools, the vector file formats; the same API generated from the headers (`mkdir -p build && doxygen docs/Doxyfile`) |
| [Explanation](docs/README.md#explanation) | why the gates exist, how it is tested, limits |
| [Who uses it](docs/consumers.md) | the SondeFox receivers and `sdr-fox-node` |

## Status and versioning

Version 0.1.0 (`project(... VERSION)` in `CMakeLists.txt`);
[`CHANGELOG.md`](CHANGELOG.md) says what each version changed. The API is
the C++ headers under `include/sonde_app/`. Before 1.0 a new minor version
may change it.

It goes with one libsonde version. It compiles against two files of libsonde
that are not part of that library's interface (`src/amateur_packets.h`, and
for the tests `tests/test_harness.h`), so the two are released as a pair:
the changelog names the libsonde version, and the configure step refuses a
libsonde whose API version is another.

It is built and tested on Linux and macOS with GCC and Clang. Windows and
MSVC are untested. [Limits](docs/explanation/limits.md) lists what is
missing.

## Questions, bugs, contributions

- Questions and bugs: the
  [issue tracker](https://github.com/SondeFox/libsonde_app/issues).
- Security: [`SECURITY.md`](SECURITY.md) (private reporting, not a public
  issue).
- Changes: [`CONTRIBUTING.md`](CONTRIBUTING.md) and the
  [code of conduct](CODE_OF_CONDUCT.md).

## Licence

Apache-2.0: [`LICENSE`](LICENSE), [`NOTICE`](NOTICE). Where the behaviour
and the test data come from: [`PROVENANCE.md`](PROVENANCE.md).
