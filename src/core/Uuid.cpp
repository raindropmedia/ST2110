#include "core/Uuid.h"

#include <chrono>
#include <cstdint>
#include <cstdio>

namespace st2110 {

std::string makeUuid(const std::string& name) {
    auto fnv = [&](uint64_t h) {
        for (unsigned char c : name) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    };
    const uint64_t a = fnv(14695981039346656037ULL);
    const uint64_t b = fnv(0x9E3779B97F4A7C15ULL);
    uint8_t bytes[16];
    for (int i = 0; i < 8; ++i) {
        bytes[i] = static_cast<uint8_t>(a >> (56 - 8 * i));
        bytes[8 + i] = static_cast<uint8_t>(b >> (56 - 8 * i));
    }
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0F) | 0x50);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3F) | 0x80);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8],
                  bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return buf;
}

std::string nmosTimestamp() {
    using namespace std::chrono;
    const auto ns = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
    const long long sec = ns / 1'000'000'000LL + 37;
    return std::to_string(sec) + ":" + std::to_string(ns % 1'000'000'000LL);
}

} // namespace st2110
