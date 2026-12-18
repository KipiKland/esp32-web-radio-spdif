#pragma once

#include <stdint.h>
#include "alac_sd.h"

class Audio;

struct AudioPlaybackState {
    const char* codec = "unknown";
    const char* radioPlaylistFailure = nullptr;
    uint32_t bitrate = 0;
    uint32_t bufferFilled = 0;
    uint32_t bufferCapacity = 0;
    uint32_t incomingBytes = 0, consumedBytes = 0, inputUnderruns = 0;
    uint32_t readCount = 0, readMicros = 0, readBytes = 0;
    uint32_t dmaBacklogRecoveries = 0;
    uint32_t dmaRecoveryUptimeSeconds = 0;
    uint32_t duration = 0;
    uint32_t elapsed = 0;
    uint32_t sampleRate = 0;
    uint32_t i2sOutputRate = 0;
    int32_t i2sClockResult = 0;
    int32_t i2sEnableResult = 0;
    uint32_t filePosition = 0;
    uint32_t alacDuration = 0;
    SdPcmFormat alacFormat = {};
    uint8_t bitsPerSample = 0;
    uint8_t volume = 0;
    uint8_t volumeSteps = 21;
    uint8_t sdReadMisses = 0;
    bool sdBuffered = false;
    bool sdDrained = false;
    bool running = false;
    bool muted = false;
    bool alacCanSeek = false;
    bool alacReadFailed = false;
    bool sdSampleRateRejected = false;
};

// Expire the extra read timing automatically when the page is closed.
void requestReadTiming(bool enabled);
bool startAudioPlaybackTask();
AudioPlaybackState audioPlaybackState();
void setAudioFeeding(bool enabled);
bool connectRadioStation(Audio& audio, const char* stationUrl);
void submitAudioCommand(void (*invoke)(Audio&, void*), void* context);

// Called by the UI task. The worker finishes the command before the caller
// returns, so the command can use the caller's stack for arguments and results.
template <typename Command>
void runAudioCommand(Command command) {
    submitAudioCommand([](Audio& audio, void* context) {
        (*static_cast<Command*>(context))(audio);
    }, &command);
}
