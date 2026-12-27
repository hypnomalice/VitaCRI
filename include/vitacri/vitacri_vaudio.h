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
 * Pump up to `max_frames` decoded ADX PCM16 frames into a `VitaAudio` stream handle.
 * Automatically duplicates mono ADX frames into stereo if the VitaAudio stream is stereo.
 * Returns number of frames written into the VitaAudio ring buffer.
 */
static inline uint32_t vcri_adx_pump_vitaaudio(VcriAdx *adx, uint32_t vaud_stream_id, uint32_t max_frames) {
    if (!adx || max_frames == 0u) return 0u;
    const VcriAdxInfo *info = vcri_adx_get_info(adx);
    if (!info) return 0u;

    int16_t tmp[1024]; /* up to 512 stereo frames per chunk */
    uint32_t total_written = 0u;

    while (total_written < max_frames) {
        uint32_t avail = vaud_stream_available_write(vaud_stream_id);
        if (avail == 0u) break;

        uint32_t want = max_frames - total_written;
        if (want > avail) want = avail;
        if (want > 512u) want = 512u;

        uint32_t got = vcri_adx_read_pcm16(adx, tmp, want);
        if (got == 0u) break;

        if (info->channels == 1u) {
            /* Expand mono -> interleaved stereo in-place backwards */
            for (int32_t i = (int32_t)got - 1; i >= 0; i--) {
                int16_t s = tmp[i];
                tmp[i * 2]     = s;
                tmp[i * 2 + 1] = s;
            }
        }
        uint32_t pushed = vaud_stream_write(vaud_stream_id, tmp, got);
        total_written += pushed;
        if (pushed < got) break;
    }
    return total_written;
}

#ifdef __cplusplus
}
#endif

#endif /* VITACRI_VAUDIO_H */
