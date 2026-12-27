/* SPDX-License-Identifier: MIT */
/* Optional header-only bridge feeding a VitaCRI ADX stream directly into a VitaAudio Core-2 SPSC stream. */
#ifndef VITACRI_VAUDIO_H
#define VITACRI_VAUDIO_H

#include "vitacri.h"
#include <vitaaudio/vitaaudio.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Convenience helper: create a VitaAudio stream sized and configured to match
 * the ADX stream's sample rate and channel count (1 = mono, 2 = stereo).
 */
static inline VaudStream *vcri_adx_create_vaud_stream(const VcriAdx *adx, uint32_t ring_frames) {
    if (!adx) return NULL;
    const VcriAdxInfo *info = vcri_adx_get_info(adx);
    if (!info || info->sample_rate == 0u || (info->channels != 1u && info->channels != 2u)) {
        return NULL;
    }
    return vaud_stream_create(info->sample_rate, info->channels, ring_frames);
}

/**
 * Pump up to `max_frames` decoded ADX PCM16 frames into a `VitaAudio` stream handle.
 * `stream` must have been created with `channels == info->channels` (e.g. via
 * `vcri_adx_create_vaud_stream()`). Returns the number of frames pushed.
 */
static inline uint32_t vcri_adx_pump_vitaaudio(VcriAdx *adx, VaudStream *stream, uint32_t max_frames) {
    if (!adx || !stream || max_frames == 0u) return 0u;
    const VcriAdxInfo *info = vcri_adx_get_info(adx);
    if (!info || (info->channels != 1u && info->channels != 2u)) return 0u;

    int16_t tmp[1024]; /* up to 512 stereo (or 1024 mono) frames per chunk */
    uint32_t total_written = 0u;

    while (total_written < max_frames) {
        uint32_t avail = vaud_stream_free_frames(stream);
        if (avail == 0u) break;

        uint32_t want = max_frames - total_written;
        if (want > avail) want = avail;
        if (want > 512u) want = 512u;

        uint32_t got = vcri_adx_read_pcm16(adx, tmp, want);
        if (got == 0u) break;

        uint32_t pushed = vaud_stream_push_s16(stream, tmp, got);
        total_written += pushed;
        if (pushed < got) break;
    }
    return total_written;
}

#ifdef __cplusplus
}
#endif

#endif /* VITACRI_VAUDIO_H */
