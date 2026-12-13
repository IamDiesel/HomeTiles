#pragma once

// Push-to-talk to a BabyCam app (user 2026-12-13, stage 2; protocol after the
// user's reverse-engineered interface notes and their Lela OS firmware):
// the panel signs in (client/online), asks the camera to play the parents'
// audio and sends the microphone as raw PCM, 44100 Hz 16 bit mono, in UDP
// packets of 500 bytes to the camera's parent audio port (50003 unless the
// status names another). Unencrypted, as the camera app defines it.

#include <stddef.h>
#include <stdint.h>

namespace babycam_talk {

// The camera's IPv4 address from NVS ("" = not set up).
const char* cameraIp();
bool setCameraIp(const char* ip);

// The panel's own client id for the camera, and the sign-in every client
// repeats about every 8 s while it uses the camera (HTTP status, blocking up
// to 1.5 s: worker tasks only).
const char* clientUuid();
int signIn();

// A Camera tile's BabyCam entry is opened (camera_entries.h, entity id
// "babycam.<address>[_l][_m]"): its address becomes the camera the panel shows
// and talks to (stored when new), its options hold until the next one. Other
// ids (the test hook's) change nothing. Loop task.
void useEntity(const char* entity);

// A JSON POST to the camera with the client headers; the HTTP status.
int postJson(const char* path, const char* body);

// "Switch resolution" (off unless set; the camera has one resolution for all
// its viewers, user 2026-12-13): lowResBegin() asks the camera for its
// smallest resolution and remembers the one it had, lowResEnd() gives that
// back a few seconds later unless a stream began again meanwhile (popup to
// full screen). Both for the stream's worker task; Begin blocks on HTTP.
bool lowResEnabled();
bool setLowResEnabled(bool enabled);
void lowResBegin();
void lowResEnd();
// Loop task: stores what lowResBegin() left to write.
void serviceLoop();

// Test hook until the Camera tile knows the source: the main loop opens the
// camera popup for the direct stream once after requestView().
// requestView(false) closes it again. takeViewRequest(): 0 nothing, 1 open,
// 2 close.
// The resolutions of the camera at `ip`, "<w>x<h>,<w>x<h>,...": asked from the
// camera and stored with `refresh` (the app must be running), else as last
// stored for this address. Loop task (it reads and writes NVS).
bool resolutions(const char* ip, bool refresh, char* out, size_t out_size);
void requestView(bool open = true);
// The same straight in the full screen (takeViewRequest() 3).
void requestFullView();
// The entity the requested view opens ("babycam.direct": the camera as last used).
void setViewEntity(const char* entity);
const char* viewEntity();
int takeViewRequest();

// Talking starts and stops in a worker task; both return at once.
// start() is false without a camera address, without Wi-Fi or while the
// last session still winds down.
bool start();
void stop();
bool active();
// One line of JSON about the running or last session.
void describe(char* out, size_t out_size);

}  // namespace babycam_talk
