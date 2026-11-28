# Changelog

Notable user-facing changes are recorded here. Versions follow Semantic Versioning.

## [Unreleased]

### Changed

- Speed up station artwork on the player and settings pages with a shared browser cache and fewer flash reads. The settings page can also resize new uploads and optimize icons already saved on the radio.
- Present firmware and radio filesystem usage in KiB and separate serial diagnostic sections with blank lines.
- Show internal RAM and PSRAM in KiB with free percentage, lowest free memory since boot, and largest free block.

### Added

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
