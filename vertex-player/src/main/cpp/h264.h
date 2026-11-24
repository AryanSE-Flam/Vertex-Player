#ifndef VERTEX_H264_H
#define VERTEX_H264_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// H.264 Annex-B helpers: cutting the stream into access units (one coded picture each)
// and reading the picture size from a sequence parameter set.

typedef struct h264_access_unit {
    uint32_t offset;    // absolute offset of the first start code
    uint32_t length;    // bytes, including start codes
    bool is_key;        // contains an IDR slice (NAL type 5)
} h264_access_unit;

// Cuts [begin, end) into access units the same way the web player's buildAuIndex does:
// an access unit runs from its first NAL up to and including the first slice NAL
// (type 1 or 5). This assumes one slice per picture, which is what the packager emits.
// Returns the number of units written to *out (caller frees), or -1 on allocation failure.
int h264_split_access_units(const uint8_t *data, uint32_t begin, uint32_t end, h264_access_unit **out);

// Finds the first NAL of `nal_type` in [begin, end). On success *nal points at the NAL
// header byte (after the start code) and *nal_len is its length up to the next start code.
bool h264_find_nal(const uint8_t *data, uint32_t begin, uint32_t end, int nal_type,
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

#endif // VERTEX_H264_H
