#pragma once
#include <stdint.h>

class Audio;

struct SdPcmFormat {
    uint32_t sampleRate;
    uint8_t bitDepth;
};

// A false return with no error allows the regular M4A player to try the file.
bool connectAlacSd(Audio &player, const char *path, bool allowM4aFallback,
                   const char *&error, uint32_t startSeconds = 0);
bool alacSdReadFailed();
uint32_t alacSdDuration();
bool alacSdCanSeek();
SdPcmFormat alacSdPcmFormat();
