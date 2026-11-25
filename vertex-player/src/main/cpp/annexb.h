#ifndef VERTEX_ANNEXB_H
#define VERTEX_ANNEXB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// H.264 and HEVC Annex-B helpers: cutting the stream into access units (one coded picture
// each) and reading the picture size from a sequence parameter set.

// One coded picture, whatever the codec (ivf.c fills the same struct for VP9 and AV1).
typedef struct access_unit {
    uint32_t offset;    // absolute offset of the first byte to give the decoder
    uint32_t length;    // bytes, including start codes
    bool is_key;        // a keyframe the decoder can start from
} access_unit;

// Cuts [begin, end) into access units the same way the web player's buildAuIndex
// (H.264) and buildHevcAuIndex (HEVC) do: an access unit runs from its first NAL up to
// and including the first slice NAL (H.264 types 1 and 5; HEVC types 0..31). Keyframes
// are H.264 type 5 and HEVC types 19 and 20. This assumes one slice per picture, which
// is what the packager emits.
// Returns the number of units written to *out (caller frees), or -1 on allocation failure.
int annexb_split_access_units(const uint8_t *data, uint32_t begin, uint32_t end, bool hevc, access_unit **out);

// Finds the first NAL of `nal_type` in [begin, end). On success *nal points at the NAL
// header byte (after the start code) and *nal_len is its length up to the next start code.
bool annexb_find_nal(const uint8_t *data, uint32_t begin, uint32_t end, bool hevc, int nal_type,
                   const uint8_t **nal, uint32_t *nal_len);

typedef struct h264_sps_info {
    int profile_idc;
    int constraint_flags;
    int level_idc;
    int width;          // after frame cropping
    int height;         // after frame cropping
    int coded_width;    // macroblock-aligned
    int coded_height;
} h264_sps_info;

// Parses a sequence parameter set NAL (starting at its NAL header byte).
bool h264_parse_sps(const uint8_t *nal, uint32_t nal_len, h264_sps_info *info);

// Reads the visible picture size (after the conformance window) from an HEVC sequence
// parameter set NAL (type 33, starting at its 2-byte NAL header).
bool hevc_parse_sps_size(const uint8_t *nal, uint32_t nal_len, int *width, int *height);

#endif // VERTEX_ANNEXB_H
