/* SPDX-License-Identifier: MIT */
/* VitaCRI quickstart: open an AFS music pack, stream a looping ADX track, and resolve SFD->MP4 cutscenes. */
#include <vitacri/vitacri.h>
#include <stdio.h>

int main(void) {
    VcriResult err = VCRI_OK;
    VcriAfs *afs = vcri_afs_open_file("ux0:data/GAME/bgm.afs", &err);
    if (afs) {
        int32_t idx = vcri_afs_find(afs, "stage01.adx");
        if (idx >= 0) {
            VcriAdx *adx = vcri_adx_open_afs(afs, (uint32_t)idx, &err);
            if (adx) {
                const VcriAdxInfo *info = vcri_adx_get_info(adx);
                printf("ADX: %u Hz, %u ch, %u samples, loop=%d\n",
                       info->sample_rate, info->channels, info->total_samples, info->loop_enabled);
                int16_t pcm[512 * 2];
                uint32_t frames = vcri_adx_read_pcm16(adx, pcm, 512);
                printf("Decoded %u frames\n", frames);
                vcri_adx_close(adx);
            }
        }
        vcri_afs_close(afs);
    }

    char mp4[256];
    if (vcri_sfd_resolve_mp4("ux0:data/GAME/movie/intro.sfd", "ux0:data/GAME/mp4", mp4, sizeof(mp4))) {
        printf("Resolved Vita hardware MP4: %s\n", mp4);
    }
    return 0;
}
