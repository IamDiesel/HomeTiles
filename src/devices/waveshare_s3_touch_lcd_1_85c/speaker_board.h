#pragma once

// Speaker wiring of the Waveshare ESP32-S3-Touch-LCD-1.85C as found on the
// tested board: its I2C bus (SDA 11, SCL 10) answers only at 0x15 (CST816),
// 0x20 (TCA9554) and 0x51 (PCF85063), so there is no ES8311/ES7210 codec as
// in Waveshare's newer demo. The speaker hangs on a codec-less I2S DAC
// (PCM5101 class): BCLK 48, LRCK 38, data 47, no MCLK, no enable pin. Volume
// and mute are applied to the samples. The microphone is not wired up here.
//
// Board revisions with the ES8311 would need Output::Es8311 at 0x18, MCLK on
// GPIO2 and the amplifier enable on GPIO15 (Waveshare demo Audio_Driver.c).

#include <driver/gpio.h>

#include "src/audio/codecs/audio_chips.h"

namespace speaker_board {

constexpr gpio_num_t kI2sMclk = GPIO_NUM_NC;
constexpr gpio_num_t kI2sBclk = GPIO_NUM_48;
constexpr gpio_num_t kI2sLrck = GPIO_NUM_38;
constexpr gpio_num_t kI2sDout = GPIO_NUM_47;
constexpr gpio_num_t kI2sDin = GPIO_NUM_NC;
// No amplifier enable (HOMETILES_SPEAKER_AMP_BY_BOARD, setAmp is a no-op).
constexpr gpio_num_t kAmpEnable = GPIO_NUM_NC;
constexpr bool kAmpActiveHigh = true;
// Full scale: the output is quiet (see the gain scale in audio_board.cpp).
constexpr float kVolumeLimit = 1.0f;
constexpr audio_chips::Output kOutput = audio_chips::Output::I2sAmp;
constexpr uint8_t kCodecAddress = 0;
constexpr audio_chips::Input kInput = audio_chips::Input::None;
constexpr uint8_t kMicAddress = 0;

void setAmp(bool on);

}  // namespace speaker_board
