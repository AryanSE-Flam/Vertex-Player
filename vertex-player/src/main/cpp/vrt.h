#ifndef VERTEX_VRT_H
#define VERTEX_VRT_H

#include "json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Reader for the .vrt header. Mirrors parseVrtHeader in the web player
// (vertex-player/packages/player-core/src/VertexPlayer.ts), versions 6 and 7:
//
//   [4]  magic "VRT!"
//   [4]  version (6 or 7)
//   [4]  flags   (bit0 vp9, bit1 alpha, bit2 av1, bit3 hevc; no codec bit = h264)
//   [4]  bundleOffset   (where the trailing preview-picture bundle starts)
//   [4]  jsonLen
//   [jsonLen] graph JSON
//   [4]  lutCount
//   [lutCount x 8] table of contents: (scene index u32, file offset u32)
//   [...] video stream, then the preview-picture bundle
//
// All integers are little-endian. Version 7 has the same bytes but promises that every
// coded frame is a 2x2 grid of variants (graph "quad": {"variants": 2..4}); variant q is
// in column q % 2, row q / 2. Like the web player, a version 7 file without a valid
// "quad" block, with the alpha bit, or with an "xstream" block is refused.
//
// For VP9 and AV1 the stream is IVF: stream_offset points at the 32-byte IVF file header
// and every table offset points at a 12-byte IVF frame header.

typedef enum vrt_codec {
    VRT_CODEC_H264,
    VRT_CODEC_HEVC,
    VRT_CODEC_VP9,
    VRT_CODEC_AV1,
} vrt_codec;

typedef enum vrt_result {
    VRT_OK,
    VRT_NEED_MORE_DATA,     // the header is not complete in the bytes given yet
    VRT_ERR_NOT_VRT,        // wrong magic
    VRT_ERR_UNSUPPORTED,    // a version this port does not read
    VRT_ERR_MALFORMED,      // bad JSON, bad offsets, missing fields
} vrt_result;

typedef struct vrt_scene {
    char *id;
    char *label;
    double start;           // seconds on the whole-ad timeline
    double end;             // seconds
    bool loop;
    int lut_index;          // index into vrt_header.lut, or -1 when the scene has no entry
} vrt_scene;

typedef struct vrt_lut_entry {
    uint32_t scene_index;   // position in the graph's scene list
    uint32_t offset;        // absolute file offset of the scene's keyframe access unit
} vrt_lut_entry;

typedef struct vrt_header {
    uint32_t version;
    uint32_t flags;
    vrt_codec codec;
    bool alpha_flag;        // flags bit1. H.264 files do not set it even when stacked.
    uint32_t bundle_offset;
    uint32_t stream_offset; // first byte after the table of contents
    double fps;             // graph "fps", 0 when absent
    int quad_variants;      // version 7: variants packed in the 2x2 grid (2..4); 0 otherwise
    int scene_count;
    vrt_scene *scenes;
    int lut_count;
    vrt_lut_entry *lut;
    json_value *graph;      // the whole parsed graph, kept for later steps
} vrt_header;

const char *vrt_result_name(vrt_result result);
const char *vrt_codec_name(vrt_codec codec);

// Parses the header from the first `len` bytes of the file. On VRT_OK the caller owns
// `out` and must call vrt_header_free. On any other result `out` is left empty.
vrt_result vrt_parse_header(const uint8_t *data, size_t len, vrt_header *out);
void vrt_header_free(vrt_header *header);

// Byte range [*begin, *end) of a scene's video data: from its table entry up to the next
// higher table entry, or up to the preview-picture bundle for the last scene.
bool vrt_scene_byte_range(const vrt_header *header, int scene_index, uint32_t *begin, uint32_t *end);

// How many frames of a scene the web player displays before it leaves the scene.
// The web player (checkSceneBoundary) leaves on the first displayed frame whose time is
// at or past scene.end minus one frame, and that frame is still drawn first. Frame k of a
// scene is at time scene.start + k * frame_duration_us.
int vrt_scene_display_frame_count(const vrt_scene *scene, int64_t frame_duration_us);

#endif // VERTEX_VRT_H
