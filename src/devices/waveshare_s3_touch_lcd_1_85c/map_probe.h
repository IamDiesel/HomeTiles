#pragma once

// Feasibility probe for a map source (2026-12-13): fetches one OpenStreetMap
// raster tile over HTTPS in a task of its own with mbedTLS allocating from
// PSRAM, then decodes it in the loop task, and reports times and the heaps'
// low marks. Debug only; nothing of it shows on the panel.

#include <cstddef>
#include <cstdint>

namespace map_probe {

// Starts fetching tile z/x/y. False while one runs.
bool start(uint8_t z, uint32_t x, uint32_t y);
// Loop task: decodes a fetched tile once and writes the state as JSON.
void describe(char* out, size_t out_size);

}  // namespace map_probe
