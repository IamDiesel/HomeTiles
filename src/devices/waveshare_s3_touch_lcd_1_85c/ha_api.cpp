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

// Reads the answer of GET /api/states as it arrives, however long it is, and
// writes "entity_id|name" for every state with a numeric latitude and
// longitude. The template API would do it in one line, but Home Assistant
// refuses it to users who are no administrators.
class PositionedScanner : public Stream {
 public:
  PositionedScanner(char* out, size_t size) : out_(out), size_(size) {}
  size_t write(uint8_t value) override {
    feed(static_cast<char>(value));
    return 1;
  }
  size_t write(const uint8_t* data, size_t length) override {
    for (size_t i = 0; i < length; ++i) feed(static_cast<char>(data[i]));
    return length;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t used() const { return used_; }

 private:
  static constexpr size_t kText = 96;
  static constexpr int kDeepest = 30;

  bool inObject() const { return depth_ >= 1 && depth_ <= kDeepest && (objects_ >> depth_) & 1U; }
  bool inAttributes() const { return depth_ == 3 && strcmp(key2_, "attributes") == 0; }

  void feed(char c) {
    if (in_string_) {
      if (escaped_) {
        escaped_ = false;
        append(c == 'n' || c == 't' || c == 'r' ? ' ' : c);
      } else if (c == '\\') {
        escaped_ = true;
      } else if (c == '"') {
        in_string_ = false;
        text_[text_used_] = '\0';
        stringDone();
      } else {
        append(c);
      }
      return;
    }
    if (number_ && !((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E')) numberDone();
    switch (c) {
      case '"':
        in_string_ = true;
        text_used_ = 0;
        break;
      case '{':
      case '[':
        ++depth_;
        if (depth_ <= kDeepest) {
          if (c == '{') objects_ |= 1U << depth_;
          else objects_ &= ~(1U << depth_);
        }
        value_ = false;
        break;
      case '}':
      case ']':
        if (c == '}' && depth_ == 2) stateDone();
        if (depth_ > 0) --depth_;
        value_ = false;
        break;
      case ':':
        value_ = true;
        break;
      case ',':
        value_ = false;
        break;
      default:
        if (value_ && inAttributes() && ((c >= '0' && c <= '9') || c == '-') &&
            (strcmp(key3_, "latitude") == 0 || strcmp(key3_, "longitude") == 0)) {
          number_ = true;
        }
        break;
    }
  }

  void append(char c) {
    if (text_used_ + 1 < kText) text_[text_used_++] = c;
  }

  void stringDone() {
    if (!inObject()) return;
    if (!value_) {
      if (depth_ == 2) snprintf(key2_, sizeof(key2_), "%s", text_);
      if (depth_ == 3) snprintf(key3_, sizeof(key3_), "%s", text_);
      return;
    }
    if (depth_ == 2 && strcmp(key2_, "entity_id") == 0) snprintf(entity_, sizeof(entity_), "%s", text_);
    if (inAttributes() && strcmp(key3_, "friendly_name") == 0) snprintf(name_, sizeof(name_), "%s", text_);
  }

  void numberDone() {
    number_ = false;
    if (key3_[1] == 'a') has_latitude_ = true;
    else has_longitude_ = true;
  }

  void stateDone() {
    if (entity_[0] && has_latitude_ && has_longitude_) {
      for (char* at = name_; *at; ++at) {
        if (*at == '|' || static_cast<uint8_t>(*at) < ' ') *at = ' ';
      }
      const size_t needed = strlen(entity_) + strlen(name_) + 2;
      if (used_ + needed + 1 <= size_) {
        used_ += static_cast<size_t>(snprintf(out_ + used_, size_ - used_, "%s|%s\n", entity_, name_[0] ? name_ : entity_));
      }
    }
    entity_[0] = name_[0] = key2_[0] = key3_[0] = '\0';
    has_latitude_ = has_longitude_ = false;
  }

  char* out_;
  size_t size_;
  size_t used_ = 0;
  int depth_ = 0;
  uint32_t objects_ = 0;  // bit n: the container at depth n is an object
  bool in_string_ = false, escaped_ = false, value_ = false, number_ = false;
  bool has_latitude_ = false, has_longitude_ = false;
  char text_[kText] = "";
  size_t text_used_ = 0;
  char key2_[24] = "", key3_[24] = "";
  char entity_[kText] = "", name_[kText] = "";
};

int request(const char* path, const char* body, char* out, size_t out_size, bool positioned = false) {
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
      if (code == 200 && positioned && out && out_size) {
        PositionedScanner scanner(out, out_size);
        http.writeToStream(&scanner);
        out[scanner.used()] = '\0';
      } else if (code > 0 && out && out_size) {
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

int listPositioned(char* out, size_t out_size) { return request("/api/states", nullptr, out, out_size, true); }

}  // namespace ha_api

#endif
