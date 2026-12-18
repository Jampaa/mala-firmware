// Digital mala: ESP32-C3 Super Mini + 0.96" 128x64 I2C OLED (SSD1306) + one
// button, with a Bluetooth LE link to the WeBuddhist Mala app.
//
// Each press is one bead. After 108 beads the mala is complete: the screen
// flashes, the mala count goes up and the beads start again from zero.
// Hold the button for 3 seconds to reset the count to zero.
// The count is kept in the board's flash, so it survives switching off.
// The screen turns off after a minute without a press, to spare the OLED,
// and comes back with the next press (which still counts).
//
// Bluetooth: the mala advertises as "WeBuddhist Mala XXXX" (XXXX from the
// chip's address, so two malas can be told apart) and the app connects to
// it. While connected, a Bluetooth sign shows at the top right, each press
// counts into the mantra open in the app, and the screen shows that mantra's
// count. Presses made while not connected are counted here as usual and
// offered to the app the next time it connects.
//
// Wiring:
//   OLED GND -> G        OLED VCC -> 3.3
//   OLED SCL -> 9        OLED SDA -> 8
//   Button: one leg -> 10, the diagonally opposite leg -> G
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
//              shown   the count on the screen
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

constexpr char FIRMWARE_VERSION[] = "1.1.1";

#define SERVICE_UUID "ffb70001-7649-443b-a87c-317a20d5002c"
#define STATE_UUID "ffb70002-7649-443b-a87c-317a20d5002c"
#define COMMAND_UUID "ffb70003-7649-443b-a87c-317a20d5002c"
#define FIRMWARE_UUID "ffb70004-7649-443b-a87c-317a20d5002c"

constexpr uint8_t COMMAND_SHOW_COUNT = 0x01;
constexpr uint8_t COMMAND_FIND = 0x02;

constexpr uint8_t SDA_PIN = 8;
constexpr uint8_t SCL_PIN = 9;
constexpr uint8_t BUTTON_PIN = 10;

constexpr int16_t SCREEN_WIDTH = 128;
constexpr int16_t SCREEN_HEIGHT = 64;
constexpr uint8_t OLED_ADDRESS = 0x3C;  // A few modules use 0x3D.

constexpr uint32_t BEADS_PER_MALA = 108;
constexpr uint32_t DEBOUNCE_MS = 30;
constexpr uint32_t RESET_HOLD_MS = 3000;
constexpr uint32_t FLASH_MS = 500;         // The screen's flash when a mala is complete.
constexpr uint8_t FIND_FLASHES = 5;        // "Find my mala": five quick flashes.
constexpr uint32_t FIND_FLASH_MS = 150;
constexpr uint32_t SCREEN_OFF_MS = 60000;  // A minute without a press.
constexpr uint32_t REDRAW_MS = 1000;       // While on, the screen is redrawn this often.

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);  // -1: no reset pin
Preferences saved;

uint32_t total = 0;   // The count on screen. Hold to reset; the app sets it while connected.
uint32_t beads = 0;   // Every press. Never reset: the app counts from the difference.
uint32_t resets = 0;  // Every hold-to-reset, so the app can reset its count too.
uint32_t lastPressAt = 0;
uint32_t drawnAt = 0;
bool screenOn = true;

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
enum class Press { None, Short, Long };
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

// Reads the button once per loop. A short press is reported when the button
// is let go; a long press as soon as it has been held long enough, and then
// nothing more until it is let go. Contact bounce shorter than DEBOUNCE_MS
// is ignored.
Press readButton() {
  static bool lastReading = false;
  static bool held = false;
  static bool longReported = false;
  static uint32_t changedAt = 0;
  static uint32_t pressedAt = 0;

  const uint32_t now = millis();
  const bool reading = digitalRead(BUTTON_PIN) == LOW;  // Pressed connects the pin to GND.

  if (reading != lastReading) {
    lastReading = reading;
    changedAt = now;
  }
  if (now - changedAt >= DEBOUNCE_MS && reading != held) {
    held = reading;
    if (held) {
      pressedAt = now;
      longReported = false;
    } else if (!longReported) {
      return Press::Short;
    }
  }
  if (held && !longReported && now - pressedAt >= RESET_HOLD_MS) {
    longReported = true;
    return Press::Long;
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

// Top line: the malas completed, every bead counted and, while the app is
// connected, the Bluetooth sign. In the middle the beads of this mala, and
// under them a bar that fills as the mala goes round.
void drawCount() {
  const uint32_t malas = total / BEADS_PER_MALA;
  const uint32_t beadsInMala = total % BEADS_PER_MALA;

  display.clearDisplay();
  drawText("Mala " + String(malas), 0, 1, Align::Left);
  if (showsConnected) {
    drawBluetoothSign(SCREEN_WIDTH - 7, 0);
    drawText("Total " + String(total), 0, 1, Align::Right, 11);
  } else {
    drawText("Total " + String(total), 0, 1, Align::Right);
  }
  drawText(String(beadsInMala), 18, 4, Align::Center);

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
  writeUInt32(data + 4, total);
  writeUInt32(data + 8, resets);
  stateCharacteristic->setValue(data, sizeof(data));
  if (connected) stateCharacteristic->notify();
}

void setTotal(uint32_t value) {
  total = value;
  saved.putUInt("total", total);
  showCount();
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
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Wire.begin(SDA_PIN, SCL_PIN);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("OLED not found: check the wiring, or try OLED_ADDRESS 0x3D.");
    while (true) delay(1000);
  }
  display.setTextColor(SSD1306_WHITE);

  saved.begin("mala", false);
  total = saved.getUInt("total", 0);
  beads = saved.getUInt("beads", 0);
  resets = saved.getUInt("resets", 0);
  showCount();

  commands = xQueueCreate(8, sizeof(Command));
  startBluetooth();
}

void loop() {
  const uint32_t now = millis();

  switch (readButton()) {
    case Press::Short:
      lastPressAt = now;
      wakeScreen();
      beads++;
      saved.putUInt("beads", beads);
      setTotal(total + 1);
      publishState();
      if (total % BEADS_PER_MALA == 0) flash(1, FLASH_MS);
      break;
    case Press::Long:
      lastPressAt = now;
      wakeScreen();
      resets++;
      saved.putUInt("resets", resets);
      setTotal(0);
      publishState();
      break;
    case Press::None:
      break;
  }

  Command command;
  while (xQueueReceive(commands, &command, 0) == pdTRUE) {
    switch (command.type) {
      case COMMAND_SHOW_COUNT:
        // Doesn't wake the screen: the count changed on the phone.
        if (command.count != total) setTotal(command.count);
        publishState();  // Confirms, even when it was already shown.
        break;
      case COMMAND_FIND:
        lastPressAt = now;
        wakeScreen();
        flash(FIND_FLASHES, FIND_FLASH_MS);
        break;
    }
  }

  if (connected != showsConnected) {
    showsConnected = connected;
    Serial.println(showsConnected ? "App connected" : "App disconnected");
    showCount();
  }

  if (screenOn && millis() - drawnAt >= REDRAW_MS) showCount();

  if (flipsLeft > 0 && now - flippedAt >= flipEveryMs) {
    inverted = !inverted;
    display.invertDisplay(inverted);
    flippedAt = now;
    flipsLeft--;
  }
  if (screenOn && now - lastPressAt >= SCREEN_OFF_MS) {
    display.ssd1306_command(SSD1306_DISPLAYOFF);
    screenOn = false;
  }
}
