#include "player.h"
#include "renderer.h"
#include "vertex_log.h"

#include <android/native_window_jni.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// JNI entry points for com.flam.vertex.NativeBridge. Every call is made on the
// GLSurfaceView render thread (VertexPlayerView guarantees this with queueEvent).

#define JNI_METHOD(return_type, method_name) \
    JNIEXPORT return_type JNICALL Java_com_flam_vertex_NativeBridge_##method_name

// One-grep device summary: `adb logcat -s VertexPlayer | grep "STEP1 SUMMARY"`.
// One line when the first decoded frame is drawn, one line 3 seconds after the load call
// (that one is printed even when setup or decoding failed, so failures show up too).
#define SUMMARY_DELAY_US 3000000

static struct {
    int64_t load_called_us;
    bool load_ok;
    bool first_frame_logged;
    bool delayed_logged;

    // Startup timeline, CLOCK_MONOTONIC microseconds (System.nanoTime uses the same clock).
    int64_t t_requested;        // playAsset/playFile called on the main thread
    int64_t t_read_start;       // render thread began reading the file
    int64_t t_read_end;
    int64_t t_load_done;        // header parsed, scene prepared
    int64_t t_gl_init_start;    // onSurfaceCreated reached native code
    int64_t t_gl_init_end;
    int64_t t_surface_set;      // decoder output surface handed over
} g_summary;

// "+123.4" ms after the request, or "-" when the stage has not been reached.
static const char *since_request(char *buf, size_t n, int64_t t) {
    if (!t || !g_summary.t_requested) snprintf(buf, n, "-");
    else snprintf(buf, n, "%+.1f", (double)(t - g_summary.t_requested) / 1000.0);
    return buf;
}

static int64_t monotonic_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void log_summary(const char *when) {
    const renderer_status *r = renderer_get_status();
    player_status p = player_get_status();
    LOGI("STEP1 SUMMARY %s | gl: renderer_init=%s essl3_external=%s sokol_setup=%s "
         "states(image,view,sampler,shader,pipeline)=%d,%d,%d,%d,%d (2=valid 3=failed) "
         "sokol_errors=%d sokol_warnings=%d gpu=\"%s\" | file: load=%s | decoder: failed=%s format=%s "
         "%dx%d stride=%d slice_height=%d crop=l%d,t%d,r%d,b%d | frames: expected=%d fed=%d released=%d "
         "latched=%d latch_timeouts=%d late=%d max_late_us=%lld",
         when, r->init_called ? "called" : "NOT CALLED", r->essl3_external ? "yes" : "NO",
         r->sokol_setup_ok ? "ok" : "FAILED", r->image_state, r->view_state, r->sampler_state,
         r->shader_state, r->pipeline_state, r->sokol_errors, r->sokol_warnings,
         r->gl_renderer ? r->gl_renderer : "?", g_summary.load_ok ? "ok" : "FAILED",
         p.decoder_failed ? "YES" : "no", p.format_seen ? "reported" : "NOT REPORTED", p.out_width, p.out_height,
         p.out_stride, p.out_slice_height, p.crop_left, p.crop_top, p.crop_right, p.crop_bottom,
         p.frames_to_show, p.frames_fed, p.frames_released, p.frames_latched, p.latch_timeouts,
         p.late_frames, (long long)p.max_late_us);

    char b[13][24];
    LOGI("STEP1 SUMMARY %s timeline (ms after the play call; - = not reached): decoder=%s | read_start=%s "
         "read_end=%s header_parsed=%s gl_init_start=%s gl_init_end=%s surface_set=%s codec_configured=%s "
         "codec_started=%s first_input=%s first_output=%s first_release=%s first_latch=%s | "
         "reanchors late=%d fast=%d",
         when, p.t_codec_started ? "started" : "NOT STARTED YET",
         since_request(b[0], 24, g_summary.t_read_start), since_request(b[1], 24, g_summary.t_read_end),
         since_request(b[2], 24, g_summary.t_load_done), since_request(b[3], 24, g_summary.t_gl_init_start),
         since_request(b[4], 24, g_summary.t_gl_init_end), since_request(b[5], 24, g_summary.t_surface_set),
         since_request(b[6], 24, p.t_codec_configured), since_request(b[7], 24, p.t_codec_started),
         since_request(b[8], 24, p.t_first_input), since_request(b[9], 24, p.t_first_output),
         since_request(b[10], 24, p.t_first_release), since_request(b[11], 24, p.t_first_latch),
         p.reanchors_late, p.reanchors_fast);
}

JNI_METHOD(jint, nativeInitGl)(JNIEnv *env, jclass cls) {
    g_summary.t_gl_init_start = monotonic_us();
    jint texture = (jint)renderer_init();
    g_summary.t_gl_init_end = monotonic_us();
    return texture;
}

JNI_METHOD(void, nativeResize)(JNIEnv *env, jclass cls, jint width, jint height) {
    renderer_resize(width, height);
}

JNI_METHOD(void, nativeSetSurface)(JNIEnv *env, jclass cls, jobject surface) {
    ANativeWindow *window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (surface && !window) LOGE("jni: ANativeWindow_fromSurface returned NULL");
    player_set_window(window);
    if (window) g_summary.t_surface_set = monotonic_us();
    if (window) ANativeWindow_release(window); // the player holds its own reference
}

JNI_METHOD(jboolean, nativeLoad)(JNIEnv *env, jclass cls, jbyteArray bytes, jboolean has_alpha,
                                  jlong requested_ns, jlong read_start_ns, jlong read_end_ns) {
    jsize len = (*env)->GetArrayLength(env, bytes);
    uint8_t *copy = malloc(len > 0 ? (size_t)len : 1);
    if (!copy) {
        LOGE("jni: cannot allocate %d bytes for the .vrt file", (int)len);
        return JNI_FALSE;
    }
    (*env)->GetByteArrayRegion(env, bytes, 0, len, (jbyte *)copy);
    g_summary.load_called_us = monotonic_us();
    g_summary.first_frame_logged = false;
    g_summary.delayed_logged = false;
    g_summary.t_requested = requested_ns / 1000;
    g_summary.t_read_start = read_start_ns / 1000;
    g_summary.t_read_end = read_end_ns / 1000;
    g_summary.load_ok = player_load(copy, (size_t)len, has_alpha);
    g_summary.t_load_done = monotonic_us();
    return g_summary.load_ok ? JNI_TRUE : JNI_FALSE;
}

JNI_METHOD(void, nativeDrawFrame)(JNIEnv *env, jclass cls, jfloatArray tex_matrix, jint frames_latched) {
    player_tick_result tick = player_tick(frames_latched);
    float matrix[16];
    (*env)->GetFloatArrayRegion(env, tex_matrix, 0, 16, matrix);
    renderer_draw(&(renderer_frame){
        .has_picture = tick.has_picture,
        .tex_matrix = matrix,
        .picture_width = tick.picture_width,
        .picture_height = tick.picture_height,
        .has_alpha = tick.has_alpha,
        .quad = tick.quad,
    });

    if (tick.has_picture && !g_summary.first_frame_logged) {
        g_summary.first_frame_logged = true;
        log_summary("first-frame-drawn");
        // Column-major; the diagonal is the crop scale and column 3 the crop offset.
        LOGI("SurfaceTexture matrix: sx %.6f sy %.6f tx %.6f ty %.6f (full: %s)", matrix[0], matrix[5],
             matrix[12], matrix[13], matrix[1] || matrix[4] ? "has rotation terms" : "no rotation terms");
    }
    if (g_summary.load_called_us && !g_summary.delayed_logged &&
        monotonic_us() - g_summary.load_called_us >= SUMMARY_DELAY_US) {
        g_summary.delayed_logged = true;
        log_summary("3s-after-load");
    }
}

JNI_METHOD(jboolean, nativeJumpToScene)(JNIEnv *env, jclass cls, jstring scene_id) {
    const char *id = (*env)->GetStringUTFChars(env, scene_id, NULL);
    if (!id) return JNI_FALSE;
    bool ok = player_jump_to_scene(id);
    (*env)->ReleaseStringUTFChars(env, scene_id, id);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNI_METHOD(void, nativeRelease)(JNIEnv *env, jclass cls) {
    player_release();
    renderer_shutdown();
}
