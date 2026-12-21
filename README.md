# ESP32 Web Radio with S/PDIF Optical Output

A DIY internet radio built around the **LILYGO T-Display-S3 Touch**. The ESP32-S3 streams compatible internet-radio audio, shows playback information on its touchscreen, and sends digital I2S audio to a **WM8805 S/PDIF interface** for optical output.

<p align="center">
  <img src="docs/IMG_1861.png" alt="The completed ESP32 web radio connected to its WM8805 optical audio board" width="420">
</p>
<p align="center"><em>The assembled radio and optical audio interface.</em></p>

## Features

### Radio and touchscreen

- Plays compatible MP3, AAC, and Ogg internet-radio streams over Wi-Fi at 48 kHz I²S output.
- A direct station has 15 seconds to produce its first audio samples. The radio retries twice at 15-second intervals, then shows **Station unavailable**. Press Play to try again or select another station at any time. Playlist entries keep their own fallback timers. Once audio starts, automatic reconnection continues without the startup limit.
- Plays SD FLAC and ALAC at their native sample rates up to 96 kHz. SD files above 96 kHz are rejected with a brief message.
- Shows the station or track, artwork, metadata, and gloss-enamel codec, sample-rate, and bit-depth badges.
- Use Previous and Next to change stations or move through tracks in the current SD folder. Use Play/Pause for SD playback, Stop to end playback, and Volume for the slider and Mute.
- Touchscreen Settings provides SD card ejection, Wi-Fi reset, firmware updates, and a Restart button with confirmation.

### Browser interface

Open the radio's IP address in a browser. The **Radio**, **SD Card**, and **Settings** tabs work on desktop and phone browsers. Radio and SD Card share a player, so you can switch tabs while the current station or track keeps playing.

- **Radio:** choose a station and see its artwork, available track metadata, and stream bitrate. The web and touchscreen volume controls share a 0–21 range. Each station remembers its volume and starts at 15 by default.
- **SD Card:** browse folders, check free space, and play supported audio files. Use Previous and Next within the playing track's folder or seek with the timeline when the track supports it. The player shows sample rate and bit depth for FLAC and ALAC, plus artist, album, and cover art when available.
- **Station editor:** manage up to 64 stations; add, edit, remove, reorder, and upload station artwork. Export or restore station names, stream URLs, and per-station volume as a JSON file; artwork is not included.
- **Artwork:** upload JPEG or PNG files up to 256 KiB. Large images can be resized to fit 192 x 192 pixels, and saved artwork can be optimized in place.
- **Device settings:** set the hostname advertised on the local network, one NTP server, and a time zone. Time synchronization starts once the radio has joined the saved Wi-Fi network and received an IPv4 address. It pauses if the connection or address is lost and resumes on reconnection. The setup hotspot does not start NTP. Choose **Test time sync** to query the entered server before saving. This test does not set the clock or change the saved server. Older settings keep the first valid server.
- **Wi-Fi provisioning:** on first boot, scan nearby networks and connect through the radio's setup access point. Hidden network names can be entered manually.
- **Diagnostics:** enable **Web diagnostics** in Settings to open the graphical **Diagnostics** tab at `/diagnostics`. The web and USB serial switches are independent and saved across restarts. Both are available during Wi-Fi setup and default to off once setup completes.
- **Network & clock** shows the reset reason, Wi-Fi channel, modem sleep verification, firmware connection attempts and disconnect events since boot. Disconnects include failed associations. The HTTP timing maxima separate time spent serving clients from time spent between service calls. Large transfers can raise the first value. An idle socket is released only if another client is queued and the first has sent no data for at least 250 ms.
- **Firmware updates:** view the installed firmware version and release date, and check the latest stable GitHub release automatically about once an hour or on demand. The update worker allocates its 12 KiB stack only for a check or installation. During playback, low internal memory can defer a check. Automatic checks retry after a minute. Installation requires confirmation, stops playback, and displays a progress modal on the touchscreen and web interface until the radio restarts.

The browser pages are embedded in firmware and gzip-compressed at build time. They are served compressed when supported by the browser and uncompressed otherwise.

### Web interface in v1.9.0

<p>
  <img src="docs/web-radio-v1.9.png" alt="Radio tab with a gloss-enamel MP3 badge, playback controls, and the station grid" width="900">
</p>
<p>
  <img src="docs/web-sd-v1.9.png" alt="SD Card tab on a phone-sized screen with FLAC, 96 kHz, and 24-bit badges, cover art, and track progress" width="320">
  <img src="docs/web-diagnostics.png" alt="Diagnostics tab showing simulated SD playback, live gauges and history charts" width="540">
</p>
<p><em>Current web pages rendered with sample station, track, and diagnostic data.</em></p>

### Playback icons and touchscreen controls

<img src="docs/icons/gloss-enamel/codec-aac.png" alt="AAC"> <img src="docs/icons/gloss-enamel/codec-alac.png" alt="ALAC"> <img src="docs/icons/gloss-enamel/codec-flac.png" alt="FLAC"> <img src="docs/icons/gloss-enamel/codec-mp3.png" alt="MP3"> <img src="docs/icons/gloss-enamel/codec-ogg.png" alt="Ogg"> <img src="docs/icons/gloss-enamel/codec-opus.png" alt="Opus"> <img src="docs/icons/gloss-enamel/sample-rate-96000hz.png" alt="96 kHz"> <img src="docs/icons/gloss-enamel/bit-depth-24bit.png" alt="24-bit">

<img src="docs/touchscreen-controls-v1.9.png" alt="Gloss-enamel touchscreen icons for Previous, Play, Pause, Stop, Next, Volume, Mute, and Unmute" width="720">

The bottom row stays available when the volume dialog is open. Press Home to browse stations, SD tracks, or device settings. The volume and mute state are shared with the web player.

### Web diagnostics

Under **Settings > Firmware updates & diagnostics**, enable **Web diagnostics** and select the **Diagnostics** tab. The page works offline on the local network. Use the chart legends to hide individual lines and inspect points by touch, mouse or arrow keys. Pause freezes the dashboard without pausing playback. Export the selected 1, 5 or 15 minutes of measurements and the event log as separate CSV files.

### Playback buffering

Direct internet streams aim for five seconds of input above the decoder threshold, or eight seconds for stations with decoder waits or two seconds of critical reserve during this boot. The initial bitrate comes from the stream when available and defaults to 128 kbps. Prefill is bounded by capacity and a ten-second wait. Direct startup also leaves time for decoding before the existing connection timeout. HLS retains its own buffering. Radio reserve below three seconds limits background work, below 1.5 seconds is critical and below half a second is an emergency.

SD playback targets 128, 192 or 256 KiB depending on format and rate, with up to 500 ms of prefill after header processing. Reads normally coast between 80% and 90% full. Below 40% is low and below 20% is critical. Short remaining playback time and slow reads can trigger protection earlier. A fully buffered ending is exempt. ALAC feeds decoded PCM to the input ring.

Protection delays optional work and never pauses a playing track to rebuild reserve. Recovery takes 1.5 seconds of improved conditions for radio or 250 ms for SD. Usable reserve excludes the decoder threshold. Decoded PCM and the DMA queue estimate are separate. Peak task wait includes the normal queue wait. Decoder waits count entries into insufficient input and can occur without audible gaps. CSV pressure values 0 through 3 mean normal, low, critical and emergency.

While web diagnostics are enabled, the radio samples every two seconds and keeps the last 15 minutes in PSRAM, even with the dashboard closed. Restarting the radio or disabling web diagnostics clears the measurements. History loads newest first. Historical CSV rows identify sources by station or SD playback ID. The browser keeps up to 300 events until you reload or leave the page. The device keeps only the latest eight web events, so long gaps can miss events. Refresh and history preferences are local to the browser. Automatic dashboard refresh runs every second when idle and every two seconds during playback. Critical buffer levels slow refresh to every five seconds. Hidden tabs stop polling.

Under **Device resources > Memory**, the largest free block shows how much internal RAM a single allocation could use. Free DMA RAM is the portion of free internal RAM available for DMA. These figures overlap. Expand **Minimum free stack** to see the lowest unused space recorded for each task since it started. The main loop, audio feed and SD worker readings refresh every ten seconds while the dashboard is open. The updater reports after it finishes. A dash means no reading is available.

Reserve is an estimate. SD uses recent consumption and radio prefers the stream bitrate. Low and critical warnings start below 1 and 0.25 seconds for SD, or 3 and 1 seconds for radio. When the rate is unknown the thresholds are 25% and 10% full. An input underrun means the decoder ran out of input. It does not prove an audible dropout. The signal path shows the configured output and I2S state. The device cannot verify optical receiver lock.

Run `python test/diagnostics_browser.py` with Chrome installed to check the page at four widths using simulated data. Set `CHROME` to the browser executable if needed.

### Serial diagnostics

The PlatformIO monitor passes ANSI cursor commands through in raw mode. If you already have the monitor open, close it and reopen it in the VS Code integrated terminal so it picks up the project settings.

Enable **Serial diagnostics** under **Settings > Firmware updates & diagnostics** and open the USB serial port at 115200 baud in an ANSI/VT100-compatible terminal. Use a window at least 80 columns wide and 37 rows tall. The SD rows report state, SPI speed, mount generation, space, indexed folders, errors, mount attempts and the last card event using cached data. The fixed dashboard updates playback, codec, bit depth, sample rate, MCLK, input buffer, and DMA recovery details in place. It shows the station for web radio and the file name and elapsed time for SD playback. Both modes show the Wi-Fi status and device IP. The NTP peer IP comes from the last successful time sync. ESP status, internal RAM, PSRAM, flash, filesystem, and NTP have dedicated rows. The last diagnostic event stays visible until another event replaces it. The M3U/XSPF section shows the latest resolved stream URL and its result, plus two earlier attempts. Long URLs are shortened. Firmware image size and filesystem usage are sampled while playback is idle.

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
  <img src="docs/esp32-radio-wm8805-microsd-wiring.svg" alt="English wiring diagram showing the T-Display-S3 Touch connections to the WM8805 and SPI microSD modules" width="950">
</p>

### Soldering and connection steps

1. **Disconnect power.** Unplug USB-C and any other supply before soldering or changing wires.
2. **Identify the connectors.** Verify the P2 pads/pins on your T-Display-S3 and the CN3 labels on your WM8805 board. Board revisions and connector orientation can differ; follow the silkscreen and verify the pin-1 end rather than relying only on a photo.
3. **Prepare six short wires.** Keep the I2S wires short and insulated. Fit a header or solder each wire to the corresponding P2/CN3 connection in the table.
4. **Inspect the joints.** Check for solder bridges, loose strands and reversed connector orientation. With a multimeter, verify ground continuity and check that 5 V is not shorted to ground or an I2S signal.
5. **Check power and logic levels.** This reference wiring uses 5 V on CN3-2 and a common ground. ESP32-S3 GPIO signals are 3.3 V; never connect 5 V to GPIO 1, 2, 10 or 11. WM8805 board accepts 3.3 V logic on its I2S inputs. No need to power the module from a separate 5 V supply, Use +5V from ESP and connect grounds together.
6. **Power up and test.** Connect USB-C, configure Wi-Fi, start a station, then connect a TOSLINK cable from the WM8805 output to an optical DAC or receiver.

The project wiring uses GPIO 10 and GPIO 11 for I2S. Do not attach another peripheral that also uses those pins. If your WM8805 module has a different connector pinout or power requirement, do not assume the table applies; verify its documentation first.

### Optional micro-SD wiring

Connect the SPI microSD module with a common ground and 3.3 V power. Use a module that accepts a 3.3 V supply and 3.3 V SPI signals.

| SD module signal | T-Display-S3 LCD | H705 AMOLED Touch 1.91" |
| --- | --- | --- |
| CS | P1-10 / GPIO 43 | P6-6 / GPIO 11 |
| CLK / SCK | P1-9 / GPIO 44 | P6-9 / GPIO 14 |
| MOSI / DI | P2-6 / GPIO 12 | P6-7 / GPIO 12 |
| MISO / DO | P2-5 / GPIO 13 | P6-8 / GPIO 13 |
| VCC | P2-12 / 3.3 V | P6-1 / 3.3 V |
| GND | P2-2 / common ground | P6-11 / common ground |

Format the card as FAT32. Insert it before or after boot. The radio detects the card and mounts it in the background. Open the radio's **SD card** page at `/sd` to browse folders, check capacity and free space, and play supported files: `.aac`, `.mp3`, `.ogg`, `.wav`, `.flac`, `.opus`, and `.m4a`, plus Apple Lossless tracks named `.alac` or `.caf`.

### Insertion, removal and ejection

Use **Eject SD card** in touchscreen Settings or the web SD Card tab. Confirm if an SD track is playing. Finish or cancel any active upload first. Wait for **Safe to remove SD card** before removing it. Removing a card during a write can corrupt the filesystem. Internet radio stays selected when a card is inserted or ejected. Removing the source of a playing SD track stops that track without starting an internet station.

With the default SPI wiring, idle checks run about every two seconds, or every five seconds during internet radio when its buffer allows. A low buffer can delay detection. During active SD playback the firmware monitors existing file reads. A fully buffered track can continue until the next card access. After ejection the firmware waits for two absence checks before allowing automatic remount. If you exchange cards too quickly for removal to be observed, use **Mount SD** on the device or **Mount SD card** in the browser.

A reader with a dedicated active-low card detect switch can use a free input GPIO. Define SD_DETECT_PIN with that GPIO number in the board build flags. The firmware enables the internal pull-up. Leave it undefined for SPI-only detection.

The browser keeps its upload queue in IndexedDB. Reinsert the original card and select **Resume upload**. A new mount invalidates old playback and write requests. A fingerprint of the card CID binds the queue to the original card. If the CID cannot be read, resumption is limited to that mount. Cancel the old queue and select the files again after remounting. The device can resume the last interrupted file at its confirmed offset when the session, card and partial file size still match. An unexpected removal can leave a hidden .radio-upload-*.part file.

### Folder playback

SD playback advances automatically in natural filename order within the current folder (2 before 10) and stops after its last track. Stop cancels the pending transition. A short gap is possible while the next decoder and artwork load. Both interfaces use the same Previous and Next commands, even when browsing another folder.

The touchscreen and web browser show 32 entries per page. Use the arrows above the touchscreen cards or the page buttons on the web. Each page lists folders first and sorts names numerically. Playback order spans the entire folder. Uncached pages load incrementally and can take longer when audio needs the card.

The player reads embedded JPEG or PNG covers up to 256 KiB from ID3 tags (including WAV ID3 chunks), FLAC picture blocks, MP4/M4A cover atoms, and Ogg Vorbis or Opus cover tags. For any SD track, a JPEG or PNG with the same base name in the same folder can supply a cover when embedded art is unavailable. For example, place `track.jpg` beside `track.caf`.

For Apple Lossless, select the file in the touchscreen or web SD browser. The player reads mono or stereo ALAC from MP4/M4A or CAF containers, including files named `.alac`. Decoded PCM flows through the existing volume, mute and optical output path. AAC-in-M4A continues to use the original decoder and its AAC profile restrictions.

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

The radio checks the latest stable public GitHub release automatically. Keep `FIRMWARE_VERSION` in [`src/main.cpp`](src/main.cpp) synchronized with the release tag. Attach the application image for each supported board under its own OTA filename.

| PlatformIO environment | Application image | GitHub release filename |
| --- | --- | --- |
| `lilygo-t-display-s3-touch` | `.pio/build/lilygo-t-display-s3-touch/firmware.bin` | `firmware.bin` |
| `h705-usb` | `.pio/build/h705-usb/firmware.bin` | `firmware-h705-usb.bin` |

The H705 USB build enables microSD storage and leaves audio disabled. It offers **Update now** only when a newer release includes its own image. **Cancel** returns to **Check for update**. For a fresh LCD installation, use `firmware.factory.bin` from the [latest release](https://github.com/KipiKland/esp32-web-radio-spdif/releases/latest) and follow that release's flashing instructions.

## Storage and notes

- The boot splash shows progress while the radio prepares its first station cards, settings, audio, and the SD card. It opens the Radio page when Wi-Fi credentials are saved and Wi-Fi setup on first boot.
- A shared SD directory index uses up to 512 KiB of PSRAM. After each mount, indexing starts at the root and progresses in small steps while playback is idle. The touchscreen and web player reuse completed folder listings. Uploads and deletions invalidate the affected folder. Track audio stays on the SD card and tags are read as needed.
- Station settings (including each station's volume) and station artwork are stored in LittleFS. Wi-Fi credentials and time settings use ESP32 Preferences. Older station files without volume values load at the default level of 15.
- The current SD cover is held in PSRAM and served from memory to the web interface. The touchscreen also keeps one decoded playback image in PSRAM for redraws. The SD cover is limited to 256 KiB and the decoded image uses about 12 KiB.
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
