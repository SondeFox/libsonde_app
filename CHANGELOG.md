# Changelog

What changed for a user of the library, newest first. A release is tagged
`v` and the version of `project()` in `CMakeLists.txt`. Before 1.0 a new
minor version may change the API.

## 0.1.1 - 2026-12-20

- `type_from_libsonde` maps libsonde's AFSK-lane types: 15 (iMet with its
  model pending, never uploaded) to `SondeType::IMET`, 16 to `IMET1` and 17
  (SRS-C50) to `C50`. They were `Unknown`, so a host that turns on libsonde's
  AFSK lanes saw its iMet-1 and C50 frames as Unknown and never uploaded them.
- **Goes with** libsonde 0.4.1.

## 0.1.0 - 2026-12-04

The first public version.

- **Upload core:** the per-frame admission gate, the JSON builders for
  telemetry entries and the listener document, the upload queue with
  de-duplication, batching, rate-limit holds and retries, the mapping from
  an HTTP response to an outcome, the plausibility filter, and the station
  position schedule. Radiosondes and Amateur payloads (Horus Binary,
  openSTRATOkit RTTY).
- **Support code:** a gzip writer over an injected deflater, CRC-32, an
  NMEA 0183 parser, geodesy.
- **Tools:** a stand-in server for the SondeHub upload API, an independent
  checker of upload documents, and a host driver that runs the upload core
  against the stand-in over sockets.
- **Goes with** libsonde 0.4.0.
