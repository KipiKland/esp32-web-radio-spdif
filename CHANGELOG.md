# Changelog

Notable user-facing changes are recorded here. Versions follow Semantic Versioning.

## [1.9.0] - 2026-12-09

### Playback and touchscreen

- Add gloss-enamel codec, sample-rate and bit-depth badges, including an Opus badge.
- Add touchscreen transport controls, SD pause and resume, folder navigation, a larger volume slider, and a mute toggle. Playback and volume state are shared with the web player.
- Reject SD files above 96 kHz and show a brief message. A file rejected during the header check leaves the current audio playing.
- Add a Restart button with confirmation in touchscreen Settings.

### Web interface and documentation

- Display the live diagnostics dashboard in Settings. Save the independent web and serial diagnostics choices across restarts.
- Update the README with current interface previews, the new icon set, and an English wiring diagram with the WM8805 and SPI microSD module.

## [1.8.0] - 2026-12-08

### Radio and Wi-Fi

- Use M3U, M3U8, and XSPF playlist links as station URLs. When a playlist offers alternative streams, the radio tries them in order until one plays. HLS streams use the HLS player.
- Import M3U station lists in web Settings. Station imports and backup restores save their changes once playback is idle.
- Live streams build up a larger audio buffer at startup. If Wi-Fi briefly drops, the radio can keep playing buffered audio while it reconnects.

### SD card and touchscreen

- Press Home to switch between Radios, SD Card, and Settings. When the card contains supported audio, swipe through folders and tracks and tap a track to play it.
- Upload songs from the web player, resume interrupted uploads, or delete tracks. Uploads and deletions are available while playback is idle.
- The touchscreen and web player share a folder index for faster browsing. Cover art is cached in memory, and both players show sample-rate and bit-depth badges for lossless tracks.

### Settings and diagnostics

- See startup progress and refreshed touchscreen controls. Settings adds confirmation prompts for restarting, clearing saved Wi-Fi credentials, and restoring the default station list.
- Firmware checks wait for idle playback. The touchscreen update progress flickers less, and the web interface shows the date of an available update alongside its version.
- Enable **Serial diagnostics** in web Settings to see live playback stats, buffer levels, Wi-Fi details, playlist attempts, and CPU load for each ESP32 core in the USB serial monitor.

## [1.7.0] - 2026-12-01

### Web interface

- Show the installed firmware version and release date, and display update progress in blocking touchscreen and web modals while playback is stopped.
- Export and restore complete `.bak` backups with station settings and original radio artwork; continue to accept older station-only JSON backups.
- Cache the embedded web pages briefly and defer building the station editor until it is near view to improve settings-page navigation.

## [1.6.0] - 2026-11-30

### Web interface

- Add a charcoal-and-coral design with responsive Radio, SD Card, and Settings tabs. Radio and SD Card share one player, so switching tabs keeps the current track and timeline visible.
- Use icons for Play, Stop, and Mute. Previous and Next navigate playable files in the current track's folder from the SD Card tab.
- Animate elapsed time between device updates and apply volume changes in place.
- Hide unsupported file types and `System Volume Information` in the SD browser. Show track information when metadata is available.

### Playback and display

- Run audio feeding, decoding, and I²S output on a dedicated ESP32 core while web requests and display work run on the other core.
- Improve buffering and recovery after stalls. Reuse FLAC sample buffers, reduce decoding work, and handle frame boundaries more safely. Reduce processing during ALAC PCM conversion.
- Preserve native FLAC and ALAC output up to 96 kHz/24-bit with the original WM8805 clock configuration.
- Show Artist - Album when tags are available and display sample rate and bit depth for SD FLAC and ALAC. Web radio continues to display bitrate.
- Clear SD metadata and return the touchscreen to the station list when a track stops or finishes. Acknowledge web Stop before audio cleanup.
- Display supported embedded covers up to 256 KiB and support matching JPEG or PNG sidecar covers.

### Diagnostics

- Report matching FLAC and ALAC playback statistics. Optional SD diagnostics show input buffer usage and DMA recovery counts.

## [1.5.0] - 2026-11-29

- Play SD FLAC and Apple Lossless at their native sample rates over optical S/PDIF.
- Display supported embedded SD cover art and matching JPEG or PNG cover files on the touchscreen and web player.
- Show codec badges during SD playback, including the new FLAC and ALAC artwork.
- Show elapsed time and track duration on the web player, with a seek slider for supported SD tracks.
- Use a faster SD bus with mount fallbacks and bypass the unused equalizer to reduce the load during high-resolution playback.

## [1.4.0] - 2026-11-29

- Browse and play audio files from the SD card in the web interface.

## [1.3.0] - 2026-11-29

### Added

- Check GitHub for firmware releases automatically every hour or on demand. The browser settings page and touchscreen show available updates and require an explicit install action before flashing.

## [1.2.0] - 2026-11-28

### Added

- Adjust the radio's volume from the web player or tap the cyan speaker beside the playback status on the ESP32 touchscreen. Both sliders share a level from 0 to 21 and can be adjusted while muted. The radio starts at level 15.

### Changed

- Browse web player stations in three rows of five. Scroll vertically to reach stations beyond the first 15.

## [1.1.0] - 2026-11-28

### Changed

- Start Wi-Fi earlier after power-on and synchronize the display clock in the background so playback and web controls can run while the clock is unset.
- Speed up station artwork on the player and settings pages with a shared browser cache and fewer flash reads. The settings page can also resize new uploads and optimize icons already saved on the radio.
- Present firmware and radio filesystem usage in KiB and separate serial diagnostic sections with blank lines.
- Show internal RAM and PSRAM in KiB with free percentage, lowest free memory since boot, and largest free block.

### Added

- Select stations from the web player at `/`, view track and codec information, and control playback with Play, Stop, and Mute. Open **+Manage Radio/Settings** to edit stations and device settings.
- Reorder stations in the web editor by dragging their handles or using the Up and Down buttons.
- Save the serial diagnostics preference from the web settings page. Diagnostics default to off and the toggle takes effect immediately.

## [1.0.0] - 2026-11-25

Initial versioned release of the current project baseline.

### Features

- Internet radio playback with a touchscreen interface, station artwork, and stream metadata.
- Wi-Fi setup through a captive portal and a browser-based configuration page.
- Browser-based management of up to 64 radio stations and JPEG/PNG station artwork.
- Configurable hostname, NTP servers, and time zone.
- LittleFS storage for station settings and artwork, with Preferences for Wi-Fi and time settings.
- Gzip-compressed embedded web pages with support for clients that request uncompressed HTML.
