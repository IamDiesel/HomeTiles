#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/ha_api.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/platform.h>

namespace ha_api {
namespace {

constexpr const char* kNamespace = "hamap";
constexpr uint32_t kTimeoutMs = 6000;

SemaphoreHandle_t g_lock = xSemaphoreCreateMutex();
bool g_loaded = false;
char g_url[kUrlChars] = "";
char g_token[kTokenChars] = "";

void* psramCalloc(size_t count, size_t size) {
  void* ptr = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return ptr ? ptr : heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void* internalCalloc(size_t count, size_t size) {
  return heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void tlsFree(void* ptr) { heap_caps_free(ptr); }

// Under g_lock.
void load() {
  if (g_loaded) return;
  g_loaded = true;
  ::Preferences prefs;
  if (!prefs.begin(kNamespace, true)) return;
  prefs.getString("url", g_url, sizeof(g_url));
  prefs.getString("token", g_token, sizeof(g_token));
  prefs.end();
}

bool validUrl(const char* url) {
  const size_t length = strlen(url);
  if (length >= kUrlChars) return false;
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return false;
  if (length <= (url[4] == 's' ? 8U : 7U)) return false;
  for (const char* c = url; *c; ++c) {
    if (static_cast<uint8_t>(*c) <= ' ' || *c == '"' || *c == '\\') return false;
  }
  return true;
}

// The body into a fixed buffer; what does not fit is dropped.
class Sink : public Stream {
 public:
  Sink(char* out, size_t size) : out_(out), size_(size) {}
  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t length) override {
    const size_t room = size_ > used_ + 1 ? size_ - used_ - 1 : 0;
    const size_t take = length < room ? length : room;
    if (take) memcpy(out_ + used_, data, take);
    used_ += take;
    return length;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t used() const { return used_; }

 private:
  char* out_;
  size_t size_;
  size_t used_ = 0;
};

int request(const char* path, const char* body, char* out, size_t out_size) {
  if (out && out_size) out[0] = '\0';
  char url[kUrlChars];
  static char token[kTokenChars];  // one request at a time (g_request)
  static SemaphoreHandle_t g_request = xSemaphoreCreateMutex();
  xSemaphoreTake(g_lock, portMAX_DELAY);
  load();
  memcpy(url, g_url, sizeof(url));
  xSemaphoreGive(g_lock);
  if (!url[0]) return 0;
  if (WiFi.status() != WL_CONNECTED) return -1;
  xSemaphoreTake(g_request, portMAX_DELAY);
  xSemaphoreTake(g_lock, portMAX_DELAY);
  memcpy(token, g_token, sizeof(token));
  xSemaphoreGive(g_lock);
  const bool tls = strncmp(url, "https://", 8) == 0;
  const bool psram_tls = tls && mbedtls_platform_set_calloc_free(psramCalloc, tlsFree) == 0;
  int code = -1;
  {
    WiFiClient plain;
    WiFiClientSecure secure;
    if (tls) {
      // A home server's certificate is its own more often than not.
      secure.setInsecure();
      secure.setHandshakeTimeout(8);
    }
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(kTimeoutMs);
    http.setConnectTimeout(4000);
    String address = url;
    address += path;
    const bool begun = tls ? http.begin(secure, address) : http.begin(plain, address);
    if (begun) {
      if (token[0]) {
        String bearer = "Bearer ";
        bearer += token;
        http.addHeader("Authorization", bearer);
      }
      if (body) http.addHeader("Content-Type", "application/json");
      code = body ? http.POST(reinterpret_cast<uint8_t*>(const_cast<char*>(body)), strlen(body)) : http.GET();
      if (code > 0 && out && out_size) {
        Sink sink(out, out_size);
        http.writeToStream(&sink);
        out[sink.used()] = '\0';
      }
      http.end();
    }
  }
  if (psram_tls) mbedtls_platform_set_calloc_free(internalCalloc, tlsFree);
  memset(token, 0, sizeof(token));
  xSemaphoreGive(g_request);
  return code;
}

}  // namespace

void describe(char* url, size_t url_size, bool& has_token) {
  xSemaphoreTake(g_lock, portMAX_DELAY);
  load();
  snprintf(url, url_size, "%s", g_url);
  has_token = g_token[0] != '\0';
  xSemaphoreGive(g_lock);
}

bool setConfig(const char* url, const char* token) {
  String address = url ? url : "";
  address.trim();
  while (address.endsWith("/")) address.remove(address.length() - 1);
  if (address.length() && !validUrl(address.c_str())) return false;
  if (token) {
    if (strlen(token) >= kTokenChars) return false;
    for (const char* c = token; *c; ++c) {
      if (static_cast<uint8_t>(*c) <= ' ' || static_cast<uint8_t>(*c) > '~') return false;
    }
  }
  xSemaphoreTake(g_lock, portMAX_DELAY);
  load();
  snprintf(g_url, sizeof(g_url), "%s", address.c_str());
  if (!address.length()) g_token[0] = '\0';
  else if (token) snprintf(g_token, sizeof(g_token), "%s", token);
  ::Preferences prefs;
  bool stored = false;
  if (prefs.begin(kNamespace, false)) {
    prefs.putString("url", g_url);
    prefs.putString("token", g_token);
    prefs.end();
    stored = true;
  }
  xSemaphoreGive(g_lock);
  Serial.printf("[HaApi] Address %s, token %s\n", g_url[0] ? "set" : "empty", g_token[0] ? "set" : "empty");
  return stored;
}

int get(const char* path, char* out, size_t out_size) { return request(path, nullptr, out, out_size); }

int renderTemplate(const char* template_text, char* out, size_t out_size) {
  String body = "{\"template\":\"";
  for (const char* c = template_text; *c; ++c) {
    if (*c == '"' || *c == '\\') body += '\\';
    if (*c == '\n') body += "\\n";
    else body += *c;
  }
  body += "\"}";
  return request("/api/template", body.c_str(), out, out_size);
}

}  // namespace ha_api

#endif
