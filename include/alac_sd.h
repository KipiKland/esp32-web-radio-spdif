#pragma once
#include <stdint.h>
#include <memory>

class Audio;

constexpr uint32_t MAX_SD_SAMPLE_RATE = 96000;
inline constexpr char SD_RATE_ERROR[] = "Cannot play files above 96 kHz";

struct SdPcmFormat {
    uint32_t sampleRate;
    uint8_t bitDepth;
};

struct PreparedAlac;
using AlacHandle = std::shared_ptr<PreparedAlac>;
AlacHandle prepareAlacSd(const char* path, bool allowM4aFallback, const char*& error,
                         uint32_t startSeconds = 0);
bool startAlacSd(Audio& player, const AlacHandle& prepared, const char*& error);

// A false return with no error allows the regular M4A player to try the file.
bool connectAlacSd(Audio &player, const char *path, bool allowM4aFallback,
                   const char *&error, uint32_t startSeconds = 0);
bool alacSdReadFailed();
uint32_t alacSdDuration();
bool alacSdCanSeek();
SdPcmFormat alacSdPcmFormat();

// A virtual WAV read includes decoding. Time the underlying container reads instead.
struct AlacReadStats { uint32_t count, micros, bytes; };
AlacReadStats alacReadStats();
void setAlacTiming(bool enabled);

uint32_t takeAlacReadPeak();
