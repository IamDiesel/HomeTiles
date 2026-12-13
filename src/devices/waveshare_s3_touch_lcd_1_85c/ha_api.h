#pragma once

// Home Assistant's REST API for the map source (user 2026-12-13: positions
// without a change in Home Assistant, set up in the Web Admin): the address
// and a long-lived access token, kept in NVS. The token is written only; it
// is never given out again.
//
// Every call reads NVS on first use: loop task or a task with a stack in
// internal RAM only, never the camera task (its stack is in PSRAM).

#include <cstddef>

namespace ha_api {

constexpr size_t kUrlChars = 96;
constexpr size_t kTokenChars = 320;

// The stored address ("" without one) and whether a token is stored.
void describe(char* url, size_t url_size, bool& has_token);
// Stores the address ("" forgets it and the token) and, unless nullptr, the
// token. False when the address is no http:// or https:// address or either
// is too long.
bool setConfig(const char* url, const char* token);
// GET `path` ("/api/states/x"): the HTTP status (below 0: no connection, 0:
// no address stored) and the body, cut at out_size and zero terminated.
int get(const char* path, char* out, size_t out_size);
// GET /api/states, read as it arrives: one "entity_id|name" line for every
// state with a numeric latitude and longitude; the HTTP status as get().
// Works for users who are no administrators (the template API does not).
int listPositioned(char* out, size_t out_size);

}  // namespace ha_api
