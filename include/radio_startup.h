#pragma once
#include <stdint.h>

// One instance per station selection. Failed starts use the existing 15 s
// cadence, including time spent connecting. Established streams can recover
// indefinitely. Playlist trials have their own per-candidate deadlines.
struct RadioStartup {
    static constexpr uint32_t interval = 15000;
    static constexpr unsigned maxAttempts = 3;
    enum class Signal { Pending, Buffering, Playlist, Playing, Failed };
    enum class Action { Wait, Connect, Buffered, Started, RetryLater, Unavailable };

    uint32_t request = 0;
    uint32_t since = 0;
    unsigned attempts = 0;
    bool established = false;
    bool buffering = false;
    bool playing = false;
    bool waiting = false;
    bool offline = false;
    uint32_t offlineSince = 0;

    constexpr Action poll(uint32_t now, bool online, Signal signal) {
        if (request) {
            if (signal == Signal::Playing) {
                if (playing) return Action::Wait;
                established = playing = true;
                return Action::Started;
            }
            if (signal == Signal::Playlist) return Action::Wait;
            const bool expired = !established && now - since >= interval;
            if (signal != Signal::Failed && !expired) {
                if (signal != Signal::Buffering || buffering) return Action::Wait;
                buffering = true;
                return Action::Buffered;
            }
            request = 0;
            buffering = playing = false;
            if (!established && attempts >= maxAttempts) return Action::Unavailable;
            if (established) since = now;
            waiting = true;
            return Action::RetryLater;
        }
        if (waiting && now - since < interval) return Action::Wait;
        if (!online) {
            if (!offline) offlineSince = now;
            offline = true;
            return !established && now - offlineSince >= interval * maxAttempts
                ? Action::Unavailable : Action::Wait;
        }
        offline = false;
        waiting = false;
        since = now;
        if (!established) ++attempts;
        return Action::Connect;
    }
};
