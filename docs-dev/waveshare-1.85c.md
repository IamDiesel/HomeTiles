# Waveshare ESP32-S3-Touch-LCD-1.85C and the BabyCam source

Developer reference for the device profile
`DEVICE_WAVESHARE_S3_TOUCH_LCD_1_85C` (`src/devices/waveshare_s3_touch_lcd_1_85c/`)
and for the Camera tile's BabyCam source, which exists on this board only.
Fork branch `waveshare-1.85c`; nothing of it is upstream.

Hardware status: one board, the maintainer of this fork's. Display, touch,
speaker, microphone, upper side key, Wi-Fi and the BabyCam path were tried on
it. Rotations 1 and 3, the battery curve and other board revisions were not.

## Board

| Part | Wiring |
| --- | --- |
| Panel | ST77916, round 360x360, QSPI: SCK 40, D0 46, D1 45, D2 42, D3 41, CS 21 |
| Backlight | GPIO 5, PWM |
| I2C | SDA 11, SCL 10: CST816 touch 0x15, TCA9554 expander 0x20 (EXIO1 touch reset, EXIO2 panel reset), RTC 0x51 |
| Speaker | PCM5101 I2S DAC without a codec: BCLK 48, LRCK 38, DOUT 47, no MCLK |
| Microphone | I2S, 32-bit Philips: BCLK 15, WS 2, DIN 39, data in the right slot |
| Battery | ADC on GPIO 8, divider x3 |
| Keys | upper side key = BOOT (GPIO 0); the lower one is the hardware reset |

The panel answers register 0x04 with `00 02 7F 7F`, which selects Waveshare's
alternate init table (`vendor/ws185c_st77916_init.*`). This board has no
ES8311/ES7210 codec (I2C shows 0x15, 0x20 and 0x51 only).

## Display

HomeTiles' popups and keyboard need the 480x480 layout, so LVGL renders a
virtual 480x480 frame into a PSRAM shadow. The driver scales it 5:3 by area
weights to a 288x288 square centred on the round glass and sends it in
12-row chunks from two DMA buffers. Touch coordinates are scaled back.

- Grid: 4x4 on trial. The grid file reader accepts files written for a
  smaller grid on this profile.
- A native 288x288 layout was tried and rejected: the setup popups and the
  keyboard do not fit.
- The popups' close button has a wider touch area here, because the glass
  cuts into the card's corner.

## Keys, speaker, battery

- Upper key: a short press turns the page. Held for 400 ms or longer it
  talks to the BabyCam until released (a chime when no camera is set).
- Speaker: `Output::I2sAmp`, no amplifier pin, no wake word
  (`HOMETILES_SPEAKER_NO_WAKE_WORD`). Soft gain 0.25 dB per step, volume
  limit 1.0.
- `speaker::playFeed()` plays PCM a caller supplies block by block; the
  BabyCam's sound uses it.

## BabyCam source

The camera is a phone running the BabyCam app (Arjona Software). The panel
talks to its HTTP API on port 8080 itself; neither Home Assistant nor the
Bridge takes part, and the entity is never declared to the Bridge.

### Entry format

Camera tile entry kind `b` (`src/types/camera/camera_entries.h`), mirrored in
`src/types/camera/admin.js`:

```
<ipv4>[,lowres|,res<n>][,mute][,gain<1|2|8|16>][,filter]
```

| Option | Meaning | Entity suffix |
| --- | --- | --- |
| `lowres` | while shown, the camera's smallest resolution | `_l` |
| `res<n>` | while shown, the resolution with the most rows of at most n | `_r<n>` |
| `mute` | without the baby's sound | `_m` |
| `gain<n>` | microphone gain when talking, 4 unless given | `_g<n>` |
| `filter` | voice filter when talking | `_f` |

Entity id: `babycam.<a>_<b>_<c>_<d>` plus the suffixes in the table's order.

### Video

The app's MJPEG stream pads every part to 81920 bytes. The S3's lwIP has a
fixed 5760-byte TCP window without scaling, which capped a plain stream
reader at about 1.5 frames a second. `babycam_fetch` therefore sends one
request per frame, reads up to the JPEG's end marker and resets the socket,
so the padding is never transferred.

`src/video/reduced_jpeg.*` decodes at 1/2, 1/4 or 1/8 size with a reduced
inverse transform (4x4, 2x2 or the DC value) instead of decoding in full and
scaling down.

- Popup: the picture as reduced to fit the popup's frame, drawn by LVGL.
- Full screen: `panel_video` writes the middle square of each frame to all
  360x360 panel pixels, past LVGL, the shadow and the 5:3 scaler. LVGL's own
  output goes to the shadow only until the video ends.
- Tile picture: `babycam_snapshot` fetches one frame in its own task at the
  tile's interval while the tile is on screen.

Measured on the board, with the baby's sound on:

| Camera resolution | Full screen | Popup |
| --- | --- | --- |
| 320x240 | about 8 fps | about 5 fps |
| 640x480 | about 5 fps | not measured |
| 800x450 | about 4.5 fps | not measured |
| 1280x720 | not measured | about 3 fps |

After a resolution change the camera delivers at a lower rate for about ten
seconds.

### Resolution

The camera has one resolution for all its clients. Without an option the
panel never changes it. With `lowres` or `res<n>` the panel sets it when the
picture opens and restores the previous one 4 s after it closes, unless a
new stream has started. The resolution owed is kept in NVS, so a restart
while the picture is shown still restores it later.

`GET /api/babycam/resolutions?ip=<ipv4>[&refresh=1]` returns the camera's
list. With `refresh` the panel asks the camera (the app must be running) and
stores the list for that address; without it the stored list is returned.
The Web Admin offers a base list of rows (240, 360, 480, 600, 720) until a
list is stored.

### Sound and push-to-talk

- Baby's sound: UDP port 50001, PCM 44100 Hz, 16 bit, mono, 500-byte
  packets, into a one-second ring in PSRAM. Silent while the panel talks.
- Talking: the popup's microphone button or the upper side key. UDP to the
  camera's port 50003, 250 samples a packet.
- Gain: applied after a slow high-pass against the microphone's offset. A
  limiter with instant attack keeps peaks below clipping.
- Voice filter (`voice_filter.h`): a 130 Hz high-pass, a 5.2 kHz low-pass
  and a downward expander that follows the room's noise floor and turns
  pauses down by about 26 dB. It does not remove noise under the voice.

### Constraints

- The camera task's stack is in PSRAM. Any NVS or flash access from it
  asserts in `cache_utils.c` and restarts the panel. All `Preferences`
  access of the BabyCam code runs in the loop task
  (`babycam_talk::serviceLoop()`) or in a task with an internal stack.
- Push-to-talk plays in the room the camera is in. Do not trigger it in
  tests.

### Debug endpoints

All under the Web Admin's guard.

| Endpoint | Purpose |
| --- | --- |
| `/api/debug/babycam` | state; `ip`, `view=1\|0\|full`, `as=<entity>`, `sound`, `lowres`, `entity=<value>` |
| `/api/debug/mic-test?start=1&seconds=5` | records the microphone |
| `/api/debug/mic-test.wav[?filter=1]` | the recording, optionally through the voice filter |

## Map source

A Camera tile entry of kind `m` shows Home Assistant entities with a position
on an OpenStreetMap map: in the tile, the popup and full screen. Nothing of it
goes through the Bridge or needs a change in Home Assistant.

- Entry value: `z<zoom>,<entity>[,<entity>...]`, zoom 3 to 19 (the closest the
  map goes), up to four entities; the tile's entity id is `map.<value>`
  (`camera_entries.h`, `parse_map`).
- Positions: `ha_api.*` asks Home Assistant's REST API
  (`GET /api/states/<entity>`, attributes `latitude`, `longitude`, a zone's
  `radius`) every 10 s while a map is shown. Address and long-lived token are
  stored in NVS (`hamap`); `GET /api/hamap/config` tells only whether a token
  is stored. `GET /api/hamap/entities` lists the entities with a position
  for the Web Admin: `GET /api/states` scanned as it arrives (the template
  API is refused to users who are no administrators).
- Tiles: `map_service.*` loads 256 px PNG tiles from `tile.openstreetmap.org`
  over HTTPS, keeps them in LittleFS (`/_map`, 700 KB at most, emptied when
  full) and up to ten decoded in PSRAM. `png565.*` decodes with the ROM's
  inflate in the worker task; LVGL's lodepng failed once LVGL's heap was in
  use.
- Picture: `map_view.*` fits all known positions (zoom out as far as needed),
  draws zones as discs and trackers as coloured markers, and the attribution.
  The popup goes through `camera_stream` (`map://<entity id>`).
- Popup and full screen draw translucent buttons into the picture: an arrow
  at each edge (a shift of 30 % of the picture) and a zoom button that goes
  through three steps, the fitted view and one and two levels closer; back at
  the fitted view the shift is gone. `map_view::tap` takes the taps
  (`camera_popup.cpp`, `map_took_tap`); a tap beside the buttons opens or
  leaves full screen as before. Debug: `/api/debug/map?tap=<fx>,<fy>`,
  `map.bmp` with `&controls`.
- The tile server sees the panel's address and the area shown.
- Debug: `/api/debug/map` (state), `?set=<entity>,<lat>,<lon>[,<radius>]` (a
  position without Home Assistant), `/api/debug/map.bmp?e=<map entity>&w=&h=`
  (the picture as BMP).
- Checked on the board against a stand-in for Home Assistant's API: entity
  list, polling, redraw on movement, popup and full screen. Not yet checked:
  a real Home Assistant with a token, HTTPS to Home Assistant, saving a map
  tile from the Web Admin on the board (covered by
  `tools/tests/web/test-camera-map-editor.mjs` in the browser only).

## Build

The toolchain is kept outside the repository in `.toolchain/` (excluded via
`.git/info/exclude`): its own arduino-cli configuration, ESP32 core 3.3.7 and
LVGL 9.6.0. `.toolchain/fast-185c.ps1 -Flash` builds incrementally and
flashes over USB.

## Open

- Several source-pattern tests of the suite still fail on this branch
  (device lists and wording checks touched by the port); they need adapting
  before anything goes upstream.
- A layout that uses the whole round glass.
- The debug endpoints are still in the build.
