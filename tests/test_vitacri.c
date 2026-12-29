/* SPDX-License-Identifier: MIT */
#include <vitacri/vitacri.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static const char *get_tmp_dir(void) {
    const char *t = getenv("TMPDIR");
    if (!t || !t[0]) t = getenv("TEMP");
    if (!t || !t[0]) t = getenv("TMP");
    if (!t || !t[0]) t = "/tmp";
    return t;
}

/* Build a valid synthetic stereo looping ADX v4 stream (4 blocks = 128 frames) */
static size_t build_test_adx(uint8_t *buf, uint8_t channels, uint8_t version, bool looping) {
    memset(buf, 0, 512);
    uint16_t copyright_off = (version == 4u) ? 0x3Cu : 0x30u;
    uint32_t data_off = (uint32_t)copyright_off + 4u;
    uint32_t num_blocks = 4u;
    uint32_t total_samples = num_blocks * 32u;

    put_be16(buf + 0, 0x8000u);
    put_be16(buf + 2, copyright_off);
    buf[4] = 3u;            /* standard ADX */
    buf[5] = 18u;           /* 18-byte block => 32 samples */
    buf[6] = 4u;            /* 4-bit nibbles */
    buf[7] = channels;
    put_be32(buf + 8, 44100u);
    put_be32(buf + 12, total_samples);
    put_be16(buf + 16, 500u);
    buf[18] = version;
    buf[19] = 0u;

    if (looping) {
        if (version == 3u) {
            put_be32(buf + 0x18, 1u);
            put_be32(buf + 0x1C, 32u);
            put_be32(buf + 0x20, data_off + 18u * channels);
            put_be32(buf + 0x24, 96u);
            put_be32(buf + 0x28, data_off + 3u * 18u * channels);
        } else {
            put_be32(buf + 0x24, 1u);
            put_be32(buf + 0x28, 32u);
            put_be32(buf + 0x2C, data_off + 18u * channels);
            put_be32(buf + 0x30, 96u);
            put_be32(buf + 0x34, data_off + 3u * 18u * channels);
        }
    }
    memcpy(buf + copyright_off - 2u, "(c)CRI", 6);

    for (uint32_t b = 0; b < num_blocks; b++) {
        for (uint32_t c = 0; c < channels; c++) {
            uint8_t *blk = buf + data_off + (b * channels + c) * 18u;
            put_be16(blk, (uint16_t)(120u + b * 20u + c * 15u));
            for (uint32_t i = 0; i < 16u; i++) {
                /* Alternating +3 / -3 nibbles (0x3, 0xD) for non-zero AC waveform */
                blk[2u + i] = (c == 0u) ? 0x3Du : 0x5Bu;
            }
        }
    }
    return data_off + num_blocks * channels * 18u;
}

int main(void) {
    /* 1. Stereo looping ADX v4 in memory */
    uint8_t adx_buf[512];
    size_t adx_len = build_test_adx(adx_buf, 2u, 4u, true);

    VcriResult err = VCRI_OK;
    VcriAdx *adx = vcri_adx_open_mem(adx_buf, adx_len, &err);
    assert(adx != NULL && err == VCRI_OK);
    const VcriAdxInfo *info = vcri_adx_get_info(adx);
    assert(info->channels == 2u && info->sample_rate == 44100u && info->total_samples == 128u);
    assert(info->loop_enabled && info->loop_start_sample == 32u && info->loop_end_sample == 96u);

    /* Read 160 frames (crosses loop_end=96 -> wraps to 32 -> reaches 96 -> wraps to 32) */
    int16_t pcm[160 * 2];
    uint32_t got = vcri_adx_read_pcm16(adx, pcm, 160u);
    assert(got == 160u);
    assert(vcri_adx_tell_sample(adx) == 32u);
    /* Verify non-silent decoded signal on both L and R channels */
    int64_t energy_l = 0, energy_r = 0;
    for (uint32_t i = 0; i < got; i++) {
        energy_l += (int64_t)pcm[i * 2] * (int64_t)pcm[i * 2];
        energy_r += (int64_t)pcm[i * 2 + 1] * (int64_t)pcm[i * 2 + 1];
    }
    assert(energy_l > 10000 && energy_r > 10000);

    /* Disable looping, seek to 100, read to EOF (28 remaining frames) */
    vcri_adx_set_looping(adx, false);
    assert(vcri_adx_seek_sample(adx, 100u) == VCRI_OK);
    assert(vcri_adx_read_pcm16(adx, pcm, 64u) == 28u);
    assert(vcri_adx_read_pcm16(adx, pcm, 64u) == 0u);
    vcri_adx_close(adx);

    /* 1b. ADX Type 4 (exponential scale: scale = 1 << (12 - shift)) */
    {
        uint8_t adx4[256];
        memset(adx4, 0, sizeof(adx4));
        uint16_t coff = 0x30u;
        uint32_t doff = coff + 4u;
        put_be16(adx4 + 0, 0x8000u);
        put_be16(adx4 + 2, coff);
        adx4[4] = 4u;  /* Type 4 exponential scale */
        adx4[5] = 18u;
        adx4[6] = 4u;
        adx4[7] = 1u;
        put_be32(adx4 + 8, 44100u);
        put_be32(adx4 + 12, 64u);
        put_be16(adx4 + 16, 0u); /* cutoff=0 => coefs=0 -> exact direct nib*scale output! */
        adx4[18] = 4u;
        /* Block 0: shift=10 -> scale = 1 << (12-10) = 4, nibbles +1, -1 */
        put_be16(adx4 + doff, 10u);
        adx4[doff + 2] = 0x1Fu;
        /* Block 1: shift=13 (> 12) -> scale = 0 */
        put_be16(adx4 + doff + 18u, 13u);
        adx4[doff + 18u + 2] = 0x77u;

        VcriAdx *a4 = vcri_adx_open_mem(adx4, doff + 36u, &err);
        assert(a4 != NULL && err == VCRI_OK);
        int16_t p4[64];
        assert(vcri_adx_read_pcm16(a4, p4, 32u) == 32u);
        assert(p4[0] == 4);
        assert(vcri_adx_seek_sample(a4, 32u) == VCRI_OK);
        assert(vcri_adx_read_pcm16(a4, p4, 32u) == 32u);
        assert(p4[0] == 0 && p4[1] == 0);
        vcri_adx_close(a4);

        /* Truncated ADX: header claims 64 samples (2 blocks) but buffer only has 1 block */
        VcriAdx *atrunc = vcri_adx_open_mem(adx4, doff + 18u, &err);
        assert(atrunc != NULL && err == VCRI_OK);
        assert(vcri_adx_read_pcm16(atrunc, p4, 64u) == 32u);
        assert(vcri_adx_read_pcm16(atrunc, p4, 64u) == 0u);
        vcri_adx_close(atrunc);
    }

    /* 2. Pack mono ADX v3 + text blob into an AFS v1 archive with filename directory table */
    uint8_t adx_mono[512];
    size_t mono_len = build_test_adx(adx_mono, 1u, 3u, false);
    const char note[] = "BILLY_HATCHER_AFS_ENTRY";

    uint8_t afs_img[2048];
    memset(afs_img, 0, sizeof(afs_img));
    memcpy(afs_img, "AFS\0", 4);
    put_le32(afs_img + 4, 2u);
    /* Entry 0 @ 0x80 */
    put_le32(afs_img + 8,  0x80u);
    put_le32(afs_img + 12, (uint32_t)mono_len);
    /* Entry 1 @ 0x300 */
    put_le32(afs_img + 16, 0x300u);
    put_le32(afs_img + 20, (uint32_t)sizeof(note));
    /* Filename table @ 0x400 (2 * 48 bytes) */
    put_le32(afs_img + 24, 0x400u);
    put_le32(afs_img + 28, 96u);

    memcpy(afs_img + 0x80, adx_mono, mono_len);
    memcpy(afs_img + 0x300, note, sizeof(note));
    strcpy((char *)(afs_img + 0x400), "stage01.adx");
    strcpy((char *)(afs_img + 0x400 + 48), "credits.txt");

    VcriAfs *afs = vcri_afs_open_mem(afs_img, sizeof(afs_img), &err);
    assert(afs != NULL && err == VCRI_OK);
    assert(vcri_afs_count(afs) == 2u);
    assert(vcri_afs_find(afs, "STAGE01.ADX") == 0);
    assert(vcri_afs_find(afs, "credits.txt") == 1);

    char txt[64] = {0};
    assert(vcri_afs_read(afs, 1u, txt, (uint32_t)sizeof(note), 0u) == (int32_t)sizeof(note));
    assert(strcmp(txt, note) == 0);

    /* Stream ADX directly out of AFS entry 0 */
    VcriAdx *afs_adx = vcri_adx_open_afs(afs, 0u, &err);
    assert(afs_adx != NULL && err == VCRI_OK);
    int16_t mono_pcm[128];
    assert(vcri_adx_read_pcm16(afs_adx, mono_pcm, 128u) == 128u);
    vcri_adx_close(afs_adx);
    /* 2b. Buffered ADX file read spanning multiple 16 KiB read-ahead refills (>20 KiB file) */
    {
        uint32_t num_blocks = 600u; /* 600 * 2ch * 18B = 21,600 bytes (> 16 KiB read-ahead buffer) */
        uint16_t coff = 0x3Cu;
        uint32_t doff = (uint32_t)coff + 4u;
        size_t big_sz = doff + (size_t)num_blocks * 2u * 18u;
        uint8_t *big = (uint8_t *)calloc(1, big_sz);
        assert(big != NULL);
        put_be16(big + 0, 0x8000u);
        put_be16(big + 2, coff);
        big[4] = 3u; big[5] = 18u; big[6] = 4u; big[7] = 2u;
        put_be32(big + 8, 44100u);
        put_be32(big + 12, num_blocks * 32u);
        put_be16(big + 16, 500u);
        big[18] = 4u;
        memcpy(big + coff - 2u, "(c)CRI", 6);
        for (uint32_t b = 0; b < num_blocks; b++) {
            for (uint32_t c = 0; c < 2u; c++) {
                uint8_t *blk = big + doff + (size_t)(b * 2u + c) * 18u;
                put_be16(blk, (uint16_t)(50u + (b & 63u) + c * 10u));
                for (uint32_t i = 0; i < 16u; i++) blk[2u + i] = (uint8_t)(((b + i) & 1u) ? 0x3Du : 0x5Bu);
            }
        }
        const char *tmp = get_tmp_dir();
        char adx_path[256];
        snprintf(adx_path, sizeof(adx_path), "%s/test_vitacri_big.adx", tmp);
        FILE *fp = fopen(adx_path, "wb");
        assert(fp != NULL && fwrite(big, 1, big_sz, fp) == big_sz);
        fclose(fp);

        VcriAdx *amem  = vcri_adx_open_mem(big, big_sz, &err);
        VcriAdx *afile = vcri_adx_open_file(adx_path, &err);
        assert(amem != NULL && afile != NULL);

        int16_t pm[137 * 2], pf[137 * 2];
        uint32_t total_got = 0u;
        while (total_got < num_blocks * 32u) {
            uint32_t gm = vcri_adx_read_pcm16(amem, pm, 137u);
            uint32_t gf = vcri_adx_read_pcm16(afile, pf, 137u);
            assert(gm == gf && gm > 0u);
            assert(memcmp(pm, pf, (size_t)gm * 2u * sizeof(int16_t)) == 0);
            total_got += gm;
        }
        assert(total_got == num_blocks * 32u);
        /* Seek backward across read-ahead window and verify exact match */
        assert(vcri_adx_seek_sample(amem, 1234u) == VCRI_OK);
        assert(vcri_adx_seek_sample(afile, 1234u) == VCRI_OK);
        assert(vcri_adx_read_pcm16(amem, pm, 100u) == 100u);
        assert(vcri_adx_read_pcm16(afile, pf, 100u) == 100u);
        assert(memcmp(pm, pf, 100u * 2u * sizeof(int16_t)) == 0);

        vcri_adx_close(amem);
        vcri_adx_close(afile);
        remove(adx_path);
        free(big);
    }

    assert(vcri_afs_find(afs, "nonexistent.bin") == -1);
    vcri_afs_close(afs);

    /* 3. Synthetic SFD MPEG-PS probe + MP4 sidecar resolver */
    uint8_t sfd_buf[64];
    memset(sfd_buf, 0, sizeof(sfd_buf));
    /* Pack start code 00 00 01 BA */
    sfd_buf[0] = 0x00; sfd_buf[1] = 0x00; sfd_buf[2] = 0x01; sfd_buf[3] = 0xBA;
    /* Video PES 00 00 01 E0 */
    sfd_buf[8] = 0x00; sfd_buf[9] = 0x00; sfd_buf[10] = 0x01; sfd_buf[11] = 0xE0;
    /* Sequence header 00 00 01 B3, 640x480 => 0x280, 0x1E0 => 28 01 E0 */
    sfd_buf[16] = 0x00; sfd_buf[17] = 0x00; sfd_buf[18] = 0x01; sfd_buf[19] = 0xB3;
    sfd_buf[20] = 0x28; sfd_buf[21] = 0x01; sfd_buf[22] = 0xE0;
    /* Audio PES 00 00 01 C0 + Sofdec tag */
    sfd_buf[28] = 0x00; sfd_buf[29] = 0x00; sfd_buf[30] = 0x01; sfd_buf[31] = 0xC0;
    memcpy(sfd_buf + 40, "Sofdec", 6);

    VcriSfdInfo sinfo;
    assert(vcri_sfd_probe_mem(sfd_buf, sizeof(sfd_buf), &sinfo) == VCRI_OK);
    assert(sinfo.valid_mpeg_ps && sinfo.has_video && sinfo.has_audio && sinfo.has_sofdec_tag);
    assert(sinfo.width == 640u && sinfo.height == 480u);

    const char *tmp = get_tmp_dir();
    char mp4_path[256];
    snprintf(mp4_path, sizeof(mp4_path), "%s/test_intro.mp4", tmp);
    FILE *mp4_dummy = fopen(mp4_path, "wb");
    assert(mp4_dummy != NULL);
    fwrite("ftyp", 1, 4, mp4_dummy);
    fclose(mp4_dummy);
    char resolved[256] = {0};
    assert(vcri_sfd_resolve_mp4("movie/test_intro.sfd", tmp, resolved, sizeof(resolved)));
    assert(strcmp(resolved, mp4_path) == 0);
    /* Too-small output buffer must not truncate-match */
    char tiny[10] = {0};
    assert(!vcri_sfd_resolve_mp4("movie/test_intro.sfd", tmp, tiny, sizeof(tiny)));
    remove(mp4_path);

    printf("[PASS] test_vitacri (ADX v3/v4 mono/stereo/loop/seek, AFS v1+dir+ADX stream, SFD probe+MP4 resolver)\n");
    return 0;
}
