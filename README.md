# ESP32 Web Radio with SPDIF Optical Out

Firmware for a LILYGO T-Display-S3 Touch internet radio with audio output through a WM8805 SPDIF/TOSLINK interface.

## Features

- Touchscreen radio playback UI with station artwork and stream metadata.
- Wi-Fi provisioning through the `ESP32-Radio-Setup` access point and a local web page.
- Web-based station management for up to 64 stations, including JPEG/PNG artwork uploads up to 256 KiB per image.
- Configurable device hostname, NTP servers, and time zone.
- Hourly GitHub release checks with optional over-the-air firmware installation.
- Station settings and artwork stored in LittleFS; Wi-Fi and time settings stored in Preferences.
- Embedded web pages are gzip-compressed at build time and served in gzip or uncompressed form, depending on browser support.

## Hardware

The configured I2S pins are:

| Signal | ESP32-S3 GPIO |
| --- | ---: |
| MCLK | 1 |
| LRCK | 2 |
| BCLK | 10 |
| SDATA | 11 |

Connect these signals to the WM8805 interface according to your board wiring.

## Build and upload

Install PlatformIO Core or the PlatformIO IDE extension, and ensure Python 3 is available. The project uses Python's standard-library `zlib` module to generate the compressed web-page header during the build.

```sh
pio run -e lilygo-t-display-s3-touch
pio run -e lilygo-t-display-s3-touch -t upload
pio device monitor
```

Dependencies and the custom dual-OTA/LittleFS partition layout are defined in `platformio.ini` and `partitions.csv`.

## First-time Wi-Fi setup

On first boot without saved credentials, connect a phone or computer to the radio's `ESP32-Radio-Setup` access point and open `http://192.168.4.1/`. After Wi-Fi is configured, open the radio's IP address in your browser.

The radio's home page opens the web player. Select **+Manage Radio/Settings** to edit stations, optimize artwork, or change device settings. [Player screenshot](docs/WEb_interface_main.png) · [Settings screenshot 1](docs/WEb_interface_settings_1.png) · [Settings screenshot 2](docs/WEb_interface_settings_2.png)

## Versioning and releases

Versions use Semantic Versioning (`MAJOR.MINOR.PATCH`) and Git tags use the `v` prefix (for example, `v1.2.3`). Record user-visible changes in [CHANGELOG.md](CHANGELOG.md) and include the corresponding notes when publishing a GitHub Release.

For OTA updates, the repository and its releases must be public because the radio does not store GitHub credentials. Publish the application image as a release asset named `firmware.bin` (the output of `pio run -e lilygo-t-display-s3-touch`). The radio checks the latest stable GitHub Release hourly and only flashes the image after the user confirms the update in the web settings page or on the touchscreen. Keep `FIRMWARE_VERSION` in `src/main.cpp` in sync with the firmware release tag.
