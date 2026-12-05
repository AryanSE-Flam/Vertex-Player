#ifndef VERTEX_PLAYER_H
#define VERTEX_PLAYER_H

#include <android/native_window.h>
#include <stdbool.h>
#include <stdint.h>

// Plays a fully loaded .vrt and follows the graph from scene to scene like the web player:
// loop scenes replay, "complete" edges are followed, and a scene with neither returns to
// the loop scene. No sound, taps, variables or streaming yet.
//
// Everything here runs on the GLSurfaceView render thread, so there is no locking.
// Decoding is polled once per draw (MediaCodec calls with zero timeout), like the web
// player's playbackLoop asks "is the next frame due?" on every animation frame.

// Takes ownership of `data` (malloc'd). Returns false and logs when the file cannot play.
bool player_load(uint8_t *data, size_t len, bool has_alpha);

// The decoder's output surface. Passing a new window (for example after the GL context
// was recreated) restarts the scene from its keyframe. The player takes a reference.
void player_set_window(ANativeWindow *window);

typedef struct player_tick_result {
    bool has_picture;
    int picture_width;
    int picture_height;
    bool has_alpha;
    bool quad;              // 2x2 grid of variants; variant 0 is shown
} player_tick_result;

// One draw tick. `frames_latched` is how many decoded frames SurfaceTexture.updateTexImage
// picked up since the last tick (0 or 1 normally; more means a frame was dropped).
player_tick_result player_tick(int frames_latched);

// Counters and decoder facts for the one-line device summary (see jni_bridge.c).
typedef struct player_status {
    bool loaded;
    bool decoder_failed;
    int64_t load_time_us;       // CLOCK_MONOTONIC when the file finished loading
    int frames_to_show;
    int frames_fed;
    int frames_released;        // handed to the surface
    int frames_latched;         // picked up by SurfaceTexture.updateTexImage
    int latch_timeouts;         // released frames that never reached the texture
    int late_frames;            // shown more than one frame late
    int64_t max_late_us;
    int reanchors_late;
    int reanchors_fast;
    // Startup timeline, CLOCK_MONOTONIC microseconds; 0 means not reached yet.
    int64_t t_codec_configured;
    int64_t t_codec_started;
    int64_t t_first_input;
    int64_t t_first_output;
    int64_t t_first_release;
    int64_t t_first_latch;
    bool format_seen;           // decoder reported an output format
    int out_width, out_height, out_stride, out_slice_height;
    int crop_left, crop_top, crop_right, crop_bottom;
} player_status;

player_status player_get_status(void);

// Jumps to a scene by id, recreating the decoder (the web player's public seekToScene).
// Returns false and logs when the scene is unknown or cannot be prepared.
bool player_jump_to_scene(const char *scene_id);

void player_release(void);

#endif // VERTEX_PLAYER_H
