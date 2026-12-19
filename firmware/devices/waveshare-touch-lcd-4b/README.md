# waveshare-touch-lcd-4b: the deck on the 4″ touch panel with audio

The deck's 4×4 board on a [Waveshare ESP32-S3-Touch-LCD-4B](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-4B)
(480×480 ST7701 LCD, GT911 touch, speaker and microphone), over USB, Wi-Fi or Bluetooth with
[Deck Link](../../../docs/link/protocol.md).

It is the [LCD-4's firmware](../waveshare-touch-lcd-4) on the 4B's wiring: the same screens, touch,
pages, Needs you, card, prompts, board panel, Wi-Fi and Bluetooth. Its README shows and explains them.
Only `src/main.cpp`, the board itself, is different, plus `src/sound.cpp`: the speaker plays the
deck's sounds (ask, done, error; [features.md](../../../docs/features.md#sounds-on-a-4-board)), with a
Sound switch on the board's panel. The microphone isn't used yet.
See [Tested](#tested) for what has run on a real board so far.

## Connect it

```sh
pio run -d firmware/devices/waveshare-touch-lcd-4b/idf5 -e idf5 -t upload --upload-port /dev/cu.usbmodem<…>
agentctl link add /dev/cu.usbmodem<…>
agentctl devices scope waveshare-touch-lcd-4b-<id> act    # answer, focus, interrupt; admin to stop
```

Wi-Fi and Bluetooth work as on the LCD-4: see its [Wi-Fi](../waveshare-touch-lcd-4/README.md#wi-fi) and
[Bluetooth](../waveshare-touch-lcd-4/README.md#bluetooth) sections, with `waveshare-touch-lcd-4b-<id>`
as the board's name.

## Build and flash

There is one build, `idf5` (arduino-esp32 3.x: USB, Wi-Fi with TLS 1.3, Bluetooth), and
`idf5-debug`, the same with one-line notes on the USB port: what it found at boot (the expander,
the touch address), and every 5 s how often it started and why, and how many frames the panel took.

```sh
pio run -d firmware/devices/waveshare-touch-lcd-4b/idf5 -e idf5 -t upload --upload-port /dev/cu.usbmodem<…>
```

The first build takes about five minutes (pioarduino rebuilds arduino-esp32's libraries with TLS 1.3).
It shares the LCD-4's display settings (bounce buffers in internal RAM, code from PSRAM); the
comments in [the LCD-4's `idf5/platformio.ini`](../waveshare-touch-lcd-4/idf5/platformio.ini) say why. If
it fails with `No module named 'SCons.Tool.FortranCommon'`, see the fix in
[the 2.1″ board's README](../waveshare-touch-lcd-21/README.md#wi-fi).

| build flag | default | what |
|---|---|---|
| `LCD4B_BOUNCE_PX` | 4800 | pixels in each of the two RGB bounce buffers (whole lines that divide the frame) |
| `LCD4B_ROTATE_180` | 0 | turn the image and the touch 180°. The 4B's panel is upright; the LCD-4's isn't |
| `LCD4B_BL_INVERT` | 1 | backlight brightest at PWM duty 0, as on this board |

## Hardware

No wiring of its own. Pins are from Waveshare's repo for this board
([`pin_config.h`](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4B/blob/main/examples/arduino/libraries/Mylibrary/pin_config.h)
and the `01_HelloWorld` demo). They differ from the LCD-4's almost everywhere:

| part | pins |
|---|---|
| ST7701 RGB | DE 17, VSYNC 3, HSYNC 46, PCLK 9; R 10 11 12 13 14; G 21 8 18 45 38 39; B 40 41 42 2 1 |
| ST7701 init (3-wire SPI) | through the TCA9554: CS EXIO0, SDA EXIO1, SCK EXIO2; Arduino_GFX `st7701_type1_init_operations`, the LCD-4's |
| I²C | SDA 47, SCL 48: TCA9554 0x20, GT911 touch 0x5D, ES8311 0x18, ES7210, QMI8658, PCF85063, AXP2101 |
| TCA9554 | EXIO3 speaker amplifier (on only while a sound plays), EXIO5 touch reset, EXIO6 touch INT, EXIO7 LCD reset |
| backlight | GPIO 4, PWM at 5 kHz, inverted (duty 0 is brightest), as in Waveshare's BSP (`bsp_display_brightness_set`) |
| audio | I²S MCLK 5, BCLK 16, LRCK 7, speaker out 6 (ES8311 at 16 kHz, MCLK 256 × the rate); mic in 15 (unused) |
| BOOT | GPIO 0 |

The AXP2101 power chip is left at its power-on settings, as Waveshare's demos leave it.

## Tested

On a real board (17 December 2026), over USB: the screen upright, touch lined up, the board panel
opens from the top edge, and `agentctl link check` passes (Hello, subscribe once approved, pings,
recovery from garbage on the line). With the deck: approved over USB, paired for Wi-Fi (certificate),
a real agent's tile and card, and the pages sliding to Needs you and back. On 19 December 2026: the
three sounds through the speaker, and the panel's Sound switch.

Not tested yet: answering a prompt from the board, the backlight dimming when idle, Wi-Fi and
Bluetooth. They are the LCD-4's code, but this board hasn't run them.
