#pragma once

#include <stdint.h>
#include <stddef.h>
#include "alac_sd.h"
#include "playback_buffer.h"

struct BufferMetrics {
    uint32_t decoderWaits = 0, criticalMs = 0, longestGapMs = 0;
    uint32_t peakReadUs = 0, maxWakeUs = 0, maxFeedMs = 0;
    uint32_t block = 0, prefill = 0, bytesPerSec = 0;
    uint16_t pcmMs = 0, dmaMs = 0;
    uint8_t pcmPercent = 0;
    PlaybackBuffer::Pressure pressure = PlaybackBuffer::Normal;
};

class Audio;

struct AudioPlaybackState {
    const char* codec = "unknown";
    uint32_t radioRequest = 0;
    bool radioPlaylistTrial = false;
    bool radioPcm = false;
    const char* radioPlaylistFailure = nullptr;
    BufferMetrics buffers;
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

// Feed task only. Reset measurements for the new SD track or seek.
void startLocalMonitoring(bool alac);
bool startAudioPlaybackTask();
uint32_t audioFeedStackFree();
AudioPlaybackState audioPlaybackState();
void setAudioFeeding(bool enabled);
// The audio worker owns the connection. A null URL cancels or stops it.
constexpr size_t radioUrlCapacity = 256;
uint32_t requestRadioStream(const char* url, bool unstable = false, bool established = false);
void discardRadioRequest();
void requestRadioVolume(uint8_t volume);
void requestRadioMute(bool muted);
bool radioPlaylistDownloading(uint32_t request);
bool radioPcmReceived();
void submitAudioCommand(void (*invoke)(Audio&, void*), void* context);

// Called by the UI task. The worker finishes the command before the caller
// returns, so the command can use the caller's stack for arguments and results.
template <typename Command>
void runAudioCommand(Command command) {
    submitAudioCommand([](Audio& audio, void* context) {
        (*static_cast<Command*>(context))(audio);
    }, &command);
}
