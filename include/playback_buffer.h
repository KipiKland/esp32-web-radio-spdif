#pragma once
#include <stdint.h>

namespace PlaybackBuffer {
constexpr uint32_t KiB = 1024;
constexpr uint32_t radioTarget(uint32_t bitrate, uint32_t block, bool unstable, uint32_t capacity) {
    // ICY can be absent, malformed or refer to an upstream encoder.
    if (bitrate < 8000 || bitrate > 1500000) bitrate = 128000;
    const uint32_t target = block + bitrate * (unstable ? 8 : 5) / 8;
    return target < capacity ? target : capacity;
}
constexpr bool radioDeadline(uint32_t prefillMs, uint32_t attemptMs, bool direct) {
    return prefillMs >= 10000 || (direct && attemptMs >= 13000);
}
constexpr uint32_t localTarget(uint32_t bitrate, uint32_t hz, bool flac) {
    if (bitrate >= 3000000 || hz > 48000) return 256 * KiB;
    if (flac || bitrate >= 1400000) return 192 * KiB;
    return 128 * KiB;
}
constexpr uint32_t usable(uint32_t filled, uint32_t block) {
    return filled > block ? filled - block : 0;
}
constexpr uint32_t reserveMs(uint32_t filled, uint32_t block, uint32_t bytesPerSec) {
    return bytesPerSec ? uint64_t(usable(filled, block)) * 1000 / bytesPerSec : 0;
}

enum Pressure : uint8_t { Normal, Low, Critical, Emergency };
constexpr Pressure radioPressure(uint32_t ms) {
    return ms < 500 ? Emergency : ms < 1500 ? Critical : ms < 3000 ? Low : Normal;
}
constexpr Pressure sdPressure(uint32_t percent, uint32_t ms, uint32_t readMs) {
    // Allow room for several slow reads, even on high-rate virtual PCM tracks.
    const uint32_t safety = readMs > 100 ? 100 : readMs;
    if (percent < 20 || ms < 80 + safety) return Critical;
    if (percent < 40 || ms < 180 + 2 * safety) return Low;
    return Normal;
}

// Escalate immediately. Wait for a sustained recovery before resuming work.
struct Protection {
    Pressure level = Normal;
    uint32_t recoveringAt = 0;
    bool recovering = false;
    constexpr void update(Pressure raw, uint32_t now, bool sd) {
        if (raw >= level) {
            level = raw;
            recovering = false;
        } else if (!recovering) {
            recoveringAt = now;
            recovering = true;
        } else if (now - recoveringAt >= (sd ? 250u : 1500u)) {
            level = raw;
            recovering = false;
        }
    }
};
}
