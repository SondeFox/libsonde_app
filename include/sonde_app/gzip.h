// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from RFC 1952 (gzip member format) and RFC 1951 section
// 3.2.4 (stored blocks); the CRC-32 is sonde_app::crc32_ieee_update
// (zlib-identical).
//
// SondeHub asks for the telemetry array as a gzip bundle. GzipWriter is a
// text Sink: stream the JSON into it and it writes a gzip member to another
// Sink through an injected Deflater:
//  - StoredDeflater (here): portable RFC 1951 stored blocks; a valid gzip
//    that any inflater accepts, uncompressed. Host tests, and a device
//    fallback.
//  - the device: the ESP32-P4 ROM tdefl (raw deflate, no zlib header), an
//    adapter in the device's uplink code.
//  - host tests: a system-zlib raw-deflate adapter (tests/zlib_deflater.h).
// No allocation, no IDF, not thread-safe.
#pragma once

#include "sonde_app/sondehub.h"

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::sondehub {

// A raw-deflate (RFC 1951) stream encoder writing to a Sink.
class Deflater {
public:
    virtual bool begin(Sink& out) = 0;
    virtual bool feed(const uint8_t* data, size_t n) = 0;
    virtual bool finish() = 0;

protected:
    ~Deflater() = default;
};

// RFC 1951 stored blocks of at most block_cap (<= 65535) bytes. Buffers one
// block in caller storage so it knows which block is the final one.
class StoredDeflater : public Deflater {
public:
    StoredDeflater(uint8_t* block, size_t block_cap);
    bool begin(Sink& out) override;
    bool feed(const uint8_t* data, size_t n) override;
    bool finish() override;

private:
    void emit(bool final_block);
    Sink* out_ = nullptr;
    uint8_t* block_;
    size_t cap_;
    size_t n_ = 0;
};

template <size_t BlockCap = 4096>
class StaticStoredDeflater : public StoredDeflater {
    static_assert(BlockCap > 0 && BlockCap <= 65535, "stored blocks hold at most 65535 bytes");

public:
    StaticStoredDeflater() : StoredDeflater(block_, BlockCap) {}

private:
    uint8_t block_[BlockCap];
};

// A gzip member: 10-byte header (ID1 0x1f, ID2 0x8b, CM 8, FLG 0, MTIME 0,
// XFL 0, OS 255), the deflate stream, CRC-32 and ISIZE (little endian).
class GzipWriter final : public Sink {
public:
    GzipWriter(Deflater& deflater, Sink& out);
    bool begin();
    void write(const char* data, size_t n) override;
    bool finish();
    bool ok() const { return ok_; }
    uint32_t crc32() const { return crc_; }
    uint32_t input_size() const { return isize_; }

private:
    Deflater& deflater_;
    Sink& out_;
    uint32_t crc_ = 0;
    uint32_t isize_ = 0;
    bool ok_ = false;
    bool started_ = false;
};

}  // namespace sonde_app::sondehub
