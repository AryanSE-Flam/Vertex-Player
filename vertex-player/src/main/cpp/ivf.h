#ifndef VERTEX_IVF_H
#define VERTEX_IVF_H

#include "annexb.h"

#include <stdbool.h>
#include <stdint.h>

// IVF helpers for VP9 and AV1 streams. Mirrors parseIvfHeader, buildIvfIndex,
// isVp9Keyframe and isAv1Keyframe in the web player.
//
//   file header (32 bytes): "DKIF", ..., width u16 at 12, height u16 at 14,
//                           rate u32 at 16, scale u32 at 20
//   per frame: size u32, timestamp u64, then `size` bytes of codec data

// Reads the IVF file header at `offset`. The frame duration is scale / rate seconds,
// clamped like the web player: outside 2000..200000 microseconds it falls back to 33333.
bool ivf_read_header(const uint8_t *data, size_t len, uint32_t offset, int *width, int *height,
                     int64_t *frame_duration_us);

// Cuts [begin, end) into frames; `begin` must be a frame header (a table offset).
// Each unit's offset and length cover the codec data only, without the 12-byte header.
// Returns the number of units written to *out (caller frees), or -1 on allocation failure.
int ivf_split_frames(const uint8_t *data, uint32_t begin, uint32_t end, bool av1, access_unit **out);

#endif // VERTEX_IVF_H
