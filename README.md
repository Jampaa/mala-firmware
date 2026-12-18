# WeBuddhist Mala firmware

Firmware for a digital mala (prayer-bead counter) built on an ESP32-C3 Super
Mini with a small OLED screen and one button. It counts on its own, and links
over Bluetooth LE to the
[WeBuddhist Mala iPhone app](https://github.com/Jampaa/webuddhist-mala).

## What it does

- Each press counts one bead. After 108 beads the screen flashes and the mala
  count goes up.
- Holding the button for 3 seconds resets the count.
- The count is saved on the board, so it survives switching off.
- The screen turns off after a minute without a press. The next press wakes
  it and still counts.
- While the app is connected, presses count into the mantra open in the app.
  Beads pressed while apart are offered to the app when it reconnects.

## Parts and wiring

ESP32-C3 Super Mini, 0.96" 128x64 I2C OLED (SSD1306), one push button.

| Part | Pin on the part | Pin on the ESP32 |
| --- | --- | --- |
| OLED | GND | G |
| OLED | VCC | 3.3 |
| OLED | SCL | 9 |
| OLED | SDA | 8 |
| Button | one leg | 10 |
| Button | the diagonally opposite leg | G |

## Put it on the board

1. Clone this repository into a folder named `MalaCounter`. The Arduino IDE
   needs the folder and the `.ino` file to have the same name:

   ```sh
   git clone https://github.com/Jampaa/mala-firmware.git MalaCounter
   ```

2. In the Arduino IDE, install the `esp32` board package (3.x) and the
   `Adafruit SSD1306` library with its dependencies.
3. Open `MalaCounter.ino` and choose the board `ESP32C3 Dev Module`. Set
   Tools > USB CDC On Boot to Enabled to see Serial messages.
4. Connect the board and click Upload.

If the screen stays blank, try changing `OLED_ADDRESS` to `0x3D`.

## Versions

| Firmware | Bluetooth protocol | App |
| --- | --- | --- |
| 1.1.1 | 1 | 1.0.0 |

To release a new version, change `FIRMWARE_VERSION` in `MalaCounter.ino`, add
a row to this table, commit, and tag the commit with the same number (for
example `v1.1.2`).

The Bluetooth protocol is described at the top of `MalaCounter.ino`. The app
has the same IDs and data layout in
`lib/features/mala/data/device/mala_device_protocol.dart`, so a change to one
needs the same change in the other.
