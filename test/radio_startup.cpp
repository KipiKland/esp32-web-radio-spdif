// Compile with a C++17 or later compiler and -Iinclude -fsyntax-only.
#include "radio_startup.h"

using Action = RadioStartup::Action;
using Signal = RadioStartup::Signal;

constexpr bool threeAttempts(uint32_t start, Signal outcome) {
    RadioStartup r;
    for (unsigned i = 1; i <= 3; ++i) {
        if (r.poll(start, true, Signal::Pending) != Action::Connect) return false;
        r.request = i;
        if (outcome == Signal::Buffering &&
            r.poll(start + 500, true, outcome) != Action::Buffered) return false;
        if (outcome != Signal::Failed &&
            r.poll(start + 14999, true, outcome) != Action::Wait) return false;
        const auto action = r.poll(start + (outcome == Signal::Failed ? 1000 : 15000), true, outcome);
        if (r.request || r.attempts != i) return false;
        if (i == 3) return action == Action::Unavailable;
        if (action != Action::RetryLater) return false;
        if (outcome == Signal::Failed && r.poll(start + 14999, true, Signal::Pending) != Action::Wait)
            return false;
        start += 15000;
    }
    return false;
}

constexpr bool recovery() {
    RadioStartup r;
    if (r.poll(0, true, Signal::Pending) != Action::Connect) return false;
    r.request = 1;
    if (r.poll(15000, true, Signal::Playing) != Action::Started) return false;
    if (r.poll(90000, true, Signal::Playing) != Action::Wait) return false;
    for (unsigned i = 1; i <= 6; ++i) {
        const uint32_t time = 100000 * i;
        if (r.poll(time, false, Signal::Failed) != Action::RetryLater) return false;
        if (r.poll(time + 14999, true, Signal::Pending) != Action::Wait) return false;
        if (r.poll(time + 15000, true, Signal::Pending) != Action::Connect) return false;
        r.request = i + 1;
    }
    return r.poll(620000, true, Signal::Playing) == Action::Started;
}

constexpr bool playlistAndSwitch() {
    RadioStartup r;
    if (r.poll(0, true, Signal::Pending) != Action::Connect) return false;
    r.request = 1;
    if (r.poll(15000, true, Signal::Playlist) != Action::Wait ||
        r.poll(70000, true, Signal::Playlist) != Action::Wait) return false;
    if (r.poll(71000, true, Signal::Playing) != Action::Started) return false;
    r = {};
    return r.poll(71010, true, Signal::Pending) == Action::Connect &&
           !r.established && !r.playing && r.attempts == 1;
}

constexpr bool offline() {
    RadioStartup r;
    return r.poll(10, false, Signal::Pending) == Action::Wait &&
           r.poll(45009, false, Signal::Pending) == Action::Wait &&
           r.poll(45010, false, Signal::Pending) == Action::Unavailable;
}

static_assert(threeAttempts(0, Signal::Pending));
static_assert(threeAttempts(100, Signal::Buffering));
static_assert(threeAttempts(UINT32_MAX - 7000, Signal::Failed));
static_assert(threeAttempts(UINT32_MAX - 7000, Signal::Buffering));
static_assert(recovery());
static_assert(playlistAndSwitch());
static_assert(offline());
