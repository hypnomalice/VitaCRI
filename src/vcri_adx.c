/* SPDX-License-Identifier: MIT */
#if !defined(_WIN32) && !defined(__vita__)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <vitacri/vitacri.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

static bool adx_fseek64(FILE *fp, uint64_t offset, int whence) {
#if defined(_WIN32)
    return _fseeki64(fp, (__int64)offset, whence) == 0;
#elif defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    if (offset > (uint64_t)LONG_MAX) return false;
    return fseek(fp, (long)offset, whence) == 0;
#else
    return fseeko(fp, (off_t)offset, whence) == 0;
#endif
}

static int64_t adx_ftell64(FILE *fp) {
#if defined(_WIN32)
    return (int64_t)_ftelli64(fp);
#elif defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    return (int64_t)ftell(fp);
#else
    return (int64_t)ftello(fp);
#endif
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline int16_t clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

struct VcriAdx {
    VcriAdxInfo    info;
    FILE          *fp;
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    SceUID         vita_fd;
#endif
    const uint8_t *mem;
    VcriAfs       *afs;
    uint32_t       afs_index;
    uint64_t       stream_size;

    uint32_t       samples_per_block;
    int32_t        coef1;
    int32_t        coef2;
    int32_t        s1[2];
    int32_t        s2[2];

    bool           loop_override;
    uint32_t       cur_sample;

    /* Optional XOR key decryption state (Type 8/9) with O(1) rolling cursor */
    bool           has_key;
    uint16_t       key_start;
    uint16_t       key_mult;
    uint16_t       key_add;
    bool           key_cache_valid;
    uint32_t       key_cache_seq;
    uint16_t       key_cache_val;

    /* Buffered sequential file read cursor to skip redundant fseek() */
    uint64_t       fp_pos;
    bool           fp_pos_valid;

    /* Cached decoded block for arbitrary frame-size reads */
    int16_t        block_pcm[2][64];
    uint32_t       block_idx_cached;
    bool           block_valid;
};

static bool adx_read_raw(VcriAdx *adx, uint64_t offset, void *dst, uint32_t len) {
    if (offset > adx->stream_size || (uint64_t)len > adx->stream_size - offset) {
        return false;
    }
    if (adx->mem) {
        memcpy(dst, adx->mem + (size_t)offset, len);
        return true;
    }
    if (adx->afs) {
        if (offset > (uint64_t)UINT32_MAX) return false;
        return vcri_afs_read(adx->afs, adx->afs_index, dst, len, (uint32_t)offset) == (int32_t)len;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    if (adx->vita_fd >= 0) {
        uint8_t *out = (uint8_t *)dst;
        uint32_t rem = len;
        uint64_t cur = offset;
        while (rem > 0u) {
            int got = sceIoPread(adx->vita_fd, out, rem, (SceOff)cur);
            if (got <= 0) return false;
            out += (uint32_t)got;
            cur += (uint32_t)got;
            rem -= (uint32_t)got;
        }
        return true;
    }
#endif
    if (adx->fp) {
        if (!adx->fp_pos_valid || adx->fp_pos != offset) {
            if (!adx_fseek64(adx->fp, offset, SEEK_SET)) {
                adx->fp_pos_valid = false;
                return false;
            }
            adx->fp_pos = offset;
            adx->fp_pos_valid = true;
        }
        if (fread(dst, 1, len, adx->fp) != len) {
            adx->fp_pos_valid = false;
            return false;
        }
        adx->fp_pos += len;
        return true;
    }
    return false;
}

static void adx_compute_coefs(uint16_t cutoff, uint32_t sr, int32_t *out_c1, int32_t *out_c2) {
    if (sr == 0u) {
        *out_c1 = 0;
        *out_c2 = 0;
        return;
    }
    double a = sqrt(2.0) - cos(2.0 * M_PI * (double)cutoff / (double)sr);
    double b = sqrt(2.0) - 1.0;
    double inner = (a + b) * (a - b);
    if (inner < 0.0) inner = 0.0;
    double c = (a - sqrt(inner)) / b;
    *out_c1 = (int32_t)floor(c * 8192.0);
    *out_c2 = (int32_t)floor(-(c * c) * 4096.0);
}

static uint16_t adx_key_for_block(VcriAdx *adx, uint32_t block_seq) {
    /* Fast O(1) incremental path for sequential playback */
    if (adx->key_cache_valid) {
        if (block_seq == adx->key_cache_seq) {
            return adx->key_cache_val;
        }
        if (block_seq == adx->key_cache_seq + 1u) {
            uint32_t k = ((uint32_t)adx->key_cache_val * (uint32_t)adx->key_mult +
                          (uint32_t)adx->key_add) & 0x7FFFu;
            adx->key_cache_seq = block_seq;
            adx->key_cache_val = (uint16_t)k;
            return (uint16_t)k;
        }
    }
    /* O(log N) affine exponentiation: x_{n+1} = (a * x_n + c) mod 32768 */
    uint32_t a = adx->key_mult & 0x7FFFu;
    uint32_t c = adx->key_add  & 0x7FFFu;
    uint32_t ra = 1u, rc = 0u;
    uint32_t n = block_seq;
    while (n > 0u) {
        if (n & 1u) {
            ra = (ra * a) & 0x7FFFu;
            rc = (rc * a + c) & 0x7FFFu;
        }
        c = (c * (a + 1u)) & 0x7FFFu;
        a = (a * a) & 0x7FFFu;
        n >>= 1;
    }
    uint16_t k = (uint16_t)((ra * (uint32_t)adx->key_start + rc) & 0x7FFFu);
    adx->key_cache_valid = true;
    adx->key_cache_seq   = block_seq;
    adx->key_cache_val   = k;
    return k;
}

static bool adx_parse_header(VcriAdx *adx, VcriResult *out_err) {
    uint8_t hdr[64];
    memset(hdr, 0, sizeof(hdr));
    uint32_t hdr_read = adx->stream_size < sizeof(hdr) ? (uint32_t)adx->stream_size : (uint32_t)sizeof(hdr);
    if (hdr_read < 20u || !adx_read_raw(adx, 0, hdr, hdr_read)) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    if (read_be16(hdr + 0) != 0x8000u) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    uint16_t copyright_off = read_be16(hdr + 2);
    uint32_t data_off = (uint32_t)copyright_off + 4u;
    if (data_off < 20u || (uint64_t)data_off > adx->stream_size) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    VcriAdxInfo *info = &adx->info;
    info->encoding_type   = hdr[4];
    info->block_size      = hdr[5];
    info->sample_bits     = hdr[6];
    info->channels        = hdr[7];
    info->sample_rate     = read_be32(hdr + 8);
    info->total_samples   = read_be32(hdr + 12);
    info->highpass_cutoff = read_be16(hdr + 16);
    info->version         = hdr[18];
    info->flags           = hdr[19];
    info->data_offset     = data_off;

    if ((info->encoding_type != 3u && info->encoding_type != 4u) ||
        info->sample_bits != 4u ||
        info->block_size < 4u || info->block_size > 34u ||
        (info->channels != 1u && info->channels != 2u) ||
        info->sample_rate == 0u) {
        if (out_err) *out_err = VCRI_ERR_UNSUPPORTED;
        return false;
    }

    adx->samples_per_block = (uint32_t)(info->block_size - 2u) * 2u;
    adx_compute_coefs(info->highpass_cutoff, info->sample_rate, &adx->coef1, &adx->coef2);

    /* Parse optional loop metadata for v3 and v4 */
    if (info->version == 3u && data_off >= 0x2Cu && hdr_read >= 0x2Cu) {
        uint32_t loop_flag = read_be32(hdr + 0x18);
        if (loop_flag != 0u) {
            info->loop_enabled      = true;
            info->loop_start_sample = read_be32(hdr + 0x1C);
            info->loop_start_byte   = read_be32(hdr + 0x20);
            info->loop_end_sample   = read_be32(hdr + 0x24);
            info->loop_end_byte     = read_be32(hdr + 0x28);
        }
    } else if (info->version == 4u && data_off >= 0x38u && hdr_read >= 0x38u) {
        uint32_t loop_flag = read_be32(hdr + 0x24);
        if (loop_flag != 0u) {
            info->loop_enabled      = true;
            info->loop_start_sample = read_be32(hdr + 0x28);
            info->loop_start_byte   = read_be32(hdr + 0x2C);
            info->loop_end_sample   = read_be32(hdr + 0x30);
            info->loop_end_byte     = read_be32(hdr + 0x34);
        }
    }

    if (info->loop_enabled) {
        if (info->loop_end_sample == 0u || info->loop_end_sample > info->total_samples) {
            info->loop_end_sample = info->total_samples;
        }
        if (info->loop_start_sample >= info->loop_end_sample) {
            info->loop_enabled = false;
        }
    }

    adx->loop_override = info->loop_enabled;
    adx->cur_sample = 0u;
    adx->block_valid = false;
    return true;
}

static bool adx_decode_block_pair(VcriAdx *adx, uint32_t block_idx) {
    uint32_t chs = adx->info.channels;
    uint32_t bsz = adx->info.block_size;
    uint64_t file_off = (uint64_t)adx->info.data_offset +
                        (uint64_t)block_idx * (uint64_t)bsz * (uint64_t)chs;
    uint8_t raw[68];
    if (!adx_read_raw(adx, file_off, raw, bsz * chs)) {
        adx->block_valid = false;
        return false;
    }

    uint32_t spb = adx->samples_per_block;
    for (uint32_t c = 0; c < chs; c++) {
        const uint8_t *blk = raw + c * bsz;
        uint16_t scale_raw = read_be16(blk);
        if (adx->has_key) {
            uint16_t k = adx_key_for_block(adx, block_idx * chs + c);
            scale_raw ^= k;
        }
        int32_t scale;
        if (adx->info.encoding_type == 4u) {
            uint32_t shift = (uint32_t)(scale_raw & 0x1FFFu);
            scale = (shift <= 12u) ? (1 << (12u - shift)) : 0;
        } else {
            scale = (int32_t)(scale_raw & 0x1FFFu) + 1;
        }

        int32_t s1 = adx->s1[c];
        int32_t s2 = adx->s2[c];
        int16_t *dst = adx->block_pcm[c];

        for (uint32_t i = 0; i < spb; i++) {
            uint8_t byte = blk[2u + (i >> 1)];
            int32_t nib = ((i & 1u) == 0u) ? (int32_t)(byte >> 4) : (int32_t)(byte & 0x0Fu);
            if (nib >= 8) nib -= 16;
            int32_t pred = (adx->coef1 * s1 + adx->coef2 * s2) >> 12;
            int16_t out = clamp_s16(nib * scale + pred);
            dst[i] = out;
            s2 = s1;
            s1 = out;
        }
        adx->s1[c] = s1;
        adx->s2[c] = s2;
    }

    adx->block_idx_cached = block_idx;
    adx->block_valid = true;
    return true;
}

VcriAdx *vcri_adx_open_file(const char *path, VcriResult *out_err) {
    if (out_err) *out_err = VCRI_OK;
    if (!path || !path[0]) {
        if (out_err) *out_err = VCRI_ERR_INVALID_ARG;
        return NULL;
    }

    VcriAdx *adx = (VcriAdx *)calloc(1, sizeof(VcriAdx));
    if (!adx) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    adx->vita_fd = -1;
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(path, &st) == 0 && st.st_size > (SceOff)LONG_MAX) {
        SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd < 0) {
            free(adx);
            if (out_err) *out_err = VCRI_ERR_IO;
            return NULL;
        }
        adx->vita_fd = fd;
        adx->stream_size = (uint64_t)st.st_size;
        if (!adx_parse_header(adx, out_err)) {
            vcri_adx_close(adx);
            return NULL;
        }
        return adx;
    }
#endif

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        free(adx);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    setvbuf(fp, NULL, _IOFBF, 16384);
    if (!adx_fseek64(fp, 0u, SEEK_END)) {
        fclose(fp);
        free(adx);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    int64_t fsz = adx_ftell64(fp);
    if (fsz < 20) {
        fclose(fp);
        free(adx);
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return NULL;
    }
    rewind(fp);

    adx->fp = fp;
    adx->fp_pos = 0u;
    adx->fp_pos_valid = true;
    adx->stream_size = (uint64_t)fsz;
    if (!adx_parse_header(adx, out_err)) {
        vcri_adx_close(adx);
        return NULL;
    }
    return adx;
}

VcriAdx *vcri_adx_open_mem(const void *data, size_t size, VcriResult *out_err) {
    if (out_err) *out_err = VCRI_OK;
    if (!data || size < 20u) {
        if (out_err) *out_err = VCRI_ERR_INVALID_ARG;
        return NULL;
    }
    VcriAdx *adx = (VcriAdx *)calloc(1, sizeof(VcriAdx));
    if (!adx) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    adx->vita_fd = -1;
#endif
    adx->mem = (const uint8_t *)data;
    adx->stream_size = (uint64_t)size;
    if (!adx_parse_header(adx, out_err)) {
        vcri_adx_close(adx);
        return NULL;
    }
    return adx;
}

VcriAdx *vcri_adx_open_afs(VcriAfs *afs, uint32_t entry_index, VcriResult *out_err) {
    if (out_err) *out_err = VCRI_OK;
    VcriAfsEntry ent;
    VcriResult st = vcri_afs_stat(afs, entry_index, &ent);
    if (st != VCRI_OK) {
        if (out_err) *out_err = st;
        return NULL;
    }
    VcriAdx *adx = (VcriAdx *)calloc(1, sizeof(VcriAdx));
    if (!adx) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    adx->vita_fd = -1;
#endif
    adx->afs = afs;
    adx->afs_index = entry_index;
    adx->stream_size = (uint64_t)ent.size;
    if (!adx_parse_header(adx, out_err)) {
        vcri_adx_close(adx);
        return NULL;
    }
    return adx;
}

void vcri_adx_close(VcriAdx *adx) {
    if (!adx) return;
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    if (adx->vita_fd >= 0) sceIoClose(adx->vita_fd);
#endif
    if (adx->fp) fclose(adx->fp);
    free(adx);
}

void vcri_adx_set_key(VcriAdx *adx, uint16_t start, uint16_t mult, uint16_t add) {
    if (!adx) return;
    adx->has_key = true;
    adx->key_start = start & 0x7FFFu;
    adx->key_mult  = mult & 0x7FFFu;
    adx->key_add   = add & 0x7FFFu;
    adx->key_cache_valid = false;
    adx->block_valid = false;
}

void vcri_adx_set_looping(VcriAdx *adx, bool enable) {
    if (!adx) return;
    adx->loop_override = enable && adx->info.loop_enabled;
}

const VcriAdxInfo *vcri_adx_get_info(const VcriAdx *adx) {
    return adx ? &adx->info : NULL;
}

uint32_t vcri_adx_tell_sample(const VcriAdx *adx) {
    return adx ? adx->cur_sample : 0u;
}

VcriResult vcri_adx_seek_sample(VcriAdx *adx, uint32_t sample_index) {
    if (!adx) return VCRI_ERR_INVALID_ARG;
    if (sample_index > adx->info.total_samples) return VCRI_ERR_OUT_OF_RANGE;
    adx->cur_sample = sample_index;
    adx->s1[0] = adx->s1[1] = 0;
    adx->s2[0] = adx->s2[1] = 0;
    adx->block_valid = false;
    return VCRI_OK;
}

static void copy_stereo_interleaved(int16_t *dst, const int16_t *l, const int16_t *r, uint32_t n) {
    uint32_t i = 0;
#if defined(__ARM_NEON)
    for (; i + 4u <= n; i += 4u) {
        int16x4x2_t pair;
        pair.val[0] = vld1_s16(l + i);
        pair.val[1] = vld1_s16(r + i);
        vst2_s16(dst + i * 2u, pair);
    }
#endif
    for (; i < n; i++) {
        dst[i * 2u]     = l[i];
        dst[i * 2u + 1u] = r[i];
    }
}

static void adx_wrap_to_loop_start(VcriAdx *adx, uint32_t limit) {
    uint32_t spb = adx->samples_per_block;
    if ((limit % spb) != 0u || (adx->info.loop_start_sample % spb) != 0u) {
        adx->s1[0] = adx->s1[1] = 0;
        adx->s2[0] = adx->s2[1] = 0;
    }
    adx->cur_sample  = adx->info.loop_start_sample;
    adx->block_valid = false;
}

uint32_t vcri_adx_read_pcm16(VcriAdx *adx, int16_t *out_pcm, uint32_t max_frames) {
    if (!adx || !out_pcm || max_frames == 0u) return 0u;

    uint32_t spb = adx->samples_per_block;
    uint32_t chs = adx->info.channels;
    uint32_t written = 0u;

    while (written < max_frames) {
        uint32_t limit = adx->loop_override ? adx->info.loop_end_sample : adx->info.total_samples;
        if (adx->cur_sample >= limit) {
            if (adx->loop_override && adx->info.loop_start_sample < limit) {
                adx_wrap_to_loop_start(adx, limit);
            } else {
                break;
            }
        }

        uint32_t blk_idx = adx->cur_sample / spb;
        uint32_t in_blk  = adx->cur_sample % spb;
        if (!adx->block_valid || adx->block_idx_cached != blk_idx) {
            if (!adx_decode_block_pair(adx, blk_idx)) {
                break;
            }
        }

        uint32_t avail_blk = spb - in_blk;
        uint32_t avail_lim = limit - adx->cur_sample;
        uint32_t take = max_frames - written;
        if (take > avail_blk) take = avail_blk;
        if (take > avail_lim) take = avail_lim;

        if (chs == 1u) {
            memcpy(out_pcm + written, adx->block_pcm[0] + in_blk, (size_t)take * sizeof(int16_t));
        } else {
            copy_stereo_interleaved(out_pcm + (size_t)written * 2u,
                                    adx->block_pcm[0] + in_blk,
                                    adx->block_pcm[1] + in_blk,
                                    take);
        }

        written += take;
        adx->cur_sample += take;
        if (adx->loop_override && adx->cur_sample >= limit && adx->info.loop_start_sample < limit) {
            adx_wrap_to_loop_start(adx, limit);
        }
    }

    return written;
}
