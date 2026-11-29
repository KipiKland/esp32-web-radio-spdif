#pragma once
#include <stdint.h>

class Audio;

// A false return with no error allows the regular M4A player to try the file.
bool connectAlacSd(Audio &player, const char *path, bool allowM4aFallback,
                   const char *&error, uint32_t startSeconds = 0);
bool alacSdReadFailed();
uint32_t alacSdDuration();
bool alacSdCanSeek();
