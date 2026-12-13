#pragma once

#include <FS.h>

#include "src/devices/device_types.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/hardware_io_profile.h"

namespace DeviceWaveshareS3TouchLCD185C {

// The physical panel is a round 360x360 ST77916 (QSPI). HomeTiles renders the
// proven 480x480 layout (popups, keyboard and setup need that size) into a
// PSRAM shadow frame; the driver scales every flushed region by 3/5 (area
// average) into a 288x288 square in the centre of the glass and maps touch
// back. The grid is 4x4 (a tile is about 64 panel pixels, 6 mm), on trial.
// (A frame of at most 360x360 would be shown 1:1 instead.)
inline constexpr uint16_t kPanelWidth = 360;
inline constexpr uint16_t kPanelHeight = 360;

inline constexpr Device::Profile kProfile{
    "waveshare_s3_touch_lcd_1_85c",
    "Waveshare ESP32-S3-Touch-LCD-1.85C",
    480,
    480,
    4,
    4,
    10,
    3,
    107,
    107,
    4,
    1,
    Device::RotationStepMode::QuarterTurns,
    0,
    2,
    // Battery: voltage on GPIO8 only (src/core/power/battery_state.cpp).
    Device::Capabilities{true, false, false, false, false, false},
    kHardwareIoProfile,
};

bool init();
void update();

void displayPushPixels(int32_t x, int32_t y, int32_t w, int32_t h,
                       const uint16_t* data);
void displayPushPixelsDMA(int32_t x, int32_t y, int32_t w, int32_t h,
                          const uint16_t* data);
bool displayTryFullFramePreview(int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t source_stride,
                                const uint16_t* data, size_t data_size,
                                bool byte_swap);
// The QSPI panel keeps its own GRAM, so there is no scanout to hide a
// partially drawn frame from: always false (callers fall back to a blackout).
bool displayBeginAtomicFrame(const char* reason);
void displayWaitDMA();
void displayFillScreen(uint16_t color);
void displaySetRotation(uint8_t rotation);

void setBrightness(uint8_t value);
uint8_t getBrightness();

bool getTouch(int16_t& x, int16_t& y);

void displaySleep();
void displayWake();
void displayWakeDark();
void displayPowerSaveOn();
void displayPowerSaveOff();
void displayWaitDisplay();
void prepareForRestart();

bool initSDCard();
bool storageReady();
fs::FS& storageFS();
void storageWriteBegin();
void storageWriteEnd();

bool sdReady();
fs::FS& sdFS();
bool suspendSDCardForNetworkTransition();
bool resumeSDCardAfterNetworkTransition();

bool initLittleFS();
void migrateStorageFromSD();

}  // namespace DeviceWaveshareS3TouchLCD185C
