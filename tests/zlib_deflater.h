// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: host-test-only adapter from the sonde_app::sondehub::Deflater
// interface to the system zlib's raw deflate (deflateInit2 with windowBits
// -15), standing in for the ESP32-P4 ROM tdefl on the host. zlib is linked
// only into host tests when CMake finds it; it is never shipped.
#pragma once

#include "sonde_app/gzip.h"

#include <zlib.h>

#include <string.h>

namespace sondehub_test {

class ZlibDeflater final : public sonde_app::sondehub::Deflater {
public:
    explicit ZlibDeflater(int level = 6) : level_(level) {}
    ~ZlibDeflater() {
        if (live_) deflateEnd(&z_);
    }
    bool begin(sonde_app::sondehub::Sink& out) override {
        if (live_) deflateEnd(&z_);
        memset(&z_, 0, sizeof z_);
        out_ = &out;
        live_ = deflateInit2(&z_, level_, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK;
        return live_;
    }
    bool feed(const uint8_t* data, size_t n) override { return pump(data, n, Z_NO_FLUSH); }
    bool finish() override {
        const bool ok = pump(nullptr, 0, Z_FINISH);
        deflateEnd(&z_);
        live_ = false;
        return ok;
    }

private:
    bool pump(const uint8_t* data, size_t n, int flush) {
        if (!live_) return false;
        z_.next_in = const_cast<Bytef*>(data);
        z_.avail_in = static_cast<uInt>(n);
        for (;;) {
            unsigned char buf[4096];
            z_.next_out = buf;
            z_.avail_out = sizeof buf;
            const int rc = deflate(&z_, flush);
            if (rc == Z_STREAM_ERROR) return false;
            const size_t produced = sizeof buf - z_.avail_out;
            if (produced) out_->write(reinterpret_cast<const char*>(buf), produced);
            if (flush == Z_FINISH ? rc == Z_STREAM_END : (z_.avail_in == 0 && z_.avail_out != 0)) return true;
        }
    }
    z_stream z_{};
    sonde_app::sondehub::Sink* out_ = nullptr;
    int level_;
    bool live_ = false;
};

}  // namespace sondehub_test
