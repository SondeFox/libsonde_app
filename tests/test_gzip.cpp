// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: RFC 1952 member structure, CRC-32/ISIZE, stored-block boundaries
// (0, 1, 65535, 65536 bytes, 1 MiB) and, when the system zlib is available, a
// round trip through zlib's own gzip inflater for both the StoredDeflater and
// the host raw-deflate adapter. argv[1] (optional): write sample .gz/.json
// pairs there for a cross-check.
#include "sonde_app/crc32.h"
#include "sonde_app/gzip.h"

#include "test_harness.h"

#if SONDE_HAVE_ZLIB
#include "zlib_deflater.h"
#endif

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <string>

using namespace sonde_app::sondehub;

namespace {

std::string g_out;

struct VecSink final : public Sink {
    std::string data;
    void write(const char* d, size_t n) override { data.append(d, n); }
};

uint32_t le32(const std::string& s, size_t at) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[at])) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 2])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 3])) << 24);
}

bool inflate_stored(const std::string& gz, std::string* out, size_t* blocks) {
    size_t p = 10;
    *blocks = 0;
    for (;;) {
        if (p + 5 > gz.size()) return false;
        const uint8_t hdr = static_cast<uint8_t>(gz[p]);
        const size_t len = static_cast<uint8_t>(gz[p + 1]) | (static_cast<uint8_t>(gz[p + 2]) << 8);
        const size_t nlen = static_cast<uint8_t>(gz[p + 3]) | (static_cast<uint8_t>(gz[p + 4]) << 8);
        if ((hdr & 6) != 0 || (len ^ 0xFFFF) != nlen) return false;
        p += 5;
        out->append(gz, p, len);
        p += len;
        ++*blocks;
        if (hdr & 1) break;
    }
    return p + 8 == gz.size();
}

std::string payload(size_t n) {
    std::string s;
    s.reserve(n);
    uint32_t x = 12345;
    while (s.size() < n) {
        x = x * 1103515245u + 12345u;
        s.push_back(static_cast<char>('a' + (x >> 16) % 26));
    }
    return s;
}

std::string gzip_with(Deflater& d, const std::string& in, uint32_t* crc = nullptr) {
    VecSink out;
    GzipWriter w(d, out);
    w.begin();
    // Feed in uneven chunks.
    size_t at = 0, step = 1;
    while (at < in.size()) {
        const size_t k = std::min(step, in.size() - at);
        w.write(in.data() + at, k);
        at += k;
        step = step * 3 + 1;
        if (step > 70000) step = 1;
    }
    w.finish();
    if (crc) *crc = w.crc32();
    return out.data;
}

SONDE_TEST(header_and_trailer_follow_rfc1952) {
    StaticStoredDeflater<4096> d;
    uint32_t crc = 0;
    const std::string in = "[{\"serial\":\"S1\"}]";
    const std::string gz = gzip_with(d, in, &crc);
    const uint8_t hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255};
    SONDE_CHECK(gz.size() >= 18 && memcmp(gz.data(), hdr, 10) == 0);
    SONDE_CHECK(le32(gz, gz.size() - 8) == sonde_app::crc32_ieee(in.data(), in.size()));
    SONDE_CHECK(crc == sonde_app::crc32_ieee(in.data(), in.size()));
    SONDE_CHECK(le32(gz, gz.size() - 4) == in.size());
    return true;
}

SONDE_TEST(stored_blocks_at_every_boundary) {
    const size_t sizes[] = {0, 1, 4095, 4096, 4097, 65535, 65536, 65537, 1 << 20};
    for (size_t n : sizes) {
        const std::string in = payload(n);
        {
            StaticStoredDeflater<65535> d;
            std::string out;
            size_t blocks = 0;
            SONDE_CHECK(inflate_stored(gzip_with(d, in), &out, &blocks));
            SONDE_CHECK(out == in);
            SONDE_CHECK(blocks == (n == 0 ? 1 : (n + 65534) / 65535));
        }
        {
            StaticStoredDeflater<1> d;  // the degenerate block size still works
            if (n <= 4097) {
                std::string out;
                size_t blocks = 0;
                SONDE_CHECK(inflate_stored(gzip_with(d, in), &out, &blocks));
                SONDE_CHECK(out == in);
            }
        }
    }
    return true;
}

SONDE_TEST(writer_refuses_use_before_begin) {
    StaticStoredDeflater<16> d;
    VecSink out;
    GzipWriter w(d, out);
    w.write("x", 1);
    SONDE_CHECK(out.data.empty());
    SONDE_CHECK(!w.finish());
    return true;
}

#if SONDE_HAVE_ZLIB
std::string zlib_gunzip(const std::string& gz, bool* ok) {
    z_stream z{};
    *ok = inflateInit2(&z, 16 + 15) == Z_OK;
    std::string out;
    if (!*ok) return out;
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(gz.data()));
    z.avail_in = static_cast<uInt>(gz.size());
    int rc;
    do {
        unsigned char buf[8192];
        z.next_out = buf;
        z.avail_out = sizeof buf;
        rc = inflate(&z, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            *ok = false;
            break;
        }
        out.append(reinterpret_cast<char*>(buf), sizeof buf - z.avail_out);
    } while (rc != Z_STREAM_END);
    *ok = *ok && z.avail_in == 0;
    inflateEnd(&z);
    return out;
}

SONDE_TEST(zlib_inflates_both_deflaters) {
    const size_t sizes[] = {0, 1, 65535, 65536, 1 << 20};
    for (size_t n : sizes) {
        const std::string in = payload(n);
        StaticStoredDeflater<65535> sd;
        bool ok = false;
        SONDE_CHECK(zlib_gunzip(gzip_with(sd, in), &ok) == in && ok);
        sondehub_test::ZlibDeflater zd;
        SONDE_CHECK(zlib_gunzip(gzip_with(zd, in), &ok) == in && ok);
    }
    // A realistic bundle: 120 near-identical telemetry entries.
    std::string json = "[";
    for (int i = 0; i < 120; ++i) {
        char e[512];
        snprintf(e, sizeof e,
                 "%s{\"software_name\":\"SondeFox-P4\",\"software_version\":\"0.1.0\",\"uploader_callsign\":"
                 "\"N0CALL\",\"time_received\":\"2026-10-08T12:00:%02d.500Z\",\"manufacturer\":\"Vaisala\","
                 "\"type\":\"RS41\",\"datetime\":\"2026-10-08T12:00:%02dZ\",\"lat\":48.%07d,\"lon\":7.%07d,"
                 "\"alt\":%d.5,\"serial\":\"S1234567\",\"frame\":%d,\"vel_h\":8.1,\"vel_v\":5.2,\"heading\":271,"
                 "\"uploader_radio\":\"RTL-SDR Blog V3\",\"uploader_antenna\":\"403 MHz whip\",\"batt\":2.9,"
                 "\"sats\":9,\"frequency\":403.5,\"subtype\":\"RS41-SG\"}",
                 i ? "," : "", i % 60, i % 60, 1234567 + i * 37, 7654321 - i * 29, 12000 + i * 5, 4000 + i);
        json += e;
    }
    json += "]";
    sondehub_test::ZlibDeflater zd;
    const std::string gz = gzip_with(zd, json);
    bool ok = false;
    SONDE_CHECK(zlib_gunzip(gz, &ok) == json && ok);
    printf("  bundle: %zu bytes JSON -> %zu bytes gzip (%.1fx)\n", json.size(), gz.size(),
           static_cast<double>(json.size()) / static_cast<double>(gz.size()));
    if (!g_out.empty()) {
        FILE* f = fopen((g_out + "/bundle.json").c_str(), "wb");
        if (f) {
            fwrite(json.data(), 1, json.size(), f);
            fclose(f);
        }
        f = fopen((g_out + "/bundle_zlib.gz").c_str(), "wb");
        if (f) {
            fwrite(gz.data(), 1, gz.size(), f);
            fclose(f);
        }
        StaticStoredDeflater<4096> sd;
        const std::string sgz = gzip_with(sd, json);
        f = fopen((g_out + "/bundle_stored.gz").c_str(), "wb");
        if (f) {
            fwrite(sgz.data(), 1, sgz.size(), f);
            fclose(f);
        }
    }
    return true;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) g_out = argv[1];
#if !SONDE_HAVE_ZLIB
    printf("system zlib not found: zlib round trips skipped\n");
#endif
    return sonde::test::runAll();
}
