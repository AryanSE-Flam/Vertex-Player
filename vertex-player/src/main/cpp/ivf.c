#include "ivf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool ivf_read_header(const uint8_t *data, size_t len, uint32_t offset, int *width, int *height,
                     int64_t *frame_duration_us) {
    if ((size_t)offset + 32 > len || memcmp(data + offset, "DKIF", 4) != 0) return false;
    const uint8_t *h = data + offset;
    *width = h[12] | (h[13] << 8);
    *height = h[14] | (h[15] << 8);
    uint32_t rate = read_u32(h + 16), scale = read_u32(h + 20);
    int64_t raw = rate > 0 ? (int64_t)llround((double)scale * 1000000.0 / rate) : 33333;
    *frame_duration_us = (raw >= 2000 && raw <= 200000) ? raw : 33333;
    return *width > 0 && *height > 0;
}

// VP9 uncompressed header: frame_marker 2, then profile, show_existing_frame, frame_type.
static bool vp9_is_key(const uint8_t *d, uint32_t len) {
    if (len < 1) return false;
    uint8_t b = d[0];
    if (((b >> 6) & 3) != 2) return false;
    int profile = (((b >> 4) & 1) << 1) | ((b >> 5) & 1);
    if (profile == 3) return false; // a reserved bit shifts the layout
    return ((b >> 3) & 1) == 0 && ((b >> 2) & 1) == 0;
}

// AV1: a temporal unit is a keyframe when it carries a sequence header OBU (type 1); the
// packager emits one only at keyframes.
static bool av1_is_key(const uint8_t *d, uint32_t len) {
    uint32_t p = 0;
    while (p < len) {
        uint8_t b0 = d[p];
        if (b0 & 0x80) return false; // forbidden bit
        int type = (b0 >> 3) & 0x0F;
        if (type == 1) return true;
        if (!((b0 >> 1) & 1)) return false; // no size field: cannot walk further
        uint32_t hdr = 1 + ((b0 >> 2) & 1);
        uint64_t size = 0;
        int i = 0;
        while (p + hdr < len && i < 8) { // leb128
            uint8_t c = d[p + hdr++];
            size |= (uint64_t)(c & 0x7F) << (7 * i++);
            if (!(c & 0x80)) break;
        }
        if (p + hdr + size > len) return false;
        p += hdr + (uint32_t)size;
    }
    return false;
}

int ivf_split_frames(const uint8_t *data, uint32_t begin, uint32_t end, bool av1, access_unit **out) {
    int capacity = 256, count = 0;
    access_unit *units = malloc(sizeof(access_unit) * (size_t)capacity);
    if (!units) return -1;
    uint32_t pos = begin;
    while (pos + 12 <= end) {
        uint32_t size = read_u32(data + pos);
        if (size > end - pos - 12) break; // a cut-off frame, as the web index stops too
        if (count == capacity) {
            capacity *= 2;
            access_unit *grown = realloc(units, sizeof(access_unit) * (size_t)capacity);
            if (!grown) { free(units); return -1; }
            units = grown;
        }
        const uint8_t *frame = data + pos + 12;
        units[count++] = (access_unit){
            .offset = pos + 12, .length = size, .is_key = av1 ? av1_is_key(frame, size) : vp9_is_key(frame, size)};
        pos += 12 + size;
    }
    *out = units;
    return count;
}
