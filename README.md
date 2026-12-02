# ESP32 Web Radio with S/PDIF Optical Output

A DIY internet radio built around the **LILYGO T-Display-S3 Touch**. The ESP32-S3 streams compatible internet-radio audio, shows playback information on its touchscreen, and sends digital I2S audio to a **WM8805 S/PDIF interface** for optical output.

<p align="center">
  <img src="docs/IMG_1808.jpg" alt="The completed ESP32 web radio connected to its WM8805 optical audio board" width="420">
</p>
<p align="center"><em>The assembled radio and optical audio interface.</em></p>

## Features

### Radio and touchscreen

- Plays compatible MP3, AAC, and Ogg internet-radio streams over Wi-Fi at 48 kHz I²S output.
- Plays SD FLAC and ALAC at their native sample rates up to 96 kHz/24-bit through the WM8805 optical output. 192kHz even supported by WNM8805 requires a different MLCK and my DAC could not lock in, still to be investigated.
- Displays the selected station, stream title and artist metadata when provided by the stream, connection status, codec, clock and station artwork.
- Browse and select stations on the touchscreen. Playback status and volume are also available there.
- A physical touchscreen control opens the Wi-Fi reset confirmation. A neighbouring update control can check for or install a published firmware update.

### Browser interface

Open the radio's IP address in a browser. The **Radio**, **SD Card**, and **Settings** tabs work on desktop and phone browsers. Radio and SD Card share a player, so you can switch tabs while the current station or track keeps playing.

- **Radio:** choose a station and see its artwork, available track metadata, and stream bitrate. The web and touchscreen volume controls share a 0–21 range. Each station remembers its volume and starts at 15 by default.
- **SD Card:** browse folders, check free space, and play supported audio files. Use Previous and Next within the playing track's folder or seek with the timeline when the track supports it. The player shows sample rate and bit depth for FLAC and ALAC, plus artist, album, and cover art when available.
- **Station editor:** manage up to 64 stations; add, edit, remove, reorder, and upload station artwork. Export or restore station names, stream URLs, and per-station volume as a JSON file; artwork is not included.
- **Artwork:** upload JPEG or PNG files up to 256 KiB. Large images can be resized to fit 192 x 192 pixels, and saved artwork can be optimized in place.
- **Device settings:** set the hostname advertised on the local network, up to three NTP servers, and a time zone.
- **Wi-Fi provisioning:** on first boot, scan nearby networks and connect through the radio's setup access point. Hidden network names can be entered manually.
- **Diagnostics:** enable optional serial diagnostics, including system, memory, flash and filesystem information.
- **Firmware updates:** view the installed firmware version and release date, and check the latest stable GitHub release automatically about once an hour or on demand. Installation requires confirmation, stops playback, and displays a progress modal on the touchscreen and web interface until the radio restarts.

The browser pages are embedded in firmware and gzip-compressed at build time. They are served compressed when supported by the browser and uncompressed otherwise.

### Screenshots

<p>
  <img src="docs/web-radio-v1.6.png" alt="Desktop Radio tab with the current station, playback controls, and station grid" width="900">
</p>
<p>
  <img src="docs/web-sd-v1.6.png" alt="SD Card tab on a phone-sized screen with album artwork, track progress, playback controls, and the file list" width="320">
  <img src="docs/web-settings-v1.6.png" alt="Desktop Settings tab showing hostname, firmware updates, and diagnostics" width="540">
</p>
<p><em>v1.6.0 web interface with sample station and track data.</em></p>

### Touchscreen controls

<p>
  <img src="docs/ESP_page2_radio_selection.png" alt="Touchscreen station selection screen with horizontally browsable radio stations" width="420">
  <img src="docs/ESP_page3_reset_updates.png" alt="Touchscreen page with Wi-Fi reset and firmware update controls" width="420">
</p>
<p><em>Swipe through station cards and tap one to play. The controls on the third page can reset saved Wi-Fi details or check for a firmware update and offer installation.</em></p>

### Serial diagnostics

The PlatformIO monitor passes ANSI cursor commands through in raw mode. If you already have the monitor open, close it and reopen it in the VS Code integrated terminal so it picks up the project settings.

Enable **Serial diagnostics** under **Settings > Diagnostics** and open the USB serial port at 115200 baud in an ANSI/VT100-compatible terminal. Use a window at least 80 columns wide and 32 rows tall. The fixed dashboard updates playback, codec, bit depth, sample rate, MCLK, input buffer, and DMA recovery details in place. It shows the station for web radio and the file name and elapsed time for SD playback. Both modes show the Wi-Fi status and device IP. The NTP peer IP comes from the last successful time sync. ESP status, internal RAM, PSRAM, flash, filesystem, and NTP have dedicated rows. The last diagnostic event stays visible until another event replaces it. The M3U/XSPF section shows the latest resolved stream URL and its result, plus two earlier attempts. Long URLs are shortened. Firmware image size and filesystem usage are sampled while playback is idle.

## Hardware

### Required parts

| Part | Purpose |
| --- | --- |
| **LILYGO T-Display-S3 Touch** | ESP32-S3 controller, 1.9-inch 170 x 320 touchscreen, Wi-Fi and USB-C programming/power. The configured board uses 16 MB flash and 8 MB OPI PSRAM. |
| **WM8805 I2S-to-S/PDIF board** | Converts the ESP32's I2S audio output to optical TOSLINK S/PDIF. Use a board variant with the six-pin I2S input described below. |
| **SPI micro-SD module and FAT32 card** | Optional local audio playback for supported files on the card. |
| **5V USB-C power supply or powered USB-C Cable connected to PC for Visual studio code serial Diagnostics** | Powers the T-Display-S3 and the I2S Board. |
| **Six insulated hookup wires or a matching cable** | Connects the T-Display-S3 P2 pins to the WM8805 board's CN3 input. |
| **Soldering iron, solder, flux and insulation** | Fits the required wires or headers to the boards. |

To listen, also connect the optical output to a DAC, amplifier or receiver with a TOSLINK input. The WM8805 board is a digital interface; it is not an analog audio amplifier or DAC.

### Board references

<p align="center">
  <img src="https://raw.githubusercontent.com/Xinyuan-LilyGO/T-Display-S3/1cc41eb1c76b2f3215130a3dd64e7138ce00b482/image/T-DISPLAY-S3-TOUCH.png" alt="Official LILYGO T-Display-S3 Touch board and pinout reference" width="560">
</p>
<p align="center"><em>Official LILYGO T-Display-S3 board/pinout reference. Image from the <a href="https://github.com/Xinyuan-LilyGO/T-Display-S3">LILYGO T-Display-S3 repository</a> (MIT License; <a href="https://github.com/Xinyuan-LilyGO/T-Display-S3/blob/1cc41eb1c76b2f3215130a3dd64e7138ce00b482/LICENSE">license</a>).</em></p>

<p align="center">
  <a href="https://www.aliexpress.com/item/1005005745718323.html">
    <img src="docs/Aliexpress_Board_WM8805_to_SPDIF_TOSLINK.png" alt="WM8805 I2S-to-S/PDIF board shown in the AliExpress product listing" width="420">
  </a>
</p>
<p align="center"><em>WM8805 board photo from the <a href="https://www.aliexpress.com/item/1005005745718323.html">AliExpress product listing</a>. Confirm the connector labels and pin order on your exact board revision before wiring.</em></p>

## Wiring

The firmware uses these I2S pins. The table maps the project schematic's T-Display-S3 **P2** connector designators to the WM8805 board's **CN3** I2S input.

| Signal | T-Display-S3 P2 | ESP32-S3 GPIO | WM8805 CN3 |
| --- | --- | ---: | --- |
| Ground | P2-2 | GND | CN3-1 GND |
| Module power | P2-1 | 5 V | CN3-2 VDD (5 V) |
| Master clock | P2-11 | GPIO 1 | CN3-3 MCLK |
| Word select / left-right clock | P2-10 | GPIO 2 | CN3-4 LRCK / WS |
| Bit clock | P2-8 | GPIO 10 | CN3-5 BCLK |
| Audio data | P2-7 | GPIO 11 | CN3-6 SDATA |

<p align="center">
  <img src="docs/Schéma ESP32-S3 vers WM8805 et DAC.png" alt="Project wiring diagram for the T-Display-S3, WM8805 board and optical DAC" width="900">
</p>
<p align="center"><em>Project wiring diagram. The table above lists the signal names in English.</em></p>

### Soldering and connection steps

1. **Disconnect power.** Unplug USB-C and any other supply before soldering or changing wires.
2. **Identify the connectors.** Verify the P2 pads/pins on your T-Display-S3 and the CN3 labels on your WM8805 board. Board revisions and connector orientation can differ; follow the silkscreen and verify the pin-1 end rather than relying only on a photo.
3. **Prepare six short wires.** Keep the I2S wires short and insulated. Fit a header or solder each wire to the corresponding P2/CN3 connection in the table.
4. **Inspect the joints.** Check for solder bridges, loose strands and reversed connector orientation. With a multimeter, verify ground continuity and check that 5 V is not shorted to ground or an I2S signal.
5. **Check power and logic levels.** This reference wiring uses 5 V on CN3-2 and a common ground. ESP32-S3 GPIO signals are 3.3 V; never connect 5 V to GPIO 1, 2, 10 or 11. WM8805 board accepts 3.3 V logic on its I2S inputs. No need to power the module from a separate 5 V supply, Use +5V from ESP and connect grounds together.
6. **Power up and test.** Connect USB-C, configure Wi-Fi, start a station, then connect a TOSLINK cable from the WM8805 output to an optical DAC or receiver.

The project wiring uses GPIO 10 and GPIO 11 for I2S. Do not attach another peripheral that also uses those pins. If your WM8805 module has a different connector pinout or power requirement, do not assume the table applies; verify its documentation first.

### Optional micro-SD wiring

Connect the SPI micro-SD module with a common ground and 3.3 V power:

| SD module signal | ESP32-S3 GPIO |
| --- | ---: |
| CS | GPIO 43 |
| CLK / SCK | GPIO 44 |
| MOSI | GPIO 12 |
| MISO | GPIO 13 |
| VCC | 3.3 V |
| GND | Common ground |

Format the card as FAT32. On boot, the firmware mounts the card; the USB serial monitor reports whether it mounted and its capacity. Open the radio's **SD card** page at `/sd` to browse folders, check capacity and free space, and play supported files: `.aac`, `.mp3`, `.ogg`, `.wav`, `.flac`, `.opus`, and `.m4a`, plus Apple Lossless tracks named `.alac` or `.caf`.

The player reads embedded JPEG or PNG covers up to 256 KiB from ID3 tags (including WAV ID3 chunks), FLAC picture blocks, MP4/M4A cover atoms, and Ogg Vorbis or Opus cover tags. For any SD track, a JPEG or PNG with the same base name in the same folder can supply a cover when embedded art is unavailable. For example, place `track.jpg` beside `track.caf`.

For Apple Lossless, select the file in the web SD browser. The player reads mono or stereo ALAC from MP4/M4A or CAF containers, including files named `.alac`. Decoded PCM flows through the existing volume, mute and optical output path. AAC-in-M4A continues to use the original decoder and its AAC profile restrictions.

## First-time setup

1. Power the radio over USB-C. If no Wi-Fi credentials are saved, it starts the open **ESP32-Radio-Setup** access point.
2. Connect a phone or computer to that access point and open [http://192.168.4.1/](http://192.168.4.1/).
3. Select a scanned network or enter a hidden network name, then save the password. After connecting, open the radio's IP address in a browser.
4. Use **Radio** at `/` or **SD Card** at `/sd`. Open **Settings** at `/settings` to edit stations, time settings, device name, diagnostics, and firmware updates.

## Build and upload

Install PlatformIO Core or the PlatformIO IDE extension and Python 3. The web-page build script uses Python's standard-library `zlib` module.

```sh
pio run -e lilygo-t-display-s3-touch
pio run -e lilygo-t-display-s3-touch -t upload
pio device monitor
```

The project uses the custom dual-OTA/LittleFS layout in [`partitions.csv`](partitions.csv). Firmware dependencies and build settings are in [`platformio.ini`](platformio.ini).

For an already-running radio, the latest stable public GitHub release is checked automatically. Releases must include an application image named `firmware.bin` for OTA. For a fresh installation, use `firmware.factory.bin` from the [latest release](https://github.com/KipiKland/esp32-web-radio-spdif/releases/latest) and follow that release's flashing instructions. Keep `FIRMWARE_VERSION` in [`src/main.cpp`](src/main.cpp) synchronized with the release tag.

## Storage and notes

- The boot splash shows progress while the radio prepares its first station cards, settings, audio, and the SD card. It opens the Radio page when Wi-Fi credentials are saved and Wi-Fi setup on first boot.
- A shared SD directory index uses up to 512 KiB of PSRAM. Boot warms the root directory, and indexing continues in small steps while playback is idle. The touchscreen and web player reuse completed folder listings. Uploads and deletions invalidate the affected folder. Track audio stays on the SD card and tags are read as needed.
- Station settings (including each station's volume) and station artwork are stored in LittleFS. Wi-Fi credentials and time settings use ESP32 Preferences. Older station files without volume values load at the default level of 15.
- The current SD cover is held in PSRAM and served from memory to the web interface. The touchscreen also keeps one decoded playback image in PSRAM for redraws. The SD cover is limited to 256 KiB and the decoded image uses about 33 KiB.
- Settings exports a complete `.bak` file with a versioned manifest and original JPEG/PNG artwork bytes. The browser builds the archive and restores artwork one image at a time; backups are not stored on the radio, avoiding duplicate LittleFS use. The radio-specific `.bak` format can be restored from Settings; older station-only JSON backups remain restorable.
- Settings can import a plain M3U file with HTTP or HTTPS radio URLs as individual stations. The device stages the station list and backup artwork in PSRAM during playback. It saves them to flash when playback is idle, even if the browser is closed.
- The custom partition table reserves two application slots for OTA and a separate filesystem partition for radio data.
- The radio needs an internet connection and a synchronized clock for verified HTTPS access to GitHub releases.
- The repository and releases are public so the device can check/download firmware without storing GitHub credentials.
- A classic M3U, M3U8, or XSPF URL can be saved as a single station. The radio downloads these playlists before trying their HTTP and HTTPS entries in order until decoded audio reaches I²S. If all candidates fail, the player reports the failure and waits for another manual selection or Play command. M3U8 files with HLS tags use the HLS decoder. XSPF playback uses track locations, with relative URLs resolved against the playlist URL or its XML base. Stream format support depends on the bundled ESP32-audioI2S decoder. The touchscreen and player display codec information when it is available from the stream.

## References

- [LILYGO T-Display-S3 documentation and schematics](https://github.com/Xinyuan-LilyGO/T-Display-S3)
- [WM8805 board product listing](https://www.aliexpress.com/item/1005005745718323.html)
- [Project wiring diagram](docs/Schéma%20ESP32-S3%20vers%20WM8805%20et%20DAC.png)
- [Firmware releases](https://github.com/KipiKland/esp32-web-radio-spdif/releases)
- [Changelog](CHANGELOG.md)
