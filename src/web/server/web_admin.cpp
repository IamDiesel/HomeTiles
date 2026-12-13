#include "src/web/server/web_admin.h"

#include <esp_heap_caps.h>

#include "src/web/server/assets/web_admin_assets.h"
#include "src/web/server/assets/web_admin_fonts.h"
#include "src/web/server/web_admin_utils.h"
#include "src/web/server/auth/web_admin_auth.h"
#include "src/core/diagnostics/loop_stall.h"
#include "src/network/transport/network_transport.h"
#include "src/video/local_camera/local_camera.h"
#include "src/core/firmware/firmware_version.h"
#include "src/video/camera_stream.h"
#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)
#include "src/devices/waveshare_s3_touch_lcd_1_85c/mic_capture.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_audio.h"
#include "src/types/camera/camera_entries.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/babycam_talk.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/voice_filter.h"
#include "src/web/server/handlers/web_admin_handler_utils.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/ha_api.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_service.h"
#include "src/devices/waveshare_s3_touch_lcd_1_85c/map_view.h"
#endif

WebAdminServer webAdminServer;

namespace {
// Routes that read and write the flash (LittleFS, NVS) hold the built-in
// camera off while they run: flash operations stall both cores, and with the
// camera streaming this tripped the interrupt watchdog during tile saves.
template <typename Handler>
auto withStorageHold(Handler handler) {
  return [handler]() {
    local_camera::ScopedStorageHold hold;
    handler();
  };
}
}  // namespace
static volatile uint32_t g_web_admin_last_activity_ms = 0;

WebAdminServer::WebAdminServer()
    : server(80), running(false), routes_registered(false),
      github_check_callback(nullptr), github_install_callback(nullptr),
      last_github_check(), github_check_valid(false),
      github_install_requested(false) {}

void WebAdminServer::setGithubUpdateCallbacks(web_github_check_callback_t check_cb,
                                               web_github_install_callback_t install_cb) {
  github_check_callback = check_cb;
  github_install_callback = install_cb;
}

void WebAdminServer::setGithubUpdateInstallFailed(const char* error) {
  if (!github_install_requested) return;
  github_install_error = error ? error : "Update failed";
}

// The Web Admin's heap watch (WebAdminServer::start()/handle()).
static constexpr uint32_t kHeapDropBytes = 16U * 1024U;
// The loop stall log names a step of 300 ms or more; the request log matches.
static constexpr uint32_t kSlowRequestMs = 300;
static bool g_heap_drop_named = false;

void webAdminMarkActivity() {
  g_web_admin_last_activity_ms = millis();
}

bool webAdminRecentlyActive(uint32_t quiet_ms) {
  const uint32_t last = g_web_admin_last_activity_ms;
  if (last == 0) return false;
  return static_cast<uint32_t>(millis() - last) < quiet_ms;
}

bool WebAdminServer::start() {
  if (running) {
    Serial.println("[WebAdmin] Server already running");
    return true;
  }
  if (!networkTransport.isConnected()) {
    Serial.println("[WebAdmin] Start aborted - no network connection");
    return false;
  }

  web_admin_auth::begin();
  // WebServer::stop() retains handlers. Register once so repeated Wi-Fi/AP
  // cycles do not allocate duplicate routes in internal heap.
  if (!routes_registered) {
    static const char* request_headers[] = {
        "Content-Length",
        "Content-Type",
        "X-HomeTiles-OTA-Filename",
        // Optional Web Admin password: session cookie and CSRF header.
        "Cookie",
        "X-HomeTiles-CSRF",
    };
    server.collectHeaders(request_headers,
                          sizeof(request_headers) / sizeof(request_headers[0]));
    // A request whose handler lowers the lowest internal heap since boot by
    // 16 KB or more is named with its path and time (V2 b596: 19 KB internal
    // free while the Web Admin loaded its folders after a restart). Read here,
    // around the handler, the path before it: once the handler ran the server
    // has cleared it (b597 after handleClient(), b598 after next() printed none).
    server.addMiddleware([](WebServer& web, Middleware::Callback next) {
      const String path = web.uri();
      const uint32_t lowest_before = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
      const uint32_t started_ms = millis();
      WebSendPacer::takeSendMs();
      WebSendPacer::takeStorageMs();
      const bool handled = next();
      // A request that held the loop for kSlowRequestMs or more is named and
      // split into reading a folder from storage, sending the answer and the
      // rest (building it): [LoopStall] names only the step (V2 b685: 0.4 to
      // 2.6 s per folder tab, cause open).
      const uint32_t took_ms = millis() - started_ms;
      const uint32_t send_ms = WebSendPacer::takeSendMs();
      const uint32_t storage_ms = WebSendPacer::takeStorageMs();
      if (took_ms >= kSlowRequestMs) {
        Serial.printf("[WebAdmin] Slow request %s: %lu ms, of that %lu ms storage, %lu ms sending\n", path.c_str(),
                      static_cast<unsigned long>(took_ms), static_cast<unsigned long>(storage_ms),
                      static_cast<unsigned long>(send_ms));
      }
      const uint32_t lowest_after = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
      if (lowest_after + kHeapDropBytes < lowest_before) {
        g_heap_drop_named = true;
        Serial.printf("[Mem] Web Admin request %s lowered the internal minimum %u -> %u KB in %lu ms"
                      " (free %u KB, largest %u KB)\n",
                      path.c_str(), static_cast<unsigned>(lowest_before / 1024),
                      static_cast<unsigned>(lowest_after / 1024), static_cast<unsigned long>(millis() - started_ms),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
      }
      return handled;
    });
#if HOMETILES_LOOP_STALL_DIAGNOSTICS
    // Names the request whose handler runs in the loop stall diagnostics.
    server.addMiddleware([](WebServer& web, Middleware::Callback next) {
      const HTTPMethod method = web.method();
      loop_stall::webRequestBegin(method == HTTP_GET    ? "GET"
                                  : method == HTTP_POST ? "POST"
                                                        : "OTHER",
                                  web.uri().c_str());
      const bool handled = next();
      loop_stall::webRequestEnd();
      return handled;
    });
#endif

    // Every route except the login page, the login endpoints and static
    // assets passes the optional password check first. Without a password
    // the check always passes, so the routes behave exactly as before.
    auto guarded = [this](auto handler) {
      return [this, handler]() {
        if (!this->authorizeRequest()) return;
        handler();
      };
    };
    // Upload chunks arrive before the final handler runs. They are dropped
    // unless the request carries a valid session and CSRF token.
    auto guardedUpload = [this](auto handler) {
      return [this, handler]() {
        const bool first_chunk = this->server.upload().status == UPLOAD_FILE_START;
#if HOMETILES_LOOP_STALL_DIAGNOSTICS
        if (first_chunk) loop_stall::webUploadBegin(this->server.uri().c_str());
#endif
        if (!this->authorizeUploadChunk(first_chunk)) {
          return;
        }
        handler();
      };
    };
    auto guardedRaw = [this](auto handler) {
      return [this, handler]() {
        const bool first_chunk = this->server.raw().status == RAW_START;
#if HOMETILES_LOOP_STALL_DIAGNOSTICS
        if (first_chunk) loop_stall::webUploadBegin(this->server.uri().c_str());
#endif
        if (!this->authorizeUploadChunk(first_chunk)) {
          return;
        }
        handler();
      };
    };
    auto guardedUploadDone = [this](auto handler) {
      return [this, handler]() {
        this->finishUploadRequest();
        if (!this->authorizeRequest()) return;
        handler();
      };
    };

    server.on("/", [this]() { this->handleRoot(); });
    server.on("/assets/inter-4.1-regular.woff2", HTTP_GET,
              [this]() { sendWebFontRegular(this->server); });
    server.on("/assets/inter-4.1-semibold.woff2", HTTP_GET,
              [this]() { sendWebFontSemibold(this->server); });
    // The stylesheet and the login script are needed by the login page and
    // hold no device data.
    server.on(adminCssAssetPath(), HTTP_GET,
              [this]() { sendAdminCssAsset(this->server); });
    server.on(authJsAssetPath(), HTTP_GET,
              [this]() { sendAuthJsAsset(this->server); });
    server.on(adminJsAssetPath(), HTTP_GET,
              guarded([this]() { sendAdminJsAsset(this->server); }));
    server.on("/api/auth/challenge", HTTP_GET,
              [this]() { this->handleAuthChallenge(); });
    server.on("/api/auth/login", HTTP_POST,
              [this]() { this->handleAuthLogin(); });
    server.on("/api/auth/logout", HTTP_POST,
              [this]() { this->handleAuthLogout(); });
    server.on("/api/auth/password", HTTP_POST,
              withStorageHold([this]() { this->handleAuthPassword(); }));
    server.on("/mqtt", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveMQTT(); })));
    server.on("/status", guarded([this]() { this->handleStatus(); }));
    server.on("/bridge_refresh", HTTP_POST,
              guarded([this]() { this->handleBridgeRefresh(); }));
    server.on("/bridge", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveBridge(); })));
    server.on("/restart", HTTP_POST,
              guarded([this]() { this->handleRestart(); }));
    // No password check: the handler accepts the Bridge address only within
    // two minutes after Pair was pressed on the panel itself.
    server.on("/api/link", HTTP_POST,
              withStorageHold([this]() { this->handleLinkSetup(); }));
    // No password check either: the panel's mDNS record, for a Bridge that
    // adds it by its IP address (issue #114).
    server.on("/api/link", HTTP_GET, [this]() { this->handleLinkInfo(); });
    server.on("/api/status", guarded([this]() { this->handleStatus(); }));
    server.on("/api/language", HTTP_GET,
              guarded([this]() { this->handleLanguage(); }));
    server.on("/api/tiles", HTTP_GET,
              guarded([this]() { this->handleGetTiles(); }));
    server.on("/api/tiles", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveTiles(); })));
    server.on("/api/tiles/reorder", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleReorderTiles(); })));
    server.on("/api/folders", HTTP_GET,
              guarded([this]() { this->handleGetFolders(); }));
    server.on("/api/folders/tab", HTTP_GET,
              guarded([this]() { this->handleGetFolderTab(); }));
    server.on("/api/folders/access", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveFolderAccess(); })));
    server.on("/api/folders/delete", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleDeleteFolder(); })));
    server.on("/api/layouts", HTTP_GET,
              guarded([this]() { this->handleGetLayouts(); }));
    server.on("/api/layouts", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveLayouts(); })));
    server.on("/api/layouts/active", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSwitchLayout(); })));
    server.on("/api/pages", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSavePages(); })));
    server.on("/api/sensor_values", HTTP_GET,
              guarded([this]() { this->handleGetSensorValues(); }));
    server.on("/api/entity_options", HTTP_GET,
              guarded([this]() { this->handleGetEntityOptions(); }));
    server.on("/api/mdi_icons", HTTP_GET,
              guarded([this]() { this->handleGetMdiIcons(); }));
    server.on("/api/entity_search", HTTP_POST,
              guarded([this]() { this->handleStartEntitySearch(); }));
    server.on("/api/entity_search", HTTP_GET,
              guarded([this]() { this->handleGetEntitySearch(); }));
    server.on("/api/camera_sources", HTTP_GET,
              guarded([this]() { this->handleGetCameraSources(); }));
    server.on("/api/radar_source", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveRadarSource(); })));
    server.on("/api/screensaver", HTTP_GET,
              guarded([this]() { this->handleGetScreensaver(); }));
    server.on("/api/screensaver", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveScreensaver(); })));
    server.on("/api/hardware-io", HTTP_GET,
              guarded([this]() { this->handleGetHardwareIo(); }));
    server.on("/api/hardware-io", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveHardwareIo(); })));
    server.on("/api/display/tile-borders", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveTileBorders(); })));
    server.on("/api/display/gestures", HTTP_GET,
              guarded([this]() { this->handleGestures(); }));
    server.on("/api/display/gestures", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleGestures(); })));
    server.on("/api/display/head-gear", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveHeadGear(); })));
    server.on("/api/display/head", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveHeadSwitch(); })));
    server.on("/api/display/home-head", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveHomeHead(); })));
    server.on("/api/display/theme", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleSaveTheme(); })));
    server.on("/api/notifications", HTTP_GET,
              guarded([this]() { this->handleNotifications(); }));
    server.on("/api/notifications", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleNotifications(); })));
    server.on("/api/notifications/action", HTTP_POST,
              guarded([this]() { this->handleNotificationAction(); }));
    server.on("/api/local-camera", HTTP_GET,
              guarded([this]() { this->handleLocalCamera(); }));
    server.on("/api/local-camera", HTTP_POST,
              guarded([this]() { this->handleLocalCamera(); }));
#if defined(HOMETILES_BETA_BUILD)
    // Test builds: the running camera stream reads nothing for ?seconds=
    // (default 20, 1-60), a Wi-Fi stall as the Bridge sees it (#116).
    server.on("/api/debug/camera-pause", HTTP_GET, guarded([this]() {
      long seconds = this->server.hasArg("seconds") ? this->server.arg("seconds").toInt() : 20;
      if (seconds < 1) seconds = 1;
      if (seconds > 60) seconds = 60;
      const bool active = camera_stream_debug_pause(static_cast<uint32_t>(seconds) * 1000U);
      this->server.send(200, "application/json",
                        String("{\"active\":") + (active ? "true" : "false") +
                            ",\"seconds\":" + String(seconds) + "}");
    }));
#endif
#if defined(DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C)
    // Microphone test recording (?seconds= 1-10, ?rate= default 44100);
    // without ?start=1 only the state of the last one.
    server.on("/api/debug/mic-test", HTTP_GET, guarded([this]() {
      bool started = false;
      if (this->server.hasArg("start")) {
        long seconds = this->server.hasArg("seconds") ? this->server.arg("seconds").toInt() : 5;
        long rate = this->server.hasArg("rate") ? this->server.arg("rate").toInt() : 44100;
        started = mic_capture::start(static_cast<uint32_t>(rate), static_cast<uint32_t>(seconds < 1 ? 1 : seconds));
      }
      char state[256];
      mic_capture::describe(state, sizeof(state));
      this->server.send(200, "application/json",
                        String("{\"started\":") + (started ? "true" : "false") + ",\"state\":" + state + "}");
    }));
    // BabyCam push-to-talk: state; ?ip= stores the camera's address
    // (empty clears it).
    // The map source's access to Home Assistant (ha_api.h). The token is
    // taken and never given out.
    server.on("/api/hamap/config", HTTP_GET, guarded([this]() {
      char url[ha_api::kUrlChars];
      bool has_token = false;
      ha_api::describe(url, sizeof(url), has_token);
      String body = "{\"url\":\"";
      body += url;  // no quote or backslash (ha_api.cpp validUrl)
      body += "\",\"token\":";
      body += has_token ? "true" : "false";
      body += "}";
      this->server.send(200, "application/json", body);
    }));
    server.on("/api/hamap/config", HTTP_POST, guarded([this]() {
      const String url = this->server.arg("url");
      const bool with_token = this->server.hasArg("token") && this->server.arg("token").length();
      String token = with_token ? this->server.arg("token") : String();
      token.trim();
      const bool ok = ha_api::setConfig(url.c_str(), with_token ? token.c_str() : nullptr);
      this->server.send(ok ? 200 : 400, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
    }));
    // Home Assistant's entities with a position, one "entity_id|name" a line.
    server.on("/api/hamap/entities", HTTP_GET, guarded([this]() {
      constexpr size_t kBytes = 12288;
      char* list = static_cast<char*>(heap_caps_malloc(kBytes, MALLOC_CAP_SPIRAM));
      if (!list) {
        this->server.send(500, "application/json", "{\"ok\":false,\"status\":0}");
        return;
      }
      const int status = ha_api::listPositioned(list, kBytes);
      String body = "{\"ok\":";
      body += status == 200 ? "true" : "false";
      body += ",\"status\":";
      body += status;
      body += ",\"entities\":[";
      bool first = true;
      for (char* line = status == 200 ? list : nullptr; line && *line;) {
        char* end = strchr(line, '\n');
        if (end) *end = '\0';
        char* bar = strchr(line, '|');
        if (bar && bar != line) {
          *bar = '\0';
          if (!first) body += ',';
          first = false;
          body += "[\"";
          web_admin_handlers::appendJsonEscaped(body, String(line));
          body += "\",\"";
          web_admin_handlers::appendJsonEscaped(body, String(bar + 1));
          body += "\"]";
        }
        line = end ? end + 1 : nullptr;
      }
      body += "]}";
      free(list);
      this->server.send(200, "application/json", body);
    }));
    // Map debug: ?set=<entity>,<lat>,<lon>[,<radius>] gives a position without
    // Home Assistant; the state as JSON.
    server.on("/api/debug/map", HTTP_GET, guarded([this]() {
      if (this->server.hasArg("set")) {
        const String set = this->server.arg("set");
        char entity[80];
        double lat = 0, lon = 0, radius = 0;
        const int fields = sscanf(set.c_str(), "%79[^,],%lf,%lf,%lf", entity, &lat, &lon, &radius);
        if (fields >= 3) map_service::inject(entity, lat, lon, static_cast<float>(radius));
      }
      // ?tap=<fx>,<fy> (0..1 across the picture): a tap on the map's buttons.
      if (this->server.hasArg("tap")) {
        float fx = 0, fy = 0;
        if (sscanf(this->server.arg("tap").c_str(), "%f,%f", &fx, &fy) == 2) map_view::tap(fx, fy);
      }
      char state[420];
      map_service::describe(state, sizeof(state));
      this->server.send(200, "application/json", state);
    }));
    // Map debug: the picture of ?e=<map entity id> at ?w= x ?h= as a BMP,
    // with &controls as the popup shows it.
    server.on("/api/debug/map.bmp", HTTP_GET, guarded([this]() {
      map_view::Spec spec;
      int w = this->server.arg("w").toInt(), h = this->server.arg("h").toInt();
      if (w < 32 || w > 480) w = 360;
      if (h < 32 || h > 480) h = 360;
      if (!map_view::parse(this->server.arg("e").c_str(), spec)) {
        this->server.send(400, "text/plain", "no map entity");
        return;
      }
      uint16_t* pixels = static_cast<uint16_t*>(heap_caps_malloc(static_cast<size_t>(w) * h * 2U, MALLOC_CAP_SPIRAM));
      const size_t row_bytes = (static_cast<size_t>(w) * 3U + 3U) & ~3U;
      uint8_t* row = static_cast<uint8_t*>(heap_caps_malloc(row_bytes, MALLOC_CAP_SPIRAM));
      if (!pixels || !row) {
        free(pixels);
        free(row);
        this->server.send(500, "text/plain", "no memory");
        return;
      }
      const map_view::Drawn drawn = map_view::render(spec, pixels, static_cast<uint16_t>(w), static_cast<uint16_t>(h),
                                                     static_cast<uint16_t>(w), this->server.hasArg("controls"));
      uint8_t header[54] = {'B', 'M'};
      const uint32_t data_bytes = static_cast<uint32_t>(row_bytes) * h;
      const auto put32 = [&](size_t at, uint32_t value) {
        for (int i = 0; i < 4; ++i) header[at + i] = static_cast<uint8_t>(value >> (8 * i));
      };
      put32(2, 54 + data_bytes);
      put32(10, 54);
      put32(14, 40);
      put32(18, static_cast<uint32_t>(w));
      put32(22, static_cast<uint32_t>(-h));  // top row first
      header[26] = 1;
      header[28] = 24;
      put32(34, data_bytes);
      this->server.sendHeader("Connection", "close");
      this->server.sendHeader("X-Map-Drawn", String(static_cast<int>(drawn)));
      this->server.setContentLength(sizeof(header) + data_bytes);
      this->server.send(200, "image/bmp", "");
      this->server.sendContent(reinterpret_cast<const char*>(header), sizeof(header));
      WebSendPacer pacer;
      memset(row, 0, row_bytes);
      for (int y = 0; y < h; ++y) {
        const uint16_t* source = pixels + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
          const uint16_t pixel = source[x];
          row[x * 3] = static_cast<uint8_t>((pixel & 31) << 3);
          row[x * 3 + 1] = static_cast<uint8_t>(((pixel >> 5) & 63) << 2);
          row[x * 3 + 2] = static_cast<uint8_t>((pixel >> 11) << 3);
        }
        this->server.sendContent(reinterpret_cast<const char*>(row), row_bytes);
        if ((y & 7) == 7) {
          delay(1);
          yield();
          pacer.wait(sizeof(header) + static_cast<size_t>(y + 1) * row_bytes);
        }
      }
      free(pixels);
      free(row);
    }));
    server.on("/api/babycam/resolutions", HTTP_GET, guarded([this]() {
      char list[200];
      const bool ok = babycam_talk::resolutions(this->server.arg("ip").c_str(), this->server.arg("refresh") == "1",
                                                list, sizeof(list));
      // Digits, 'x' and ',' only (parseResolution).
      String body = "{\"ok\":";
      body += ok ? "true" : "false";
      body += ",\"resolutions\":\"";
      body += list;
      body += "\"}";
      this->server.send(200, "application/json", body);
    }));
    server.on("/api/debug/babycam", HTTP_GET, guarded([this]() {
      bool stored = true;
      if (this->server.hasArg("ip")) stored = babycam_talk::setCameraIp(this->server.arg("ip").c_str());
      // ?lowres=1/0: the camera is set to its smallest resolution while shown.
      // ?entity=<value>: the entity id a BabyCam entry of that value gets.
      if (this->server.hasArg("entity")) {
        this->server.send(200, "text/plain",
                          camera_entries::entity_of(camera_entries::kBabycam, this->server.arg("entity").c_str()).c_str());
        return;
      }
      if (this->server.hasArg("sound")) babycam_audio::setEnabled(this->server.arg("sound") == "1");
      if (this->server.hasArg("lowres")) babycam_talk::setLowResEnabled(this->server.arg("lowres") == "1");
      // ?view=1 opens the camera popup with the direct stream, ?view=0 closes it.
      if (this->server.hasArg("as")) babycam_talk::setViewEntity(this->server.arg("as").c_str());
      if (this->server.arg("view") == "full") babycam_talk::requestFullView();
      else if (this->server.hasArg("view")) babycam_talk::requestView(this->server.arg("view") != "0");
      char state[420];
      babycam_talk::describe(state, sizeof(state));
      this->server.send(stored ? 200 : 400, "application/json", state);
    }));
    server.on("/api/debug/mic-test.wav", HTTP_GET, guarded([this]() {
      const int16_t* samples = nullptr;
      size_t count = 0;
      uint32_t rate = 0;
      if (!mic_capture::get(&samples, &count, &rate)) {
        this->server.send(409, "text/plain", "no recording");
        return;
      }
      // ?filter=1: the recording through the talk path's voice filter, in place.
      if (this->server.arg("filter") == "1") {
        VoiceFilter voice(static_cast<float>(rate));
        int16_t* writable = const_cast<int16_t*>(samples);
        for (size_t i = 0; i < count; ++i) {
          float value = voice.process(static_cast<float>(writable[i]));
          if (value > 32767.0f) value = 32767.0f;
          if (value < -32768.0f) value = -32768.0f;
          writable[i] = static_cast<int16_t>(value);
        }
      }
      const size_t data_bytes = count * sizeof(int16_t);
      uint8_t header[mic_capture::kWavHeaderBytes];
      mic_capture::wavHeader(header, static_cast<uint32_t>(data_bytes), rate);
      this->server.sendHeader("Connection", "close");
      this->server.setContentLength(sizeof(header) + data_bytes);
      this->server.send(200, "audio/wav", "");
      this->server.sendContent(reinterpret_cast<const char*>(header), sizeof(header));
      WebSendPacer pacer;
      const char* data = reinterpret_cast<const char*>(samples);
      constexpr size_t kPiece = 4096;
      for (size_t offset = 0; offset < data_bytes; offset += kPiece) {
        const size_t length = data_bytes - offset < kPiece ? data_bytes - offset : kPiece;
        this->server.sendContent(data + offset, length);
        delay(2);
        yield();
        pacer.wait(offset + length);
      }
    }));
#endif
    server.on("/api/screensaver/wallpaper", HTTP_GET,
              guarded([this]() { this->handleGetScreensaverWallpaper(); }));
    server.on("/api/sd_images", HTTP_GET,
              guarded([this]() { this->handleGetSdImages(); }));
    server.on("/api/screenshot", HTTP_POST,
              guarded([this]() { this->handleCreateScreenshot(); }));
    server.on("/api/screenshot/download", HTTP_GET,
              guarded([this]() { this->handleDownloadScreenshot(); }));
    server.on("/api/ota/prepare", HTTP_POST,
              guarded([this]() { this->handlePrepareOtaUpload(); }));
    server.on(
        "/api/ota/upload", HTTP_POST,
        guardedUploadDone([this]() { this->handleOtaUploadDone(); }),
        guardedUpload([this]() { this->handleOtaUpdate(); }));
    server.on(
        "/api/ota/upload/raw", HTTP_POST,
        guardedUploadDone([this]() { this->handleOtaUploadDone(); }),
        guardedRaw([this]() { this->handleOtaRawUpdate(); }));
    // The System page's Icons card: download now, or an uploaded file.
    server.on("/api/icons/download", HTTP_POST,
              guarded([this]() { this->handleIconFileDownload(); }));
    server.on(
        "/api/icons/upload", HTTP_POST,
        guardedUploadDone([this]() { this->handleIconFileUploadDone(); }),
        guardedRaw([this]() { this->handleIconFileUpload(); }));
    server.on("/api/ota/install", HTTP_POST,
              guarded([this]() { this->handleStartOtaInstall(); }));
    server.on("/api/ota/status", HTTP_GET,
              guarded([this]() { this->handleGetOtaStatus(); }));
    server.on("/api/ota/github/check", HTTP_POST,
              guarded([this]() { this->handleGithubUpdateCheck(); }));
    server.on("/api/ota/github/install", HTTP_POST,
              guarded([this]() { this->handleGithubUpdateInstall(); }));
    server.on("/api/ota/github/status", HTTP_GET,
              guarded([this]() { this->handleGetGithubUpdateStatus(); }));
    server.on("/api/files/list", HTTP_GET,
              guarded([this]() { this->handleFileManagerList(); }));
    server.on("/api/files/download", HTTP_GET,
              guarded([this]() { this->handleFileManagerDownload(); }));
    server.on("/api/files/delete", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleFileManagerDelete(); })));
    server.on("/api/files/rename", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleFileManagerRename(); })));
    server.on("/api/files/mkdir", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleFileManagerMkdir(); })));
    server.on(
        "/api/files/upload", HTTP_POST,
        guardedUploadDone([this]() { this->handleFileManagerUploadDone(); }),
        guardedUpload([this]() { this->handleFileManagerUpload(); }));
    server.on("/api/coredump", HTTP_GET,
              guarded([this]() { this->handleCoreDumpDownload(); }));
    server.on("/api/coredump/erase", HTTP_POST,
              guarded(withStorageHold([this]() { this->handleCoreDumpErase(); })));
    server.on("/api/crashlog", HTTP_GET,
              guarded([this]() { this->handleCrashLogDownload(); }));
    server.on("/api/sd-diagnostics", HTTP_GET,
              guarded([this]() { this->handleSdDiagnosticsDownload(); }));
    routes_registered = true;
  }

  server.begin();
  running = true;
  IPAddress ip = networkTransport.localIP();
  Serial.printf("[WebAdmin] Available at http://%s\n", ip.toString().c_str());
  return true;
}

void WebAdminServer::stop() {
  if (!running) return;
  server.stop();
  running = false;
  Serial.println("[WebAdmin] Server stopped");
}

void WebAdminServer::handle() {
  if (!running) return;
  // The heap watch of the request handlers (start()) names a request that
  // lowers the lowest internal heap since boot; a drop outside any handler
  // (accepting, reading the request) is logged here.
  const uint32_t lowest_before = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
  g_heap_drop_named = false;
  server.handleClient();
  loop_stall::webIdle();
  const uint32_t lowest_after = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
  if (!g_heap_drop_named && lowest_after + kHeapDropBytes < lowest_before) {
    Serial.printf("[Mem] Web Admin lowered the internal minimum %u -> %u KB outside a request handler\n",
                  static_cast<unsigned>(lowest_before / 1024), static_cast<unsigned>(lowest_after / 1024));
  }
  webAdminServiceOta();
}

void WebAdminServer::handleRoot() {
  webAdminMarkActivity();
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  if (web_admin_auth::enabled()) {
    const String cookie = server.header("Cookie");
    if (web_admin_auth::checkRequest(cookie.c_str(), nullptr, false) !=
        web_admin_auth::AccessResult::Allowed) {
      sendChunkedResponse(server, 200, "text/html; charset=utf-8", getLoginPage());
      return;
    }
  }
  sendChunkedResponse(server, 200, "text/html; charset=utf-8", getAdminPage());
  webAdminMarkActivity();
}
