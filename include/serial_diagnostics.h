#pragma once

// Keep the latest diagnostic message available to the serial dashboard.
void recordSerialDiagnostic(const char* format, ...) __attribute__((format(printf, 1, 2)));

// These status strings have static lifetime. A URL starts a new recorded attempt.
void recordM3uDiagnostic(const char* status, const char* attemptedUrl);
void recordM3uPlaylistPhase(const char* status, const char* playlistUrl = nullptr);
