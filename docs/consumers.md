# Who uses it

How the projects libsonde_app was written for take it in.

## The SondeFox embedded receivers

The SondeFox embedded receivers build this library and libsonde from source
as ESP-IDF components, side by side, and give the upload core their own
socket, TLS, clock and deflater. Comments in the sources that mention
"T-Display P4", "Tab5" or "the device" refer to these builds; "the phones"
are the SondeFox apps, whose own uploader (in Kotlin) is the implementation
the golden vectors were exported from.

What they rely on, and what a change here must therefore keep:

- the requests the phone-parity mode produces, byte for byte: the vectors
  under `testdata/golden/sondehub/` pin them;
- the device defaults and their documented deviations from phone parity
  (listed at the top of `sondehub.h` and in `sondehub_queue.h`);
- the software names in `sondehub.h`, which are theirs and nobody else's.

## `sdr-fox-node`

On the branch `tracker` of
[`sdr-fox-node`](https://github.com/SondeFox/sdr-fox-node/tree/tracker) the
firmware decodes on the board with libsonde and, when it finds this library,
uploads to SondeHub with it and reads its GPS through `nmea.h`. Its build
looks for libsonde first (an option, an environment variable, or a
directory `libsonde` beside its own checkout) and then for a directory
named exactly `libsonde_app` beside that libsonde. Three checkouts side by
side need no option:

```text
somewhere/sdr-fox-node
somewhere/libsonde
somewhere/libsonde_app
```

A test build of that firmware replays this repository's golden vectors on
the device, reading them with `tests/sondehub_vectors.h`, so that header is
used outside this repository's own tests.

This page describes `firmware/CMakeLists.txt` and `firmware/main/CMakeLists.txt`
of that branch as they were read when the page was written. That
repository's own documentation is the authority on it.
