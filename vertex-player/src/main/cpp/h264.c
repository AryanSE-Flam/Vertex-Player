#include "h264.h"

#include <stdlib.h>
#include <string.h>

// Position of the next 3- or 4-byte start code at or after `from`, or `end` when none.
// For a 4-byte code the returned position is its first zero, like the web player's nextSC.
static uint32_t next_start_code(const uint8_t *d, uint32_t from, uint32_t end) {
    uint32_t i = from;
    while (i + 3 <= end) {
        if (d[i] == 0 && d[i + 1] == 0) {
            if (d[i + 2] == 1) return i;
            if (d[i + 2] == 0 && i + 3 < end && d[i + 3] == 1) return i;
            i += 1;
        } else {
            i += 1;
        }
    }
    return end;
}

static uint32_t start_code_length(const uint8_t *d, uint32_t pos) {
    return d[pos + 2] == 1 ? 3 : 4;
}

int h264_split_access_units(const uint8_t *data, uint32_t begin, uint32_t end, h264_access_unit **out) {
    int capacity = 256;
    int count = 0;
    h264_access_unit *units = malloc(sizeof(h264_access_unit) * (size_t)capacity);
    if (!units) return -1;

    uint32_t pos = next_start_code(data, begin, end);
    while (pos < end) {
        uint32_t au_start = pos;
        bool is_key = false;
        // A trailing unit with no slice NAL is still kept, as the web player does.
        while (pos < end) {
            uint32_t sc = start_code_length(data, pos);
            int type = (pos + sc < end) ? (data[pos + sc] & 0x1F) : 0;
            pos = next_start_code(data, pos + sc, end);
            if (type == 5) is_key = true;
            if (type == 5 || type == 1) break;
        }
        if (count == capacity) {
            capacity *= 2;
            h264_access_unit *grown = realloc(units, sizeof(h264_access_unit) * (size_t)capacity);
            if (!grown) { free(units); return -1; }
            units = grown;
        }
        units[count++] = (h264_access_unit){.offset = au_start, .length = pos - au_start, .is_key = is_key};
    }
    *out = units;
    return count;
}

bool h264_find_nal(const uint8_t *data, uint32_t begin, uint32_t end, int nal_type,
                   const uint8_t **nal, uint32_t *nal_len) {
    uint32_t pos = next_start_code(data, begin, end);
    while (pos < end) {
        uint32_t sc = start_code_length(data, pos);
        uint32_t next = next_start_code(data, pos + sc, end);
        if (pos + sc < end && (data[pos + sc] & 0x1F) == nal_type) {
            *nal = data + pos + sc;
            *nal_len = next - (pos + sc);
            return true;
        }
        pos = next;
    }
    return false;
}

// Bit reader over an RBSP (emulation-prevention bytes already removed).
typedef struct bit_reader {
    const uint8_t *buf;
    size_t len;
    size_t bit;
    bool overrun;
} bit_reader;

static uint32_t read_bit(bit_reader *br) {
    if (br->bit >= br->len * 8) { br->overrun = true; return 0; }
    uint32_t b = (br->buf[br->bit >> 3] >> (7 - (br->bit & 7))) & 1;
    br->bit++;
    return b;
}

static uint32_t read_bits(bit_reader *br, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | read_bit(br);
    return v;
}

static uint32_t read_ue(bit_reader *br) {
    int zeros = 0;
    while (read_bit(br) == 0) {
        if (++zeros > 31 || br->overrun) { br->overrun = true; return 0; }
    }
    return ((1u << zeros) - 1) + read_bits(br, zeros);
}

static int32_t read_se(bit_reader *br) {
    uint32_t v = read_ue(br);
    return (v & 1) ? (int32_t)((v + 1) / 2) : -(int32_t)(v / 2);
}

static void skip_scaling_list(bit_reader *br, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0) {
            int delta = read_se(br);
            next = (last + delta + 256) % 256;
        }
        last = (next == 0) ? last : next;
    }
}

bool h264_parse_sps(const uint8_t *nal, uint32_t nal_len, h264_sps_info *info) {
    if (nal_len < 4 || (nal[0] & 0x1F) != 7) return false;

    // Strip emulation-prevention bytes (00 00 03 -> 00 00).
    uint8_t *rbsp = malloc(nal_len);
    if (!rbsp) return false;
    size_t n = 0;
    for (uint32_t i = 1; i < nal_len; i++) {
        if (i + 2 < nal_len && nal[i] == 0 && nal[i + 1] == 0 && nal[i + 2] == 3) {
            rbsp[n++] = 0;
            rbsp[n++] = 0;
            i += 2;
        } else {
            rbsp[n++] = nal[i];
        }
    }

    bit_reader br = {.buf = rbsp, .len = n};
    memset(info, 0, sizeof(*info));
    info->profile_idc = (int)read_bits(&br, 8);
    info->constraint_flags = (int)read_bits(&br, 8);
    info->level_idc = (int)read_bits(&br, 8);
    read_ue(&br); // seq_parameter_set_id

    uint32_t chroma_format_idc = 1;
    bool separate_colour_plane = false;
    switch (info->profile_idc) {
        case 100: case 110: case 122: case 244: case 44: case 83:
        case 86: case 118: case 128: case 138: case 139: case 134: case 135:
            chroma_format_idc = read_ue(&br);
            if (chroma_format_idc == 3) separate_colour_plane = read_bit(&br) != 0;
            read_ue(&br); // bit_depth_luma_minus8
            read_ue(&br); // bit_depth_chroma_minus8
            read_bit(&br); // qpprime_y_zero_transform_bypass_flag
            if (read_bit(&br)) { // seq_scaling_matrix_present_flag
                int lists = (chroma_format_idc != 3) ? 8 : 12;
                for (int i = 0; i < lists; i++) {
                    if (read_bit(&br)) skip_scaling_list(&br, i < 6 ? 16 : 64);
                }
            }
            break;
        default:
            break;
    }

    read_ue(&br); // log2_max_frame_num_minus4
    uint32_t poc_type = read_ue(&br);
    if (poc_type == 0) {
        read_ue(&br); // log2_max_pic_order_cnt_lsb_minus4
    } else if (poc_type == 1) {
        read_bit(&br); // delta_pic_order_always_zero_flag
        read_se(&br);  // offset_for_non_ref_pic
        read_se(&br);  // offset_for_top_to_bottom_field
        uint32_t cycle = read_ue(&br);
        for (uint32_t i = 0; i < cycle && !br.overrun; i++) read_se(&br);
    }
    read_ue(&br);  // max_num_ref_frames
    read_bit(&br); // gaps_in_frame_num_value_allowed_flag
    uint32_t width_mbs = read_ue(&br) + 1;
    uint32_t height_map_units = read_ue(&br) + 1;
    uint32_t frame_mbs_only = read_bit(&br);
    if (!frame_mbs_only) read_bit(&br); // mb_adaptive_frame_field_flag
    read_bit(&br); // direct_8x8_inference_flag

    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    if (read_bit(&br)) {
        crop_l = read_ue(&br);
        crop_r = read_ue(&br);
        crop_t = read_ue(&br);
        crop_b = read_ue(&br);
    }
    free(rbsp);
    if (br.overrun) return false;

    // Crop units from the H.264 spec (7.4.2.1.1): they depend on chroma subsampling.
    uint32_t chroma_array_type = separate_colour_plane ? 0 : chroma_format_idc;
    uint32_t sub_w = (chroma_array_type == 1 || chroma_array_type == 2) ? 2 : 1;
    uint32_t sub_h = (chroma_array_type == 1) ? 2 : 1;
    uint32_t crop_unit_x = chroma_array_type == 0 ? 1 : sub_w;
    uint32_t crop_unit_y = (chroma_array_type == 0 ? 1 : sub_h) * (2 - frame_mbs_only);

    info->coded_width = (int)(width_mbs * 16);
    info->coded_height = (int)(height_map_units * 16 * (2 - frame_mbs_only));
    info->width = info->coded_width - (int)(crop_unit_x * (crop_l + crop_r));
    info->height = info->coded_height - (int)(crop_unit_y * (crop_t + crop_b));
    return info->width > 0 && info->height > 0;
}
