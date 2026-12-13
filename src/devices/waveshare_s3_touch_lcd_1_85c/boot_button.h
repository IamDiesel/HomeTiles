#pragma once

// The BOOT key of the Waveshare ESP32-S3-Touch-LCD-1.85C (GPIO0, active low)
// turns the pages: a press shows the next page, after the last one Home. A
// sleeping display or the screensaver only wakes. Held for a second it plays
// a test chime instead. Called every loop pass,
// awake and asleep.
namespace boot_button {
void service();
}
