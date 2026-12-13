#pragma once

// A BabyCam app's sound straight from the camera (user 2026-12-13): after
// audio/baby/start-stop the camera sends raw PCM, 44100 Hz 16 bit mono, in
// UDP packets of 500 bytes to this panel's port 50001. A task takes them into
// a ring the speaker worker plays from (speaker::playFeed). Silent while the
// panel talks to the camera (half duplex: the baby's room would hear itself).

namespace babycam_audio {

// Both return at once; the camera calls happen in the audio task.
void start();
void stop();
bool active();

// The camera's sound with its picture: on unless switched off (stored).
bool enabled();
bool setEnabled(bool enabled);
// The same until the next restart, nothing stored.
void setEnabledNow(bool enabled);

}  // namespace babycam_audio
