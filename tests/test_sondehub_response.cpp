// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays response.tsv (the Kotlin put() status mapping and the
// bounded 202 text, including malformed and oversized bodies), then checks the
// User-Agent and the base-URL policy (plain HTTP only to the configured mock
// host, never to SondeHub).
#include "sonde_app/sondehub_http.h"

#include "sondehub_vectors.h"
#include "test_harness.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

using namespace sonde_app::sondehub;

namespace {

std::string g_dir;

SONDE_TEST(response_mapping_matches_kotlin) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/response.tsv").c_str(), &lines));
    int rows = 0, bad = 0;
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c[0] != "R") continue;
        SONDE_CHECK(c.size() == 8);
        const int status = static_cast<int>(sondehub_vec::i64(c[1]));
        const bool drop = c[2] == "drop";
        const std::string ra = sondehub_vec::text(c[3]);
        const std::string body = sondehub_vec::text(c[4]);
        Outcome o;
        if (drop) {
            o = map_transport_error("MockSondeHubServer: connection dropped at start");
        } else {
            const bool complete = body.size() <= kMaxResponseBodyBytes;
            o = map_http_response(status, c[3] == "-" ? nullptr : ra.c_str(), body.data(),
                                  complete ? body.size() : 0, complete, 1);
        }
        std::string kind, value, msg = "-";
        switch (o.kind) {
            case Outcome::Kind::Success: kind = "S"; value = std::to_string(o.count); break;
            case Outcome::Kind::Accepted: kind = "W"; value = std::to_string(o.code); msg = o.message; break;
            case Outcome::Kind::Throttled: kind = "T"; value = std::to_string(o.retry_after_ms); break;
            case Outcome::Kind::Error: kind = "E"; value = std::to_string(o.code); msg = o.message; break;
            case Outcome::Kind::Skipped: kind = "K"; value = "0"; break;
        }
        const std::string want_msg = c[7] == "-" ? "-" : sondehub_vec::text(c[7]);
        ++rows;
        if (kind != c[5] || value != c[6] || msg != want_msg) {
            if (++bad <= 10) {
                fprintf(stderr, "  row %d status %d: got %s %s '%s'\n   want %s %s '%s'\n", rows, status,
                        kind.c_str(), value.c_str(), msg.c_str(), c[5].c_str(), c[6].c_str(), want_msg.c_str());
            }
        }
    }
    printf("  response rows %d, mismatches %d\n", rows, bad);
    SONDE_CHECK(rows > 60);
    SONDE_CHECK(bad == 0);
    return true;
}

SONDE_TEST(accepted_text_never_echoes_payload_and_stays_bounded) {
    char out[kOutcomeMessageMax];
    const char* body = "{\"errors\":[{\"error_message\":\"bad\",\"payload\":{\"uploader_position\":[48.1,7.2,200]}}]}";
    accepted_with_issues_message(body, strlen(body), true, out, sizeof out);
    SONDE_CHECK(strcmp(out, "HTTP 202: error: bad") == 0);
    // Deeply nested arrays: validated without recursion, collected to a bound.
    std::string deep(1000, '[');
    deep += std::string(1000, ']');
    accepted_with_issues_message(deep.data(), deep.size(), true, out, sizeof out);
    SONDE_CHECK(strcmp(out, "HTTP 202: SondeHub reported upload errors or warnings") == 0);
    // A tiny output buffer is truncated, terminated, never overrun.
    char tiny[12];
    accepted_with_issues_message(body, strlen(body), true, tiny, sizeof tiny);
    SONDE_CHECK(strlen(tiny) == sizeof tiny - 1);
    return true;
}

SONDE_TEST(kotlin_long_parsing) {
    int64_t v = 0;
    SONDE_CHECK(parse_kotlin_long("17", &v) && v == 17);
    SONDE_CHECK(parse_kotlin_long("+20", &v) && v == 20);
    SONDE_CHECK(parse_kotlin_long("-5", &v) && v == -5);
    SONDE_CHECK(parse_kotlin_long("-9223372036854775808", &v) && v == INT64_MIN);
    SONDE_CHECK(!parse_kotlin_long("9223372036854775808", &v));
    SONDE_CHECK(!parse_kotlin_long("", &v));
    SONDE_CHECK(!parse_kotlin_long("-", &v));
    SONDE_CHECK(!parse_kotlin_long(" 1", &v));
    SONDE_CHECK(!parse_kotlin_long("1.5", &v));
    return true;
}

SONDE_TEST(user_agent_names_the_board) {
    Identity id;
    make_identity_p4("0.1.0", &id);
    char ua[128];
    user_agent(id, "LilyGO T-Display-P4; RTL-SDR", ua, sizeof ua);
    SONDE_CHECK(strcmp(ua, "SondeFox-P4/0.1.0 (LilyGO T-Display-P4; RTL-SDR)") == 0);
    return true;
}

SONDE_TEST(plain_http_only_to_the_configured_mock_host) {
    UrlParts p;
    UrlPolicy off;
    SONDE_CHECK(check_base_url("https://api.v2.sondehub.org", off, &p) == UrlVerdict::Ok);
    SONDE_CHECK(p.https && strcmp(p.host, "api.v2.sondehub.org") == 0 && p.port == 443 && p.base_path[0] == 0);
    SONDE_CHECK(check_base_url("http://192.168.1.20:8080", off, &p) == UrlVerdict::InsecureDisabled);
    UrlPolicy dev;
    dev.allow_insecure_dev = true;
    dev.insecure_host = "192.168.1.20";
    SONDE_CHECK(check_base_url("http://192.168.1.20:8080/", dev, &p) == UrlVerdict::Ok);
    SONDE_CHECK(!p.https && p.port == 8080 && strcmp(p.base_path, "") == 0);
    SONDE_CHECK(check_base_url("http://192.168.1.21:8080", dev, &p) == UrlVerdict::InsecureHostMismatch);
    SONDE_CHECK(check_base_url("http://api.v2.sondehub.org", dev, &p) == UrlVerdict::InsecureToSondeHub);
    dev.insecure_host = "api.v2.SondeHub.org";
    SONDE_CHECK(check_base_url("http://API.v2.sondehub.org", dev, &p) == UrlVerdict::InsecureToSondeHub);
    SONDE_CHECK(check_base_url("http://sondehub.org", dev, &p) == UrlVerdict::InsecureToSondeHub);
    dev.insecure_host = "notsondehub.org";
    SONDE_CHECK(check_base_url("http://notsondehub.org/api", dev, &p) == UrlVerdict::Ok);
    SONDE_CHECK(strcmp(p.base_path, "/api") == 0);
    SONDE_CHECK(check_base_url("ftp://x", dev, &p) == UrlVerdict::BadScheme);
    SONDE_CHECK(check_base_url("https://", dev, &p) == UrlVerdict::Malformed);
    SONDE_CHECK(check_base_url("https://host:0", dev, &p) == UrlVerdict::Malformed);
    SONDE_CHECK(check_base_url("https://host:70000", dev, &p) == UrlVerdict::Malformed);
    SONDE_CHECK(check_base_url("https://user@host", dev, &p) == UrlVerdict::Malformed);
    SONDE_CHECK(check_base_url("https://host/a?b", dev, &p) == UrlVerdict::Malformed);
    SONDE_CHECK(is_sondehub_host("SONDEHUB.ORG") && !is_sondehub_host("sondehub.org.evil"));
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    return sonde::test::runAll();
}
