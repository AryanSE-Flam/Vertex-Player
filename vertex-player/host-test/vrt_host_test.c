// Host test for the platform-independent C code (header reader, JSON reader, H.264, HEVC
// and IVF cutting). Build and run on a desktop machine:
//   vertex-player/host-test/run.sh path/to/test.vrt
// It prints what the parser found and checks the values that are known for each demo file
// from an independent reading of it (Python for test.vrt; ffprobe on the cut-out streams
// for test_hevc.vrt, test_vp9.vrt and test_av1.vrt).

#include "annexb.h"
#include "ivf.h"
#include "vrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (cond) {                                         \
            printf("PASS  " __VA_ARGS__);                   \
        } else {                                            \
            printf("FAIL  " __VA_ARGS__);                   \
            failures++;                                     \
        }                                                   \
        printf("\n");                                       \
    } while (0)

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)size);
    if (buf && fread(buf, 1, (size_t)size, f) != (size_t)size) { free(buf); buf = NULL; }
    fclose(f);
    *len = (size_t)size;
    return buf;
}

// test_hevc.vrt, test_vp9.vrt and test_av1.vrt: ffprobe reads 192 frames, 540x540, 24 fps,
// one keyframe (frame 0), and the graph says quad.variants 3 with one looping 8 s scene.
static void check_quad_file(const vrt_header *h, const uint8_t *data, size_t len) {
    CHECK(h->quad_variants == 3 && !h->alpha_flag && h->fps == 24.0 && h->scene_count == 1,
          "version 7, quad variants 3, no alpha bit, 24 fps, 1 scene");
    uint32_t b = 0, e = 0;
    CHECK(vrt_scene_byte_range(h, 0, &b, &e), "scene 0 has a byte range");
    bool ivf = h->codec == VRT_CODEC_VP9 || h->codec == VRT_CODEC_AV1;
    access_unit *units = NULL;
    int n = ivf ? ivf_split_frames(data, b, e, h->codec == VRT_CODEC_AV1, &units)
                : annexb_split_access_units(data, b, e, h->codec == VRT_CODEC_HEVC, &units);
    int keys = 0;
    for (int k = 0; k < n; k++) keys += units[k].is_key;
    printf("scene 0 bytes [%u,%u) units %d keyframes %d first key=%d at %u\n", b, e, n, keys,
           n > 0 ? units[0].is_key : -1, n > 0 ? units[0].offset : 0);
    CHECK(n == 192 && keys == 1 && units[0].is_key && units[0].offset == b + (ivf ? 12 : 0),
          "192 units, the first is the only keyframe");
    if (n > 0) {
        uint32_t covered = 0;
        for (int k = 0; k < n; k++) covered += units[k].length + (ivf ? 12 : 0);
        CHECK(covered == e - b, "units cover the scene bytes exactly (%u of %u)", covered, e - b);
    }
    int w = 0, hh = 0;
    int64_t dur = 0;
    if (ivf) {
        CHECK(ivf_read_header(data, len, h->stream_offset, &w, &hh, &dur) && w == 540 && hh == 540 && dur == 41667,
              "IVF header 540x540, frame 41667 us (got %dx%d, %lld)", w, hh, (long long)dur);
    } else {
        const uint8_t *sps = NULL;
        uint32_t sps_len = 0;
        bool ok = annexb_find_nal(data, b, units[0].offset + units[0].length, true, 33, &sps, &sps_len) &&
                  hevc_parse_sps_size(sps, sps_len, &w, &hh);
        CHECK(ok && w == 540 && hh == 540, "HEVC sps 540x540 (got %dx%d)", w, hh);
        const int sets[3] = {32, 33, 34};
        for (int i = 0; i < 3; i++) {
            CHECK(annexb_find_nal(data, units[0].offset, units[0].offset + units[0].length, true, sets[i], &sps, &sps_len),
                  "keyframe carries parameter set NAL type %d", sets[i]);
        }
    }
    CHECK(vrt_scene_display_frame_count(&h->scenes[0], 41667) == 192, "web rule shows 192 frames");
    free(units);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s file.vrt\n", argv[0]); return 2; }
    size_t len = 0;
    uint8_t *data = read_file(argv[1], &len);
    if (!data) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }

    // A truncated header must ask for more data rather than fail.
    vrt_header partial;
    CHECK(vrt_parse_header(data, 100, &partial) == VRT_NEED_MORE_DATA, "first 100 bytes -> need more data");

    vrt_header h;
    vrt_result r = vrt_parse_header(data, len, &h);
    CHECK(r == VRT_OK, "parse result: %s", vrt_result_name(r));
    if (r != VRT_OK) return 1;

    printf("version %u flags 0x%x codec %s alpha_flag %d bundle %u stream %u fps %.3f scenes %d lut %d quad %d\n",
           h.version, h.flags, vrt_codec_name(h.codec), h.alpha_flag, h.bundle_offset,
           h.stream_offset, h.fps, h.scene_count, h.lut_count, h.quad_variants);
    if (h.version == 7) {
        check_quad_file(&h, data, len);
        vrt_header_free(&h);
        free(data);
        printf("%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
        return failures ? 1 : 0;
    }
    CHECK(h.version == 6 && h.codec == VRT_CODEC_H264 && !h.alpha_flag, "version 6, h264, no alpha bit");
    CHECK(h.bundle_offset == 13895285 && h.stream_offset == 1697, "bundle 13895285, stream 1697");
    CHECK(h.scene_count == 3 && h.lut_count == 3 && h.fps == 30.0, "3 scenes, 3 table entries, 30 fps");

    const int expected_frames[3] = {93, 44, 924};
    const int frame_duration_us = 33333; // Math.round(1e6 / 30), as in the web player
    for (int i = 0; i < h.scene_count; i++) {
        const vrt_scene *s = &h.scenes[i];
        uint32_t b = 0, e = 0;
        bool has_range = vrt_scene_byte_range(&h, i, &b, &e);
        access_unit *units = NULL;
        int n = has_range ? annexb_split_access_units(data, b, e, false, &units) : -1;
        int keys = 0;
        for (int k = 0; k < n; k++) keys += units[k].is_key;
        int shown = vrt_scene_display_frame_count(s, frame_duration_us);
        printf("scene %d id=%s label=%s start=%.3f end=%.3f loop=%d bytes [%u,%u) units %d keyframes %d"
               " first unit key=%d at %u, shown by web rule %d\n",
               i, s->id, s->label, s->start, s->end, s->loop, b, e, n, keys,
               n > 0 ? units[0].is_key : -1, n > 0 ? units[0].offset : 0, shown);
        CHECK(n == expected_frames[i], "scene %d unit count %d == %d", i, n, expected_frames[i]);
        CHECK(n > 0 && units[0].is_key && keys == 1 && units[0].offset == b,
              "scene %d starts with its only keyframe at its table offset", i);
        free(units);
    }
    CHECK(vrt_scene_display_frame_count(&h.scenes[0], frame_duration_us) == 88,
          "scene 0 shows 88 frames (0..87), confirmed against the web rule by vertex-core-c3");

    uint32_t b0, e0;
    vrt_scene_byte_range(&h, 0, &b0, &e0);
    const uint8_t *sps = NULL, *pps = NULL;
    uint32_t sps_len = 0, pps_len = 0;
    bool found = annexb_find_nal(data, b0, e0, false, 7, &sps, &sps_len) &&
                 annexb_find_nal(data, b0, e0, false, 8, &pps, &pps_len);
    CHECK(found, "scene 0 has a sequence and a picture parameter set (lengths %u, %u)", sps_len, pps_len);
    h264_sps_info info;
    bool sps_ok = found && h264_parse_sps(sps, sps_len, &info);
    if (sps_ok) {
        printf("sps: profile %d constraints 0x%02x level %d coded %dx%d visible %dx%d\n", info.profile_idc,
               info.constraint_flags, info.level_idc, info.coded_width, info.coded_height, info.width, info.height);
    }
    CHECK(sps_ok && info.profile_idc == 66 && info.constraint_flags == 0xC0 && info.level_idc == 40 &&
          info.width == 512 && info.height == 2048, "sps is Constrained Baseline 4.0, 512x2048");

    // JSON reader edge cases.
    const char *text = "{\"a\":[1,-2.5e1,true,null,\"x\\u00e9\\ud83d\\ude00\"]}";
    json_value *j = json_parse(text, strlen(text));
    const json_value *arr = json_get(j, "a");
    CHECK(arr && arr->count == 5 && json_at(arr, 1)->number == -25.0 &&
          strcmp(json_at(arr, 4)->string, "x\xc3\xa9\xf0\x9f\x98\x80") == 0, "json escapes and numbers");
    json_free(j);
    CHECK(json_parse("{\"a\":1,}", strlen("{\"a\":1,}")) == NULL, "json rejects a trailing comma");

    vrt_header_free(&h);
    free(data);
    printf("%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
