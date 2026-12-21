# LilyGO T-Display-S3 AMOLED Touch 1.91" (H705)

Use USB power and the external microSD module. Leave the WM8805
disconnected. The LCD wiring uses GPIO2 for LRCK, which conflicts with
the H705 touch controller's I2C clock.

| PlatformIO environment | Purpose |
| --- | --- |
| `lilygo-t-display-s3-touch` | Original LCD radio, the default build |
| `h705-display-test` | Touch calibration with 24 targets |
| `h705-usb` | Radio interface, Wi-Fi provisioning, web UI and microSD storage |

Always select an explicit H705 environment for upload. Check the port
with `pio device list` and replace COM6 if the device has moved.

```powershell
pio run -e h705-usb -t upload --upload-port COM6
pio device monitor --port COM6 --baud 115200
```

On first boot, connect to the hotspot named on screen and open
http://192.168.4.1/ to configure Wi-Fi. After connection, check the menu,
touch targets and web interface. The USB test skips audio startup
and blocks installation of LCD releases over the air. Use USB to return
to the diagnostic with `pio run -e h705-display-test -t upload --upload-port COM6`.

Both H705 builds use native 536 × 240 landscape coordinates. The radio
preview shows up to four stations. Tap a logo or its label to open the
player, swipe to browse, and use the home key to switch screens.
The display transfers the band from the first changed row to the last.
Measure transfer time and audio buffer headroom for radio and SD separately
before enabling external audio.

To check the native layout, select the first and fourth visible stations,
then swipe to the end of the list. Check that the last station is reachable.
Open Settings, choose Restart and tap Cancel to verify dialog alignment.

## Idle CPU checkpoint before WM8805 integration

Keep the H705 and the original LCD in the same project. Build both profiles
after shared changes. Keep the LCD as the default and explicitly select
`h705-usb` for this board. The next hardware step is WM8805 I2S output
on the H705, followed by separate radio and SD playback tests for uninterrupted
audio and matching web and touchscreen controls.

Measure with the station menu visible, Wi-Fi connected, the SD card ready
and no playback or uploads. Discard results if the panel is black or the
reported board differs. In **Diagnostics** open **CPU by task · idle only**
and select **Measure for 5 seconds**. Repeat with live monitoring paused.
Compare core 0 and core 1 separately. IDLE rows are spare capacity. Loop
timings include waits and preemption. Starting playback cancels the sample.

The H705 tracks drawing requests and limits interactive updates to 30 Hz.
An unchanged screen gets a fallback comparison once a second. Page changes
still force a full transfer and one replay after 120 ms. Check scrolling,
the clock, SD browsing, dialogs and remote controls after a display change.

On 2026-12-21 the H705 USB build with audio disabled and SD mounted gave
the following dashboard readings at approximately 2.1-second intervals.

| Station menu at rest | Samples | Core 0 mean | Core 1 mean |
| --- | ---: | ---: | ---: |
| Before display optimization | 5 | 38.4% | 0.2% |
| After optimization | 5 | 21.0% | 0.2% |
| Follow-up | 12 | 18.4% | 0.25% |
| Adaptive idle delay | 12 | 10.58% | 0.25% |
| Adaptive delay and GPIO21 touch interrupt | 12 | 8.83% | 0.17% |

The adaptive delay is specific to the H705. At rest the loop yields for
up to 5 ms, capped by the next touch scan. Touch gestures, scrolling,
playback, SD indexing and uploads keep the original 1 ms delay. The LCD
profile retains its 1 ms delay throughout.

With the menu visible, separate five-second task profiles before and after
this change showed core 0 busy time falling from 25.50% to 12.04% and
loop frequency from 895 to 256 calls/s. Twelve local GET requests to
`/api/player` averaged 20.7 ms before and 21.9 ms after the change.

During separate five-second task profiles, time spent inside
`display.present()` fell from 28.97% to 1.25% of elapsed time.
Repeat these measurements with I2S enabled before comparing audio builds.

The GPIO21 falling edge signals new CST816T data. The main loop reads I2C
and tracks gestures at the original 10–15 ms intervals. A 60 ms idle poll
checks for missed contacts. If a new contact arrives without an edge, normal
polling resumes until a new contact signals an interrupt. The USB test
recorded 160 edges and zero missed contacts reported by the fallback during
scrolling, Home navigation and Restart/Cancel tests. The polling baseline
is commit `ed45066`.

## microSD storage

The display uses SPI2. The external card uses SPI3 (HSPI) on P6 pins
6 through 9. Open `/sd` to check capacity, browse folders, upload tracks
and eject the card. With a card mounted, Home cycles from the station
list to the SD browser and then to Settings. Playback requires the audio build.

## Proposed WM8805 wiring for the next audio build

The current `h705-usb` build leaves I2S disabled. This pin plan
is for the six-pin CN3 module documented in the [project README](../README.md).
Check the actual module's pin 1, 5 V supply rating and compatibility with
3.3 V logic before connecting. Power off and disconnect USB and battery
while wiring. Use short wires and a single supply.

Find P6 by the 3V3 end (pin 1) followed by GPIO1. GPIO16 is at the
opposite end (pin 14). Do not count from a photo of the reverse side.

| WM8805 input | H705 P6 pin | Signal on H705 |
| --- | --- | --- |
| CN3-1 GND | 11 | GND |
| CN3-2 VDD | 12 | USB VBUS (5 V with USB power) |
| CN3-3 MCLK | 2 | GPIO1 |
| CN3-4 LRCK / WS | 10 | GPIO15 |
| CN3-5 BCLK | 5 | GPIO10 |
| CN3-6 SDATA | 14 | GPIO16 |

P6-13 is also VBUS. Leave it unused. Never connect VBUS to a GPIO.
GPIO2 and GPIO3 carry touch I2C. Reserve P6 pins 6 through 9 for the
external microSD module in the order CS (GPIO11), MOSI (GPIO12),
MISO (GPIO13), SCK (GPIO14).

Sources are the [LilyGO Touch schematic, sheets 2 and 4](https://github.com/Xinyuan-LilyGO/LilyGo-AMOLED-Series/blob/master/schematic/T-Display-S3-AMOLED-Touch.pdf)
and the [LilyGO external SD pin table](https://github.com/Xinyuan-LilyGO/LilyGo-AMOLED-Series#t-display-s3-amoled-pinout).
