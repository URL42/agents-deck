#pragma once
// The 4B's speaker: the ES8311 codec on I2S, its amplifier switched by the
// TCA9554's EXIO3. It plays panel-core's sounds (chime.h, chime_synth.h).
#include "chime.h"

namespace sound {

// After Wire is up and the amp is off: the codec, I2S, and the sounds
// rendered into PSRAM. `amp` switches the amplifier; it is only ever called
// from loop() (the expander shares the I2C bus with touch). False: no sound.
bool begin(void (*amp)(bool on));

// GridBoard.chime: queues a sound and returns (the loop starts it).
void play(Chime kind);

// Every loop(): the amp on before a sound starts and off once it has played out.
void loop();

}  // namespace sound
