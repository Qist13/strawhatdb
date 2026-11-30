#pragma once

#include <cstdint>
#include <cstring>

// Helpers for reading/writing integers at arbitrary byte offsets.
// memcpy avoids unaligned-access undefined behavior; the compiler turns it
// into a plain load/store. Byte order is the machine's (little-endian on
// x86/ARM), so database files aren't portable to big-endian machines.

inline uint16_t read_u16(const char* p) {
    uint16_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline void write_u16(char* p, uint16_t v) { std::memcpy(p, &v, sizeof(v)); }

inline uint32_t read_u32(const char* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline void write_u32(char* p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }
