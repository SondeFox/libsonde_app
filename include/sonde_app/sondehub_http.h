// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin SondeHubClient.put()
// and its 202 message extraction (acceptedWithIssuesMessage /
// collectUploadIssueMessages) and the SondeHub API request contract. Parity
// with the Kotlin mapping is proven against response.tsv.
//
// Transport-neutral HTTP pieces of the uploader: what to send (paths,
// headers), how to read the answer (status -> Outcome, including the bounded
// 202 issue text that never echoes the `payload` the server returns), and the
// base-URL policy that keeps plain HTTP confined to a configured mock host.
// No sockets here: the caller brings its own (esp_http_client on a device).
// Portable C++17, no heap, no exceptions.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sonde_app/sondehub.h"

namespace sonde_app::sondehub {

constexpr const char* kPathTelemetry = "/sondes/telemetry";
// Horus Binary and openSTRATOkit RTTY go to SondeHub's separate Amateur API;
// a request never mixes the two schemas. The station document (kPathListeners)
// is shared: the phones have no Amateur listener upload.
constexpr const char* kPathAmateurTelemetry = "/amateur/telemetry";
// kPathTelemetry or kPathAmateurTelemetry.
const char* telemetry_path(Endpoint e);
constexpr const char* kPathListeners = "/listeners";
constexpr const char* kProductionHost = "api.v2.sondehub.org";
constexpr const char* kProductionBaseUrl = "https://api.v2.sondehub.org";
constexpr int64_t kDefaultRetryAfterMs = 30000;  // 429 without a usable Retry-After
constexpr size_t kMaxResponseBodyBytes = 64 * 1024;  // a longer 202 body is not read
constexpr int64_t kConnectTimeoutMs = 10000;
constexpr int64_t kTotalTimeoutMs = 15000;

constexpr size_t kOutcomeMessageMax = 600;   // "HTTP 202: " + 512 UTF-16 units of UTF-8

struct Outcome {
    enum class Kind : uint8_t {
        Skipped = 0,   // nothing sent (not opted in / nothing uploadable)
        Success,       // 2xx other than 202; `count` records went out
        Accepted,      // 202: accepted with issues; terminal, never retried
        Throttled,     // 429; `retry_after_ms`
        Error,         // anything else; code 0 = transport failure
    };
    Kind kind = Kind::Skipped;
    int32_t code = 0;
    int64_t count = 0;
    int64_t retry_after_ms = 0;
    char message[kOutcomeMessageMax] = {0};
};

Outcome outcome_skipped();
Outcome outcome_success(int64_t count);

// SondeHubClient.put()'s response mapping. `retry_after` is the raw header
// value (nullptr when absent). `body` holds what was read of the response
// body; `body_complete` is false when the body exceeded
// kMaxResponseBodyBytes (or its Content-Length did), which the Kotlin treats
// as an empty body. `success_count` is the number of records sent.
Outcome map_http_response(int status, const char* retry_after, const char* body, size_t body_len,
                          bool body_complete, int64_t success_count);
// A request that failed before a status (connect, TLS, timeout, reset).
Outcome map_transport_error(const char* message);

// Kotlin String.toLongOrNull (radix 10, optional '+'/'-'); false otherwise.
bool parse_kotlin_long(const char* s, int64_t* out);

// The bounded 202 text: "HTTP 202: " + up to 4 distinct error/warning
// messages (each trimmed, whitespace-collapsed, <= 240 UTF-16 units) joined
// by "; ", <= 512 UTF-16 units. Never traverses `payload`. Returns length.
size_t accepted_with_issues_message(const char* body, size_t len, bool body_complete, char* out,
                                    size_t cap);

// User-Agent: "<software_name>/<version> (<platform>)", e.g.
// "SondeFox-P4/0.1.2 (LilyGO T-Display-P4)" (the board only:
// each entry's uploader_radio names its receiver). The phone form is
// "SondeFox/<v> (radiosonde chase; github.com/SondeFox/SondeFox)".
size_t user_agent(const Identity& id, const char* platform, char* out, size_t cap);

// ------------------------------------------------------- base-URL policy --

constexpr size_t kUrlHostMax = 64;
constexpr size_t kUrlPathMax = 64;

struct UrlParts {
    bool https = false;
    char host[kUrlHostMax] = {0};
    uint16_t port = 0;
    char base_path[kUrlPathMax] = {0};   // without a trailing '/'
};

// Plain HTTP is allowed only when allow_insecure_dev is set AND the URL's
// host equals `insecure_host` exactly AND that host is not SondeHub's.
// (CONFIG_SF_SONDEHUB_INSECURE_DEV + CONFIG_SF_SONDEHUB_MOCK_HOST on the
// device.) HTTPS is always allowed.
struct UrlPolicy {
    bool allow_insecure_dev = false;
    const char* insecure_host = nullptr;
};

enum class UrlVerdict : uint8_t {
    Ok = 0,
    Malformed,          // not scheme://host[:port][/path], or too long
    BadScheme,          // neither http nor https
    InsecureDisabled,   // http:// while the dev flag is off
    InsecureToSondeHub, // http:// to *.sondehub.org: never
    InsecureHostMismatch,  // http:// to a host other than the configured mock
};

UrlVerdict check_base_url(const char* url, const UrlPolicy& policy, UrlParts* out);
const char* url_verdict_name(UrlVerdict v);
// True for sondehub.org and any subdomain (case-insensitive).
bool is_sondehub_host(const char* host);

}  // namespace sonde_app::sondehub
