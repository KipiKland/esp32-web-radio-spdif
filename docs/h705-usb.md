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
