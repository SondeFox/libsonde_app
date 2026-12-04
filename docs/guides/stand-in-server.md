# Run the stand-in server

How to run `tools/sondehub_mock.py` (file and test names say "mock"), a
local stand-in for the SondeHub
upload API, send it requests from the host driver, make it fail on purpose
and read what it logged. It is for anyone developing an uploader with this
library; the commands assume the build from the [README](../../README.md)
and Python 3. The stand-in applies the checks of `tools/sondehub_check.py`;
passing them does not show that the SondeHub service accepts a request.

## Start it, send a run, stop it

It is a test tool for one machine or a network you trust. Bound to another
address with `--bind`, anything on that network can send to it; it does not
authenticate, and it keeps the newest 20000 requests in memory whatever
their size (a request may hold 5000 entries).

The server binds `127.0.0.1` unless told otherwise. With `--port 0` the
system picks a free port, and the first line on standard error names the URL.
`build/sondehub_host_driver` then plays a device: its `live` scenario sends
three synthetic sondes on a virtual clock and does not sleep, so the run
below covers 120 s of traffic without waiting for them.

<!-- verify: run; expect 1 lines /"transport_errors":0/ -->
```sh
work=$(mktemp -d)
python3 tools/sondehub_mock.py --port 0 --log "$work/mock.jsonl" 2> "$work/mock.err" &
mock=$!
trap 'kill $mock' EXIT
until grep -q '^mock SondeHub on' "$work/mock.err"; do sleep 0.1; done
url=$(sed -n 's/^mock SondeHub on \(http:[^ ]*\) .*/\1/p' "$work/mock.err")
build/sondehub_host_driver --base-url "$url" --scenario live --seconds 120 --out "$work"
curl -s --noproxy 127.0.0.1 "$url/_mock/stats"; echo
```

The driver prints its summary, then `/_mock/stats` answers with the server's
counters. The counts depend on the wall clock the run started at:

```text
{"requests":7,"transport_errors":0,"listener_puts":2,"uploaded":195,"admitted":231,"skipped":69,"expired":0,"retry_exhausted":0,"rejected":0,"accepted_with_issues":0,"queue_overflow":0,"pending":36,"last_error":""}
{"stats": {"requests": 9, "status_200": 9}, "faults": {"telemetry": [], "amateur": [], "listeners": []}, "script": 0, "software_names": ["SondeFox-P4"]}
```

The driver accepts only `http://127.0.0.1:<port>` as base URL: it runs the
base-URL policy of `sondehub_http.h` with that one host configured, and
exits with status 2 for any other.

## Queue faults

A fault queue holds one token per coming request of its target: `ok`, a
status from 200 to 599 such as `500`, `429` (with `Retry-After: 30`),
`429:<secs>` or `429:none` (no `Retry-After`), `drop` (the connection is
closed without an answer), `slow[:<ms>]` and `stall[:<ms>]` (the answer is
delayed, by 2000 ms and 30000 ms when no time is given, by at most
600000 ms). Give the queue at start (`--faults`,
`--amateur-faults`, `--listener-faults`) or append to it while the server
runs. Here the first telemetry request is answered 500, the next 429 with
`Retry-After: 20`, the third 400:

<!-- verify: run; expect 3 lines / status (500|429|400) entries / -->
```sh
work=$(mktemp -d)
python3 tools/sondehub_mock.py --port 0 --log "$work/mock.jsonl" --faults 500 2> "$work/mock.err" &
mock=$!
trap 'kill $mock' EXIT
until grep -q '^mock SondeHub on' "$work/mock.err"; do sleep 0.1; done
url=$(sed -n 's/^mock SondeHub on \(http:[^ ]*\) .*/\1/p' "$work/mock.err")
curl -s --noproxy 127.0.0.1 -X POST --data '429:20,400' "$url/_mock/faults?target=telemetry"; echo
build/sondehub_host_driver --base-url "$url" --scenario live --seconds 180 --out "$work" > "$work/summary.json"
python3 -c 'import json, sys
for line in open(sys.argv[1], encoding="utf-8"):
    r = json.loads(line)
    print("request", r["seq"], r["path"], "status", r["status"], "entries", r.get("entries", "-"))' "$work/mock.jsonl"
```

```text
{"queued": 2}
request 1 /listeners status 200 entries -
request 2 /sondes/telemetry status 500 entries 22
request 3 /sondes/telemetry status 429 entries 58
request 4 /listeners status 200 entries -
request 5 /sondes/telemetry status 400 entries 113
request 6 /sondes/telemetry status 200 entries 22
...
```

The entry counts differ from run to run. The frames answered 500 and 429
are requeued and sent again with newer ones. The batch answered 400 is
dropped: `rejected` in `$work/summary.json` counts its frames.

## Read the log

`--log FILE` appends one JSON object per `PUT` to an upload path, written
before the answer is sent, so a client that waits for each answer finds the
lines in its own request order.

| Key | Content |
|---|---|
| `seq`, `ts`, `client` | arrival number, server time, client address |
| `path`, `headers` | request path; `User-Agent`, `Date`, `Content-Encoding`, `Content-Type`, `Content-Length` |
| `status` | the status answered, or `"drop"` |
| `fault` | the fault applied (its `kind` and arguments), or `null` |
| `entries`, `body` | number of telemetry entries and the decoded document; the receiver's position and contact address are redacted unless `--log-positions` and `--log-contact` are given |
| `body_sha256`, `body_bytes`, `inflated_bytes`, `entry_sha256` | hash of the inflated body, sizes as received and inflated, one hash per entry |
| `problems` | faults of the whole request; answered 400 |
| `entry_errors` | `index` and `message` per failing entry; answered 202 |
| `warnings` | logged only: a missing `Date`, a `Date` more than `--date-tolerance-ms` from the server clock, no gzip, another `Content-Type` |
| `date_skew_ms`, `error` | `Date` minus server clock; why a body could not be read |

The host driver's virtual clock runs ahead of the server clock, so its runs
log `Date` warnings.

## Control endpoints

| Request | Effect |
|---|---|
| `GET /_mock/stats` | counters, the three fault queues, the number of scripted answers left, the software names seen |
| `POST /_mock/faults?target=telemetry\|amateur\|listeners` | append the tokens in the body to that queue (default `telemetry`) |
| `POST /_mock/script` | body: a JSON list of answers (`status`, `retry_after`, `body`, `drop`) given verbatim to the next requests, ahead of any fault queue |
| `POST /_mock/reset` | empty the fault queues and the script, zero the counters, forget the software names seen and the records kept in memory; the numbering of requests goes on |

`/_mock/reset` takes no body.
The control endpoints answer this machine only: a loopback client, a client
at the address the server is bound to, and addresses named with
`--control-from`. Any other client, and any `GET` outside `/_mock/stats`,
gets 405: an uploader never reads from the upload API.

## The self-test

`tools/sondehub_mock_selftest.py` runs the driver against servers it starts
on `127.0.0.1` and checks both sides. CTest runs it as `app_sondehub_mock`,
after the entries that unpack the vectors:

<!-- verify: run; expect 1 lines /100% tests passed/ -->
```sh
ctest --test-dir build -R app_sondehub_mock --output-on-failure
```

| Stage | What it checks |
|---|---|
| `live` | a clean 240 s run: every bundle is gzipped, answered 200 and inflates to the bytes the C++ encoder wrote; no entry is older than 120 s at its `Date`; no DFM group above 2500 m has fewer than 11 frames; `sats` below 4 is omitted; the receiver position is redacted in the log; the listener PUT is accepted |
| `faults` | queue `500,drop,429:20,ok,400,202,ok`: retries wait 15 s, then 30 s; the 429 hold lasts at least 20 s; the dropped connection counts as a transport error; the 400 batch is not resent; the 202 is terminal |
| `stall` | the server stalls 2.5 s, the client gives up after 1 s and a later attempt succeeds |
| `replay`, `replay_amateur` | every request of `sync.tsv` and `sync_amateur.tsv` goes over HTTP to the path the vector names with the body the vector holds; no request mixes the two schemas |
| `order` | four sequential requests are logged in request order although logging the first is slowed |
| `control` | the access rule of the control endpoints, on the rule itself |
| `reset` | `POST /_mock/reset` without a body |
| `malformed` | requests the stand-in must answer (with 400, or with a 202 that names the entry) and log, instead of dropping the connection; faults and scripts it could not apply are refused when they are set |
| `names` | any software name is accepted by default, only the listed ones with `--expect-software`; the contact address is kept out of the log |
| `get` | `GET /sondes/telemetry` is answered 405 |
