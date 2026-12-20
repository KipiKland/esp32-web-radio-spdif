# LilyGO T-Display-S3 AMOLED Touch 1.91" (H705)

Connect only USB for this test. Leave the WM8805 and microSD module
disconnected. The LCD wiring uses GPIO2 for LRCK, which conflicts with
the H705 touch controller's I2C clock.

| PlatformIO environment | Purpose |
| --- | --- |
| `lilygo-t-display-s3-touch` | Original LCD radio, the default build |
| `h705-display-test` | AMOLED colour bars and touch coordinates |
| `h705-usb` | Radio interface, Wi-Fi provisioning and web UI |

Always select an explicit H705 environment for upload. Check the port
with `pio device list` and replace COM6 if the device has moved.

```powershell
pio run -e h705-usb -t upload --upload-port COM6
pio device monitor --port COM6 --baud 115200
```

On first boot, connect to the hotspot named on screen and open
http://192.168.4.1/ to configure Wi-Fi. After connection, check the menu,
touch targets and web interface. The USB test skips audio and SD startup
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

## Proposed WM8805 wiring for the next audio build

The current `h705-usb` build leaves I2S and SD disabled. This pin plan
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
MISO (GPIO13), SCK (GPIO14). Leave SD disconnected for the I2S test.

Sources are the [LilyGO Touch schematic, sheets 2 and 4](https://github.com/Xinyuan-LilyGO/LilyGo-AMOLED-Series/blob/master/schematic/T-Display-S3-AMOLED-Touch.pdf)
and the [LilyGO external SD pin table](https://github.com/Xinyuan-LilyGO/LilyGo-AMOLED-Series#t-display-s3-amoled-pinout).
