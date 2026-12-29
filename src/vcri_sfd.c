/* SPDX-License-Identifier: MIT */
#include <vitacri/vitacri.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void probe_mpeg_buffer(const uint8_t *buf, size_t len, VcriSfdInfo *info) {
    for (size_t i = 0; i + 4u <= len; i++) {
        if (buf[i] == 'S' && buf[i + 1] == 'o' && buf[i + 2] == 'f' &&
            buf[i + 3] == 'd' && i + 6u <= len && buf[i + 4] == 'e' && buf[i + 5] == 'c') {
            info->has_sofdec_tag = true;
        }
        if (buf[i] == 0x00u && buf[i + 1] == 0x00u && buf[i + 2] == 0x01u) {
            uint8_t code = buf[i + 3];
            if (code == 0xBAu) {
                info->valid_mpeg_ps = true;
            } else if (code >= 0xE0u && code <= 0xEFu) {
                info->has_video = true;
                info->video_packets++;
            } else if (code >= 0xC0u && code <= 0xDFu) {
                info->has_audio = true;
                info->audio_packets++;
            } else if (code == 0xB3u && info->width == 0u && i + 7u <= len) {
                /* MPEG-1/2 Sequence Header: 12-bit horizontal_size, 12-bit vertical_size */
                uint32_t w = ((uint32_t)buf[i + 4] << 4) | ((uint32_t)buf[i + 5] >> 4);
                uint32_t h = (((uint32_t)buf[i + 5] & 0x0Fu) << 8) | (uint32_t)buf[i + 6];
                if (w >= 16u && w <= 4096u && h >= 16u && h <= 4096u) {
                    info->width = w;
                    info->height = h;
                }
            }
        }
    }
}

VcriResult vcri_sfd_probe_mem(const void *data, size_t size, VcriSfdInfo *out_info) {
    if (!data || !out_info || size < 4u) return VCRI_ERR_INVALID_ARG;
    memset(out_info, 0, sizeof(*out_info));
    out_info->file_size = (uint32_t)size;
    probe_mpeg_buffer((const uint8_t *)data, size, out_info);
    return out_info->valid_mpeg_ps ? VCRI_OK : VCRI_ERR_BAD_FORMAT;
}

VcriResult vcri_sfd_probe_file(const char *sfd_path, VcriSfdInfo *out_info) {
    if (!sfd_path || !out_info) return VCRI_ERR_INVALID_ARG;
    FILE *fp = fopen(sfd_path, "rb");
    if (!fp) return VCRI_ERR_IO;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return VCRI_ERR_IO;
    }
    long fsz = ftell(fp);
    if (fsz < 4) {
        fclose(fp);
        return VCRI_ERR_BAD_FORMAT;
    }
    rewind(fp);

    /* Scan up to first 64 KiB for pack headers, Sofdec metadata, and sequence header */
    size_t scan_len = (size_t)fsz > 65536u ? 65536u : (size_t)fsz;
    uint8_t *buf = (uint8_t *)malloc(scan_len);
    if (!buf) {
        fclose(fp);
        return VCRI_ERR_NO_MEM;
    }
    size_t got = fread(buf, 1, scan_len, fp);
    fclose(fp);

    memset(out_info, 0, sizeof(*out_info));
    out_info->file_size = (uint32_t)fsz;
    probe_mpeg_buffer(buf, got, out_info);
    free(buf);
    return out_info->valid_mpeg_ps ? VCRI_OK : VCRI_ERR_BAD_FORMAT;
}

static bool file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fclose(fp);
    return true;
}

bool vcri_sfd_resolve_mp4(const char *sfd_path, const char *mp4_dir,
                          char *out_mp4_path, size_t out_size) {
    if (!sfd_path || !out_mp4_path || out_size < 8u) return false;

    const char *base = strrchr(sfd_path, '/');
    const char *bslash = strrchr(sfd_path, '\\');
    if (bslash && (!base || bslash > base)) base = bslash;
    base = base ? (base + 1) : sfd_path;

    const char *dot = strrchr(base, '.');
    size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
    if (stem_len == 0u || stem_len >= 200u) return false;

    char stem[208];
    memcpy(stem, base, stem_len);
    stem[stem_len] = '\0';

    /* 1. Check dedicated mp4_dir/<stem>.mp4 first */
    if (mp4_dir && mp4_dir[0]) {
        int n = snprintf(out_mp4_path, out_size, "%s/%s.mp4", mp4_dir, stem);
        if (n > 0 && (size_t)n < out_size && file_exists(out_mp4_path)) return true;
    }

    /* 2. Check sibling <dir>/<stem>.mp4 */
    size_t dir_len = (size_t)(base - sfd_path);
    if (dir_len + stem_len + 5u <= out_size) {
        memcpy(out_mp4_path, sfd_path, dir_len);
        int n = snprintf(out_mp4_path + dir_len, out_size - dir_len, "%s.mp4", stem);
        if (n > 0 && (size_t)n < out_size - dir_len && file_exists(out_mp4_path)) return true;
    }

    out_mp4_path[0] = '\0';
    return false;
}
