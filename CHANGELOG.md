# Changelog

Notable user-facing changes are recorded here. Versions follow Semantic Versioning.

## [Unreleased]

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
