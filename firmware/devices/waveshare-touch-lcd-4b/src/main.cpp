// agents deck on the Waveshare ESP32-S3-Touch-LCD-4B: the deck as a 4 x 4 grid
// of tiles on the 480 x 480 screen, with touch.
//
// This file is the board: the ST7701 panel on RGB parallel, the GT911 touch,
// the TCA9554 IO expander (resets, the ST7701's 3-wire SPI, the speaker amp),
// and the backlight on GPIO 4. The speaker is sound.cpp. Everything else (Deck Link, the fleet, the layout, the
// touch UI) is panel-core's grid_app.h.
//
// The 4B has the LCD-4's panel, init sequence and timings, wired differently.
// Pins are from Waveshare's repo for this board
// (github.com/waveshareteam/ESP32-S3-Touch-LCD-4B: examples/arduino/libraries/
// Mylibrary/pin_config.h, and the 01_HelloWorld demo for the init).
// The frame scan-out (three frames in PSRAM, bounce buffers refilled by the
// LCD interrupt) is the LCD-4's (../../waveshare-touch-lcd-4/src/main.cpp),
// with the pins and the expander changed.
//
// arduino-esp32 3.x only (idf5/platformio.ini): it needs the RGB bounce buffer.
#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_system.h>

#include "grid_app.h"
#include "layout_big.h"
#include "sound.h"

#define FW_VERSION "0.1.0"

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR < 3
#error "waveshare-touch-lcd-4b builds on arduino-esp32 3.x only: pio run -d idf5"
#endif

// Build settings (idf5/platformio.ini build_flags):
//   LCD4B_BOUNCE_PX    pixels in each of the two RGB bounce buffers: whole lines that divide the frame
//   LCD4B_ROTATE_180   1: the image and the touch turned 180 degrees (the LCD-4 needs it)
//   LCD4B_BL_INVERT    1: the backlight is brightest at duty 0
#ifndef LCD4B_BOUNCE_PX
#define LCD4B_BOUNCE_PX 4800
#endif
#ifndef LCD4B_ROTATE_180
#define LCD4B_ROTATE_180 0
#endif
#ifndef LCD4B_BL_INVERT
#define LCD4B_BL_INVERT 1
#endif
static_assert(LCD4B_BOUNCE_PX > 0 && LCD4B_BOUNCE_PX % 480 == 0 && (480 * 480) % LCD4B_BOUNCE_PX == 0,
              "LCD4B_BOUNCE_PX: whole lines that divide the frame");

// ---------------------------------------------------------------- pins
constexpr int kW = 480, kH = 480;
constexpr int PIN_SDA = 47, PIN_SCL = 48, PIN_BOOT = 0, PIN_BACKLIGHT = 4;
constexpr uint8_t ADDR_TCA9554 = 0x20;
constexpr uint8_t ADDR_GT911 = 0x5D, ADDR_GT911_ALT = 0x14;

// The TCA9554's pins (EXIO0..7).
constexpr uint8_t EXIO_LCD_CS = 0, EXIO_LCD_SDA = 1, EXIO_LCD_SCL = 2, EXIO_AMP = 3, EXIO_TP_RST = 5,
                  EXIO_TP_INT = 6, EXIO_LCD_RST = 7;

// RGB565 on the parallel bus, as esp_lcd numbers it: B0..B4, G0..G5, R0..R4.
constexpr int PIN_DE = 17, PIN_VSYNC = 3, PIN_HSYNC = 46, PIN_PCLK = 9;
constexpr int kDataPins[16] = {40, 41, 42, 2, 1,           // B0..B4
                               21, 8, 18, 45, 38, 39,      // G0..G5
                               10, 11, 12, 13, 14};        // R0..R4

// Waveshare's BSP for this board: 5 kHz, 10 bits, inverted (duty 0 is brightest).
constexpr int BL_FREQ = 5000, BL_BITS = 10;

// ---------------------------------------------------------------- display
// The ST7701's init goes over 9-bit 3-wire SPI bit-banged through the TCA9554
// (Arduino_GFX's Arduino_XCA9554SWSPI, as Waveshare's demo does); its begin()
// also pulses the LCD reset on EXIO7. Then RGB565 on the parallel bus at
// 12 MHz, with the LCD-4's timings (Waveshare's demo uses the same).
static Arduino_XCA9554SWSPI* expander =
    new Arduino_XCA9554SWSPI(EXIO_LCD_RST, EXIO_LCD_CS, EXIO_LCD_SCL, EXIO_LCD_SDA, &Wire, ADDR_TCA9554);
static bool haveTca = false;
static uint8_t gt911 = 0;

#ifdef PANEL_DEBUG
bool diagOnVsync(esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t*, void*);   // (diagnostics, below)
#endif

// The frames, three of them in PSRAM, and the panel scans one while the next
// is drawn into another: nothing is copied into a frame buffer, so a frame
// costs its drawing only. The RGB peripheral reads two bounce buffers
// (LCD4B_BOUNCE_PX each) in internal RAM; the LCD interrupt refills each from the frame on
// screen (fill(), below), turned 180 degrees on the way if LCD4B_ROTATE_180.
// A new frame goes on screen at the start of a panel frame, so a picture is
// never shown half drawn.
//
// The frame on screen is a table of row pointers: the rows of one of the three
// frames, or rows that a layout keeps (pushRows: the board's panel sliding
// over the screen, cut from two pictures with nothing drawn or copied).
//
// Frames are drawn in strips of internal RAM (grid_app.h) and copied in by
// rows: a row whose pixels are the same as that frame's last time (a hash of
// each row, per frame) is not copied.
namespace scan {
constexpr int kSlots = 3;
static uint16_t* frames[kSlots];                       // PSRAM
static const uint16_t* rows[kSlots][kH];               // what each slot shows, row by row (internal RAM)
static uint32_t hashes[kSlots][kH];                    // each frame's rows as last copied in
static bool hashed[kSlots];                            // false: the frame was drawn whole, its hashes are stale
static FrameSplit splits[kSlots];                      // a slot showing two pictures side by side (home's pages sliding)
static bool isSplit[kSlots];
static volatile int onScreen = -1, next = -1;          // the slots the interrupt shows and shows next
static int drawing = -1;                               // the slot being drawn into
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static esp_lcd_panel_handle_t panel = nullptr;

// A slot neither on screen nor waiting to be (there always is one of three).
static int freeSlot() {
  portENTER_CRITICAL(&lock);
  const int a = next, b = onScreen;
  portEXIT_CRITICAL(&lock);
  for (int k = 0; k < kSlots; k++)
    if (k != a && k != b) return k;
  return 0;
}

static void show(int k) {
  portENTER_CRITICAL(&lock);
  next = k;
  portEXIT_CRITICAL(&lock);
  drawing = -1;
}

static void slotRows(int k) {
  isSplit[k] = false;
  for (int y = 0; y < kH; y++) rows[k][y] = frames[k] + (size_t)y * kW;
}

// The interrupt: `len` bytes of the panel from pixel `pos` (whole lines), from
// the frame on screen. Turned 180 degrees: the last row first and each row
// backwards.
static IRAM_ATTR bool fill(esp_lcd_panel_handle_t, void* buf, int pos, int len, void*) {
  if (pos == 0) {                                      // a new panel frame: the next picture, if there is one
    portENTER_CRITICAL_ISR(&lock);
    if (next >= 0) {
      onScreen = next;
      next = -1;
    }
    portEXIT_CRITICAL_ISR(&lock);
  }
  uint32_t* out = (uint32_t*)buf;
  const int k = onScreen, y0 = pos / kW, n = len / 2 / kW;
  if (k < 0) {
    for (int i = 0; i < len / 4; i++) out[i] = 0;
    return false;
  }
  if (isSplit[k]) {                                    // two pictures: source pixel x < W - s from a at x + s, else b
    const FrameSplit& sp = splits[k];
    uint16_t* o = (uint16_t*)buf;
    const int na = kW - sp.shift;
    for (int y = y0; y < y0 + n; y++) {
#if LCD4B_ROTATE_180
      const size_t row = (size_t)(kH - 1 - y) * kW;
      if (sp.b) for (const uint16_t* p = sp.b + row + sp.shift - 1; p >= sp.b + row; p--) *o++ = *p;
      else for (int i = 0; i < sp.shift; i++) *o++ = sp.fill;
      if (sp.a) for (const uint16_t* p = sp.a + row + kW - 1; p >= sp.a + row + sp.shift; p--) *o++ = *p;
      else for (int i = 0; i < na; i++) *o++ = sp.fill;
#else
      const size_t row = (size_t)y * kW;
      if (sp.a) for (const uint16_t* p = sp.a + row + sp.shift; p < sp.a + row + kW; p++) *o++ = *p;
      else for (int i = 0; i < na; i++) *o++ = sp.fill;
      if (sp.b) for (const uint16_t* p = sp.b + row; p < sp.b + row + sp.shift; p++) *o++ = *p;
      else for (int i = 0; i < sp.shift; i++) *o++ = sp.fill;
#endif
    }
    return false;
  }
  for (int y = y0; y < y0 + n; y++) {
#if LCD4B_ROTATE_180
    const uint32_t* in = (const uint32_t*)rows[k][kH - 1 - y] + kW / 2;
    for (int i = 0; i < kW / 2; i += 4, out += 4) {
      const uint32_t a = in[-1], b = in[-2], c = in[-3], d = in[-4];
      in -= 4;
      out[0] = a >> 16 | a << 16;
      out[1] = b >> 16 | b << 16;
      out[2] = c >> 16 | c << 16;
      out[3] = d >> 16 | d << 16;
    }
#else
    memcpy(out, rows[k][y], kW * 2);
    out += kW / 2;
#endif
  }
  return false;
}

static uint32_t rowHash(const uint16_t* px) {
  const uint32_t* w = (const uint32_t*)px;
  uint32_t h = 2166136261u;
  for (int i = 0; i < kW / 2; i++) h = (h ^ w[i]) * 16777619u;
  return h;
}

// grid_app.h: a strip of the next frame, from internal RAM.
static void pushStrip(const uint16_t* px, int y0, int n, bool last) {
  if (y0 == 0 || drawing < 0) {
    drawing = freeSlot();
    slotRows(drawing);                                 // (a slide may have pointed its rows elsewhere)
    if (!hashed[drawing]) {
      for (int y = 0; y < kH; y++) hashes[drawing][y] = 0;
      hashed[drawing] = true;
    }
  }
  const int k = drawing;
  for (int y = y0; y < y0 + n; y++, px += kW) {
    const uint32_t h = rowHash(px) | 1;                // never 0: 0 is "not copied yet"
    if (hashes[k][y] == h) continue;
    hashes[k][y] = h;
    memcpy(frames[k] + (size_t)y * kW, px, kW * 2);
  }
  if (last) show(k);
}

// A whole frame: drawn into a free slot, which then needs every row next time it is drawn in strips.
static uint16_t* frameBegin() {
  if (!panel) return nullptr;
  drawing = freeSlot();
  slotRows(drawing);
  hashed[drawing] = false;
  return frames[drawing];
}

static void push(const uint16_t* frame) {
  if (drawing >= 0 && frame == frames[drawing]) show(drawing);
}

// Rows a layout keeps (the board's panel sliding): shown as they are.
static void pushRows(const uint16_t* const* r) {
  const int k = drawing >= 0 ? drawing : freeSlot();
  for (int y = 0; y < kH; y++) rows[k][y] = r[y];
  isSplit[k] = false;
  hashed[k] = false;
  show(k);
}

// Two pictures side by side (home's pages sliding): composed as the interrupt refills.
static void pushSplit(const FrameSplit& sp) {
  const int k = drawing >= 0 ? drawing : freeSlot();
  splits[k] = sp;
  isSplit[k] = true;
  hashed[k] = false;
  show(k);
}

// The panel: esp_lcd's RGB driver at 12 MHz, with no frame buffer and fill()
// as the bounce buffers' source.
static bool begin() {
  for (int k = 0; k < kSlots; k++) {
    frames[k] = (uint16_t*)heap_caps_calloc((size_t)kW * kH, 2, MALLOC_CAP_SPIRAM);
    if (!frames[k]) return false;
    slotRows(k);
  }
  esp_lcd_rgb_panel_config_t cfg = {};
  cfg.clk_src = LCD_CLK_SRC_DEFAULT;
  cfg.timings.pclk_hz = 12000000;
  cfg.timings.h_res = kW;
  cfg.timings.v_res = kH;
  cfg.timings.hsync_front_porch = 10;
  cfg.timings.hsync_pulse_width = 8;
  cfg.timings.hsync_back_porch = 50;
  cfg.timings.vsync_front_porch = 10;
  cfg.timings.vsync_pulse_width = 8;
  cfg.timings.vsync_back_porch = 20;
  cfg.timings.flags.hsync_idle_low = 0;              // polarity 1
  cfg.timings.flags.vsync_idle_low = 0;
  cfg.timings.flags.de_idle_high = 0;
  cfg.timings.flags.pclk_active_neg = 0;             // pclk on the rising edge
  cfg.timings.flags.pclk_idle_high = 0;
  cfg.data_width = 16;
  cfg.bits_per_pixel = 16;
  cfg.num_fbs = 0;
  cfg.bounce_buffer_size_px = LCD4B_BOUNCE_PX;
  cfg.dma_burst_size = 64;
  cfg.hsync_gpio_num = PIN_HSYNC;
  cfg.vsync_gpio_num = PIN_VSYNC;
  cfg.de_gpio_num = PIN_DE;
  cfg.pclk_gpio_num = PIN_PCLK;
  cfg.disp_gpio_num = -1;
  for (int i = 0; i < 16; i++) cfg.data_gpio_nums[i] = kDataPins[i];
  cfg.flags.disp_active_low = 1;
  cfg.flags.no_fb = 1;
  if (esp_lcd_new_rgb_panel(&cfg, &panel) != ESP_OK) return false;
  esp_lcd_rgb_panel_event_callbacks_t cbs = {};
  cbs.on_bounce_empty = fill;
#ifdef PANEL_DEBUG
  cbs.on_vsync = diagOnVsync;
#endif
  if (esp_lcd_rgb_panel_register_event_callbacks(panel, &cbs, nullptr) != ESP_OK) return false;
  if (esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK) return false;
  return true;
}
}  // namespace scan

// ---------------------------------------------------------------- I2C
static bool i2cWrite(uint8_t addr, const uint8_t* data, size_t n) {
  Wire.beginTransmission(addr);
  Wire.write(data, n);
  return Wire.endTransmission() == 0;
}

static bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// A stuck slave can hold SDA low after a reset: clock it free.
static void i2cRecover() {
  pinMode(PIN_SDA, INPUT_PULLUP);
  pinMode(PIN_SCL, OUTPUT);
  for (int i = 0; i < 9; i++) {
    digitalWrite(PIN_SCL, LOW);
    delayMicroseconds(5);
    digitalWrite(PIN_SCL, HIGH);
    delayMicroseconds(5);
  }
  pinMode(PIN_SCL, INPUT_PULLUP);
}

// The expander: its begin() makes every pin an input, then pulses the LCD
// reset and sets the SPI lines. Then the speaker amplifier off and the touch
// out of reset with INT held low, which gives the GT911 address 0x5D.
// (Every expander write goes through `expander`, which keeps the output
// register: a write of our own would put it out of step.)
static void expanderInit() {
  i2cRecover();
  Wire.begin(PIN_SDA, PIN_SCL, 400000);
  for (int tries = 0; tries < 5 && !haveTca; tries++) {
    haveTca = i2cPresent(ADDR_TCA9554);
    if (!haveTca) delay(50);
  }
  expander->begin();                                   // (Wire is running: it doesn't restart it)
  expander->pinMode(EXIO_AMP, OUTPUT);
  expander->digitalWrite(EXIO_AMP, LOW);
  expander->pinMode(EXIO_TP_INT, OUTPUT);
  expander->pinMode(EXIO_TP_RST, OUTPUT);
  expander->digitalWrite(EXIO_TP_INT, LOW);
  expander->digitalWrite(EXIO_TP_RST, LOW);
  delay(10);
  expander->digitalWrite(EXIO_TP_RST, HIGH);
  delay(60);
  expander->pinMode(EXIO_TP_INT, INPUT);               // the GT911 drives it from now on
}

// ---------------------------------------------------------------- GT911
static bool gtRead(uint16_t reg, uint8_t* out, size_t n) {
  Wire.beginTransmission(gt911);
  Wire.write((uint8_t)(reg >> 8));
  Wire.write((uint8_t)reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(gt911, (uint8_t)n) != n) return false;
  for (size_t i = 0; i < n; i++) out[i] = Wire.read();
  return true;
}

static void gtWrite8(uint16_t reg, uint8_t v) {
  const uint8_t d[3] = {(uint8_t)(reg >> 8), (uint8_t)reg, v};
  i2cWrite(gt911, d, 3);
}

static bool touchRead(int& x, int& y) {
  static bool lastDown = false;
  static int lastX = 0, lastY = 0;
  static uint32_t lastPoll = 0;
  if (!gt911) return false;
  if (millis() - lastPoll < 15) { x = lastX; y = lastY; return lastDown; }   // ~60 Hz is plenty
  lastPoll = millis();
  uint8_t status = 0;
  if (!gtRead(0x814E, &status, 1)) return lastDown = false;
  if (!(status & 0x80)) { x = lastX; y = lastY; return lastDown; }        // no new report: same as before
  const int n = status & 0x0F;
  if (n > 0) {
    uint8_t p[6];
    if (gtRead(0x8150, p, sizeof p)) {
      lastX = p[0] | p[1] << 8;
      lastY = p[2] | p[3] << 8;
    }
  }
  gtWrite8(0x814E, 0);
  lastDown = n > 0;
  x = lastX;
  y = lastY;
  return lastDown;
}

// Touch in frame pixels: turned like the image.
static bool touch(int& x, int& y) {
  if (!touchRead(x, y)) return false;
#if LCD4B_ROTATE_180
  x = kW - 1 - x;
  y = kH - 1 - y;
#endif
  return true;
}

// ---------------------------------------------------------------- diagnostics
// Debug build: every 5 s on the USB port, how often the board has started
// since power-on and why (esp_reset_reason of the last 8 starts, oldest
// first: 1 power-on, 3 software, 4 panic, 5 and 6 and 7 watchdogs, 9
// brownout, 11 USB), and how many frames the panel took (about 42 a second).
#ifdef PANEL_DEBUG
RTC_NOINIT_ATTR static uint32_t diagMagic;
RTC_NOINIT_ATTR static uint32_t diagBoots;
RTC_NOINIT_ATTR static uint8_t diagWhy[8];
static volatile uint32_t diagVsyncs = 0;
IRAM_ATTR bool diagOnVsync(esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t*, void*) {
  diagVsyncs = diagVsyncs + 1;
  return false;
}
static void diagBegin() {
  if (diagMagic != 0x4C434442) {             // power-on: the RTC memory holds nothing
    diagMagic = 0x4C434442;
    diagBoots = 0;
    memset(diagWhy, 0, sizeof diagWhy);
  }
  if (diagBoots >= 8) memmove(diagWhy, diagWhy + 1, 7);
  diagWhy[diagBoots < 8 ? diagBoots : 7] = (uint8_t)esp_reset_reason();
  diagBoots++;
}
static void diagLoop() {
  static uint32_t last = 0;
  if (millis() - last < 5000) return;
  last = millis();
  const uint32_t v = diagVsyncs;
  diagVsyncs = 0;
  PANEL_LOG("lcd4b: starts %u why %u %u %u %u %u %u %u %u, panel frames %u in 5 s, up %u s, tca9554 %s, gt911 0x%02X",
            (unsigned)diagBoots, diagWhy[0], diagWhy[1], diagWhy[2], diagWhy[3], diagWhy[4], diagWhy[5], diagWhy[6], diagWhy[7],
            (unsigned)v, (unsigned)(millis() / 1000), haveTca ? "yes" : "NONE", gt911);
}
#endif

// ---------------------------------------------------------------- backlight
static bool backlightBegin() {
  return ledcAttach(PIN_BACKLIGHT, BL_FREQ, BL_BITS);
}

static void brightness(uint8_t level) {
  uint32_t duty = (uint32_t)level * ((1u << BL_BITS) - 1) / 255;
  if (LCD4B_BL_INVERT) duty = ((1u << BL_BITS) - 1) - duty;
  ledcWrite(PIN_BACKLIGHT, duty);
}

// The speaker's amplifier (sound.cpp calls it from loop() only).
static void amp(bool on) {
  if (haveTca) expander->digitalWrite(EXIO_AMP, on ? HIGH : LOW);
}

// ---------------------------------------------------------------- the board
static bool boardBegin() {
  expanderInit();
  // The ST7701's own setup over the expander's SPI, as Arduino_RGB_Display::begin does it; then the panel.
  expander->sendCommand(0x01);                         // software reset
  delay(120);
  expander->batchOperation(st7701_type1_init_operations, sizeof(st7701_type1_init_operations));
  if (!scan::begin()) return false;
  const bool backlight = backlightBegin();
  gt911 = i2cPresent(ADDR_GT911) ? ADDR_GT911 : i2cPresent(ADDR_GT911_ALT) ? ADDR_GT911_ALT : 0;
  PANEL_LOG("lcd4b: tca9554 %s, gt911 0x%02X, backlight %s, rotate %d, backlight invert %d", haveTca ? "yes" : "NONE",
            gt911, backlight ? "ok" : "FAILED", LCD4B_ROTATE_180, LCD4B_BL_INVERT);
  const bool speaker = haveTca && sound::begin(amp);
  if (!speaker) grid_app::board.chime = nullptr;      // no Sound switch for a speaker that doesn't work
  PANEL_LOG("lcd4b: speaker %s", speaker ? "ok" : "NONE");
#ifdef PANEL_DEBUG
  diagBegin();
#endif
  return true;
}

void setup() {
  GridBoard b{};
  b.type = "waveshare-touch-lcd-4b";
  static const BigPanel layout(specBig480());   // the desk panel's UI at 2/3
  b.layout = &layout;
  b.begin = boardBegin;
  b.push = scan::push;
  b.pushRows = scan::pushRows;
  b.frameBegin = scan::frameBegin;
  b.stripRows = 24;                                   // 23 KB of internal RAM
  b.pushStrip = scan::pushStrip;
  b.pushSplit = scan::pushSplit;
  b.touch = touch;
  b.brightness = brightness;
  b.chime = sound::play;
  b.bootPin = PIN_BOOT;
  b.brightActive = 255;
  b.brightIdle = 60;
  gridAppSetup(b, FW_VERSION);
}

void loop() {
  gridAppLoop();
  sound::loop();
#ifdef PANEL_DEBUG
  diagLoop();
#endif
}
