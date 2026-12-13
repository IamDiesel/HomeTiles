#include "src/audio/speaker_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C) && defined(HOMETILES_SPEAKER)

#include <Arduino.h>
#include <Wire.h>

#include "src/audio/codecs/codec_bus.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/speaker_board.h"

namespace speaker_board {

// The DAC has no enable line.
void setAmp(bool) {}

}  // namespace speaker_board

// codec_bus over the Arduino Wire object (HOMETILES_CODEC_BUS_BY_BOARD), for
// board revisions with an I2C codec; unused with the codec-less DAC. The
// device driver opened it for the touch controller and the I/O expander, and
// Wire serialises the transfers of the loop task and the speaker worker.
namespace codec_bus {

esp_err_t attach(uint8_t address, Device* device) {
  if (!device) return ESP_ERR_INVALID_ARG;
  *device = Device{};
  Wire.beginTransmission(address);
  if (Wire.endTransmission() != 0) return ESP_ERR_NOT_FOUND;
  device->address = address;
  device->attached = true;
  return ESP_OK;
}

esp_err_t write(const Device& device, uint8_t reg, uint8_t value) {
  if (!device.attached) return ESP_ERR_INVALID_STATE;
  Wire.beginTransmission(device.address);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t read(const Device& device, uint8_t reg, uint8_t* value) {
  if (!device.attached || !value) return ESP_ERR_INVALID_STATE;
  Wire.beginTransmission(device.address);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return ESP_FAIL;
  if (Wire.requestFrom(static_cast<int>(device.address), 1) != 1) return ESP_FAIL;
  *value = static_cast<uint8_t>(Wire.read());
  return ESP_OK;
}

void detach(Device* device) {
  if (device) *device = Device{};
}

}  // namespace codec_bus

#endif  // defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C) && defined(HOMETILES_SPEAKER)
