#include "src/devices/waveshare_s3_touch_lcd_1_85c/device_waveshare_s3_touch_lcd_1_85c.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/panel_video.h"
#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include <Arduino.h>
#include <LittleFS.h>
#include <Wire.h>
#include <driver/spi_master.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

#include <algorithm>
#include <cstring>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/vendor/esp_lcd_st77916.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/vendor/ws185c_st77916_init.h"

namespace {

using namespace DeviceWaveshareS3TouchLCD185C;

constexpr const char* kLogTag = "[Device/Waveshare ESP32-S3-Touch-LCD-1.85C]";

// ST77916 QSPI panel (Waveshare Display_ST77916.h, V2 board).
constexpr spi_host_device_t kLcdHost = SPI2_HOST;
constexpr int kLcdSck = 40;
constexpr int kLcdData0 = 46;
constexpr int kLcdData1 = 45;
constexpr int kLcdData2 = 42;
constexpr int kLcdData3 = 41;
constexpr int kLcdCs = 21;
constexpr uint32_t kLcdIdClockHz = 5U * 1000U * 1000U;
constexpr uint32_t kLcdClockHz = 80U * 1000U * 1000U;
constexpr uint64_t kLcdOpcodeReadCmd = 0x0BULL;

// Backlight: plain LEDC PWM, active high.
constexpr int kBacklightPin = 5;
constexpr uint32_t kBacklightFrequency = 20000;
constexpr uint8_t kBacklightResolutionBits = 10;
constexpr uint32_t kBacklightMaxDuty = (1U << kBacklightResolutionBits) - 1U;

// Shared I2C bus: TCA9554 expander, CST816 touch, PCF85063 RTC, QMI8658 IMU,
// ES8311/ES7210 codecs.
constexpr int kI2cSda = 11;
constexpr int kI2cScl = 10;
constexpr uint32_t kI2cFrequency = 400000;

// TCA9554 IO expander: EXIO1 = touch reset, EXIO2 = LCD reset.
constexpr uint8_t kExpanderAddress = 0x20;
constexpr uint8_t kExpanderRegOutput = 0x01;
constexpr uint8_t kExpanderRegConfig = 0x03;
constexpr uint8_t kExpanderTouchReset = 1U << 0;
constexpr uint8_t kExpanderLcdReset = 1U << 1;

// CST816 capacitive touch (single point, panel coordinates 0..359).
constexpr uint8_t kTouchAddress = 0x15;
constexpr uint8_t kTouchRegGesture = 0x01;
constexpr uint8_t kTouchRegChipId = 0xA7;
constexpr uint8_t kTouchRegDisableAutoSleep = 0xFE;
constexpr uint8_t kTouchErrorReleaseThreshold = 16;

constexpr uint32_t kExpectedFlashBytes = 16U * 1024U * 1024U;
constexpr uint32_t kExpectedPsramBytes = 8U * 1024U * 1024U;

// The LVGL frame is a square centred on the round 360x360 glass. A frame that
// fits the panel is shown 1:1 (kNativeFrame); a 480x480 frame is scaled 5:3.
constexpr int kVirtualW = kProfile.screen_width;
constexpr int kVirtualH = kProfile.screen_height;
constexpr bool kNativeFrame = kVirtualW <= kPanelWidth && kVirtualH <= kPanelHeight;
constexpr int kBlockIn = kNativeFrame ? 1 : 5;
constexpr int kBlockOut = kNativeFrame ? 1 : 3;
constexpr int kOutW = kVirtualW / kBlockIn * kBlockOut;
constexpr int kOutH = kVirtualH / kBlockIn * kBlockOut;
constexpr int kOutX = (kPanelWidth - kOutW) / 2;
constexpr int kOutY = (kPanelHeight - kOutH) / 2;
static_assert(kVirtualW % kBlockIn == 0 && kVirtualH % kBlockIn == 0, "whole blocks expected");
static_assert(kOutW <= kPanelWidth && kOutH <= kPanelHeight, "scaled frame must fit the panel");
// Panel rows per QSPI transfer and the input rows they come from.
constexpr int kChunkOutRows = 12;
constexpr int kChunkInRows = kChunkOutRows / kBlockOut * kBlockIn;
constexpr size_t kChunkPixels = static_cast<size_t>(kPanelWidth) * kChunkOutRows;

esp_lcd_panel_io_handle_t g_io = nullptr;
esp_lcd_panel_handle_t g_panel = nullptr;
uint16_t* g_shadow = nullptr;          // kVirtualW x kVirtualH, PSRAM
uint16_t* g_chunk[2] = {nullptr, nullptr};  // internal DMA RAM
uint8_t g_chunk_index = 0;
volatile uint32_t g_tx_submitted = 0;
volatile uint32_t g_tx_completed = 0;

bool g_video = false;  // panel_video.h
bool g_display_ready = false;
bool g_backlight_ready = false;
bool g_expander_ready = false;
bool g_touch_ready = false;
bool g_littlefs_ready = false;
uint8_t g_expander_output = 0xFF;
uint8_t g_brightness = 0;
uint8_t g_applied_brightness = 0;
uint8_t g_rotation = kProfile.rotation_default;

bool g_touch_active = false;
int16_t g_touch_last_x = 0;
int16_t g_touch_last_y = 0;
uint8_t g_touch_error_streak = 0;

void ensureStorageLayout() {
  if (!g_littlefs_ready) return;
  LittleFS.mkdir("/_tile_grids");
  LittleFS.mkdir("/_tile_links");
}

// ---------------------------------------------------------------- I2C helpers

bool writeRegister(uint8_t address, uint8_t reg, uint8_t value) {
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    Wire.beginTransmission(address);
    Wire.write(reg);
    Wire.write(value);
    if (Wire.endTransmission() == 0) return true;
    delay(2);
  }
  return false;
}

bool readRegisters(uint8_t address, uint8_t reg, uint8_t* data, size_t len) {
  Wire.beginTransmission(address);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  const size_t received =
      Wire.requestFrom(static_cast<int>(address), static_cast<int>(len));
  if (received != len) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (size_t i = 0; i < len; ++i) data[i] = static_cast<uint8_t>(Wire.read());
  return true;
}

bool probe(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

void logI2cScan() {
  Serial.printf("%s I2C scan (SDA %d / SCL %d):", kLogTag, kI2cSda, kI2cScl);
  for (uint8_t address = 0x08; address < 0x78; ++address) {
    if (probe(address)) Serial.printf(" 0x%02X", address);
  }
  Serial.println();
}

bool setExpanderBit(uint8_t mask, bool high) {
  if (!g_expander_ready) return false;
  const uint8_t next =
      high ? static_cast<uint8_t>(g_expander_output | mask)
           : static_cast<uint8_t>(g_expander_output & ~mask);
  if (!writeRegister(kExpanderAddress, kExpanderRegOutput, next)) return false;
  g_expander_output = next;
  return true;
}

bool initExpander() {
  if (g_expander_ready) return true;
  Wire.begin(kI2cSda, kI2cScl, kI2cFrequency);
  delay(5);
  if (!probe(kExpanderAddress)) {
    Serial.printf("%s ERROR: TCA9554 expander not found at 0x%02X\n", kLogTag,
                  kExpanderAddress);
    logI2cScan();
    return false;
  }
  // All pins outputs, all high (the TCA9554 power-on output state), as the
  // Waveshare examples do with TCA9554PWR_Init(0x00).
  g_expander_output = 0xFF;
  if (!writeRegister(kExpanderAddress, kExpanderRegOutput, g_expander_output) ||
      !writeRegister(kExpanderAddress, kExpanderRegConfig, 0x00)) {
    Serial.printf("%s ERROR: TCA9554 configuration failed\n", kLogTag);
    return false;
  }
  g_expander_ready = true;
  return true;
}

// ------------------------------------------------------------------ backlight

void applyBrightness(uint8_t value, bool remember = true) {
  if (remember) g_brightness = value;
  if (!g_backlight_ready) {
    if (!ledcAttach(kBacklightPin, kBacklightFrequency, kBacklightResolutionBits)) {
      Serial.printf("%s ERROR: backlight PWM attach failed\n", kLogTag);
      return;
    }
    g_backlight_ready = true;
  }
  const uint32_t duty = (static_cast<uint32_t>(value) * kBacklightMaxDuty + 127U) / 255U;
  ledcWrite(kBacklightPin, duty);
  g_applied_brightness = value;
}

// -------------------------------------------------------------------- display

bool IRAM_ATTR onColorTransferDone(esp_lcd_panel_io_handle_t io,
                                   esp_lcd_panel_io_event_data_t* event,
                                   void* user_ctx) {
  (void)io;
  (void)event;
  (void)user_ctx;
  g_tx_completed = g_tx_completed + 1;
  return false;
}

bool waitTransfers(uint32_t timeout_ms) {
  const uint32_t started = millis();
  while (g_tx_completed != g_tx_submitted) {
    if (millis() - started > timeout_ms) return false;
    delayMicroseconds(50);
  }
  return true;
}

esp_err_t newPanelIo(uint32_t clock_hz, esp_lcd_panel_io_handle_t* out) {
  esp_lcd_panel_io_spi_config_t io_config{};
  io_config.cs_gpio_num = kLcdCs;
  io_config.dc_gpio_num = -1;
  io_config.spi_mode = 0;
  io_config.pclk_hz = clock_hz;
  io_config.trans_queue_depth = 10;
  io_config.on_color_trans_done = onColorTransferDone;
  io_config.user_ctx = nullptr;
  io_config.lcd_cmd_bits = 32;
  io_config.lcd_param_bits = 8;
  io_config.flags.quad_mode = 1;
  return esp_lcd_new_panel_io_spi(
      static_cast<esp_lcd_spi_bus_handle_t>(kLcdHost), &io_config, out);
}

// RGB565 <-> spread form with gaps between the channels, so weighted sums of
// all three channels fit in one 32-bit word (weights sum to 8).
inline uint32_t spread(uint16_t c) {
  return (static_cast<uint32_t>(c) | (static_cast<uint32_t>(c) << 16)) & 0x07E0F81FU;
}

// Divides a weight-8 sum by 8 with rounding, staying in spread form.
inline uint32_t norm8(uint32_t v) {
  constexpr uint32_t kRound = (4U << 21) | (4U << 11) | 4U;
  return ((v + kRound) >> 3) & 0x07E0F81FU;
}

inline uint16_t unspreadSwapped(uint32_t v) {
  const uint16_t c = static_cast<uint16_t>((v | (v >> 16)) & 0xFFFFU);
  // The panel takes big-endian RGB565.
  return static_cast<uint16_t>((c >> 8) | (c << 8));
}

// Scales the 5-row block of the shadow starting at row `vy`, columns
// [vx0, vx0 + vw) (vw a multiple of 5) into three panel rows in `out`
// (row stride `ow`). Each output pixel covers 5/3 input pixels per axis; the
// area weights (3,2 | 1,3,1 | 2,3)/5 are rounded to eighths.
void scaleBlock(int vx0, int vw, int vy, uint16_t* out, int ow) {
  const uint16_t* row = g_shadow + static_cast<size_t>(vy) * kVirtualW + vx0;
  if (kNativeFrame) {
    // 1:1: one row, only the byte order changes.
    for (int i = 0; i < vw; ++i) out[i] = static_cast<uint16_t>((row[i] >> 8) | (row[i] << 8));
    return;
  }
  uint16_t* o0 = out;
  uint16_t* o1 = out + ow;
  uint16_t* o2 = out + 2 * ow;
  for (int k = 0; k < vw / kBlockIn; ++k) {
    uint32_t h[5][3] = {};
    for (int j = 0; j < kBlockIn; ++j) {
      const uint16_t* p = row + static_cast<size_t>(j) * kVirtualW + kBlockIn * k;
      const uint32_t a = spread(p[0]);
      const uint32_t b = spread(p[kNativeFrame ? 0 : 1]);
      const uint32_t c = spread(p[kNativeFrame ? 0 : 2]);
      const uint32_t d = spread(p[kNativeFrame ? 0 : 3]);
      const uint32_t e = spread(p[kNativeFrame ? 0 : 4]);
      h[j][0] = norm8(5U * a + 3U * b);
      h[j][1] = norm8(2U * b + 4U * c + 2U * d);
      h[j][2] = norm8(3U * d + 5U * e);
    }
    for (int m = 0; m < kBlockOut; ++m) {
      o0[3 * k + m] = unspreadSwapped(norm8(5U * h[0][m] + 3U * h[1][m]));
      o1[3 * k + m] = unspreadSwapped(norm8(2U * h[1][m] + 4U * h[2][m] + 2U * h[3][m]));
      o2[3 * k + m] = unspreadSwapped(norm8(3U * h[3][m] + 5U * h[4][m]));
    }
  }
}

// Sends the shadow region [x0, x1) x [y0, y1) (virtual pixels) to the panel,
// widened to whole 5x5 blocks.
void presentRegion(int x0, int y0, int x1, int y1) {
  if (!g_display_ready) return;
  x0 = std::max(0, x0) / kBlockIn * kBlockIn;
  y0 = std::max(0, y0) / kBlockIn * kBlockIn;
  x1 = std::min(kVirtualW, (x1 + kBlockIn - 1) / kBlockIn * kBlockIn);
  y1 = std::min(kVirtualH, (y1 + kBlockIn - 1) / kBlockIn * kBlockIn);
  if (x1 <= x0 || y1 <= y0) return;

  const int vw = x1 - x0;
  const int ow = vw / kBlockIn * kBlockOut;
  const int ox = kOutX + x0 / kBlockIn * kBlockOut;
  for (int vy = y0; vy < y1; vy += kChunkInRows) {
    const int in_rows = std::min(kChunkInRows, y1 - vy);
    const int out_rows = in_rows / kBlockIn * kBlockOut;
    uint16_t* buf = g_chunk[g_chunk_index];
    // The buffer was submitted two chunks ago; the panel IO finished it
    // before it accepted the following chunk's window commands, but wait in
    // case that chunk was the last of an earlier region.
    if (g_tx_submitted - g_tx_completed >= 2U) waitTransfers(100);
    for (int b = 0; b < in_rows / kBlockIn; ++b) {
      scaleBlock(x0, vw, vy + kBlockIn * b,
                 buf + static_cast<size_t>(kBlockOut * b) * ow, ow);
    }
    const int oy = kOutY + vy / kBlockIn * kBlockOut;
    g_tx_submitted = g_tx_submitted + 1;
    const esp_err_t err =
        esp_lcd_panel_draw_bitmap(g_panel, ox, oy, ox + ow, oy + out_rows, buf);
    if (err != ESP_OK) {
      g_tx_submitted = g_tx_submitted - 1;
      Serial.printf("[Display/1.85C] draw_bitmap failed: %s\n", esp_err_to_name(err));
      return;
    }
    g_chunk_index ^= 1U;
  }
}

// Blacks out the whole panel memory, including the border around the frame.
void clearPanel() {
  waitTransfers(200);
  memset(g_chunk[0], 0, kChunkPixels * sizeof(uint16_t));
  for (int y = 0; y < kPanelHeight; y += kChunkOutRows) {
    const int rows = std::min(kChunkOutRows, static_cast<int>(kPanelHeight) - y);
    g_tx_submitted = g_tx_submitted + 1;
    if (esp_lcd_panel_draw_bitmap(g_panel, 0, y, kPanelWidth, y + rows, g_chunk[0]) != ESP_OK) {
      g_tx_submitted = g_tx_submitted - 1;
      return;
    }
  }
  waitTransfers(200);
}

void copyToShadow(int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t* data) {
  int32_t sx = 0;
  int32_t sy = 0;
  if (x < 0) { sx = -x; w += x; x = 0; }
  if (y < 0) { sy = -y; h += y; y = 0; }
  const int32_t stride = w + sx;
  if (x + w > kVirtualW) w = kVirtualW - x;
  if (y + h > kVirtualH) h = kVirtualH - y;
  if (w <= 0 || h <= 0) return;
  for (int32_t row = 0; row < h; ++row) {
    memcpy(g_shadow + static_cast<size_t>(y + row) * kVirtualW + x,
           data + static_cast<size_t>(sy + row) * stride + sx,
           static_cast<size_t>(w) * sizeof(uint16_t));
  }
}

void applyPanelRotation() {
  if (!g_panel) return;
  waitTransfers(100);
  bool swap = false;
  bool mirror_x = false;
  bool mirror_y = false;
  switch (g_rotation & 0x03) {
    case 1: swap = true; mirror_x = true; break;
    case 2: mirror_x = true; mirror_y = true; break;
    case 3: swap = true; mirror_y = true; break;
    default: break;
  }
  esp_lcd_panel_swap_xy(g_panel, swap);
  esp_lcd_panel_mirror(g_panel, mirror_x, mirror_y);
}

bool initDisplay() {
  if (g_display_ready) return true;
  if (!g_expander_ready) return false;

  // Hardware reset through EXIO2.
  setExpanderBit(kExpanderLcdReset, false);
  delay(10);
  setExpanderBit(kExpanderLcdReset, true);
  delay(50);

  g_shadow = static_cast<uint16_t*>(heap_caps_calloc(
      static_cast<size_t>(kVirtualW) * kVirtualH, sizeof(uint16_t),
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  for (auto& chunk : g_chunk) {
    chunk = static_cast<uint16_t*>(heap_caps_malloc(
        kChunkPixels * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  }
  if (!g_shadow || !g_chunk[0] || !g_chunk[1]) {
    Serial.printf("%s ERROR: display buffer allocation failed\n", kLogTag);
    return false;
  }

  spi_bus_config_t bus{};
  bus.data0_io_num = kLcdData0;
  bus.data1_io_num = kLcdData1;
  bus.sclk_io_num = kLcdSck;
  bus.data2_io_num = kLcdData2;
  bus.data3_io_num = kLcdData3;
  bus.data4_io_num = -1;
  bus.data5_io_num = -1;
  bus.data6_io_num = -1;
  bus.data7_io_num = -1;
  bus.max_transfer_sz = static_cast<int>(kChunkPixels * sizeof(uint16_t) + 64);
  bus.flags = SPICOMMON_BUSFLAG_MASTER;
  esp_err_t err = spi_bus_initialize(kLcdHost, &bus, SPI_DMA_CH_AUTO);
  if (err != ESP_OK) {
    Serial.printf("%s ERROR: QSPI bus init failed: %s\n", kLogTag, esp_err_to_name(err));
    return false;
  }

  // Read the panel ID at a slow clock to choose the init table, as the
  // Waveshare example does: 00 02 7F 7F needs Waveshare's own table.
  uint8_t id[4] = {};
  esp_lcd_panel_io_handle_t id_io = nullptr;
  err = newPanelIo(kLcdIdClockHz, &id_io);
  if (err == ESP_OK) {
    const int cmd = static_cast<int>((kLcdOpcodeReadCmd << 24) | (0x04U << 8));
    err = esp_lcd_panel_io_rx_param(id_io, cmd, id, sizeof(id));
    esp_lcd_panel_io_del(id_io);
  }
  if (err != ESP_OK) {
    Serial.printf("%s Panel ID read failed: %s (using default table)\n", kLogTag,
                  esp_err_to_name(err));
  }
  const bool alternate_table =
      id[0] == 0x00 && id[1] == 0x02 && id[2] == 0x7F && id[3] == 0x7F;

  err = newPanelIo(kLcdClockHz, &g_io);
  if (err != ESP_OK) {
    Serial.printf("%s ERROR: panel IO init failed: %s\n", kLogTag, esp_err_to_name(err));
    return false;
  }

  st77916_vendor_config_t vendor{};
  vendor.flags.use_qspi_interface = 1;
  if (alternate_table) {
    vendor.init_cmds = ws185c_st77916_init_cmds_id0002();
    vendor.init_cmds_size = ws185c_st77916_init_cmds_id0002_count();
  }
  esp_lcd_panel_dev_config_t panel_config{};
  panel_config.reset_gpio_num = -1;
  panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panel_config.data_endian = LCD_RGB_DATA_ENDIAN_BIG;
  panel_config.bits_per_pixel = 16;
  panel_config.vendor_config = &vendor;
  err = esp_lcd_new_panel_st77916(g_io, &panel_config, &g_panel);
  if (err == ESP_OK) err = esp_lcd_panel_reset(g_panel);
  if (err == ESP_OK) err = esp_lcd_panel_init(g_panel);
  if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(g_panel, true);
  if (err != ESP_OK) {
    Serial.printf("%s ERROR: ST77916 init failed: %s\n", kLogTag, esp_err_to_name(err));
    return false;
  }

  g_display_ready = true;
  applyPanelRotation();
  clearPanel();
  Serial.printf(
      "%s Display ready: ST77916 QSPI %u MHz, panel ID %02X %02X %02X %02X (%s table), "
      "virtual %dx%d -> %dx%d centred, PSRAM free=%u KB\n",
      kLogTag, static_cast<unsigned>(kLcdClockHz / 1000000U), id[0], id[1], id[2], id[3],
      alternate_table ? "Waveshare" : "default", kVirtualW, kVirtualH, kOutW, kOutH,
      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  return true;
}

// ---------------------------------------------------------------------- touch

bool initTouch() {
  if (g_touch_ready) return true;
  if (!g_expander_ready) return false;
  setExpanderBit(kExpanderTouchReset, false);
  delay(10);
  setExpanderBit(kExpanderTouchReset, true);
  delay(50);
  if (!probe(kTouchAddress)) {
    Serial.printf("%s CST816 touch not found at 0x%02X\n", kLogTag, kTouchAddress);
    return false;
  }
  uint8_t chip[3] = {};
  readRegisters(kTouchAddress, kTouchRegChipId, chip, sizeof(chip));
  // Keep the controller awake: an auto-sleeping CST816 stops answering I2C
  // until the next touch.
  writeRegister(kTouchAddress, kTouchRegDisableAutoSleep, 0x01);
  logI2cScan();
  Serial.printf("%s CST816 ready: chip=0x%02X project=0x%02X fw=0x%02X\n", kLogTag,
                chip[0], chip[1], chip[2]);
  g_touch_active = false;
  g_touch_ready = true;
  return true;
}

int16_t scalePanelToVirtual(int value, int offset, int out_size, int virtual_size) {
  const int scaled = ((value - offset) * virtual_size + out_size / 2) / out_size;
  return static_cast<int16_t>(std::max(0, std::min(virtual_size - 1, scaled)));
}

void mapTouch(int raw_x, int raw_y, int16_t& x, int16_t& y) {
  constexpr int kMax = kPanelWidth - 1;
  int ux = raw_x;
  int uy = raw_y;
  switch (g_rotation & 0x03) {
    case 1: ux = raw_y; uy = kMax - raw_x; break;
    case 2: ux = kMax - raw_x; uy = kMax - raw_y; break;
    case 3: ux = kMax - raw_y; uy = raw_x; break;
    default: break;
  }
  x = scalePanelToVirtual(ux, kOutX, kOutW, kVirtualW);
  y = scalePanelToVirtual(uy, kOutY, kOutH, kVirtualH);
}

}  // namespace

bool DeviceWaveshareS3TouchLCD185C::init() {
  Serial.printf("%s Initialising board...\n", kLogTag);

  if (!psramFound()) {
    Serial.printf("%s ERROR: PSRAM not detected\n", kLogTag);
    return false;
  }
  const uint32_t flash_bytes = ESP.getFlashChipSize();
  const uint32_t psram_bytes = ESP.getPsramSize();
  Serial.printf("%s Flash=%u MB, PSRAM=%u MB\n", kLogTag,
                static_cast<unsigned>(flash_bytes / (1024U * 1024U)),
                static_cast<unsigned>(psram_bytes / (1024U * 1024U)));
  if (flash_bytes != kExpectedFlashBytes || psram_bytes != kExpectedPsramBytes) {
    Serial.printf("%s ERROR: expected 16 MB flash and 8 MB PSRAM\n", kLogTag);
    return false;
  }

  applyBrightness(0, false);
  if (!initExpander()) return false;
  if (!initLittleFS()) return false;
  if (!initDisplay()) return false;
  if (!initTouch()) {
    Serial.printf("%s Touch unavailable; continuing\n", kLogTag);
  }
  return true;
}

void DeviceWaveshareS3TouchLCD185C::update() {}

void DeviceWaveshareS3TouchLCD185C::displayPushPixels(
    int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t* data) {
  if (!g_display_ready || !data || w <= 0 || h <= 0) return;
  copyToShadow(x, y, w, h, data);
  // Under a video the panel is its alone (panel_video.h).
  if (!g_video) presentRegion(x, y, x + w, y + h);
}

namespace panel_video {

void frame(const uint16_t* pixels, int width, int height, int stride) {
  if (!g_display_ready || !pixels || width <= 0 || height <= 0) return;
  g_video = true;
  // Nearest source column of each panel column.
  static uint16_t columns[kPanelWidth];
  static int columns_for = 0;
  if (columns_for != width) {
    for (int x = 0; x < kPanelWidth; ++x) columns[x] = static_cast<uint16_t>(x * width / kPanelWidth);
    columns_for = width;
  }
  for (int y = 0; y < kPanelHeight; y += kChunkOutRows) {
    const int rows = std::min(kChunkOutRows, static_cast<int>(kPanelHeight) - y);
    if (g_tx_submitted - g_tx_completed >= 2U) waitTransfers(100);
    uint16_t* buf = g_chunk[g_chunk_index];
    int last_source = -1;
    for (int r = 0; r < rows; ++r) {
      const int source_y = (y + r) * height / kPanelHeight;
      uint16_t* out = buf + static_cast<size_t>(r) * kPanelWidth;
      if (source_y == last_source) {
        memcpy(out, out - kPanelWidth, static_cast<size_t>(kPanelWidth) * sizeof(uint16_t));
        continue;
      }
      last_source = source_y;
      const uint16_t* row = pixels + static_cast<size_t>(source_y) * stride;
      for (int x = 0; x < kPanelWidth; ++x) {
        const uint16_t c = row[columns[x]];
        out[x] = static_cast<uint16_t>((c >> 8) | (c << 8));
      }
    }
    g_tx_submitted = g_tx_submitted + 1;
    if (esp_lcd_panel_draw_bitmap(g_panel, 0, y, kPanelWidth, y + rows, buf) != ESP_OK) {
      g_tx_submitted = g_tx_submitted - 1;
      return;
    }
    g_chunk_index ^= 1U;
  }
}

void end() {
  if (!g_video) return;
  g_video = false;
  clearPanel();
  presentRegion(0, 0, kVirtualW, kVirtualH);
}

}  // namespace panel_video

void DeviceWaveshareS3TouchLCD185C::displayPushPixelsDMA(
    int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t* data) {
  displayPushPixels(x, y, w, h, data);
}

bool DeviceWaveshareS3TouchLCD185C::displayTryFullFramePreview(
    int32_t, int32_t, int32_t, int32_t, int32_t, const uint16_t*, size_t, bool) {
  return false;
}

bool DeviceWaveshareS3TouchLCD185C::displayBeginAtomicFrame(const char* reason) {
  (void)reason;
  return false;
}

void DeviceWaveshareS3TouchLCD185C::displayWaitDMA() {
  waitTransfers(100);
}

void DeviceWaveshareS3TouchLCD185C::displayFillScreen(uint16_t color) {
  if (!g_display_ready) return;
  std::fill(g_shadow, g_shadow + static_cast<size_t>(kVirtualW) * kVirtualH, color);
  presentRegion(0, 0, kVirtualW, kVirtualH);
}

void DeviceWaveshareS3TouchLCD185C::displaySetRotation(uint8_t rotation) {
  g_rotation = rotation & 0x03;
  applyPanelRotation();
}

void DeviceWaveshareS3TouchLCD185C::setBrightness(uint8_t value) {
  applyBrightness(value);
}

uint8_t DeviceWaveshareS3TouchLCD185C::getBrightness() {
  return g_brightness;
}

bool DeviceWaveshareS3TouchLCD185C::getTouch(int16_t& x, int16_t& y) {
  if (!g_touch_ready) return false;

  uint8_t data[6] = {};
  if (!readRegisters(kTouchAddress, kTouchRegGesture, data, sizeof(data))) {
    if (g_touch_error_streak < UINT8_MAX) ++g_touch_error_streak;
    if (g_touch_active && g_touch_error_streak < kTouchErrorReleaseThreshold) {
      x = g_touch_last_x;
      y = g_touch_last_y;
      return true;
    }
    g_touch_active = false;
    return false;
  }
  g_touch_error_streak = 0;

  const uint8_t points = data[1] & 0x0F;
  if (points == 0) {
    g_touch_active = false;
    return false;
  }
  const int raw_x = ((data[2] & 0x0F) << 8) | data[3];
  const int raw_y = ((data[4] & 0x0F) << 8) | data[5];
  if (raw_x >= kPanelWidth || raw_y >= kPanelHeight) {
    if (!g_touch_active) return false;
    x = g_touch_last_x;
    y = g_touch_last_y;
    return true;
  }
  mapTouch(raw_x, raw_y, x, y);
  g_touch_last_x = x;
  g_touch_last_y = y;
  g_touch_active = true;
  return true;
}

void DeviceWaveshareS3TouchLCD185C::displaySleep() {
  applyBrightness(0, false);
}

void DeviceWaveshareS3TouchLCD185C::displayWake() {
  applyBrightness(g_brightness ? g_brightness : 160, false);
}

void DeviceWaveshareS3TouchLCD185C::displayWakeDark() {
  applyBrightness(0, false);
}

void DeviceWaveshareS3TouchLCD185C::displayPowerSaveOn() {
  displaySleep();
}

void DeviceWaveshareS3TouchLCD185C::displayPowerSaveOff() {
  displayWake();
}

void DeviceWaveshareS3TouchLCD185C::displayWaitDisplay() {
  waitTransfers(100);
}

void DeviceWaveshareS3TouchLCD185C::prepareForRestart() {
  applyBrightness(0, false);
  displayFillScreen(0x0000);
  waitTransfers(100);
  delay(20);
}

bool DeviceWaveshareS3TouchLCD185C::initSDCard() {
  return false;
}

bool DeviceWaveshareS3TouchLCD185C::storageReady() {
  return g_littlefs_ready;
}

fs::FS& DeviceWaveshareS3TouchLCD185C::storageFS() {
  return LittleFS;
}

// The QSPI panel keeps its own GRAM; flash writes cannot disturb the picture.
void DeviceWaveshareS3TouchLCD185C::storageWriteBegin() {}
void DeviceWaveshareS3TouchLCD185C::storageWriteEnd() {}

bool DeviceWaveshareS3TouchLCD185C::sdReady() {
  return false;
}

fs::FS& DeviceWaveshareS3TouchLCD185C::sdFS() {
  return LittleFS;
}

bool DeviceWaveshareS3TouchLCD185C::suspendSDCardForNetworkTransition() {
  return false;
}

bool DeviceWaveshareS3TouchLCD185C::resumeSDCardAfterNetworkTransition() {
  return false;
}

bool DeviceWaveshareS3TouchLCD185C::initLittleFS() {
  if (g_littlefs_ready) return true;
  if (!LittleFS.begin(true, "/littlefs", 10, "spiffs")) {
    Serial.printf("%s LittleFS mount failed\n", kLogTag);
    return false;
  }
  g_littlefs_ready = true;
  ensureStorageLayout();
  Serial.printf("%s LittleFS ready, total=%u, used=%u\n", kLogTag,
                static_cast<unsigned>(LittleFS.totalBytes()),
                static_cast<unsigned>(LittleFS.usedBytes()));
  return true;
}

void DeviceWaveshareS3TouchLCD185C::migrateStorageFromSD() {
  if (!initLittleFS() || LittleFS.exists("/_migrated")) return;
  ensureStorageLayout();
  Serial.println("[Storage] SD is not supported by this profile; LittleFS is active");
  File flag = LittleFS.open("/_migrated", FILE_WRITE);
  if (flag) {
    flag.print("1");
    flag.close();
  }
}

#endif  // defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)
