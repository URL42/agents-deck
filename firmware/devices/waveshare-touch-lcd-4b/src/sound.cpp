// The 4B's speaker. See sound.h.
//
// The ES8311 is set up by hand (a few register writes, the sequence from
// Espressif's es8311 driver) as an I2S follower: 16 kHz, 16-bit, its master
// clock from the ESP32 on GPIO 5 (256 x the rate, ESP_I2S's default). Only
// the DAC is used (the mics are the ES7210's); the sequence powers the ADC's
// front end too (register 0x0E), as Espressif's does.
//
// Each sound is rendered once at boot into PSRAM and streamed from there by
// a one-shot task: computing samples while the DMA waits starves it and
// crackles. The amplifier comes on 8 ms before a sound and goes off once the
// silence after it has pushed the sound out of the DMA, so it doesn't pop or
// hiss; a sound asked for meanwhile plays with the amp left on.
#include "sound.h"

#include <Arduino.h>
#include <ESP_I2S.h>
#include <Wire.h>
#include <esp_heap_caps.h>

#include <initializer_list>

#include "chime_synth.h"

#ifdef PANEL_DEBUG
#define SOUND_LOG(...) do { Serial.printf(__VA_ARGS__); Serial.print("\n"); } while (0)
#else
#define SOUND_LOG(...) do {} while (0)
#endif

namespace sound {
namespace {

constexpr int PIN_MCLK = 5, PIN_BCLK = 16, PIN_LRCK = 7, PIN_DOUT = 6;
constexpr uint8_t ADDR_ES8311 = 0x18;
constexpr uint32_t kRate = 16000;
constexpr float kGain = 0.7f;          // the sounds' peak, of full scale: headroom for the codec and the small amp
constexpr uint8_t kDacVolume = 0xBF;   // ES8311 register 0x32: 0xBF is 0 dB (0.5 dB a step)
constexpr uint32_t kAmpSettleMs = 8;
constexpr uint32_t kDmaFrames = 6 * 240;   // ESP_I2S's DMA queue: 90 ms at 16 kHz (it sends silence once empty)
constexpr int kChunk = 256;

I2SClass i2s;
void (*ampSwitch)(bool) = nullptr;
bool ready = false;

struct Clip {
  int16_t* pcm = nullptr;
  uint32_t frames = 0;
};
Clip clips[4];                          // by Chime (None stays empty)

// All but `finished` are the loop's own (play() is called from the loop too).
Chime queued = Chime::None;            // asked for, not started
bool playing = false;                  // the task is streaming
volatile bool finished = false;        // set by the task when it is done
Chime current = Chime::None;
bool ampOn = false;
uint32_t ampOnAt = 0;                  // when the amp came on
int16_t chunk[kChunk * 2];             // stereo frames, off the task's stack

bool reg(uint8_t r, uint8_t v) {
  Wire.beginTransmission(ADDR_ES8311);
  Wire.write(r);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

bool regRead(uint8_t r, uint8_t& v) {
  Wire.beginTransmission(ADDR_ES8311);
  Wire.write(r);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(ADDR_ES8311, (uint8_t)1) != 1) return false;
  v = Wire.read();
  return true;
}

bool regMask(uint8_t r, uint8_t keep, uint8_t set) {
  uint8_t v;
  return regRead(r, v) && reg(r, (uint8_t)((v & keep) | set));
}

// For 16 kHz from a 4.096 MHz MCLK: Espressif's table says pre_div 1, x1,
// ADC and DAC dividers 1, single speed, LRCK divider 0x00FF, BCLK divider 4,
// oversampling 0x10.
bool codecBegin() {
  bool ok = reg(0x00, 0x1F) && reg(0x00, 0x00) && reg(0x00, 0x80);   // reset, then power on as a follower
  ok = ok && reg(0x01, 0x3F);                                        // clocks on, MCLK from its pin
  ok = ok && regMask(0x02, 0x07, 0x00);                              // pre_div 1, x1
  ok = ok && reg(0x03, 0x10) && reg(0x04, 0x10);                     // ADC, DAC oversampling
  ok = ok && reg(0x05, 0x00);                                        // ADC, DAC dividers 1
  ok = ok && regMask(0x06, 0xC0, 4 - 1);                             // BCLK divider 4, not inverted
  ok = ok && regMask(0x07, 0xC0, 0x00) && reg(0x08, 0xFF);           // LRCK divider
  ok = ok && reg(0x09, 3 << 2) && reg(0x0A, 3 << 2);                 // I2S in and out, 16-bit
  ok = ok && reg(0x0D, 0x01);                                        // analog on
  ok = ok && reg(0x0E, 0x02);
  ok = ok && reg(0x12, 0x00);                                        // DAC on
  ok = ok && reg(0x13, 0x10);                                        // output driver on
  ok = ok && reg(0x1C, 0x6A);
  ok = ok && reg(0x37, 0x08);                                        // DAC equalizer bypassed
  ok = ok && reg(0x32, kDacVolume);
  ok = ok && regMask(0x31, (uint8_t)~0x60, 0x00);                    // DAC not muted
  return ok;
}

void setAmp(bool on) {
  if (ampSwitch) ampSwitch(on);
  ampOn = on;
  if (on) ampOnAt = millis();
}

void task(void*) {
  const Clip& c = clips[(int)current];
  for (uint32_t n = 0; n < c.frames;) {
    int k = 0;
    for (; k < kChunk && n < c.frames; k++, n++) chunk[2 * k] = chunk[2 * k + 1] = c.pcm[n];
    i2s.write((uint8_t*)chunk, (size_t)k * 4);
  }
  // More silence than the DMA holds: when the last write returns, the sound has played out.
  memset(chunk, 0, sizeof chunk);
  for (uint32_t n = 0; n < kDmaFrames + kChunk; n += kChunk) i2s.write((uint8_t*)chunk, sizeof chunk);
  finished = true;
  vTaskDelete(nullptr);
}

}  // namespace

bool begin(void (*amp)(bool on)) {
  ampSwitch = amp;
  setAmp(false);
  i2s.setPins(PIN_BCLK, PIN_LRCK, PIN_DOUT, -1, PIN_MCLK);
  if (!i2s.begin(I2S_MODE_STD, kRate, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    SOUND_LOG("sound: I2S didn't start");
    return false;
  }
  if (!codecBegin()) {
    SOUND_LOG("sound: no ES8311 at 0x%02X", ADDR_ES8311);
    return false;
  }
  const uint32_t t0 = millis();
  bool any = false;
  for (Chime k : {Chime::Done, Chime::Error, Chime::Ask}) {
    Clip& c = clips[(int)k];
    const uint32_t want = chimeFrames(k, kRate);
    c.pcm = (int16_t*)heap_caps_malloc(want * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (c.pcm) c.frames = chimeRender(k, kRate, c.pcm, want, kGain);
    any = any || c.frames;
  }
  if (!any) {
    SOUND_LOG("sound: no PSRAM for the sounds");
    return false;
  }
  ready = true;
  (void)t0;   // only the debug build's note uses it
  SOUND_LOG("sound: ES8311 ready, sounds rendered in %u ms", (unsigned)(millis() - t0));
  return true;
}

void play(Chime kind) {
  if (!ready || kind == Chime::None || !clips[(int)kind].frames) return;
  queued = kind;   // a newer one replaces one not started yet; one asked while another plays waits for it
}

void loop() {
  if (!ready) return;
  if (finished) {
    finished = false;
    playing = false;
    current = Chime::None;
    if (queued == Chime::None) setAmp(false);   // another one waiting: the amp stays on
  }
  if (playing) return;
  if (current == Chime::None) {
    if (queued == Chime::None) return;
    current = queued;
    queued = Chime::None;
    if (!ampOn) setAmp(true);                     // then it settles before the sound starts
  }
  if (millis() - ampOnAt >= kAmpSettleMs) {
    playing = true;
    if (xTaskCreatePinnedToCore(task, "sound", 3072, nullptr, 5, nullptr, 0) != pdPASS) finished = true;
  }
}

}  // namespace sound
