// Digital mala: ESP32-C3 Super Mini + 0.96" 128x64 I2C OLED (SSD1306) + two
// buttons, with a Bluetooth LE link to the WeBuddhist Mala app.
//
// Count button: each press is one bead. After 108 beads the mala is complete:
// the screen flashes, the mala count goes up and the beads start again from
// zero. Hold it for 3 seconds to reset the count on the screen to zero.
// Switch button: goes to the next mantra. Each mantra keeps its own count.
// Both held for a second: locks the buttons, or unlocks them. Pressing both
// never counts a bead or changes the mantra. Switching off also unlocks.
// The counts are kept in the board's flash, so they survive switching off.
// The screen turns off after a minute without a press, to spare the OLED.
// The Count button brings it back and still counts; the Switch button only
// brings it back.
//
// Bluetooth: the mala advertises as "WeBuddhist Mala XXXX" (XXXX from the
// chip's address, so two malas can be told apart) and the app connects to
// it. While connected, a Bluetooth sign shows at the top right, each press
// counts into the mantra open in the app, and the screen shows that mantra's
// count. The app chooses the mantra then: the Switch button only says so.
// After the app is gone the mala goes on from the app's count, until the
// Switch button is pressed. Presses made while not connected are offered to
// the app the next time it connects, as one number for all mantras.
//
// Wiring:
//   OLED GND -> G        OLED VCC -> 3.3
//   OLED SCL -> 9        OLED SDA -> 8
//   Count button:  one leg -> 10, the diagonally opposite leg -> G
//   Switch button: one leg -> 7, the diagonally opposite leg -> G
//
// Arduino IDE:
//   Board: "ESP32C3 Dev Module" (esp32 board package 3.x; it brings the BLE
//   library). Tools > USB CDC On Boot: Enabled, to see Serial messages.
//   Libraries (Library Manager): "Adafruit SSD1306", which also installs
//   "Adafruit GFX Library" and "Adafruit BusIO".
//
// ---- Bluetooth protocol, version 1 ----
// The app has the same UUIDs and byte layout in
// lib/features/mala/data/device/mala_device_protocol.dart; change both.
// Numbers are unsigned 32-bit, little-endian.
//
// Service  ffb70001-7649-443b-a87c-317a20d5002c
//   State    ffb70002-...  read, notify. 12 bytes:
//              beads   every press since this firmware first ran; it never
//                      goes back, so the app counts the difference
//              shown   the count of the mantra open in the app, as far as
//                      the mala knows; on the screen while connected
//              resets  how many times the button was held to reset
//            Notified after every press, reset and count the app sends.
//   Command  ffb70003-...  write. The first byte says what to do:
//              0x01 + count  show this count (the app's count for its mantra)
//              0x02          find my mala: flash the screen
//   Firmware ffb70004-...  read. The version below, as text.

#include <Wire.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>

constexpr char FIRMWARE_VERSION[] = "2.0.0";

#define SERVICE_UUID "ffb70001-7649-443b-a87c-317a20d5002c"
#define STATE_UUID "ffb70002-7649-443b-a87c-317a20d5002c"
#define COMMAND_UUID "ffb70003-7649-443b-a87c-317a20d5002c"
#define FIRMWARE_UUID "ffb70004-7649-443b-a87c-317a20d5002c"

constexpr uint8_t COMMAND_SHOW_COUNT = 0x01;
constexpr uint8_t COMMAND_FIND = 0x02;

constexpr uint8_t SDA_PIN = 8;
constexpr uint8_t SCL_PIN = 9;
constexpr uint8_t COUNT_PIN = 10;
constexpr uint8_t SWITCH_PIN = 7;

constexpr int16_t SCREEN_WIDTH = 128;
constexpr int16_t SCREEN_HEIGHT = 64;
constexpr uint8_t OLED_ADDRESS = 0x3C;  // A few modules use 0x3D.

constexpr uint32_t BEADS_PER_MALA = 108;
constexpr uint32_t DEBOUNCE_MS = 30;
constexpr uint32_t RESET_HOLD_MS = 3000;
constexpr uint32_t LOCK_HOLD_MS = 1000;
constexpr uint32_t FLASH_MS = 500;         // The screen's flash when a mala is complete.
constexpr uint8_t FIND_FLASHES = 5;        // "Find my mala": five quick flashes.
constexpr uint32_t FIND_FLASH_MS = 150;
constexpr uint32_t SCREEN_OFF_MS = 60000;  // A minute without a press.
constexpr uint32_t LOCKED_SCREEN_OFF_MS = 5000;  // Sooner while locked: presses in a bag wake it.
constexpr uint32_t REDRAW_MS = 1000;       // While on, the screen is redrawn this often.
constexpr uint32_t PHONE_HINT_MS = 2000;   // "Switch on the phone" shows this long.

// What the screen can count. The first is the mantra open in the app; the
// rest are the app's mantras, for counting without it.
struct Page {
  // Where its count is saved. For a mantra, the start of its id in the app.
  // Never change a key: its count would be lost.
  const char* key;
  // At most 18 letters, to leave room for the signs. The font has no Tibetan.
  const char* name;
};
constexpr Page PAGES[] = {
  {"total", "Phone mantra"},  // Firmware 1 saved its only count here.
  {"665e78c3", "Itipiso"},
  {"5d3deef3", "Akshobhya"},
  {"facec15b", "Vajrasattva 100"},
  {"e8bbcb28", "Vajrasattva"},
  {"79b32a6e", "Green Tara"},
  {"ef625c6b", "Padmasambhava"},
  {"08975538", "Prajnaparamita"},
  {"906c2855", "Avalokiteshvara"},
  {"3cc99511", "Manjushri"},
};
constexpr uint8_t PAGE_COUNT = sizeof(PAGES) / sizeof(PAGES[0]);
constexpr uint8_t PHONE_PAGE = 0;
constexpr uint8_t FIRST_MANTRA = 1;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);  // -1: no reset pin
Preferences saved;

uint32_t counts[PAGE_COUNT] = {};  // Hold to reset; the app sets the phone page's.
uint8_t page = FIRST_MANTRA;       // The one on the screen. Always PHONE_PAGE while connected.
bool locked = false;
uint32_t beads = 0;   // Every press. Never reset: the app counts from the difference.
uint32_t resets = 0;  // Every hold-to-reset, so the app can reset its count too.
uint32_t lastPressAt = 0;
uint32_t drawnAt = 0;
bool screenOn = true;
bool phoneHint = false;  // Whether the screen says to switch on the phone.
uint32_t phoneHintAt = 0;

// Screen flashes: the display is inverted and put back, flipsLeft times in all.
uint8_t flipsLeft = 0;
uint32_t flipEveryMs = 0;
uint32_t flippedAt = 0;
bool inverted = false;

BLECharacteristic* stateCharacteristic = nullptr;

// The Bluetooth callbacks run on the Bluetooth task, not in loop(). They only
// hand work over to loop(), which alone uses the screen and the flash.
struct Command {
  uint8_t type;
  uint32_t count;
};
QueueHandle_t commands;
volatile bool connected = false;
bool showsConnected = false;  // Whether the screen shows the Bluetooth sign.

// Declared before the first function: the Arduino IDE writes the functions'
// prototypes above it, and they need these types.
enum class Press { None, Count, Hold, Switch, Both };
enum class Align { Left, Center, Right };

uint32_t readUInt32(const uint8_t* bytes) {
  return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

void writeUInt32(uint8_t* bytes, uint32_t value) {
  bytes[0] = value;
  bytes[1] = value >> 8;
  bytes[2] = value >> 16;
  bytes[3] = value >> 24;
}

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer*) override {
    connected = true;
  }
  // Advertising starts again by itself (advertiseOnDisconnect below).
  void onDisconnect(BLEServer*) override {
    connected = false;
  }
};

class CommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic) override {
    const uint8_t* data = characteristic->getData();
    const size_t length = characteristic->getLength();
    if (length == 0) return;
    Command command{data[0], 0};
    if (command.type == COMMAND_SHOW_COUNT) {
      if (length < 5) return;
      command.count = readUInt32(data + 1);
    } else if (command.type != COMMAND_FIND) {
      return;  // From a newer app: ignored.
    }
    xQueueSend(commands, &command, 0);
  }
};

// One button, read once per loop. Contact bounce shorter than DEBOUNCE_MS is
// ignored.
struct Button {
  const uint8_t pin;
  bool held = false;
  uint32_t pressedAt = 0;
  bool lastReading = false;
  uint32_t changedAt = 0;

  // Returns true when the button has just been let go.
  bool update(uint32_t now) {
    const bool reading = digitalRead(pin) == LOW;  // Pressed connects the pin to GND.
    if (reading != lastReading) {
      lastReading = reading;
      changedAt = now;
    }
    if (now - changedAt < DEBOUNCE_MS || reading == held) return false;
    held = reading;
    if (held) pressedAt = now;
    return !held;
  }
};
Button countButton{COUNT_PIN};
Button switchButton{SWITCH_PIN};

// Reads both buttons once per loop. A press is reported when the button is
// let go; a hold as soon as it has lasted long enough, and then nothing more
// until it is let go. Once both buttons have been down together, only holding
// both is reported until both are up, so locking never counts or switches.
Press readButtons(uint32_t now) {
  static bool together = false;
  static uint32_t togetherAt = 0;
  static bool holdReported = false;

  const bool countLetGo = countButton.update(now);
  const bool switchLetGo = switchButton.update(now);
  const bool bothHeld = countButton.held && switchButton.held;

  if (bothHeld && !together) {
    together = true;
    togetherAt = now;
    holdReported = false;
  }
  if (together) {
    if (!bothHeld) togetherAt = now;  // Pressed again, the second starts over.
    if (!countButton.held && !switchButton.held) {
      together = false;
      holdReported = false;
    } else if (!holdReported && now - togetherAt >= LOCK_HOLD_MS) {
      holdReported = true;
      return Press::Both;
    }
    return Press::None;
  }

  if (countLetGo) {
    const bool wasHold = holdReported;
    holdReported = false;
    return wasHold ? Press::None : Press::Count;
  }
  if (switchLetGo) return Press::Switch;
  if (countButton.held && !holdReported && now - countButton.pressedAt >= RESET_HOLD_MS) {
    holdReported = true;
    return Press::Hold;
  }
  return Press::None;
}

void drawText(const String& text, int16_t y, uint8_t size, Align align, int16_t rightMargin = 0) {
  int16_t x1, y1;
  uint16_t width, height;
  display.setTextSize(size);
  display.getTextBounds(text, 0, y, &x1, &y1, &width, &height);
  const int16_t x = align == Align::Left     ? 0
                    : align == Align::Center ? (SCREEN_WIDTH - width) / 2
                                             : SCREEN_WIDTH - rightMargin - width;
  display.setCursor(x, y);
  display.print(text);
}

// The Bluetooth rune, 7 x 10 pixels, with its top left corner at (x, y).
void drawBluetoothSign(int16_t x, int16_t y) {
  display.drawLine(x + 3, y, x + 3, y + 9, SSD1306_WHITE);
  display.drawLine(x + 3, y, x + 6, y + 3, SSD1306_WHITE);
  display.drawLine(x + 6, y + 3, x, y + 8, SSD1306_WHITE);
  display.drawLine(x + 3, y + 9, x + 6, y + 6, SSD1306_WHITE);
  display.drawLine(x + 6, y + 6, x, y + 1, SSD1306_WHITE);
}

// A closed padlock, 7 x 9 pixels, with its top left corner at (x, y).
void drawLockSign(int16_t x, int16_t y) {
  display.drawRoundRect(x + 1, y, 5, 7, 2, SSD1306_WHITE);
  display.fillRect(x, y + 4, 7, 5, SSD1306_WHITE);
}

// Top line: the mantra and, when they apply, the lock and Bluetooth signs.
// Second line: the malas completed and every bead counted, or a hint. In the
// middle the beads of this mala, and under them a bar that fills as the mala
// goes round.
void drawCount() {
  const uint32_t total = counts[page];
  const uint32_t malas = total / BEADS_PER_MALA;
  const uint32_t beadsInMala = total % BEADS_PER_MALA;

  display.clearDisplay();
  drawText(PAGES[page].name, 0, 1, Align::Left);
  if (locked) drawLockSign(SCREEN_WIDTH - 18, 0);
  if (showsConnected) drawBluetoothSign(SCREEN_WIDTH - 7, 0);
  if (locked) {
    drawText("Locked: hold both", 9, 1, Align::Center);
  } else if (phoneHint) {
    drawText("Switch on the phone", 9, 1, Align::Center);
  } else {
    drawText("Mala " + String(malas), 9, 1, Align::Left);
    // The Bluetooth sign reaches down into this line.
    drawText("Total " + String(total), 9, 1, Align::Right, showsConnected ? 11 : 0);
  }
  drawText(String(beadsInMala), 19, 4, Align::Center);

  display.drawRect(0, 52, SCREEN_WIDTH, 12, SSD1306_WHITE);
  display.fillRect(2, 54, (SCREEN_WIDTH - 4) * beadsInMala / BEADS_PER_MALA, 8, SSD1306_WHITE);
  display.display();
}

bool screenAnswers() {
  Wire.beginTransmission(OLED_ADDRESS);
  return Wire.endTransmission() == 0;
}

// Starts the I2C bus and the screen again. The screen loses its flash and
// comes on.
void restartScreen() {
  Wire.end();
  Wire.begin(SDA_PIN, SCL_PIN);
  display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, false, false);
  display.setTextColor(SSD1306_WHITE);
  inverted = false;
  flipsLeft = 0;
  screenOn = true;
}

// Draws the count. The radio's bursts can disturb the screen's I2C wires on
// these small boards, leaving the screen stuck on an old count while the
// mala goes on counting: a screen that stops answering is restarted, and the
// loop redraws every REDRAW_MS in case a picture was lost on the way.
void showCount() {
  drawCount();
  if (!screenAnswers()) {
    Serial.println("Screen stopped answering: restarting it");
    restartScreen();
    drawCount();
  }
  drawnAt = millis();
}

// Puts the numbers where the app can read them, and tells it if it is listening.
void publishState() {
  uint8_t data[12];
  writeUInt32(data, beads);
  writeUInt32(data + 4, counts[PHONE_PAGE]);
  writeUInt32(data + 8, resets);
  stateCharacteristic->setValue(data, sizeof(data));
  if (connected) stateCharacteristic->notify();
}

void setCount(uint8_t ofPage, uint32_t value) {
  counts[ofPage] = value;
  saved.putUInt(PAGES[ofPage].key, value);
  showCount();
}

void selectPage(uint8_t next) {
  if (next == page) return;
  page = next;
  saved.putString("page", PAGES[page].key);
}

void wakeScreen() {
  if (!screenOn) {
    display.ssd1306_command(SSD1306_DISPLAYON);
    screenOn = true;
  }
}

// Flashes the screen [times] times, each flash lasting [everyMs].
void flash(uint8_t times, uint32_t everyMs) {
  if (inverted) {
    inverted = false;
    display.invertDisplay(false);
  }
  flipsLeft = times * 2;
  flipEveryMs = everyMs;
  flippedAt = millis() - everyMs;  // The first flip is now.
}

void startBluetooth() {
  // The last two bytes of the chip's address tell two malas apart.
  const uint64_t address = ESP.getEfuseMac();
  char name[24];
  snprintf(name, sizeof(name), "WeBuddhist Mala %02X%02X", uint8_t(address >> 32), uint8_t(address >> 40));

  BLEDevice::init(name);
  // 0 dBm instead of the default +9: plenty for a phone in the same room,
  // and weaker radio bursts disturb the screen's wires less.
  BLEDevice::setPower(ESP_PWR_LVL_N0, ESP_BLE_PWR_TYPE_DEFAULT);
  BLEDevice::setPower(ESP_PWR_LVL_N0, ESP_BLE_PWR_TYPE_ADV);
  BLEServer* server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  server->advertiseOnDisconnect(true);

  BLEService* service = server->createService(SERVICE_UUID);
  stateCharacteristic = service->createCharacteristic(
    STATE_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
#ifdef CONFIG_BLUEDROID_ENABLED
  // The switch the app flips to get notified. NimBLE (the ESP32-C3's
  // default) adds it by itself; Bluedroid needs it added.
  stateCharacteristic->addDescriptor(new BLE2902());
#endif
  BLECharacteristic* command = service->createCharacteristic(COMMAND_UUID, BLECharacteristic::PROPERTY_WRITE);
  command->setCallbacks(new CommandCallbacks());
  BLECharacteristic* firmware = service->createCharacteristic(FIRMWARE_UUID, BLECharacteristic::PROPERTY_READ);
  firmware->setValue(FIRMWARE_VERSION);
  service->start();
  publishState();

  // The 128-bit service UUID fills most of the 31-byte advertisement and the
  // name goes in the scan response. Add nothing more to the advertisement:
  // when it is full the library silently drops the UUID, and the app (which
  // searches by it) no longer finds the mala.
  BLEAdvertising* advertising = BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  advertising->setScanResponse(true);
  // Every 152.5-211.25 ms (units of 0.625 ms; Apple's suggested values)
  // instead of the library's 20-40 ms: a phone still finds it at once.
  advertising->setMinInterval(244);
  advertising->setMaxInterval(338);
  BLEDevice::startAdvertising();

  Serial.print("Bluetooth ready as ");
  Serial.println(name);
}

void setup() {
  Serial.begin(115200);
  pinMode(COUNT_PIN, INPUT_PULLUP);
  pinMode(SWITCH_PIN, INPUT_PULLUP);

  Wire.begin(SDA_PIN, SCL_PIN);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("OLED not found: check the wiring, or try OLED_ADDRESS 0x3D.");
    while (true) delay(1000);
  }
  display.setTextColor(SSD1306_WHITE);

  saved.begin("mala", false);
  // After an update from firmware 1, go on from its count.
  if (saved.isKey(PAGES[PHONE_PAGE].key)) page = PHONE_PAGE;
  const String savedPage = saved.getString("page", "");
  for (uint8_t i = 0; i < PAGE_COUNT; i++) {
    counts[i] = saved.getUInt(PAGES[i].key, 0);
    if (savedPage == PAGES[i].key) page = i;
  }
  beads = saved.getUInt("beads", 0);
  resets = saved.getUInt("resets", 0);
  showCount();

  commands = xQueueCreate(8, sizeof(Command));
  startBluetooth();
}

void loop() {
  const uint32_t now = millis();

  if (connected != showsConnected) {
    showsConnected = connected;
    Serial.println(showsConnected ? "App connected" : "App disconnected");
    phoneHint = false;
    if (showsConnected) selectPage(PHONE_PAGE);
    showCount();
  }

  const Press press = readButtons(now);
  if (press != Press::None) {
    const bool wasOn = screenOn;
    lastPressAt = now;
    wakeScreen();
    if (press == Press::Both) {
      locked = !locked;
      showCount();
    } else if (locked) {
      showCount();  // Says how to unlock.
    } else if (press == Press::Count) {
      beads++;
      saved.putUInt("beads", beads);
      setCount(page, counts[page] + 1);
      publishState();
      if (counts[page] % BEADS_PER_MALA == 0) flash(1, FLASH_MS);
    } else if (press == Press::Hold) {
      resets++;
      saved.putUInt("resets", resets);
      setCount(page, 0);
      publishState();
    } else if (showsConnected) {
      phoneHint = true;
      phoneHintAt = now;
      showCount();
    } else if (wasOn) {
      selectPage(page + 1 < PAGE_COUNT ? page + 1 : FIRST_MANTRA);
      showCount();
    }
  }

  Command command;
  while (xQueueReceive(commands, &command, 0) == pdTRUE) {
    switch (command.type) {
      case COMMAND_SHOW_COUNT:
        // Doesn't wake the screen: the count changed on the phone.
        if (command.count != counts[PHONE_PAGE]) setCount(PHONE_PAGE, command.count);
        publishState();  // Confirms, even when it was already shown.
        break;
      case COMMAND_FIND:
        lastPressAt = now;
        wakeScreen();
        flash(FIND_FLASHES, FIND_FLASH_MS);
        break;
    }
  }

  if (phoneHint && now - phoneHintAt >= PHONE_HINT_MS) {
    phoneHint = false;
    showCount();
  }
  if (screenOn && millis() - drawnAt >= REDRAW_MS) showCount();

  if (flipsLeft > 0 && now - flippedAt >= flipEveryMs) {
    inverted = !inverted;
    display.invertDisplay(inverted);
    flippedAt = now;
    flipsLeft--;
  }
  if (screenOn && now - lastPressAt >= (locked ? LOCKED_SCREEN_OFF_MS : SCREEN_OFF_MS)) {
    display.ssd1306_command(SSD1306_DISPLAYOFF);
    screenOn = false;
  }
}
