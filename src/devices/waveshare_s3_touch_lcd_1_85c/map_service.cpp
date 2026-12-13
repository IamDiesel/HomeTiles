#include "src/devices/device_select.h"

#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)

#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_service.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/platform.h>

#include "src/devices/waveshare_s3_touch_lcd_1_85c/ha_api.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/png565.h"

namespace map_service {
namespace {

// OSM tile usage policy: a User-Agent that names the application, tiles kept
// (flash) instead of fetched again, only what is shown.
constexpr const char* kUserAgent = "HomeTiles-185C/0.9 (private home dashboard)";
constexpr const char* kDir = "/_map";
constexpr size_t kMaxPngBytes = 96 * 1024;
// Flash: what the map may take, and what has to stay free for everything else.
constexpr size_t kStoreQuotaBytes = 700 * 1024;
constexpr size_t kStoreKeepFreeBytes = 300 * 1024;
// A full-screen map covers up to 3 x 3 tiles.
constexpr size_t kSlots = 10;
constexpr size_t kTileBytes = static_cast<size_t>(kTilePx) * kTilePx * sizeof(uint16_t);
constexpr size_t kPending = 12;
constexpr size_t kBackoffs = 8;
constexpr uint32_t kTileBackoffMs = 30000;
constexpr size_t kEntities = 6;
constexpr size_t kEntityChars = 72;
constexpr uint32_t kWantedMs = 45000;       // an entity nobody asked for that long is dropped from polling
constexpr uint32_t kPollMs = 10000;
constexpr uint32_t kPollFailedMs = 30000;
constexpr uint32_t kSlotIdleMs = 60000;     // a tile's pixels nobody copied that long are freed
constexpr uint32_t kWorkerIdleMs = 20000;
constexpr size_t kStateBytes = 6144;

using Key = uint64_t;
inline Key keyOf(uint8_t z, uint32_t x, uint32_t y) {
  return (static_cast<Key>(z) << 40) | (static_cast<Key>(x) << 20) | y;
}
inline uint8_t zOf(Key key) { return static_cast<uint8_t>(key >> 40); }
inline uint32_t xOf(Key key) { return static_cast<uint32_t>((key >> 20) & 0xFFFFF); }
inline uint32_t yOf(Key key) { return static_cast<uint32_t>(key & 0xFFFFF); }

struct Slot {
  Key key = 0;
  bool valid = false;
  bool busy = false;  // the worker decodes into it
  uint32_t used_ms = 0;
  uint16_t* pixels = nullptr;
};
struct Backoff {
  Key key = 0;
  uint32_t until_ms = 0;
};
struct Entity {
  char name[kEntityChars] = "";
  uint32_t wanted_ms = 0;
  uint32_t next_ms = 0;
  bool injected = false;
  Position position;
};

SemaphoreHandle_t g_lock = xSemaphoreCreateMutex();
Slot g_slots[kSlots];
Key g_pending[kPending];
size_t g_pending_count = 0;
Backoff g_backoffs[kBackoffs];
Entity g_entities[kEntities];
volatile uint32_t g_version = 1;
TaskHandle_t g_worker = nullptr;
uint32_t g_wanted_ms = 0;  // the last request of anything

// The worker's PNG of the tile it loads.
uint8_t* g_png = nullptr;

size_t g_store_bytes = 0;
bool g_store_counted = false;
uint32_t g_fetched = 0, g_from_flash = 0, g_fetch_failed = 0, g_decode_failed = 0, g_polls = 0, g_poll_failed = 0;
int g_last_poll_status = 0;

struct Lock {
  Lock() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(g_lock); }
};

void* psramCalloc(size_t count, size_t size) {
  void* ptr = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return ptr ? ptr : heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void* internalCalloc(size_t count, size_t size) {
  return heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void tlsFree(void* ptr) { heap_caps_free(ptr); }

void pathOf(Key key, char* out, size_t size) {
  snprintf(out, size, "%s/%u_%lu_%lu.png", kDir, static_cast<unsigned>(zOf(key)),
           static_cast<unsigned long>(xOf(key)), static_cast<unsigned long>(yOf(key)));
}

// Worker only.
void countStore() {
  if (g_store_counted) return;
  g_store_counted = true;
  g_store_bytes = 0;
  if (!LittleFS.exists(kDir)) {
    LittleFS.mkdir(kDir);
    return;
  }
  File dir = LittleFS.open(kDir);
  for (File file = dir.openNextFile(); file; file = dir.openNextFile()) g_store_bytes += file.size();
}

void clearStore() {
  File dir = LittleFS.open(kDir);
  char path[64];
  for (File file = dir.openNextFile(); file; file = dir.openNextFile()) {
    snprintf(path, sizeof(path), "%s/%s", kDir, file.name());
    file.close();
    LittleFS.remove(path);
  }
  g_store_bytes = 0;
  Serial.println("[Map] Tile store emptied");
}

size_t loadStored(Key key) {
  char path[64];
  pathOf(key, path, sizeof(path));
  File file = LittleFS.open(path, "r");
  if (!file) return 0;
  const size_t size = file.size();
  size_t got = 0;
  if (size && size <= kMaxPngBytes) got = file.read(g_png, size);
  file.close();
  return got == size ? got : 0;
}

void store(Key key, size_t bytes) {
  countStore();
  if (g_store_bytes + bytes > kStoreQuotaBytes) clearStore();
  const size_t total = LittleFS.totalBytes();
  const size_t used = LittleFS.usedBytes();
  if (total < used + bytes + kStoreKeepFreeBytes) return;
  char path[64];
  pathOf(key, path, sizeof(path));
  File file = LittleFS.open(path, "w");
  if (!file) return;
  const size_t written = file.write(g_png, bytes);
  file.close();
  if (written == bytes) g_store_bytes += bytes;
  else LittleFS.remove(path);
}

size_t fetch(Key key) {
  if (WiFi.status() != WL_CONNECTED) return 0;
  size_t bytes = 0;
  const bool psram_tls = mbedtls_platform_set_calloc_free(psramCalloc, tlsFree) == 0;
  {
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(10);
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(10000);
    http.setUserAgent(kUserAgent);
    char url[96];
    snprintf(url, sizeof(url), "https://tile.openstreetmap.org/%u/%lu/%lu.png", static_cast<unsigned>(zOf(key)),
             static_cast<unsigned long>(xOf(key)), static_cast<unsigned long>(yOf(key)));
    if (http.begin(client, url)) {
      const int code = http.GET();
      if (code == 200) {
        auto* stream = http.getStreamPtr();
        const int total = http.getSize();
        const uint32_t deadline = millis() + 10000;
        while (stream && bytes < kMaxPngBytes && millis() < deadline &&
               (total < 0 || bytes < static_cast<size_t>(total))) {
          const int got = stream->read(g_png + bytes, kMaxPngBytes - bytes);
          if (got > 0) bytes += static_cast<size_t>(got);
          else if (!stream->connected()) break;
          else vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (total > 0 && bytes != static_cast<size_t>(total)) bytes = 0;
      } else {
        Serial.printf("[Map] Tile %u/%lu/%lu: HTTP %d\n", static_cast<unsigned>(zOf(key)),
                      static_cast<unsigned long>(xOf(key)), static_cast<unsigned long>(yOf(key)), code);
      }
      http.end();
    }
  }
  if (psram_tls) mbedtls_platform_set_calloc_free(internalCalloc, tlsFree);
  return bytes;
}

// "key": number in `json` after `from`; false for null or none.
bool numberAfter(const char* from, const char* key, double& out) {
  const char* at = strstr(from, key);
  if (!at) return false;
  at += strlen(key);
  while (*at == ' ' || *at == ':') ++at;
  char* end = nullptr;
  out = strtod(at, &end);
  return end != at;
}

// Worker: one entity's position from Home Assistant.
void poll(size_t index, char* body) {
  char name[kEntityChars];
  {
    Lock lock;
    memcpy(name, g_entities[index].name, sizeof(name));
  }
  char path[kEntityChars + 16];
  snprintf(path, sizeof(path), "/api/states/%s", name);
  const int status = ha_api::get(path, body, kStateBytes);
  g_last_poll_status = status;
  ++g_polls;
  Position found;
  if (status == 200) {
    const char* attributes = strstr(body, "\"attributes\"");
    double lat = 0, lon = 0, radius = 0;
    if (attributes && numberAfter(attributes, "\"latitude\"", lat) && numberAfter(attributes, "\"longitude\"", lon) &&
        fabs(lat) <= 90.0 && fabs(lon) <= 180.0) {
      found.known = true;
      found.lat = lat;
      found.lon = lon;
      if (strncmp(name, "zone.", 5) == 0 && numberAfter(attributes, "\"radius\"", radius) && radius > 0) {
        found.radius_m = static_cast<float>(radius);
      }
    }
  } else {
    ++g_poll_failed;
  }
  Lock lock;
  Entity& entity = g_entities[index];
  if (strcmp(entity.name, name) != 0) return;
  entity.next_ms = millis() + (status == 200 ? kPollMs : kPollFailedMs);
  // A failed request keeps the last known position.
  if (status != 200) return;
  const Position& old = entity.position;
  if (old.known != found.known || old.lat != found.lat || old.lon != found.lon || old.radius_m != found.radius_m) {
    entity.position = found;
    ++g_version;
  }
}

// Under g_lock: the slot for a new tile, its pixels allocated; the one nobody
// copied from the longest goes.
Slot* claimSlot() {
  Slot* best = nullptr;
  for (Slot& slot : g_slots) {
    if (slot.busy) continue;
    if (!slot.valid) {
      best = &slot;
      break;
    }
    if (!best || static_cast<int32_t>(slot.used_ms - best->used_ms) < 0) best = &slot;
  }
  if (!best) return nullptr;
  if (!best->pixels) best->pixels = static_cast<uint16_t*>(heap_caps_malloc(kTileBytes, MALLOC_CAP_SPIRAM));
  best->valid = false;
  if (!best->pixels) return nullptr;
  best->busy = true;
  best->used_ms = millis();
  return best;
}

void backOff(Key key) {
  Backoff* slot = &g_backoffs[0];
  for (Backoff& backoff : g_backoffs) {
    if (static_cast<int32_t>(backoff.until_ms - slot->until_ms) < 0) slot = &backoff;
  }
  slot->key = key;
  slot->until_ms = millis() + kTileBackoffMs;
}

void worker(void*) {
  char* body = static_cast<char*>(heap_caps_malloc(kStateBytes, MALLOC_CAP_SPIRAM));
  countStore();
  for (;;) {
    const uint32_t now = millis();
    Key key = 0;
    int entity = -1;
    bool idle = false;
    {
      Lock lock;
      if (g_png && g_pending_count) {
        key = g_pending[0];
        memmove(g_pending, g_pending + 1, (--g_pending_count) * sizeof(Key));
      } else {
        for (size_t i = 0; i < kEntities && entity < 0; ++i) {
          const Entity& candidate = g_entities[i];
          if (!candidate.name[0] || candidate.injected) continue;
          if (now - candidate.wanted_ms > kWantedMs) continue;
          if (static_cast<int32_t>(now - candidate.next_ms) >= 0) entity = static_cast<int>(i);
        }
        idle = !g_pending_count && now - g_wanted_ms > kWorkerIdleMs;
        if (idle && entity < 0) g_worker = nullptr;
      }
    }
    if (key) {
      size_t bytes = loadStored(key);
      const bool stored = bytes != 0;
      if (!bytes) {
        bytes = fetch(key);
        if (bytes) store(key, bytes);
      }
      Slot* slot = nullptr;
      {
        Lock lock;
        if (bytes) {
          ++(stored ? g_from_flash : g_fetched);
          slot = claimSlot();
        } else {
          ++g_fetch_failed;
        }
        if (!slot) backOff(key);
      }
      if (!slot) continue;
      // Outside the lock: nobody else touches a busy slot.
      const bool decoded = png565::decode(g_png, bytes, slot->pixels, kTilePx, kTilePx);
      Lock lock;
      slot->busy = false;
      if (decoded) {
        slot->key = key;
        slot->used_ms = millis();
        slot->valid = true;
        ++g_version;
      } else {
        ++g_decode_failed;
        backOff(key);
        Serial.printf("[Map] Tile %u/%lu/%lu: no PNG the panel reads (%u bytes)\n", static_cast<unsigned>(zOf(key)),
                      static_cast<unsigned long>(xOf(key)), static_cast<unsigned long>(yOf(key)),
                      static_cast<unsigned>(bytes));
        if (stored) {
          char path[64];
          pathOf(key, path, sizeof(path));
          LittleFS.remove(path);
        }
      }
      continue;
    }
    if (entity >= 0 && body) {
      poll(static_cast<size_t>(entity), body);
      continue;
    }
    if (idle) break;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  free(body);
  vTaskDelete(nullptr);
}

// Under g_lock.
void wake() {
  g_wanted_ms = millis();
  if (g_worker) return;
  if (!g_png) g_png = static_cast<uint8_t*>(heap_caps_malloc(kMaxPngBytes, MALLOC_CAP_SPIRAM));
  // HTTPS and the file system run on it: a stack in internal RAM.
  if (xTaskCreate(worker, "map_worker", 12288, nullptr, tskIDLE_PRIORITY + 1, &g_worker) != pdPASS) g_worker = nullptr;
}

}  // namespace

bool position(const char* entity, Position& out) {
  out = Position();
  if (!entity || !entity[0] || strlen(entity) >= kEntityChars) return false;
  Lock lock;
  const uint32_t now = millis();
  Entity* found = nullptr;
  Entity* spare = nullptr;
  for (Entity& candidate : g_entities) {
    if (strcmp(candidate.name, entity) == 0) found = &candidate;
    if (candidate.injected) continue;
    // An unused place first, else the one nobody asked for the longest.
    if (!spare || (spare->name[0] && (!candidate.name[0] ||
                                      static_cast<int32_t>(candidate.wanted_ms - spare->wanted_ms) < 0))) {
      spare = &candidate;
    }
  }
  if (!found) {
    if (!spare) return false;
    found = spare;
    *found = Entity();
    snprintf(found->name, sizeof(found->name), "%s", entity);
    found->next_ms = now;
  }
  found->wanted_ms = now;
  if (!found->injected) wake();
  out = found->position;
  return out.known;
}

bool copyTile(uint8_t z, uint32_t x, uint32_t y, uint16_t* dst, uint16_t stride, uint16_t sx, uint16_t sy,
              uint16_t w, uint16_t h) {
  if (z > kMaxZoom || !dst || sx + w > kTilePx || sy + h > kTilePx) return false;
  const Key key = keyOf(z, x, y);
  Lock lock;
  const uint32_t now = millis();
  for (Slot& slot : g_slots) {
    if (!slot.valid || slot.key != key) continue;
    slot.used_ms = now;
    for (uint16_t row = 0; row < h; ++row) {
      memcpy(dst + static_cast<size_t>(row) * stride, slot.pixels + static_cast<size_t>(sy + row) * kTilePx + sx,
             static_cast<size_t>(w) * sizeof(uint16_t));
    }
    return true;
  }
  for (const Backoff& backoff : g_backoffs) {
    if (backoff.key == key && static_cast<int32_t>(backoff.until_ms - now) > 0) return false;
  }
  bool queued = false;
  for (size_t i = 0; i < g_pending_count; ++i) queued = queued || g_pending[i] == key;
  if (!queued && g_pending_count < kPending) g_pending[g_pending_count++] = key;
  wake();
  return false;
}

uint32_t version() { return g_version; }

void service() {
  const uint32_t now = millis();
  static uint32_t swept_ms = 0;
  if (now - swept_ms < 5000) return;
  swept_ms = now;
  Lock lock;
  for (Slot& slot : g_slots) {
    if (slot.pixels && !slot.busy && now - slot.used_ms > kSlotIdleMs) {
      free(slot.pixels);
      slot.pixels = nullptr;
      slot.valid = false;
    }
  }
}

void inject(const char* entity, double lat, double lon, float radius_m) {
  if (!entity || !entity[0] || strlen(entity) >= kEntityChars) return;
  Lock lock;
  Entity* found = nullptr;
  for (Entity& candidate : g_entities) {
    if (strcmp(candidate.name, entity) == 0) found = &candidate;
  }
  for (Entity& candidate : g_entities) {
    if (!found && !candidate.name[0]) found = &candidate;
  }
  if (!found) found = &g_entities[kEntities - 1];
  *found = Entity();
  snprintf(found->name, sizeof(found->name), "%s", entity);
  found->injected = true;
  found->position.known = true;
  found->position.lat = lat;
  found->position.lon = lon;
  found->position.radius_m = radius_m;
  ++g_version;
}

void describe(char* out, size_t out_size) {
  Lock lock;
  size_t slots = 0, known = 0, entities = 0;
  for (const Slot& slot : g_slots) slots += slot.valid ? 1 : 0;
  for (const Entity& entity : g_entities) {
    entities += entity.name[0] ? 1 : 0;
    known += entity.name[0] && entity.position.known ? 1 : 0;
  }
  snprintf(out, out_size,
           "{\"version\":%lu,\"worker\":%s,\"tiles_in_ram\":%u,\"pending\":%u,\"fetched\":%lu,\"from_flash\":%lu,"
           "\"fetch_failed\":%lu,\"decode_failed\":%lu,\"store_bytes\":%u,\"entities\":%u,\"positions_known\":%u,\"polls\":%lu,"
           "\"poll_failed\":%lu,\"last_poll_status\":%d}",
           static_cast<unsigned long>(g_version), g_worker ? "true" : "false", static_cast<unsigned>(slots),
           static_cast<unsigned>(g_pending_count), static_cast<unsigned long>(g_fetched),
           static_cast<unsigned long>(g_from_flash), static_cast<unsigned long>(g_fetch_failed),
           static_cast<unsigned long>(g_decode_failed), static_cast<unsigned>(g_store_bytes), static_cast<unsigned>(entities), static_cast<unsigned>(known),
           static_cast<unsigned long>(g_polls), static_cast<unsigned long>(g_poll_failed), g_last_poll_status);
}

}  // namespace map_service

#endif
