# Getting started

A walk from two fresh checkouts to a first upload, sent to a server on your
own machine. It takes a few minutes and contacts nothing outside your
computer. You need CMake 3.16 or newer, a C++17 compiler (Clang or GCC) and
Python 3, on Linux or macOS.

## 1. Two checkouts, side by side

libsonde_app needs the source of libsonde next to it: it includes one of
its headers, and its tests use libsonde's test harness. Nothing of libsonde
is compiled or linked.

```text
somewhere/libsonde
somewhere/libsonde_app
```

<!-- verify: skip (needs the published repositories and network access) -->
```sh
git clone https://github.com/SondeFox/libsonde.git libsonde
git clone https://github.com/SondeFox/libsonde_app.git libsonde_app
cd libsonde_app
```

If libsonde is somewhere else, say where:
[the side-by-side checkout](guides/side-by-side.md).

## 2. Build and test

<!-- verify: run -->
```sh
cmake -S . -B build
cmake --build build -j 4
ctest --test-dir build --output-on-failure -j 4
```

The tests replay vectors exported from another implementation of the same
uploader and must reproduce it byte for byte; one of them starts the
stand-in server and drives the library against it over real sockets.
[How it is tested](explanation/testing.md) explains what that proves.

## 3. Send a first upload, to yourself

`tools/sondehub_mock.py` is a stand-in for the SondeHub upload API. It
listens on `127.0.0.1`, checks every request it receives, and logs it.
`build/sondehub_host_driver` is a small host program around the library: it
simulates three sondes and does what a device's upload task does, over
plain HTTP. This block starts the server, runs the driver for a minute of
simulated time, and stops the server. Its first line removes an earlier
log, because the server appends to it; the `trap` line stops the server if
the driver fails:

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

The driver prints one line of JSON: how many requests it made, how many
frames were admitted and uploaded, how many were skipped by a gate.

## 4. Read what arrived

Each line of `build/requests.jsonl` is one request as the server saw it:
the path, the headers, the decoded body, and what the server's checks found.

<!-- verify: run; expect 1 lines /^telemetry requests: [1-9]/ -->
```sh
python3 - <<'PY'
import json
requests = [json.loads(line) for line in open("build/requests.jsonl")]
telemetry = [r for r in requests if r["path"] == "/sondes/telemetry"]
print("telemetry requests:", len(telemetry))
print("listener requests:", sum(1 for r in requests if r["path"] == "/listeners"))
print("entries with a problem:", sum(len(r["entry_errors"]) for r in requests))
PY
```

The log leaves the station's position out unless the server was started
with `--log-positions`: a log gets passed on, and that position is
where a receiver stands.

## 5. What your own receiver has to add

The library builds requests and decides what goes into them. Your code:

- gives it decoded frames (from libsonde, or any decoder that fills the
  same fields) and the time;
- owns the socket, TLS, the clock and a deflater, and sends what the
  library hands over;
- reports each response back, so the queue can retry, hold or drop.

`tools/sondehub_host_driver.cpp` is a complete program that does all of
this on a host, without TLS, and is the worked example to read next to the
[API reference](reference/api.md). It exists to reproduce the SondeFox
receivers' requests against the stand-in server, so it uses their software
identity. A receiver of your own must not: it fills its own `Identity`
([uploading responsibly](guides/uploading-responsibly.md)).

Before a receiver of yours talks to SondeHub itself, read
[Uploading responsibly](guides/uploading-responsibly.md).
