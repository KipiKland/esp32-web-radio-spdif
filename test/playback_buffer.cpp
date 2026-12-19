#include "playback_buffer.h"
using namespace PlaybackBuffer;
static_assert(radioTarget(192000, 18000, false, 640 * KiB) == 138000);
static_assert(radioTarget(192000, 18000, true, 640 * KiB) == 210000);
static_assert(radioTarget(0, 18000, false, 640 * KiB) == 98000);
static_assert(radioTarget(1500000, 65535, true, 640 * KiB) == 640 * KiB);
static_assert(radioDeadline(10000, 11000, false));
static_assert(radioDeadline(900, 13000, true));
static_assert(!radioDeadline(900, 13000, false));
static_assert(reserveMs(18432, 18000, 24000) == 18);
static_assert(usable(12000, 18000) == 0);
static_assert(radioPressure(499) == Emergency && radioPressure(500) == Critical);
static_assert(radioPressure(1500) == Low && radioPressure(3000) == Normal);
static_assert(localTarget(192000, 44100, false) == 128 * KiB);
static_assert(localTarget(800000, 44100, true) == 192 * KiB);
static_assert(localTarget(6144000, 96000, false) == 256 * KiB);
static_assert(sdPressure(19, 500, 0) == Critical && sdPressure(39, 500, 0) == Low);
static_assert(sdPressure(50, 250, 0) == Normal && sdPressure(50, 250, 60) == Low);
constexpr bool recovery(bool sd) {
    Protection p;
    p.update(Critical, UINT32_MAX - 11, sd);
    p.update(Normal, UINT32_MAX - 10, sd);
    const uint32_t duration = sd ? 250 : 1500;
    p.update(Normal, duration - 12, sd);
    if (p.level != Critical) return false;
    p.update(Normal, duration - 11, sd);
    return p.level == Normal;
}
static_assert(recovery(true) && recovery(false));
