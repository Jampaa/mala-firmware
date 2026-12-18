# WeBuddhist Mala firmware

Firmware for a digital mala (prayer-bead counter) built on an ESP32-C3 Super
Mini with a small OLED screen and two buttons. It counts nine mantras on its
own, and links over Bluetooth LE to the
[WeBuddhist Mala iPhone app](https://github.com/Jampaa/webuddhist-mala).

## Buttons

| Action | What happens |
| --- | --- |
| Press Count | Counts one bead |
| Hold Count for 3 seconds | Resets the count on the screen |
| Press Switch | Goes to the next mantra; after the last comes the first |
| Hold both for 1 second | Locks the buttons, or unlocks them |

Pressing both never counts a bead or changes the mantra. Switching the mala
off also unlocks it.

## What it does

- After 108 beads the screen flashes and the mala count goes up.
- Each mantra keeps its own count: Itipiso, Akshobhya, Vajrasattva 100 (the
  100-syllable mantra), Vajrasattva, Green Tara, Padmasambhava,
  Prajnaparamita, Avalokiteshvara and Manjushri.
- The counts are saved on the board, so they survive switching off.
- The screen turns off after a minute without a press (5 seconds while
  locked). Count wakes it and still counts; Switch only wakes it.

## With the app

- While the app is connected, the screen shows "Phone mantra" and presses
  count into the mantra open in the app. Change the mantra on the phone: the
  Switch button can't do it yet.
- After the app disconnects, the mala goes on from that count. Press Switch to
  go to the mala's own nine mantras.
- Beads pressed while apart are offered to the app when it reconnects, as one
  number: the app does not yet know which of the nine mantras they were for.
- The nine counts on the mala are separate from the app's counts.

## Parts and wiring

ESP32-C3 Super Mini, 0.96" 128x64 I2C OLED (SSD1306), two push buttons.

| Part | Pin on the part | Pin on the ESP32 |
| --- | --- | --- |
| OLED | GND | G |
| OLED | VCC | 3.3 |
| OLED | SCL | 9 |
| OLED | SDA | 8 |
| Count button | one leg | 10 |
| Count button | the diagonally opposite leg | G |
| Switch button | one leg | 7 |
| Switch button | the diagonally opposite leg | G |

A mala with only the Count button works too, as it did with firmware 1.1.1.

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
| 2.0.0 (not yet tested on a board) | 1 | 1.0.0 |
| 1.1.1 | 1 | 1.0.0 |

Updating from 1.1.1 keeps the count: it is shown as "Phone mantra".

To release a new version, change `FIRMWARE_VERSION` in `MalaCounter.ino`, add
a row to this table, commit, and tag the commit with the same number (for
example `v2.0.1`).

The Bluetooth protocol is described at the top of `MalaCounter.ino`. The app
has the same IDs and data layout in
`lib/features/mala/data/device/mala_device_protocol.dart`, so a change to one
needs the same change in the other.
