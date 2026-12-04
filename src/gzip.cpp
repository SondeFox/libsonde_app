// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from RFC 1952 section 2.3 and RFC 1951 section 3.2.4.
#include "sonde_app/gzip.h"

#include "sonde_app/crc32.h"

#include <string.h>

namespace sonde_app::sondehub {

StoredDeflater::StoredDeflater(uint8_t* block, size_t block_cap)
    : block_(block), cap_(block_cap > 65535 ? 65535 : block_cap) {}

bool StoredDeflater::begin(Sink& out) {
    out_ = &out;
    n_ = 0;
    return cap_ > 0;
}

void StoredDeflater::emit(bool final_block) {
    // BFINAL + BTYPE=00 in the low bits; the stream is byte aligned at every
    // block start because each stored block ends on a byte boundary.
    const uint8_t hdr[5] = {
        static_cast<uint8_t>(final_block ? 1 : 0),
        static_cast<uint8_t>(n_ & 0xFF),
        static_cast<uint8_t>((n_ >> 8) & 0xFF),
        static_cast<uint8_t>(~n_ & 0xFF),
        static_cast<uint8_t>((~n_ >> 8) & 0xFF),
    };
    out_->write(reinterpret_cast<const char*>(hdr), sizeof hdr);
    if (n_) out_->write(reinterpret_cast<const char*>(block_), n_);
    n_ = 0;
}

bool StoredDeflater::feed(const uint8_t* data, size_t n) {
    if (!out_) return false;
    while (n) {
        if (n_ == cap_) emit(false);  // more input follows, so not final
        const size_t take = (cap_ - n_) < n ? (cap_ - n_) : n;
        memcpy(block_ + n_, data, take);
        n_ += take;
        data += take;
        n -= take;
    }
    return true;
}

bool StoredDeflater::finish() {
    if (!out_) return false;
    emit(true);  // possibly an empty final block
    out_ = nullptr;
    return true;
}

GzipWriter::GzipWriter(Deflater& deflater, Sink& out) : deflater_(deflater), out_(out) {}

bool GzipWriter::begin() {
    static const uint8_t kHeader[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255};
    crc_ = 0;
    isize_ = 0;
    started_ = true;
    out_.write(reinterpret_cast<const char*>(kHeader), sizeof kHeader);
    ok_ = deflater_.begin(out_);
    return ok_;
}

void GzipWriter::write(const char* data, size_t n) {
    if (!started_ || !ok_ || n == 0) return;
    crc_ = crc32_ieee_update(crc_, data, n);
    isize_ += static_cast<uint32_t>(n);  // ISIZE is the size modulo 2^32
    ok_ = deflater_.feed(reinterpret_cast<const uint8_t*>(data), n);
}

bool GzipWriter::finish() {
    if (!started_) return false;
    started_ = false;
    if (!ok_) return false;
    ok_ = deflater_.finish();
    if (!ok_) return false;
    const uint8_t trailer[8] = {
        static_cast<uint8_t>(crc_), static_cast<uint8_t>(crc_ >> 8),
        static_cast<uint8_t>(crc_ >> 16), static_cast<uint8_t>(crc_ >> 24),
        static_cast<uint8_t>(isize_), static_cast<uint8_t>(isize_ >> 8),
        static_cast<uint8_t>(isize_ >> 16), static_cast<uint8_t>(isize_ >> 24),
    };
    out_.write(reinterpret_cast<const char*>(trailer), sizeof trailer);
    return true;
}

}  // namespace sonde_app::sondehub
