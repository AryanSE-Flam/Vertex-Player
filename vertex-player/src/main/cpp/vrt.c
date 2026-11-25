#include "vrt.h"
#include "vertex_log.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

const char *vrt_result_name(vrt_result result) {
    switch (result) {
        case VRT_OK: return "ok";
        case VRT_NEED_MORE_DATA: return "need more data";
        case VRT_ERR_NOT_VRT: return "not a .vrt file";
        case VRT_ERR_UNSUPPORTED: return "unsupported .vrt version";
        case VRT_ERR_MALFORMED: return "malformed .vrt header";
    }
    return "unknown";
}

const char *vrt_codec_name(vrt_codec codec) {
    switch (codec) {
        case VRT_CODEC_H264: return "h264";
        case VRT_CODEC_HEVC: return "hevc";
        case VRT_CODEC_VP9: return "vp9";
        case VRT_CODEC_AV1: return "av1";
    }
    return "unknown";
}

static char *dup_string(const json_value *v) {
    const char *s = (v && v->type == JSON_STRING) ? v->string : "";
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (out) memcpy(out, s, n + 1);
    return out;
}

static bool read_scenes(vrt_header *h) {
    const json_value *scenes = json_get(h->graph, "scenes");
    if (!scenes || scenes->type != JSON_ARRAY || scenes->count == 0) {
        LOGE("vrt: graph has no scenes array");
        return false;
    }
    h->scenes = calloc((size_t)scenes->count, sizeof(vrt_scene));
    if (!h->scenes) return false;
    h->scene_count = scenes->count;
    for (int i = 0; i < scenes->count; i++) {
        const json_value *s = json_at(scenes, i);
        const json_value *start = json_get(s, "start");
        const json_value *end = json_get(s, "end");
        const json_value *loop = json_get(s, "loop");
        vrt_scene *out = &h->scenes[i];
        out->id = dup_string(json_get(s, "id"));
        out->label = dup_string(json_get(s, "label"));
        out->lut_index = -1;
        if (!out->id || !out->label) return false;
        if (!start || start->type != JSON_NUMBER || !end || end->type != JSON_NUMBER) {
            LOGE("vrt: scene %d has no numeric start/end", i);
            return false;
        }
        out->start = start->number;
        out->end = end->number;
        out->loop = loop && loop->type == JSON_BOOL && loop->boolean;
    }
    return true;
}

vrt_result vrt_parse_header(const uint8_t *data, size_t len, vrt_header *out) {
    memset(out, 0, sizeof(*out));
    if (len < 8) return VRT_NEED_MORE_DATA;
    if (memcmp(data, "VRT!", 4) != 0) return VRT_ERR_NOT_VRT;

    vrt_header h = {0};
    h.version = read_u32(data + 4);
    if (h.version != 6 && h.version != 7) {
        LOGE("vrt: version %u is not supported by this port (only 6 and 7)", h.version);
        return VRT_ERR_UNSUPPORTED;
    }
    if (len < 20) return VRT_NEED_MORE_DATA;
    h.flags = read_u32(data + 8);
    // Same precedence as the web player: av1, then hevc, then vp9, else h264.
    h.codec = (h.flags & 0x04) ? VRT_CODEC_AV1
            : (h.flags & 0x08) ? VRT_CODEC_HEVC
            : (h.flags & 0x01) ? VRT_CODEC_VP9
            : VRT_CODEC_H264;
    h.alpha_flag = (h.flags & 0x02) != 0;
    h.bundle_offset = read_u32(data + 12);
    uint32_t json_len = read_u32(data + 16);

    size_t lut_off = 20 + (size_t)json_len;
    if (len < lut_off + 4) return VRT_NEED_MORE_DATA;
    uint32_t lut_count = read_u32(data + lut_off);
    size_t stream_off = lut_off + 4 + (size_t)lut_count * 8;
    if (len < stream_off) return VRT_NEED_MORE_DATA;
    if (stream_off > UINT32_MAX || h.bundle_offset < stream_off) {
        LOGE("vrt: bundle offset %u is before the stream start %zu", h.bundle_offset, stream_off);
        return VRT_ERR_MALFORMED;
    }
    h.stream_offset = (uint32_t)stream_off;

    h.graph = json_parse((const char *)data + 20, json_len);
    if (!h.graph || h.graph->type != JSON_OBJECT) {
        LOGE("vrt: graph JSON did not parse to an object");
        vrt_header_free(&h);
        return VRT_ERR_MALFORMED;
    }
    const json_value *fps = json_get(h.graph, "fps");
    h.fps = (fps && fps->type == JSON_NUMBER) ? fps->number : 0.0;
    if (!read_scenes(&h)) {
        vrt_header_free(&h);
        return VRT_ERR_MALFORMED;
    }
    if (h.version == 7) {
        // Same trust boundary as the web player: refuse rather than draw a 4-up mosaic.
        const json_value *qv = json_get(json_get(h.graph, "quad"), "variants");
        double v = (qv && qv->type == JSON_NUMBER) ? qv->number : 0.0;
        if (v != floor(v) || v < 2 || v > 4 || h.alpha_flag || json_get(h.graph, "xstream")) {
            LOGE("vrt: version 7 needs quad.variants 2..4, no alpha bit and no xstream block");
            vrt_header_free(&h);
            return VRT_ERR_MALFORMED;
        }
        h.quad_variants = (int)v;
    }

    h.lut = calloc(lut_count ? lut_count : 1, sizeof(vrt_lut_entry));
    if (!h.lut) { vrt_header_free(&h); return VRT_ERR_MALFORMED; }
    h.lut_count = (int)lut_count;
    for (uint32_t i = 0; i < lut_count; i++) {
        const uint8_t *e = data + lut_off + 4 + (size_t)i * 8;
        h.lut[i].scene_index = read_u32(e);
        h.lut[i].offset = read_u32(e + 4);
        if (h.lut[i].offset < h.stream_offset || h.lut[i].offset >= h.bundle_offset) {
            LOGE("vrt: table entry %u offset %u is outside the stream [%u, %u)",
                 i, h.lut[i].offset, h.stream_offset, h.bundle_offset);
            vrt_header_free(&h);
            return VRT_ERR_MALFORMED;
        }
        // Like the web player's Map, a later entry for the same scene wins.
        if (h.lut[i].scene_index < (uint32_t)h.scene_count) {
            h.scenes[h.lut[i].scene_index].lut_index = (int)i;
        } else {
            LOGW("vrt: table entry %u names scene %u, but the graph has %d scenes",
                 i, h.lut[i].scene_index, h.scene_count);
        }
    }

    *out = h;
    return VRT_OK;
}

void vrt_header_free(vrt_header *header) {
    if (!header) return;
    for (int i = 0; i < header->scene_count; i++) {
        free(header->scenes[i].id);
        free(header->scenes[i].label);
    }
    free(header->scenes);
    free(header->lut);
    json_free(header->graph);
    memset(header, 0, sizeof(*header));
}

bool vrt_scene_byte_range(const vrt_header *header, int scene_index, uint32_t *begin, uint32_t *end) {
    if (scene_index < 0 || scene_index >= header->scene_count) return false;
    int li = header->scenes[scene_index].lut_index;
    if (li < 0) return false;
    uint32_t b = header->lut[li].offset;
    uint32_t e = header->bundle_offset;
    for (int i = 0; i < header->lut_count; i++) {
        uint32_t o = header->lut[i].offset;
        if (o > b && o < e) e = o;
    }
    *begin = b;
    *end = e;
    return true;
}

int vrt_scene_display_frame_count(const vrt_scene *scene, int64_t frame_duration_us) {
    // Same arithmetic as the web player: integer microsecond clock starting at the scene
    // start, compared in seconds against end minus one frame.
    const double frame_sec = (double)frame_duration_us / 1000000.0;
    const int64_t start_us = (int64_t)floor(scene->start * 1000000.0);
    for (int k = 0; k < 1000000; k++) {
        double t = (double)(start_us + k * frame_duration_us) / 1000000.0;
        if (t >= scene->end - frame_sec) return k + 1;
    }
    return 0;
}
