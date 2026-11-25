#include "annexb.h"
#include "vertex_log.h"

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

static int nal_type_at(const uint8_t *d, uint32_t pos, bool hevc) {
    return hevc ? (d[pos] >> 1) & 0x3F : d[pos] & 0x1F;
}

int annexb_split_access_units(const uint8_t *data, uint32_t begin, uint32_t end, bool hevc, access_unit **out) {
    int capacity = 256;
    int count = 0;
    access_unit *units = malloc(sizeof(access_unit) * (size_t)capacity);
    if (!units) return -1;

    bool warned = false;
    uint32_t pos = next_start_code(data, begin, end);
    while (pos < end) {
        uint32_t au_start = pos;
        bool is_key = false;
        // A trailing unit with no slice NAL is still kept, as the web player does.
        while (pos < end) {
            uint32_t sc = start_code_length(data, pos);
            uint32_t nal = pos + sc;
            int type = (nal < end) ? nal_type_at(data, nal, hevc) : -1;
            pos = next_start_code(data, nal, end);
            // A slice that is not the first of its picture means a multi-slice file, which
            // this cutting (like the web player's) would split into broken pictures.
            if (hevc && type >= 0 && type <= 31 && nal + 2 < end && !(data[nal + 2] & 0x80) && !warned) {
                LOGE("hevc: slice at byte %u is not the first slice of its picture; multi-slice "
                     "pictures are cut wrongly and will decode corrupted", nal);
                warned = true;
            }
            if (hevc ? (type == 19 || type == 20) : type == 5) is_key = true;
            if (hevc ? (type >= 0 && type <= 31) : (type == 5 || type == 1)) break;
        }
        if (count == capacity) {
            capacity *= 2;
            access_unit *grown = realloc(units, sizeof(access_unit) * (size_t)capacity);
            if (!grown) { free(units); return -1; }
            units = grown;
        }
        units[count++] = (access_unit){.offset = au_start, .length = pos - au_start, .is_key = is_key};
    }
    *out = units;
    return count;
}

bool annexb_find_nal(const uint8_t *data, uint32_t begin, uint32_t end, bool hevc, int nal_type,
                   const uint8_t **nal, uint32_t *nal_len) {
    uint32_t pos = next_start_code(data, begin, end);
    while (pos < end) {
        uint32_t sc = start_code_length(data, pos);
        uint32_t next = next_start_code(data, pos + sc, end);
        if (pos + sc < end && nal_type_at(data, pos + sc, hevc) == nal_type) {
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

// Copies the NAL payload after its `header_len`-byte header with emulation-prevention
// bytes stripped (00 00 03 -> 00 00). Returns NULL on allocation failure; caller frees.
static uint8_t *strip_to_rbsp(const uint8_t *nal, uint32_t nal_len, uint32_t header_len, size_t *n) {
    uint8_t *rbsp = malloc(nal_len);
    if (!rbsp) return NULL;
    *n = 0;
    for (uint32_t i = header_len; i < nal_len; i++) {
        if (i + 2 < nal_len && nal[i] == 0 && nal[i + 1] == 0 && nal[i + 2] == 3) {
            rbsp[(*n)++] = 0;
            rbsp[(*n)++] = 0;
            i += 2;
        } else {
            rbsp[(*n)++] = nal[i];
        }
    }
    return rbsp;
}

bool h264_parse_sps(const uint8_t *nal, uint32_t nal_len, h264_sps_info *info) {
    if (nal_len < 4 || (nal[0] & 0x1F) != 7) return false;

    size_t n = 0;
    uint8_t *rbsp = strip_to_rbsp(nal, nal_len, 1, &n);
    if (!rbsp) return false;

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

bool hevc_parse_sps_size(const uint8_t *nal, uint32_t nal_len, int *width, int *height) {
    if (nal_len < 4 || ((nal[0] >> 1) & 0x3F) != 33) return false;
    size_t n = 0;
    uint8_t *rbsp = strip_to_rbsp(nal, nal_len, 2, &n);
    if (!rbsp) return false;

    // H.265 7.3.2.2 up to the conformance window.
    bit_reader br = {.buf = rbsp, .len = n};
    read_bits(&br, 4); // sps_video_parameter_set_id
    uint32_t max_sub_layers_minus1 = read_bits(&br, 3);
    read_bit(&br);     // sps_temporal_id_nesting_flag
    // profile_tier_level(1, max_sub_layers_minus1): 88 bits of general profile, 8 of level.
    read_bits(&br, 32); read_bits(&br, 32); read_bits(&br, 24); read_bits(&br, 8);
    bool sub_profile[8] = {0}, sub_level[8] = {0};
    for (uint32_t i = 0; i < max_sub_layers_minus1; i++) {
        sub_profile[i] = read_bit(&br);
        sub_level[i] = read_bit(&br);
    }
    if (max_sub_layers_minus1 > 0) {
        for (uint32_t i = max_sub_layers_minus1; i < 8; i++) read_bits(&br, 2); // reserved
    }
    for (uint32_t i = 0; i < max_sub_layers_minus1; i++) {
        if (sub_profile[i]) { read_bits(&br, 32); read_bits(&br, 32); read_bits(&br, 24); }
        if (sub_level[i]) read_bits(&br, 8);
    }
    read_ue(&br); // sps_seq_parameter_set_id
    uint32_t chroma_format_idc = read_ue(&br);
    bool separate_colour_plane = chroma_format_idc == 3 && read_bit(&br);
    uint32_t w = read_ue(&br), h = read_ue(&br);
    uint32_t l = 0, r = 0, t = 0, b = 0;
    if (read_bit(&br)) { // conformance_window_flag
        l = read_ue(&br); r = read_ue(&br); t = read_ue(&br); b = read_ue(&br);
    }
    free(rbsp);
    if (br.overrun) return false;

    // Conformance window units (Table 6-1): SubWidthC and SubHeightC, 1 for 4:0:0 and 4:4:4.
    uint32_t chroma = separate_colour_plane ? 0 : chroma_format_idc;
    uint32_t sub_w = (chroma == 1 || chroma == 2) ? 2 : 1;
    uint32_t sub_h = (chroma == 1) ? 2 : 1;
    *width = (int)w - (int)(sub_w * (l + r));
    *height = (int)h - (int)(sub_h * (t + b));
    return *width > 0 && *height > 0;
}
