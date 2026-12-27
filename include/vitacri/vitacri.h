/* SPDX-License-Identifier: MIT */
#ifndef VITACRI_H
#define VITACRI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VITACRI_VERSION_MAJOR 1
#define VITACRI_VERSION_MINOR 0
#define VITACRI_VERSION_PATCH 0

typedef enum VcriResult {
    VCRI_OK               =  0,
    VCRI_ERR_INVALID_ARG  = -1,
    VCRI_ERR_NO_MEM       = -2,
    VCRI_ERR_IO           = -3,
    VCRI_ERR_BAD_FORMAT   = -4,
    VCRI_ERR_NOT_FOUND    = -5,
    VCRI_ERR_OUT_OF_RANGE = -6,
    VCRI_ERR_UNSUPPORTED  = -7,
} VcriResult;

/* =========================================================================
 * CRI .AFS Archive Reader (v1 / v2)
 * ========================================================================= */

typedef struct VcriAfsEntry {
    uint32_t index;
    uint32_t offset;
    uint32_t size;
    char     name[33];    /* Populated when AFS filename directory table is present */
    uint16_t year;
    uint16_t month;
    uint16_t day;
    uint16_t hour;
    uint16_t minute;
    uint16_t second;
} VcriAfsEntry;

typedef struct VcriAfs VcriAfs;

/** Open a CRI `.afs` archive file (supports both AFS v1 `AFS\0` and v2 `AFS `). */
VcriAfs   *vcri_afs_open_file(const char *path, VcriResult *out_err);
VcriAfs   *vcri_afs_open_mem(const void *data, size_t size, VcriResult *out_err);
void       vcri_afs_close(VcriAfs *afs);

uint32_t   vcri_afs_count(const VcriAfs *afs);
VcriResult vcri_afs_stat(const VcriAfs *afs, uint32_t index, VcriAfsEntry *out_entry);
int32_t    vcri_afs_find(const VcriAfs *afs, const char *name);
int32_t    vcri_afs_read(VcriAfs *afs, uint32_t index, void *dst, uint32_t length, uint32_t offset);

/* =========================================================================
 * CRI .ADX Audio Decoder (v3 & v4, Mono/Stereo, Seamless Loops, Optional XOR Key)
 * ========================================================================= */

typedef struct VcriAdxInfo {
    uint8_t  encoding_type;      /* 3 = standard ADX, 4 = exponential scale ADX */
    uint8_t  block_size;         /* Typically 18 bytes */
    uint8_t  sample_bits;        /* Typically 4 bits */
    uint8_t  channels;           /* 1 = mono, 2 = stereo */
    uint32_t sample_rate;        /* e.g. 32000, 44100, 48000 */
    uint32_t total_samples;      /* Total PCM frames per channel */
    uint16_t highpass_cutoff;    /* Typically 500 Hz */
    uint8_t  version;            /* 3 or 4 */
    uint8_t  flags;              /* 0x08 / 0x09 = encrypted */
    uint32_t data_offset;        /* Byte offset where ADX frames start */
    bool     loop_enabled;
    uint32_t loop_start_sample;
    uint32_t loop_end_sample;
    uint32_t loop_start_byte;
    uint32_t loop_end_byte;
} VcriAdxInfo;

typedef struct VcriAdx VcriAdx;

/** Open a CRI `.adx` stream from file, memory buffer, or directly inside an open `.afs` archive. */
VcriAdx *vcri_adx_open_file(const char *path, VcriResult *out_err);
VcriAdx *vcri_adx_open_mem(const void *data, size_t size, VcriResult *out_err);
VcriAdx *vcri_adx_open_afs(VcriAfs *afs, uint32_t entry_index, VcriResult *out_err);
void     vcri_adx_close(VcriAdx *adx);

/** Configure optional XOR decryption parameters for Type 8 / Type 9 encrypted ADX files. */
void vcri_adx_set_key(VcriAdx *adx, uint16_t start, uint16_t mult, uint16_t add);

/** Override loop behavior (by default follows header's `loop_enabled` flag). */
void vcri_adx_set_looping(VcriAdx *adx, bool enable);

/** Inspect parsed ADX metadata and current playback sample cursor. */
const VcriAdxInfo *vcri_adx_get_info(const VcriAdx *adx);
uint32_t           vcri_adx_tell_sample(const VcriAdx *adx);

/** Seek to an arbitrary PCM frame index (clears predictor history cleanly). */
VcriResult vcri_adx_seek_sample(VcriAdx *adx, uint32_t sample_index);

/**
 * Decode up to `max_frames` interleaved PCM16 frames (`max_frames * channels` int16 samples).
 * When looping is enabled, seamlessly wraps at `loop_end_sample` -> `loop_start_sample`.
 * Returns number of frames decoded (>= 0), or 0 at EOF (when non-looping).
 */
uint32_t vcri_adx_read_pcm16(VcriAdx *adx, int16_t *out_pcm, uint32_t max_frames);

/* =========================================================================
 * CRI .SFD (Sofdec MPEG-PS) Inspector & Vita Hardware MP4 Sidecar Resolver
 * ========================================================================= */

typedef struct VcriSfdInfo {
    bool     valid_mpeg_ps;
    bool     has_video;
    bool     has_audio;
    bool     has_sofdec_tag;
    uint32_t file_size;
    uint32_t width;              /* Parsed from MPEG-1/2 sequence header if found */
    uint32_t height;             /* Parsed from MPEG-1/2 sequence header if found */
    uint32_t video_packets;
    uint32_t audio_packets;
} VcriSfdInfo;

/** Inspect a CRI `.sfd` file (validates MPEG-PS pack headers, sequence header dimensions, and streams). */
VcriResult vcri_sfd_probe_file(const char *sfd_path, VcriSfdInfo *out_info);
VcriResult vcri_sfd_probe_mem(const void *data, size_t size, VcriSfdInfo *out_info);

/**
 * Resolve a pre-transcoded hardware-decodable `.mp4` sidecar for a `.sfd` cutscene path
 * (for direct hand-off to `VitaMedia` / `SceAvPlayer`). Checks `mp4_dir/<stem>.mp4` then
 * sibling `<path_no_ext>.mp4`. Returns true if an existing `.mp4` file was found.
 */
bool vcri_sfd_resolve_mp4(const char *sfd_path, const char *mp4_dir,
                          char *out_mp4_path, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* VITACRI_H */
