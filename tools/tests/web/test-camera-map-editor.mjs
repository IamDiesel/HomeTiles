// The Camera tile's "Map" source (Waveshare 1.85C): an entry names up to four
// Home Assistant entities with a position and the closest zoom; the panel
// asks Home Assistant itself (ha_api.h), so the editor also holds the access.
// The token only travels to the panel and is never shown again. Runs the
// delivered editor in a browser against the real CSS.
import assert from 'node:assert/strict';
import {extractDeliveredFunction, inlineScriptSafe, readRepoFile} from '../../lib/admin-source.mjs';
import {runDomHarness} from '../../lib/headless-dom.mjs';

const admin = readRepoFile('src/types/camera/admin.js');
const scripts = readRepoFile('src/types/camera/web_scripts.cpp');
const entries = readRepoFile('src/types/camera/camera_entries.h');
const server = readRepoFile('src/web/server/web_admin.cpp');

for (const key of ['camera_source_map', 'camera_list_maps', 'camera_add_map', 'camera_new_map', 'camera_map_zoom', 'camera_map_entities',
                   'camera_map_query', 'camera_map_failed', 'camera_map_ha_address', 'camera_map_ha_token', 'camera_map_ha_token_set',
                   'camera_map_ha_save', 'camera_map_denied', 'camera_map_pick']) {
  assert.ok(scripts.includes(`tr.${key}`), key);
}
assert.match(entries, /constexpr char kMap = 'm';/);
assert.match(entries, /return "map\." \+ value;/, 'The entity id carries the whole value');
// The token is write-only: the page learns only whether one is stored.
assert.match(server, /"\/api\/hamap\/config", HTTP_GET/);
assert.match(server, /"\/api\/hamap\/config", HTTP_POST/);
assert.match(server, /"\/api\/hamap\/entities", HTTP_GET/);
const getHandler = server.slice(server.indexOf('"/api/hamap/config", HTTP_GET'), server.indexOf('"/api/hamap/config", HTTP_POST'));
assert.match(getHandler, /has_token \? "true" : "false"/);
assert.doesNotMatch(readRepoFile('src/devices/waveshare_s3_touch_lcd_1_85c/ha_api.h'), /token\(char|getToken|readToken/, 'No way to read the token back');

const css = readRepoFile('src/web/assets/admin.css');
const harness = `<!doctype html><html><head><meta charset="utf-8"><style>${css.replaceAll('</', '<\\/')}</style></head><body data-result="running">
<div class="tile-settings"><div id="tSettings"><div class="tile-head-row"><textarea id="t_tile_title"></textarea><input id="t_tile_icon"></div>
<div class="tile-place-slot" id="t_tile_head_slot"></div>
<div class="tile-settings-body"><div class="tile-place-slot" id="t_tile_top_slot"></div>
<div class="tile-settings-group" id="t_tile_group_advanced">Advanced</div>
<div id="t_camera_fields" class="type-fields show">
<input type="hidden" id="t_camera_entity"><input type="hidden" id="t_camera_entries">
<div class="tile-place camera-tile-fields" data-tile-place="head">
<select id="t_camera_source"><option value="h">H</option><option value="r">R</option><option value="w">W</option><option value="m">M</option></select>
<label id="t_camera_list_label"></label>
<div class="camera-entries-wrap" data-tab="t"><div class="camera-entries" id="t_camera_list"></div><button type="button" class="camera-entry-add" id="t_camera_add" data-camera-add></button></div>
</div>
<select id="t_camera_display"><option value="0">0</option><option value="1">1</option></select>
<div class="camera-shows-row hidden" id="t_camera_shows_row"><label>x</label><select id="t_camera_shows"></select></div>
<select id="t_camera_tap"><option value="0">0</option><option value="1">1</option></select>
<div id="t_camera_picture_fields"><select id="t_camera_fit"><option value="fill">f</option></select>
<select id="t_camera_head"><option value="auto">a</option></select>
<div id="t_camera_every_row"><input id="t_camera_every" value="10"></div>
<input id="t_camera_transparency" value="0"><output id="t_camera_transparency_value"></output></div>
<input type="hidden" id="t_tile_icon_color" value="#FFFFFF" data-unset="1">
</div></div></div></div>
<script>${inlineScriptSafe(`
const CAMERA_TEXT = Object.freeze({entity:'Picture or camera',listPlaces:'Places',listWebcams:'Webcams',place:'Place',address:'Address',
  addEntity:'Add picture',addPlace:'Add place',addWebcam:'Add webcam',newWebcam:'New webcam',placeHome:'Home',kindZone:'Zone',kindImage:'Picture',
  ownCoordinates:'Own coordinates',ownCoordinatesHint:'Enter',noCoordinates:'No coordinates yet',latitudeLabel:'Lat',longitudeLabel:'Lon',
  latitudeRange:'Latitude: from -90 to 90.',longitudeRange:'Longitude: from -180 to 180.',noPictureFound:'No picture',showsLast:'Last chosen',
  siteBlocked:'This site blocks',map:'Map',listMaps:'Maps',addMap:'Add map',newMap:'New map',mapZoom:'Zoom',
  mapEntities:'Entities with a position',mapQuery:'Ask Home Assistant',mapFailed:'Home Assistant not reachable',mapHaAddress:'Address',
  mapHaToken:'Access token',mapHaTokenSet:'Token stored',mapHaSave:'Save access',mapDenied:'Token refused',mapPick:'Tick one',remove:'Remove',title:'Title',auto:'Auto',icon:'Icon'});
const entityRemoteInfo = new Map();
const sensorMetaCache = {names:{'camera.door':'Door'},icons:{}};
let previews = 0, drafts = 0, saves = 0;
function updateTilePreview() { previews++; }
function updateDraft() { drafts++; }
function scheduleAutoSave() { saves++; }
function escapeHtml(text) { const d = document.createElement('div'); d.textContent = String(text); return d.innerHTML.replaceAll('"', '&quot;'); }
function t(key) { return key; }
function normalizeMdiIconName(name) { return String(name || '').replace(/^mdi[:-]/, ''); }
function isExplicitlyDisabledValue(value) { return String(value) === 'none'; }
function titleFromEntity(entity) { return String(entity).split('.')[1] || ''; }
function normalizeTileTitle(title) { return String(title); }
function loadIconColorFields() {}
function saveIconColorFields() {}
function resetIconColorFields() {}
function setIconColorInput(tab, color) {
  const input = document.getElementById(tab + '_tile_icon_color');
  input.value = color || '#FFFFFF';
  input.dataset.unset = color ? '0' : '1';
}
function syncIconColorFields() {}
function syncSwitchChoices() {}
function setupEntityPickers() {}
function entityPickerEntryFor(input, value) {
  return {value, name: value === 'camera.door' ? 'Door' : value === 'zone.arbeit' ? 'Arbeit' : value.startsWith('geo:') ? 'Trento' : value,
    context: value === 'zone.arbeit' ? 'Home Assistant' : value.startsWith('geo:') ? 'Trentino, Italia' : ''};
}
${admin}
${extractDeliveredFunction('placeTileTypeParts')}
${extractDeliveredFunction('syncTileAdvancedCaption')}
function check(ok, what) { if (!ok) throw new Error(what); }
const $ = id => document.getElementById(id);
const click = selector => { const el = document.querySelector(selector); check(el, 'missing ' + selector); el.click(); };
const type = (id, value) => { const el = $(id); el.value = value; el.dispatchEvent(new Event('input', {bubbles: true})); };
const pick = value => { const el = $('t_camera_entry_value'); el.value = value; el.dispatchEvent(new Event('change', {bubbles: true})); };
const rows = () => [...document.querySelectorAll('.camera-entry')];
const saved = () => {
  const out = {};
  saveCameraFields('t', {append: (key, value) => { out[key] = value; }});
  return out;
};
const calls = [];
let stored = {url: '', token: false};
window.fetch = (url, init) => {
  calls.push({url, body: init?.body || ''});
  if (url === '/api/hamap/config' && init?.method === 'POST') {
    const form = new URLSearchParams(init.body);
    stored = {url: form.get('url'), token: stored.token || !!form.get('token')};
    return Promise.resolve({ok: true, json: () => Promise.resolve({ok: true})});
  }
  if (url === '/api/hamap/config') return Promise.resolve({ok: true, json: () => Promise.resolve(stored)});
  if (url === '/api/hamap/entities') {
    return Promise.resolve({ok: true, json: () => Promise.resolve(stored.token
      ? {ok: true, entities: [['zone.home', 'Home'], ['device_tracker.lola', 'Lola <GPS>'], ['person.a', 'A'], ['person.b', 'B'], ['person.c', 'C'], ['Bad Id', 'x']]}
      : {ok: false, status: 401})});
  }
  return Promise.resolve({ok: false, json: () => Promise.resolve(null)});
};
const settle = () => new Promise(resolve => setTimeout(resolve, 20));
const boxes = () => [...document.querySelectorAll('[data-camera-map-entity]')];
const tick = entity => { const box = boxes().find(b => b.dataset.cameraMapEntity === entity); check(box, 'no box ' + entity); box.click(); };
(async () => {
try {
  placeTileTypeParts('t');
  loadCameraFields('t', {sensor_entity: '', camera_source: 'm'});
  check($('t_camera_source').value === 'm', 'the source is kept without entries');
  check($('t_camera_add').textContent.includes('Add map') && $('t_camera_list_label').textContent.includes('Maps'), 'the map words');

  // A new map opens at once, with the access fields; nothing is saved yet.
  click('[data-camera-add]');
  await settle();
  check(rows().length === 1 && $('t_camera_entry_ha_url') && $('t_camera_entry_ha_token'), 'the access fields');
  check($('t_camera_entry_ha_token').type === 'password', 'the token is not shown while typed');
  check(saved().camera_entries === '' && $('t_camera_entity').value === '', 'an empty map is not saved');

  // Asking without access tells so.
  click('[data-camera-map-query]');
  await settle();
  check(!$('t_camera_entry_map_fail').hidden, 'no access: told');
  check($('t_camera_entry_map_fail').textContent === 'Token refused', 'a refused token is named: ' + $('t_camera_entry_map_fail').textContent);
  check($('t_camera_entry_map_pick').hidden, 'nothing to tick yet');

  // The access goes to the panel; the token field is empty afterwards.
  $('t_camera_entry_ha_url').value = 'http://ha.test:8123';
  $('t_camera_entry_ha_token').value = 'test-token';
  click('[data-camera-ha-save]');
  await settle();
  const post = calls.find(call => call.body.includes('token='));
  check(post && post.body === 'url=http%3A%2F%2Fha.test%3A8123&token=test-token', 'the POST: ' + post?.body);
  check($('t_camera_entry_ha_token').value === '' && $('t_camera_entry_ha_token').placeholder === 'Token stored', 'the token leaves the page');
  check(![...document.querySelectorAll('input, textarea')].some(el => el.value.includes('test-token')) &&
    !$('tSettings').innerHTML.includes('test-token'), 'nowhere in the editor');
  check($('t_camera_entry_map_fail').hidden, 'the list came');
  check(boxes().length === 5, 'entities with a valid id: ' + boxes().length);
  check($('t_camera_entry_map_list').innerHTML.includes('Lola &lt;GPS&gt;'), 'names are escaped');

  check(!$('t_camera_entry_map_pick').hidden, 'a map without an entity says so');
  // Ticking entities writes the entry; a fifth cannot be ticked.
  tick('zone.home');
  tick('device_tracker.lola');
  check($('t_camera_entity').value === 'map.z16,zone.home,device_tracker.lola', 'the entity: ' + $('t_camera_entity').value);
  check($('t_camera_entry_map_pick').hidden, 'the hint goes');
  check(saved().camera_entries.startsWith('m\\tz16,zone.home,device_tracker.lola\\t'), 'the record: ' + saved().camera_entries);
  check(rows()[0].textContent.includes('Home, Lola <GPS>'), 'the row names them');
  const before = saves;
  $('t_camera_entry_map_zoom').value = '18';
  $('t_camera_entry_map_zoom').dispatchEvent(new Event('input', {bubbles: true}));
  check($('t_camera_entity').value === 'map.z18,zone.home,device_tracker.lola' && saves > before, 'the zoom saves');
  tick('person.a');
  tick('person.b');
  check(boxes().find(b => b.dataset.cameraMapEntity === 'person.c').disabled, 'four at most');
  tick('person.b');
  check(!boxes().find(b => b.dataset.cameraMapEntity === 'person.c').disabled, 'free again');

  // What was saved loads again, also when Home Assistant is not asked.
  const draft = saved();
  $('t_camera_source').value = 'h';
  resetCameraFields('t');
  loadCameraFields('t', draft);
  check($('t_camera_source').value === 'm' && rows().length === 1, 'the map loads');
  check($('t_camera_entity').value === 'map.z18,zone.home,device_tracker.lola,person.a', 'with its entities');
  click('[data-camera-toggle="0"]');
  await settle();
  check(boxes().filter(b => b.checked).length === 3 && $('t_camera_entry_map_zoom').value === '18', 'and its details');

  // Values the panel would refuse are no map.
  for (const bad of ['z16', 'z2,zone.home', 'z20,zone.home', 'z16,Zone.Home', 'z16,zone.home,zone.home', 'z16,a.b,c.d,e.f,g.h,i.j']) {
    check(cameraEntryEntity('m', bad) === '', 'refused: ' + bad);
  }
  document.body.dataset.result = 'pass';
} catch (error) {
  document.body.dataset.result = 'fail';
  document.body.dataset.error = String(error && error.stack || error);
}
})();
`)}</script></body></html>`;

runDomHarness({label: 'Camera map editor', html: harness, tmpPrefix: 'camera-map-', extraArgs: ['--virtual-time-budget=5000']});
console.log('Camera map editor: PASS');
