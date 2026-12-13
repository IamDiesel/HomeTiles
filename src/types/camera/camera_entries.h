#pragma once

// A Camera tile's entries (user 2026-11-06, mockup webcam-radar/radar-tall.html):
// one source per tile, under it a list of Home Assistant cameras and images,
// rain radar places or webcams. The record lives in Tile::flow_entities
// (/_tile_flow_entities), one line per entry, tab separated:
//
//   <kind>\t<value>\t<own title>\t<own icon>\t<name>\t<line under the name>
//     [\t<button>[\t<button title>[\t<button icon>]]]
//
//   h  a Home Assistant camera or image, value camera.x or image.x
//   r  a radar place, value zone.x or geo:<lat>,<lon> from the search
//   c  a radar place by own coordinates, value geo:<lat>,<lon>
//   w  a webcam, value its https address (a picture or a page)
//   b  a BabyCam app's camera in the local network (user 2026-12-13), value
//      its IPv4 address, then ",lowres" (the camera is set to its smallest
//      resolution while shown), ",mute" (without its sound) and ",gain<n>"
//      (the microphone's gain when talking: 1, 2, 8 or 16; 4 unless given)
//      and ",res<n>" (while shown, the camera's largest resolution of at
//      most n rows; instead of ",lowres", its smallest) and ",filter" (the voice filter
//      when talking) where chosen.
//      The panel fetches its picture and sound itself and talks to it; its
//      entity id "babycam.<a>_<b>_<c>_<d>[_l|_r<n>][_m][_g<n>][_f]" never goes to the Bridge.
//
//   m  a map of Home Assistant entities with a position (user 2026-12-13),
//      value "z<zoom>,<entity>[,<entity>...]": the closest zoom (3..19) and
//      up to four entities (device_tracker, person, zone, ...). The panel
//      loads the map tiles and asks Home Assistant for the positions itself;
//      its entity id "map.<value>" never goes to the Bridge.
//
// An empty own title takes <name>, an empty own icon the entity's. <button>
// (#178, user 2026-12-11) is what the entry's button in the popup runs: what a
// Button tile takes, a scene, script or button entity id or a Bridge alias;
// written only when set, so older panels read the record as before. With a
// <button title> the button is a pill with its icon and the title, without
// one a round icon; an empty <button icon> takes the target's. Every kind
// becomes one entity id; the Bridge creates the radar places and webcams
// itself when the panel declares them (camera_sources.py), so everything else
// on the panel keeps working with plain entity ids.
//
// No Arduino types, so tools/tests/tiles/test-camera-entries.mjs runs it
// unchanged. web/admin mirrors entity_of in types/camera/admin.js.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace camera_entries {

constexpr size_t kMaxEntries = 8;
constexpr size_t kMaxValue = 400;  // webcam_source.py URL_MAX_CHARS
constexpr size_t kMaxTitle = 64;   // camera_sources.py MAX_NAME_CHARS
constexpr size_t kMaxIcon = 48;
constexpr size_t kMaxLine = 64;
constexpr size_t kMaxAction = 128;
constexpr size_t kMaxRecord = 4096;  // tile_config.cpp kFlowEntityRecordMax

constexpr char kHomeAssistant = 'h';
constexpr char kRadarPlace = 'r';
constexpr char kRadarCoordinates = 'c';
constexpr char kWebcam = 'w';
constexpr char kBabycam = 'b';
constexpr char kMap = 'm';

struct Entry {
  char kind = kHomeAssistant;
  std::string value;
  std::string title;
  std::string icon;
  std::string name;
  std::string line;
  std::string action;  // the popup button's target, "" without one
  std::string action_title;
  std::string action_icon;
  std::string entity;  // the entity id of kind and value
};

inline uint32_t fnv1a(const char* text) {
  uint32_t hash = 2166136261u;
  for (const char* c = text; *c; ++c) {
    hash ^= static_cast<uint8_t>(*c);
    hash *= 16777619u;
  }
  return hash;
}

// geo:<lat>,<lon> in range; a comma or a dot never appears inside a number here.
inline bool parse_coordinates(const std::string& value, double& lat, double& lon) {
  if (value.compare(0, 4, "geo:") != 0) return false;
  const char* start = value.c_str() + 4;
  char* end = nullptr;
  lat = std::strtod(start, &end);
  if (end == start || *end != ',') return false;
  const char* second = end + 1;
  lon = std::strtod(second, &end);
  if (end == second || *end) return false;
  return std::fabs(lat) <= 90.0 && std::fabs(lon) <= 180.0;
}

inline std::string hundredths(double value) {
  const long number = std::lround(value * 100.0);
  char text[16];
  if (number < 0) std::snprintf(text, sizeof(text), "m%ld", -number);
  else std::snprintf(text, sizeof(text), "%ld", number);
  return text;
}

inline bool plain_part(const char* text) {
  if (!*text) return false;
  for (const char* c = text; *c; ++c) {
    const bool plain = (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_';
    if (!plain) return false;
  }
  return true;
}

inline bool https_address(const std::string& value) {
  if (value.size() > kMaxValue || value.compare(0, 8, "https://") != 0 || value.size() <= 8) return false;
  for (char c : value) {
    if (static_cast<uint8_t>(c) <= ' ' || c == '"' || c == '\\') return false;
  }
  return true;
}

// A button's target that is an entity id (scene_target.h sceneTargetIsEntityId,
// the Bridge's ACTION_DOMAINS): declared to the Bridge like a Button tile's.
// A Bridge alias is released by the Bridge already.
inline bool is_action_entity(const std::string& action) {
  for (const char* domain : {"scene.", "script.", "button.", "input_button."}) {
    const size_t length = std::strlen(domain);
    if (action.compare(0, length, domain) == 0) return plain_part(action.c_str() + length);
  }
  return false;
}

// A BabyCam entry's value: the address in `ip` (16 bytes) and its options.
constexpr uint8_t kBabycamGain = 4;

inline bool babycam_gain(unsigned gain) { return gain == 1 || gain == 2 || gain == 4 || gain == 8 || gain == 16; }

constexpr unsigned kBabycamRowsMin = 100;
constexpr unsigned kBabycamRowsMax = 4320;

inline bool parse_babycam(const std::string& value, char* ip, bool& low_res, bool& mute, uint8_t& gain,
                          uint16_t& rows, bool& filter) {
  low_res = mute = filter = false;
  gain = kBabycamGain;
  rows = 0;
  size_t end = value.find(',');
  const std::string address = value.substr(0, end);
  unsigned parts[4] = {0, 0, 0, 0};
  size_t part = 0, digits = 0;
  for (char c : address) {
    if (c == '.') {
      if (!digits || ++part > 3) return false;
      digits = 0;
    } else if (c >= '0' && c <= '9') {
      parts[part] = parts[part] * 10 + static_cast<unsigned>(c - '0');
      if (++digits > 3 || parts[part] > 255) return false;
    } else {
      return false;
    }
  }
  if (part != 3 || !digits) return false;
  while (end != std::string::npos) {
    const size_t next = value.find(',', end + 1);
    const std::string option = value.substr(end + 1, next == std::string::npos ? std::string::npos : next - end - 1);
    if (option == "lowres") low_res = true;
    else if (option == "mute") mute = true;
    else if (option == "filter") filter = true;
    else if (option.compare(0, 3, "res") == 0 && option.size() > 3 && option.size() <= 7) {
      unsigned number = 0;
      for (size_t i = 3; i < option.size(); ++i) {
        if (option[i] < '0' || option[i] > '9') return false;
        number = number * 10 + static_cast<unsigned>(option[i] - '0');
      }
      if (number < kBabycamRowsMin || number > kBabycamRowsMax) return false;
      rows = static_cast<uint16_t>(number);
    } else if (option.compare(0, 4, "gain") == 0 && option.size() > 4 && option.size() <= 6) {
      unsigned number = 0;
      for (size_t i = 4; i < option.size(); ++i) {
        if (option[i] < '0' || option[i] > '9') return false;
        number = number * 10 + static_cast<unsigned>(option[i] - '0');
      }
      if (!babycam_gain(number)) return false;
      gain = static_cast<uint8_t>(number);
    } else return false;
    end = next;
  }
  if (low_res && rows) return false;
  if (ip) std::snprintf(ip, 16, "%u.%u.%u.%u", parts[0], parts[1], parts[2], parts[3]);
  return true;
}

// The same from an entry's entity id (the popup knows only that).
inline bool parse_babycam_entity(const char* entity, char* ip, bool& low_res, bool& mute, uint8_t& gain,
                                 uint16_t& rows, bool& filter) {
  low_res = mute = filter = false;
  gain = kBabycamGain;
  rows = 0;
  if (!entity || std::strncmp(entity, "babycam.", 8) != 0) return false;
  unsigned a = 0, b = 0, c = 0, d = 0;
  int used = 0;
  if (std::sscanf(entity + 8, "%3u_%3u_%3u_%3u%n", &a, &b, &c, &d, &used) != 4) return false;
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  const char* rest = entity + 8 + used;
  if (std::strncmp(rest, "_l", 2) == 0) {
    low_res = true;
    rest += 2;
  } else if (std::strncmp(rest, "_r", 2) == 0) {
    unsigned number = 0;
    int digits = 0;
    if (std::sscanf(rest + 2, "%4u%n", &number, &digits) != 1 || number < kBabycamRowsMin || number > kBabycamRowsMax) return false;
    rows = static_cast<uint16_t>(number);
    rest += 2 + digits;
  }
  if (std::strncmp(rest, "_m", 2) == 0) {
    mute = true;
    rest += 2;
  }
  if (std::strncmp(rest, "_g", 2) == 0) {
    unsigned number = 0;
    int digits = 0;
    if (std::sscanf(rest + 2, "%2u%n", &number, &digits) != 1 || !babycam_gain(number) || number == kBabycamGain) return false;
    gain = static_cast<uint8_t>(number);
    rest += 2 + digits;
  }
  if (std::strncmp(rest, "_f", 2) == 0) {
    filter = true;
    rest += 2;
  }
  if (*rest) return false;
  if (ip) std::snprintf(ip, 16, "%u.%u.%u.%u", a, b, c, d);
  return true;
}

// A map entry's value: its closest zoom and its entities.
constexpr unsigned kMapZoomMin = 3;
constexpr unsigned kMapZoomMax = 19;
constexpr unsigned kMapZoom = 16;
constexpr size_t kMapEntities = 4;
constexpr size_t kMapEntityChars = 71;
constexpr size_t kMapValue = 300;

// An entity id as Home Assistant writes it: <domain>.<object id>.
inline bool plain_entity(const std::string& text) {
  const size_t dot = text.find('.');
  if (dot == std::string::npos || dot == 0 || text.size() > kMapEntityChars) return false;
  for (size_t i = 0; i < dot; ++i) {
    if (!((text[i] >= 'a' && text[i] <= 'z') || text[i] == '_')) return false;
  }
  return plain_part(text.c_str() + dot + 1);
}

inline bool parse_map(const std::string& value, unsigned& zoom, std::vector<std::string>& entities) {
  zoom = kMapZoom;
  entities.clear();
  if (value.size() > kMapValue || value.size() < 2 || value[0] != 'z') return false;
  size_t end = value.find(',');
  if (end == std::string::npos || end < 2 || end > 3) return false;
  unsigned number = 0;
  for (size_t i = 1; i < end; ++i) {
    if (value[i] < '0' || value[i] > '9') return false;
    number = number * 10 + static_cast<unsigned>(value[i] - '0');
  }
  if (number < kMapZoomMin || number > kMapZoomMax) return false;
  zoom = number;
  while (end != std::string::npos) {
    const size_t next = value.find(',', end + 1);
    const std::string entity = value.substr(end + 1, next == std::string::npos ? std::string::npos : next - end - 1);
    if (!plain_entity(entity) || entities.size() >= kMapEntities) return false;
    for (const std::string& other : entities) {
      if (other == entity) return false;
    }
    entities.push_back(entity);
    end = next;
  }
  return !entities.empty();
}

// The entity id of an entry, "" when its value names nothing.
inline std::string entity_of(char kind, const std::string& value) {
  char hash[16];
  double lat = 0, lon = 0;
  switch (kind) {
    case kHomeAssistant: {
      const bool camera = value.compare(0, 7, "camera.") == 0;
      const bool image = value.compare(0, 6, "image.") == 0;
      if ((!camera && !image) || !plain_part(value.c_str() + (camera ? 7 : 6))) return "";
      return value;
    }
    case kRadarPlace:
      if (value == "zone.home") return "camera.ht_radar_home";
      if (value.compare(0, 5, "zone.") == 0) {
        const char* zone = value.c_str() + 5;
        if (!plain_part(zone)) return "";
        if (std::strlen(zone) <= 43) return "camera.ht_radar_zone_" + std::string(zone);
        // The Bridge takes object ids up to 48 characters.
        std::snprintf(hash, sizeof(hash), "%08lx", static_cast<unsigned long>(fnv1a(zone)));
        return "camera.ht_radar_zone_" + std::string(hash);
      }
      [[fallthrough]];
    case kRadarCoordinates:
      if (!parse_coordinates(value, lat, lon)) return "";
      return "camera.ht_radar_" + hundredths(lat) + "_" + hundredths(lon);
    case kWebcam:
      if (!https_address(value)) return "";
      std::snprintf(hash, sizeof(hash), "%08lx", static_cast<unsigned long>(fnv1a(value.c_str())));
      return "camera.ht_cam_" + std::string(hash);
    case kBabycam: {
      char ip[16];
      bool low_res = false, mute = false;
      uint8_t gain = kBabycamGain;
      uint16_t rows = 0;
      bool filter = false;
      if (!parse_babycam(value, ip, low_res, mute, gain, rows, filter)) return "";
      std::string id = "babycam.";
      for (const char* c = ip; *c; ++c) id += *c == '.' ? '_' : *c;
      if (low_res) id += "_l";
      if (rows) id += "_r" + std::to_string(static_cast<unsigned>(rows));
      if (mute) id += "_m";
      if (gain != kBabycamGain) id += "_g" + std::to_string(static_cast<unsigned>(gain));
      if (filter) id += "_f";
      return id;
    }
    case kMap: {
      unsigned zoom = 0;
      std::vector<std::string> entities;
      if (!parse_map(value, zoom, entities)) return "";
      return "map." + value;
    }
    default:
      return "";
  }
}

// A field without control characters, cut at a whole UTF-8 character.
inline std::string clean_field(const std::string& text, size_t limit) {
  std::string out;
  for (char c : text) {
    if (static_cast<uint8_t>(c) >= ' ') out += c;
  }
  if (out.size() > limit) {
    size_t cut = limit;
    while (cut > 0 && (static_cast<uint8_t>(out[cut]) & 0xC0) == 0x80) --cut;
    out.resize(cut);
  }
  return out;
}

// The valid entries of a record, each entity once, at most kMaxEntries.
inline std::vector<Entry> parse(const char* record) {
  std::vector<Entry> entries;
  const char* line = record ? record : "";
  while (*line && entries.size() < kMaxEntries) {
    const char* end = std::strchr(line, '\n');
    const size_t length = end ? static_cast<size_t>(end - line) : std::strlen(line);
    std::string fields[9];
    size_t field = 0;
    for (size_t i = 0; i < length; ++i) {
      if (line[i] == '\t') {
        if (++field == 9) break;
      } else {
        fields[field] += line[i];
      }
    }
    line += length + (end ? 1 : 0);
    Entry entry;
    entry.kind = fields[0].size() == 1 ? fields[0][0] : '\0';
    entry.value = fields[1];
    entry.entity = entity_of(entry.kind, entry.value);
    if (entry.entity.empty()) continue;
    bool known = false;
    for (const Entry& other : entries) known = known || other.entity == entry.entity;
    if (known) continue;
    entry.title = clean_field(fields[2], kMaxTitle);
    entry.icon = clean_field(fields[3], kMaxIcon);
    entry.name = clean_field(fields[4], kMaxTitle);
    entry.line = clean_field(fields[5], kMaxLine);
    entry.action = clean_field(fields[6], kMaxAction);
    if (!entry.action.empty()) {
      entry.action_title = clean_field(fields[7], kMaxTitle);
      entry.action_icon = clean_field(fields[8], kMaxIcon);
    }
    entries.push_back(entry);
  }
  return entries;
}

// The record again from its valid entries ("" with none); what would not fit
// kMaxRecord is left out.
inline std::string normalize(const char* record) {
  std::string out;
  for (const Entry& entry : parse(record)) {
    std::string line(1, entry.kind);
    for (const std::string* field : {&entry.value, &entry.title, &entry.icon, &entry.name, &entry.line}) {
      line += '\t';
      line += *field;
    }
    if (!entry.action.empty()) {
      line += '\t' + entry.action;
      if (!entry.action_title.empty() || !entry.action_icon.empty()) line += '\t' + entry.action_title;
      if (!entry.action_icon.empty()) line += '\t' + entry.action_icon;
    }
    if (out.size() + line.size() + 1 > kMaxRecord) break;
    if (!out.empty()) out += '\n';
    out += line;
  }
  return out;
}

// The entry's position by its entity id, 0 without it.
inline size_t index_of(const std::vector<Entry>& entries, const char* entity) {
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].entity == (entity ? entity : "")) return i;
  }
  return 0;
}

// What the panel reaches itself: nothing of it is declared to the Bridge.
inline bool is_direct(const Entry& entry) { return entry.kind == kBabycam || entry.kind == kMap; }

inline bool is_bridge_source(const Entry& entry) { return entry.kind != kHomeAssistant && !is_direct(entry); }

inline void append_json_string(std::string& out, const std::string& text) {
  out += '"';
  for (char c : text) {
    if (c == '"' || c == '\\') out += '\\';
    if (static_cast<uint8_t>(c) >= ' ') out += c;
  }
  out += '"';
}

// The Bridge's declaration item of a radar place or webcam ("" for a Home
// Assistant entity): camera_sources.py clean_source.
inline std::string source_json(const Entry& entry) {
  if (!is_bridge_source(entry)) return "";
  const std::string id = entry.entity.substr(7);  // after "camera."
  if (id == "ht_radar_home") return "{\"id\":\"ht_radar_home\"}";
  std::string out = "{\"id\":\"" + id + "\",";
  if (entry.kind == kWebcam) {
    out += "\"url\":";
    append_json_string(out, entry.value);
  } else if (entry.value.compare(0, 5, "zone.") == 0) {
    out += "\"zone\":\"" + entry.value + "\"";
  } else {
    double lat = 0, lon = 0;
    if (!parse_coordinates(entry.value, lat, lon)) return "";
    char numbers[48];
    std::snprintf(numbers, sizeof(numbers), "\"lat\":%.4f,\"lon\":%.4f", lat, lon);
    out += numbers;
  }
  const std::string& name = entry.title.empty() ? entry.name : entry.title;
  if (!name.empty()) {
    out += ",\"n\":";
    append_json_string(out, name);
  }
  out += '}';
  return out;
}

}  // namespace camera_entries
