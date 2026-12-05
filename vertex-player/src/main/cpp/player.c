#include "player.h"
#include "annexb.h"
#include "ivf.h"
#include "vertex_log.h"
#include "vrt.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// If a released frame has not reached the SurfaceTexture after this long, stop waiting
// for it and say so; otherwise a lost callback would freeze playback silently.
#define LATCH_TIMEOUT_US 200000
// Same as the web player's no-sound clock (playbackLoop): when the next frame is more than
// 200 ms late, re-anchor the clock so it is due now, instead of rushing to catch up.
#define REANCHOR_LATE_US 200000
// Decoded frames dequeued from the codec but not yet released to the surface. The web
// player keeps a similar lead (frameQueue, up to 24). The real ceiling is how many output
// buffers the codec allocates for surface output; max_held in the log shows it.
#define MAX_HELD 32

typedef struct held_frame {
    ssize_t index;
    int64_t pts_us;
    int64_t since_us;       // when the decoder handed it over
} held_frame;

typedef struct player {
    uint8_t *data;
    size_t len;
    bool has_alpha;
    vrt_header header;
    bool loaded;

    // The scene being played, and the graph's loop scene (first scene with loop, else 0).
    int scene_index;
    int loop_scene;
    bool shown_any;         // a frame has reached the texture since this file was loaded
    int64_t t_jump;         // when the last jump to another scene (or the same one) started
    access_unit *units;
    int unit_count;
    int frames_to_show;     // web rule: up to and including the first frame at end - 1 frame
    int64_t frame_duration_us;
    int width, height;      // whole coded picture, visible part (all variants, colour and matte)

    ANativeWindow *window;
    AMediaCodec *codec;
    bool failed;            // a fatal decoder error was logged; stop trying

    int next_input;         // next access unit to queue
    bool input_eos_sent;
    bool output_eos_seen;

    // Decoded frames waiting for their due time, oldest first. Only the head is released,
    // at most one per tick, so the SurfaceTexture never has more than one frame in flight.
    held_frame held[MAX_HELD];
    int held_count;
    int max_held;
    int64_t latch_blocked_us;   // time this frame spent waiting for the previous one to latch
    int late_decoder;           // late frames the decoder handed over after their due time
    int late_latch_wait;        // late frames held back by the one-frame-in-flight rule
    int late_other;             // late for neither reason (draw tick timing)

    // Pacing: frame k is due at clock_start_us + k * frame_duration_us.
    int64_t clock_start_us;
    int frames_released;
    int frames_latched;
    int64_t waiting_for_latch_since_us;
    int64_t max_late_us;
    int late_frames;
    int dropped_frames;
    bool summary_logged;
    int64_t first_release_us;
    int64_t last_release_us;
    int latch_timeouts;
    int64_t load_time_us;

    // Pacing diagnostics: draw ticks between the first and last release, and the time
    // from releasing a frame to SurfaceTexture picking it up.
    int ticks_while_playing;
    int reanchors_late;     // clock moved later after a stall
    int reanchors_fast;     // frame held back to avoid two releases within half a frame

    // Startup timeline (CLOCK_MONOTONIC microseconds, 0 = not reached yet).
    int64_t t_codec_configured;
    int64_t t_codec_started;
    int64_t t_first_input;
    int64_t t_first_output;
    int64_t t_first_latch;
    int64_t latch_delay_total_us;
    int64_t latch_delay_max_us;

    bool format_seen;
    int32_t out_width, out_height, out_stride, out_slice_height;
    int32_t crop_left, crop_top, crop_right, crop_bottom;
} player;

static player g_player;

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

// Per-scene feeding and pacing state; the decoder itself is left alone.
static void reset_scene_playback(void) {
    g_player.next_input = 0;
    g_player.input_eos_sent = false;
    g_player.output_eos_seen = false;
    g_player.held_count = 0;
    g_player.max_held = 0;
    g_player.latch_blocked_us = 0;
    g_player.clock_start_us = 0;
    g_player.frames_released = 0;
    g_player.frames_latched = 0;
    g_player.waiting_for_latch_since_us = 0;
    g_player.max_late_us = 0;
    g_player.late_frames = 0;
    g_player.dropped_frames = 0;
    g_player.summary_logged = false;
    g_player.latch_timeouts = 0;
    g_player.ticks_while_playing = 0;
    g_player.reanchors_late = 0;
    g_player.reanchors_fast = 0;
    g_player.late_decoder = 0;
    g_player.late_latch_wait = 0;
    g_player.late_other = 0;
    g_player.t_first_input = 0;
    g_player.t_first_output = 0;
    g_player.first_release_us = 0;
    g_player.t_first_latch = 0;
    g_player.latch_delay_total_us = 0;
    g_player.latch_delay_max_us = 0;
}

static void stop_codec(void) {
    if (g_player.codec) {
        AMediaCodec_stop(g_player.codec);
        AMediaCodec_delete(g_player.codec);
        g_player.codec = NULL;
    }
    reset_scene_playback();
    g_player.format_seen = false;
    g_player.t_codec_configured = 0;
    g_player.t_codec_started = 0;
}

static bool prepare_scene(int scene_index) {
    player *p = &g_player;
    const vrt_scene *scene = &p->header.scenes[scene_index];
    uint32_t begin = 0, end = 0;
    if (!vrt_scene_byte_range(&p->header, scene_index, &begin, &end)) {
        LOGE("player: scene %d (%s) has no table-of-contents entry", scene_index, scene->id);
        return false;
    }
    if (end > p->len) {
        LOGE("player: scene %d ends at byte %u but the file has only %zu bytes", scene_index, end, p->len);
        return false;
    }
    vrt_codec codec = p->header.codec;
    bool ivf = codec == VRT_CODEC_VP9 || codec == VRT_CODEC_AV1;
    free(p->units);
    p->units = NULL;
    p->unit_count = ivf ? ivf_split_frames(p->data, begin, end, codec == VRT_CODEC_AV1, &p->units)
                        : annexb_split_access_units(p->data, begin, end, codec == VRT_CODEC_HEVC, &p->units);
    if (p->unit_count <= 0) {
        LOGE("player: no access units found in scene %d bytes [%u, %u)", scene_index, begin, end);
        return false;
    }
    // IVF units start after their 12-byte frame header.
    if (!p->units[0].is_key || p->units[0].offset != begin + (ivf ? 12 : 0)) {
        LOGE("player: scene %d does not start with a keyframe at its table offset %u", scene_index, begin);
        return false;
    }

    // Picture size: IVF header for VP9/AV1 (read in player_load), sequence header otherwise.
    const uint8_t *sps = NULL;
    uint32_t sps_len = 0;
    uint32_t key_end = p->units[0].offset + p->units[0].length;
    if (codec == VRT_CODEC_H264) {
        h264_sps_info info;
        if (!annexb_find_nal(p->data, begin, key_end, false, 7, &sps, &sps_len) || !h264_parse_sps(sps, sps_len, &info)) {
            LOGE("player: scene %d keyframe has no readable sequence parameter set", scene_index);
            return false;
        }
        p->width = info.width;
        p->height = info.height;
        LOGI("player: sps profile %d constraints 0x%02x level %d, coded %dx%d",
             info.profile_idc, info.constraint_flags, info.level_idc, info.coded_width, info.coded_height);
    } else if (codec == VRT_CODEC_HEVC) {
        if (!annexb_find_nal(p->data, begin, key_end, true, 33, &sps, &sps_len) ||
            !hevc_parse_sps_size(sps, sps_len, &p->width, &p->height)) {
            LOGE("player: scene %d keyframe has no readable HEVC sequence parameter set", scene_index);
            return false;
        }
    }

    int web_count = vrt_scene_display_frame_count(scene, p->frame_duration_us);
    p->frames_to_show = web_count < p->unit_count ? web_count : p->unit_count;
    p->scene_index = scene_index;
    LOGI("player: scene %d id=%s label=%s start=%.3f end=%.3f loop=%d bytes [%u, %u)",
         scene_index, scene->id, scene->label, scene->start, scene->end, scene->loop, begin, end);
    LOGI("player: scene %d has %d frames in its bytes; web rule shows %d; playing %d",
         scene_index, p->unit_count, web_count, p->frames_to_show);
    LOGI("player: codec %s, picture %dx%d, alpha setting %s, quad variants %d (showing variant 0)",
         vrt_codec_name(codec), p->width, p->height, p->has_alpha ? "on" : "off", p->header.quad_variants);
    return true;
}

// Forgets the loaded file and its decoder, but keeps the output window.
static void unload_file(void) {
    stop_codec();
    vrt_header_free(&g_player.header);
    free(g_player.units);
    free(g_player.data);
    g_player.units = NULL;
    g_player.unit_count = 0;
    g_player.data = NULL;
    g_player.len = 0;
    g_player.loaded = false;
    g_player.failed = false;
    g_player.shown_any = false;
    g_player.t_jump = 0;
}

static int scene_index_of(const char *id) {
    for (int i = 0; i < g_player.header.scene_count; i++) {
        if (strcmp(g_player.header.scenes[i].id, id) == 0) return i;
    }
    return -1;
}

static const char *json_string_or(const json_value *v, const char *fallback) {
    return (v && v->type == JSON_STRING) ? v->string : fallback;
}

// The web player's end-of-scene decision (checkSceneBoundary and tryAdvanceAtEof):
// a loop scene replays; otherwise the first "complete" edge out of the scene; otherwise
// the loop scene; otherwise -1 (hold the last frame).
// Until step 3 (variables and links): an edge with a condition is skipped, and its actions
// and link are not carried out. All three are logged so they cannot go unnoticed.
static int scene_after_end(void) {
    player *p = &g_player;
    const vrt_scene *scene = &p->header.scenes[p->scene_index];
    if (scene->loop) return p->scene_index;
    const json_value *edges = json_get(p->header.graph, "edges");
    for (int i = 0; edges && edges->type == JSON_ARRAY && i < edges->count; i++) {
        const json_value *e = json_at(edges, i);
        if (strcmp(json_string_or(json_get(e, "from"), ""), scene->id) != 0 ||
            strcmp(json_string_or(json_get(json_get(e, "trigger"), "type"), ""), "complete") != 0) continue;
        if (json_get(e, "condition")) {
            LOGE("player: complete edge %d from %s has a condition; conditions need variables (step 3), "
                 "so this edge is skipped", i, scene->id);
            continue;
        }
        if (json_get(e, "actions")) LOGE("player: complete edge %d: its actions are not applied yet (step 3)", i);
        if (json_get(e, "url")) LOGE("player: complete edge %d: its link %s is not opened yet (step 3)",
                                     i, json_string_or(json_get(e, "url"), "?"));
        const char *to = json_string_or(json_get(e, "to"), "");
        int next = scene_index_of(to);
        if (next < 0) {
            LOGE("player: complete edge %d leads to scene \"%s\", which is not in the graph", i, to);
            return -1; // the web player's seek also stops on an unknown scene
        }
        return next;
    }
    return p->loop_scene != p->scene_index ? p->loop_scene : -1;
}

// Restarts decoding at a scene's keyframe. A soft jump (graph transitions) flushes the
// decoder, as the web player's softReset; a hard jump (requested from outside) recreates
// it, as its resetBackend. Decoded frames of the old scene are dropped without being shown.
static void jump_to_scene(int index, bool hard) {
    player *p = &g_player;
    LOGI("player: %s jump from scene %s to scene %s", hard ? "hard" : "soft",
         p->header.scenes[p->scene_index].id, p->header.scenes[index].id);
    p->t_jump = now_us();
    if (!prepare_scene(index)) {
        p->failed = true;
        return;
    }
    if (hard || !p->codec) {
        stop_codec(); // the next tick creates a new decoder
        return;
    }
    for (int i = 0; i < p->held_count; i++) AMediaCodec_releaseOutputBuffer(p->codec, (size_t)p->held[i].index, false);
    p->held_count = 0;
    media_status_t st = AMediaCodec_flush(p->codec);
    if (st != AMEDIA_OK) {
        LOGE("player: AMediaCodec_flush failed with %d; recreating the decoder", (int)st);
        stop_codec();
        return;
    }
    reset_scene_playback();
}

bool player_load(uint8_t *data, size_t len, bool has_alpha) {
    unload_file();
    player *p = &g_player;
    p->data = data;
    p->len = len;
    p->has_alpha = has_alpha;

    vrt_result r = vrt_parse_header(data, len, &p->header);
    if (r != VRT_OK) {
        LOGE("player: cannot read the .vrt header: %s", vrt_result_name(r));
        return false;
    }
    LOGI("player: .vrt version %u, codec %s, alpha bit %d, %d scenes, %d table entries, fps %.3f, %zu bytes",
         p->header.version, vrt_codec_name(p->header.codec), p->header.alpha_flag, p->header.scene_count,
         p->header.lut_count, p->header.fps, len);
    if (p->header.alpha_flag) p->has_alpha = true; // same as the web: setting OR header bit
    if (p->has_alpha && p->header.quad_variants) {
        // The web player refuses this for files (the alpha bit); the setting must agree.
        LOGE("player: the alpha setting cannot be used with a quadrant-packed (version 7) file");
        return false;
    }
    p->frame_duration_us = p->header.fps > 0 ? (int64_t)llround(1000000.0 / p->header.fps) : 33333;
    if (p->header.codec == VRT_CODEC_VP9 || p->header.codec == VRT_CODEC_AV1) {
        // Like the web player, VP9 and AV1 take the frame time from the IVF header.
        if (!ivf_read_header(data, len, p->header.stream_offset, &p->width, &p->height, &p->frame_duration_us)) {
            LOGE("player: no readable IVF header at the stream start %u", p->header.stream_offset);
            return false;
        }
    }

    // Starting scene, as the web player's sceneAtTime(0): the scene the timeline starts in
    // (one frame of slack before its start), otherwise the loop scene.
    p->loop_scene = 0;
    for (int i = p->header.scene_count - 1; i >= 0; i--) {
        if (p->header.scenes[i].loop) p->loop_scene = i;
    }
    int start = p->loop_scene;
    double slack = (double)p->frame_duration_us / 1000000.0;
    for (int i = 0; i < p->header.scene_count; i++) {
        if (0.0 >= p->header.scenes[i].start - slack && 0.0 < p->header.scenes[i].end) { start = i; break; }
    }
    uint32_t begin = 0, end = 0;
    bool ivf = p->header.codec == VRT_CODEC_VP9 || p->header.codec == VRT_CODEC_AV1;
    uint32_t first_frame = p->header.stream_offset + (ivf ? 32 : 0); // after the IVF file header
    if (vrt_scene_byte_range(&p->header, start, &begin, &end) && begin != first_frame) {
        LOGW("player: starting scene %d begins at byte %u, not at the stream start %u; the web player "
             "plays linearly from the stream start here", start, begin, p->header.stream_offset);
    }
    if (!prepare_scene(start)) return false;
    p->loaded = true;
    p->load_time_us = now_us();
    return true;
}

void player_set_window(ANativeWindow *window) {
    stop_codec();
    if (g_player.window) ANativeWindow_release(g_player.window);
    g_player.window = window;
    if (window) ANativeWindow_acquire(window);
    g_player.failed = false;
}

// Appends the keyframe's NALs of the given types, each with an Annex-B start code, as
// MediaCodec expects in csd buffers. Returns the new length, or 0 when a type is missing.
static uint32_t append_parameter_sets(uint8_t *out, uint32_t len, bool hevc, const int *types, int count) {
    player *p = &g_player;
    uint32_t key_end = p->units[0].offset + p->units[0].length;
    for (int i = 0; i < count; i++) {
        const uint8_t *nal = NULL;
        uint32_t nal_len = 0;
        if (!annexb_find_nal(p->data, p->units[0].offset, key_end, hevc, types[i], &nal, &nal_len)) {
            LOGE("player: keyframe is missing parameter set NAL type %d", types[i]);
            return 0;
        }
        memcpy(out + len, "\0\0\0\1", 4);
        memcpy(out + len + 4, nal, nal_len);
        len += 4 + nal_len;
    }
    return len;
}

static bool start_codec(void) {
    player *p = &g_player;
    static const char *mimes[] = {
        [VRT_CODEC_H264] = "video/avc", [VRT_CODEC_HEVC] = "video/hevc",
        [VRT_CODEC_VP9] = "video/x-vnd.on2.vp9", [VRT_CODEC_AV1] = "video/av01"};
    const char *mime = mimes[p->header.codec];
    AMediaFormat *format = AMediaFormat_new();
    AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, p->width);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, p->height);

    // Codec-specific data: H.264 csd-0 = SPS, csd-1 = PPS; HEVC csd-0 = VPS + SPS + PPS.
    // VP9 and AV1 need none; their keyframe carries everything.
    if (p->header.codec == VRT_CODEC_H264 || p->header.codec == VRT_CODEC_HEVC) {
        bool hevc = p->header.codec == VRT_CODEC_HEVC;
        static const int h264_sps[] = {7}, h264_pps[] = {8}, hevc_sets[] = {32, 33, 34};
        uint8_t *csd = malloc(p->units[0].length + 16); // parameter sets lie inside the keyframe
        uint32_t n0 = 0, n1 = 0;
        if (csd) n0 = hevc ? append_parameter_sets(csd, 0, true, hevc_sets, 3) : append_parameter_sets(csd, 0, false, h264_sps, 1);
        if (csd && n0 && !hevc) n1 = append_parameter_sets(csd, n0, false, h264_pps, 1);
        if (!csd || !n0 || (!hevc && !n1)) {
            free(csd);
            AMediaFormat_delete(format);
            return false;
        }
        AMediaFormat_setBuffer(format, "csd-0", csd, n0);
        if (!hevc) AMediaFormat_setBuffer(format, "csd-1", csd + n0, n1 - n0);
        free(csd);
    }

    p->codec = AMediaCodec_createDecoderByType(mime);
    if (!p->codec) {
        LOGE("player: no %s decoder available (AMediaCodec_createDecoderByType returned NULL)", mime);
        AMediaFormat_delete(format);
        return false;
    }
    char *name = NULL;
    if (__builtin_available(android 28, *)) AMediaCodec_getName(p->codec, &name);
    LOGI("player: %s decoder %s", mime, name ? name : "(name needs Android 9)");
    if (name) AMediaCodec_releaseName(p->codec, name);
    media_status_t st = AMediaCodec_configure(p->codec, format, p->window, NULL, 0);
    LOGI("player: decoder input format %s", AMediaFormat_toString(format));
    AMediaFormat_delete(format);
    if (st != AMEDIA_OK) {
        LOGE("player: AMediaCodec_configure failed with %d", (int)st);
        return false;
    }
    p->t_codec_configured = now_us();
    st = AMediaCodec_start(p->codec);
    if (st != AMEDIA_OK) {
        LOGE("player: AMediaCodec_start failed with %d", (int)st);
        return false;
    }
    p->t_codec_started = now_us();
    LOGI("player: decoder started for scene %d", p->scene_index);
    return true;
}

static void feed_input(void) {
    player *p = &g_player;
    while (!p->input_eos_sent) {
        ssize_t index = AMediaCodec_dequeueInputBuffer(p->codec, 0);
        if (index < 0) return; // no free input buffer this tick
        if (p->next_input >= p->frames_to_show) {
            AMediaCodec_queueInputBuffer(p->codec, (size_t)index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
            p->input_eos_sent = true;
            LOGI("player: queued end of stream after %d access units", p->next_input);
            return;
        }
        size_t capacity = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(p->codec, (size_t)index, &capacity);
        const access_unit *au = &p->units[p->next_input];
        if (!buf || au->length > capacity) {
            LOGE("player: access unit %d (%u bytes) does not fit the input buffer (%zu bytes)",
                 p->next_input, au->length, capacity);
            p->failed = true;
            return;
        }
        memcpy(buf, p->data + au->offset, au->length);
        uint64_t pts = (uint64_t)((int64_t)p->next_input * p->frame_duration_us);
        media_status_t st = AMediaCodec_queueInputBuffer(p->codec, (size_t)index, 0, au->length, pts, 0);
        if (st != AMEDIA_OK) {
            LOGE("player: queueInputBuffer failed with %d at access unit %d", (int)st, p->next_input);
            p->failed = true;
            return;
        }
        if (p->next_input == 0) p->t_first_input = now_us();
        p->next_input++;
    }
}

static void log_output_format(void) {
    AMediaFormat *f = AMediaCodec_getOutputFormat(g_player.codec);
    if (!f) return;
    int32_t w = -1, h = -1, stride = -1, slice = -1, cl = -1, ct = -1, cr = -1, cb = -1, color = -1;
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w);
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_STRIDE, &stride);
    AMediaFormat_getInt32(f, "slice-height", &slice);
    AMediaFormat_getInt32(f, "crop-left", &cl);
    AMediaFormat_getInt32(f, "crop-top", &ct);
    AMediaFormat_getInt32(f, "crop-right", &cr);
    AMediaFormat_getInt32(f, "crop-bottom", &cb);
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, &color);
    player *p = &g_player;
    p->format_seen = true;
    p->out_width = w; p->out_height = h; p->out_stride = stride; p->out_slice_height = slice;
    p->crop_left = cl; p->crop_top = ct; p->crop_right = cr; p->crop_bottom = cb;
    LOGI("player: decoder output format width %d height %d stride %d slice-height %d crop l%d t%d r%d b%d "
         "color-format %d (-1 = not reported)", w, h, stride, slice, cl, ct, cr, cb, color);
    LOGI("player: decoder output format (full) %s", AMediaFormat_toString(f));
    AMediaFormat_delete(f);
}

static void drain_output(void) {
    player *p = &g_player;
    while (p->held_count < MAX_HELD && !p->output_eos_seen) {
        AMediaCodecBufferInfo info;
        ssize_t index = AMediaCodec_dequeueOutputBuffer(p->codec, &info, 0);
        if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return;
        if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { log_output_format(); continue; }
        if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (index < 0) {
            LOGE("player: dequeueOutputBuffer failed with %zd", index);
            p->failed = true;
            return;
        }
        bool eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        if (info.size > 0) {
            if (!p->t_first_output) p->t_first_output = now_us();
            p->held[p->held_count++] = (held_frame){
                .index = index, .pts_us = info.presentationTimeUs, .since_us = now_us()};
            if (p->held_count > p->max_held) p->max_held = p->held_count;
        } else {
            AMediaCodec_releaseOutputBuffer(p->codec, (size_t)index, false);
        }
        if (eos) p->output_eos_seen = true;
    }
}

static void release_due_frame(void) {
    player *p = &g_player;
    if (p->held_count == 0) return;
    const held_frame head = p->held[0];
    int64_t now = now_us();

    // Never push a second frame before the SurfaceTexture has taken the previous one:
    // it keeps only the newest, so the earlier frame would be lost without a trace.
    if (p->frames_released > p->frames_latched) {
        if (p->frames_released > 0) {
            int64_t due_now = p->clock_start_us + (int64_t)p->frames_released * p->frame_duration_us;
            if (now > due_now) p->latch_blocked_us = now - due_now;
        }
        if (now - p->waiting_for_latch_since_us < LATCH_TIMEOUT_US) return;
        LOGW("player: frame %d was released %lld us ago but never reached the texture; continuing",
             p->frames_released - 1, (long long)(now - p->waiting_for_latch_since_us));
        p->frames_latched = p->frames_released;
        p->latch_timeouts++;
    }

    int k = p->frames_released;
    int64_t expected_pts = (int64_t)k * p->frame_duration_us;
    if (head.pts_us != expected_pts) {
        LOGW("player: decoder output pts %lld, expected %lld for frame %d",
             (long long)head.pts_us, (long long)expected_pts, k);
    }
    if (k == 0) {
        p->clock_start_us = now;
        p->first_release_us = now;
    }
    int64_t due = p->clock_start_us + (int64_t)k * p->frame_duration_us;
    int64_t late = now - due;
    if (late > p->max_late_us) p->max_late_us = late;
    if (late > p->frame_duration_us) {
        p->late_frames++;
        int64_t decoded_after_due = head.since_us - due;
        const char *reason;
        if (decoded_after_due > 0) { reason = "decoder handed it over late"; p->late_decoder++; }
        else if (p->latch_blocked_us > 0) { reason = "waited for the previous frame to latch"; p->late_latch_wait++; }
        else { reason = "draw tick timing"; p->late_other++; }
        LOGW("player: frame %d due %lld us ago (%s: decoded %+lld us vs due, latch wait %lld us, "
             "%d decoded frames held)", k, (long long)late, reason, (long long)decoded_after_due,
             (long long)p->latch_blocked_us, p->held_count);
    }
    if (late > REANCHOR_LATE_US) {
        // The late frame is still shown; the timeline slides later from here.
        p->clock_start_us = now - (int64_t)k * p->frame_duration_us;
        p->reanchors_late++;
        due = now;
    }
    if (now < due) return;
    // The web player's 120 Hz guard: never show two frames less than half a frame apart;
    // hold this one until one frame after the previous release instead.
    if (k > 0 && now - p->last_release_us < p->frame_duration_us / 2) {
        p->clock_start_us = p->last_release_us + p->frame_duration_us - (int64_t)k * p->frame_duration_us;
        p->reanchors_fast++;
        return;
    }
    AMediaCodec_releaseOutputBuffer(p->codec, (size_t)head.index, true);
    memmove(&p->held[0], &p->held[1], sizeof(held_frame) * (size_t)(p->held_count - 1));
    p->held_count--;
    p->latch_blocked_us = 0;
    p->frames_released++;
    p->waiting_for_latch_since_us = now;
    p->last_release_us = now;
    if (k == 0) LOGI("player: first frame released to the surface");
}

// Returns true once, when the scene's last frame to show has reached the texture. That is
// the web player's boundary moment (checkSceneBoundary); when the scene has fewer frames
// than its rule (tryAdvanceAtEof) it is the last frame there is. The decoder's
// end-of-stream signal is not waited for, since some devices send it late.
static bool log_summary_once(void) {
    player *p = &g_player;
    if (p->summary_logged || p->frames_released < p->frames_to_show) return false;
    if (p->frames_latched < p->frames_released) return false;
    p->summary_logged = true;
    double span_ms = (double)(p->last_release_us - p->first_release_us) / 1000.0;
    double expected_ms = (double)(p->frames_released - 1) * (double)p->frame_duration_us / 1000.0;
    LOGI("player: scene %d done: fed %d, released %d, latched %d, dropped %d, late %d (max %lld us), "
         "first-to-last release %.1f ms (ideal %.1f ms).",
         p->scene_index, p->next_input, p->frames_released, p->frames_latched, p->dropped_frames,
         p->late_frames, (long long)p->max_late_us, span_ms, expected_ms);
    LOGI("player: pacing: %d draw ticks while playing (average %.1f ms per tick), release-to-latch "
         "average %.1f ms, max %.1f ms, clock re-anchored %d times after a stall and %d times to keep "
         "half a frame apart; late frames by cause: decoder %d, latch wait %d, other %d; most decoded "
         "frames held at once %d",
         p->ticks_while_playing, p->ticks_while_playing ? span_ms / p->ticks_while_playing : 0.0,
         p->frames_latched ? (double)p->latch_delay_total_us / p->frames_latched / 1000.0 : 0.0,
         (double)p->latch_delay_max_us / 1000.0, p->reanchors_late, p->reanchors_fast,
         p->late_decoder, p->late_latch_wait, p->late_other, p->max_held);
    if (p->frames_released != p->frames_to_show) {
        LOGE("player: expected to show %d frames but released %d", p->frames_to_show, p->frames_released);
    }
    return true;
}

player_tick_result player_tick(int frames_latched) {
    player *p = &g_player;
    player_tick_result result = {0};
    if (frames_latched > 1) {
        p->dropped_frames += frames_latched - 1;
        LOGW("player: %d frames arrived at the texture in one tick; %d were never drawn",
             frames_latched, frames_latched - 1);
    }
    if (frames_latched > 0 && !p->t_first_latch) {
        p->t_first_latch = now_us();
        if (p->t_jump) {
            LOGI("player: scene %s first frame on screen %.1f ms after the jump",
                 p->header.scenes[p->scene_index].id, (double)(p->t_first_latch - p->t_jump) / 1000.0);
        }
    }
    if (frames_latched > 0) p->shown_any = true;
    if (frames_latched > 0 && p->waiting_for_latch_since_us > 0) {
        int64_t delay = now_us() - p->waiting_for_latch_since_us;
        p->latch_delay_total_us += delay;
        if (delay > p->latch_delay_max_us) p->latch_delay_max_us = delay;
    }
    p->frames_latched += frames_latched;
    if (p->frames_released > 0 && !p->summary_logged) p->ticks_while_playing++;
    if (!p->loaded) return result;

    result.picture_width = p->width;
    result.picture_height = p->height;
    result.has_alpha = p->has_alpha;
    result.quad = p->header.quad_variants > 0;
    result.has_picture = p->shown_any; // the texture keeps the last frame across jumps

    if (!p->window || p->failed) return result;
    if (!p->codec && !start_codec()) {
        p->failed = true;
        return result;
    }
    feed_input();
    if (p->failed) return result;
    drain_output();
    if (p->failed) return result;
    release_due_frame();
    if (log_summary_once()) {
        int next = scene_after_end();
        if (next >= 0) jump_to_scene(next, false);
        else LOGI("player: scene %s ended with nowhere to go; holding its last frame",
                  p->header.scenes[p->scene_index].id);
    }
    return result;
}

bool player_jump_to_scene(const char *scene_id) {
    if (!g_player.loaded) return false;
    int index = scene_index_of(scene_id);
    if (index < 0) {
        LOGE("player: cannot jump to scene \"%s\": not in the graph", scene_id);
        return false;
    }
    jump_to_scene(index, true);
    return !g_player.failed;
}

player_status player_get_status(void) {
    const player *p = &g_player;
    return (player_status){
        .loaded = p->loaded,
        .decoder_failed = p->failed,
        .load_time_us = p->load_time_us,
        .frames_to_show = p->frames_to_show,
        .frames_fed = p->next_input,
        .frames_released = p->frames_released,
        .frames_latched = p->frames_latched,
        .latch_timeouts = p->latch_timeouts,
        .late_frames = p->late_frames,
        .max_late_us = p->max_late_us,
        .reanchors_late = p->reanchors_late,
        .reanchors_fast = p->reanchors_fast,
        .t_codec_configured = p->t_codec_configured,
        .t_codec_started = p->t_codec_started,
        .t_first_input = p->t_first_input,
        .t_first_output = p->t_first_output,
        .t_first_release = p->first_release_us,
        .t_first_latch = p->t_first_latch,
        .format_seen = p->format_seen,
        .out_width = p->out_width,
        .out_height = p->out_height,
        .out_stride = p->out_stride,
        .out_slice_height = p->out_slice_height,
        .crop_left = p->crop_left,
        .crop_top = p->crop_top,
        .crop_right = p->crop_right,
        .crop_bottom = p->crop_bottom,
    };
}

void player_release(void) {
    unload_file();
    if (g_player.window) ANativeWindow_release(g_player.window);
    memset(&g_player, 0, sizeof(g_player));
}
