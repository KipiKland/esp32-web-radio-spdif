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

The diagnostic uses native 536 × 240 coordinates. The USB radio preview
scales the 320 × 170 LCD layout to the panel and maps touch positions
back to the same layout. Its full-frame refresh is for UI testing only.
Measure display transfer time and audio buffer headroom on both radio
and SD playback before enabling external audio.
