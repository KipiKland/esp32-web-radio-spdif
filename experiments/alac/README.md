# Native-rate ALAC prototype

This standalone firmware plays ALAC from an M4A file on the radio's SPI SD card. Espressif's M4A parser and ALAC decoder feed one stereo I2S transmitter on the existing WM8805 pins. The transmitter follows 44.1, 48, 88.2 or 96 kHz sources. Other rates produce a serial error. Mono is duplicated to stereo. The output stage applies volume and mute, packs PCM into 32-bit I2S slots, and keeps up to 24 meaningful bits.

The normal radio builds from the repository root. Flashing this prototype temporarily replaces the player, TFT and web controls on the test board. Both targets use the radio's partition layout.

## Build and run

Run these commands from the repository root, substituting your board's port for COM4.

```sh
pio run -d experiments/alac
pio run -d experiments/alac -t upload --upload-port COM4
pio device monitor -p COM4 -b 115200
```

Send a command followed by Enter. To play your own file, enter its absolute SD path, such as `/Music/track.m4a`. Espressif's streaming parser requires the M4A index (`moov`) before the media data (`mdat`). FFmpeg can move the index without re-encoding the audio.

```sh
ffmpeg -i original.m4a -map 0:a:0 -c:a copy -movflags +faststart test.m4a
```

Use `+` and `-` to change volume in ten-point steps, `m` to toggle mute and `q` to stop playback. At end of file the I2S clock keeps running at the selected rate so the receiver's display can be checked.

## Hardware checks

At 100% volume with mute off, send each command separately. Check that the DAC reports the same rate, then switch back. The two half-second stereo tones are included in the firmware. A PASS checks the decoded format, frame count and CRC-32 of every stereo word submitted to I2S against independently decoded FFmpeg PCM.

| Source | Command | Expected format | Stereo frames | PCM CRC-32 |
| --- | --- | --- | ---: | --- |
| Flash or SD | `96` or `sd96` | 96 kHz, 24-bit | 48,000 | `3b6b02d9` |
| Flash or SD | `44` or `sd44` | 44.1 kHz, 16-bit | 22,050 | `c89ea978` |

The SD checks create `/alac-prototype-test.tmp`, reopen it through the regular SD playback path, then remove it. They stop if that path already exists. The flash checks work without a card. For a sustained playback test, use a longer ALAC file representative of your library and listen for dropouts. The SD bus starts at the radio's existing 4 MHz setting.

To restore the full radio, run the following from the repository root.

```sh
pio run -e lilygo-t-display-s3-touch -t upload --upload-port COM4
```
