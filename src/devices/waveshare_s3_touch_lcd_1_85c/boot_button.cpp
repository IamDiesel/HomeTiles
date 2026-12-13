#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/boot_button.h"

#include <Arduino.h>

#include "src/audio/speaker.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_talk.h"
#include "src/core/config/config_manager.h"
#include "src/core/display/display_manager.h"
#include "src/core/power/power_manager.h"
#include "src/ui/screensaver/image_screensaver.h"
#include "src/ui/popups/camera/camera_popup.h"
#include "src/ui/ui_manager.h"

namespace boot_button {
namespace {

// Strapping pin with the board's pull-up; the key pulls it to ground.
constexpr uint8_t kPin = 0;
constexpr uint32_t kDebounceMs = 30;
constexpr uint32_t kLongPressMs = 1000;
// Held this long the key talks to the BabyCam until its release.
constexpr uint32_t kTalkHoldMs = 400;

void onPress() {
  if (!configManager.isConfigured()) return;
  if (powerManager.isInSleep()) {
    Serial.println("[BootKey] wake");
    powerManager.wakeFromDisplaySleep("boot key");
    displayManager.resetActivityTimer();
    return;
  }
  displayManager.resetActivityTimer();
  if (is_image_screensaver_visible()) {
    Serial.println("[BootKey] screensaver closed");
    hide_image_screensaver();
    return;
  }
  uiManager.showNextPage();
}

}  // namespace

// A hold tried to start talking: its release never turns the page.
bool g_talk_tried = false;
uint32_t g_talk_tried_ms = 0;

void service() {
  static bool started = false;
  static bool raw_pressed = false;
  static bool pressed = false;
  static uint32_t changed_ms = 0;
  const uint32_t now = millis();
  babycam_talk::serviceLoop();
  const int view_request = babycam_talk::takeViewRequest();
  if (view_request == 2) hide_camera_popup();
  if ((view_request == 1 || view_request == 3) && babycam_talk::cameraIp()[0]) {
    CameraPopupInit init;
    init.full_screen = view_request == 3;
    init.entity_id = babycam_talk::viewEntity();
    init.title = "BabyCam";
    init.icon_name = "baby-face-outline";
    show_camera_popup(init);
  }
  if (!started) {
    pinMode(kPin, INPUT_PULLUP);
    // A key still held from boot counts only after its release.
    raw_pressed = pressed = digitalRead(kPin) == LOW;
    changed_ms = now;
    started = true;
    return;
  }
  const bool raw = digitalRead(kPin) == LOW;
  if (raw != raw_pressed) {
    raw_pressed = raw;
    changed_ms = now;
    return;
  }
  if (raw == pressed) {
    if (pressed && now - changed_ms >= kTalkHoldMs && !babycam_talk::active() &&
        babycam_talk::cameraIp()[0] && !g_talk_tried && now - g_talk_tried_ms > 1000 && configManager.isConfigured() &&
        !powerManager.isInSleep()) {
      g_talk_tried = true;
      g_talk_tried_ms = now;
      displayManager.resetActivityTimer();
      babycam_talk::start();
    }
    return;
  }
  if (now - changed_ms < kDebounceMs) return;
  pressed = raw;
  static uint32_t pressed_ms = 0;
  if (pressed) {
    pressed_ms = now;
    return;
  }
  // Acts on release: a short press turns the page. With a BabyCam set up a
  // hold talks to it (started above while held) and ends here; without
  // one a hold of a second plays a test chime.
  if (g_talk_tried) {
    g_talk_tried = false;
    babycam_talk::stop();
    return;
  }
  if (now - pressed_ms >= kLongPressMs) {
    if (babycam_talk::cameraIp()[0]) return;
    const bool started = speaker::playChime(0, 1, 0.8f);
    Serial.printf("[BootKey] speaker test chime %s\n", started ? "started" : "not started");
    return;
  }
  onPress();
}

}  // namespace boot_button

#endif
