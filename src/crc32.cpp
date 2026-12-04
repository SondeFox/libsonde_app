// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: standard table-driven IEEE 802.3 CRC-32 written from the
// polynomial definition.
#include "sonde_app/crc32.h"

namespace sonde_app {

namespace {
struct Table {
    uint32_t v[256];
    constexpr Table() : v() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            v[i] = c;
        }
    }
};
constexpr Table kTable{};  // computed at compile time, lives in rodata/flash
}  // namespace

uint32_t crc32_ieee_update(uint32_t crc, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = kTable.v[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t crc32_ieee(const void* data, size_t len) { return crc32_ieee_update(0, data, len); }

}  // namespace sonde_app
