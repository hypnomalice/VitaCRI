/* SPDX-License-Identifier: MIT */
#include <vitacri/vitacri.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int strcasecmp_ascii(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

struct VcriAfs {
    FILE         *fp;
    const uint8_t *mem;
    size_t        total_size;
    VcriAfsEntry *entries;
    uint32_t      count;
};

static bool afs_read_raw(const VcriAfs *afs, uint32_t offset, void *dst, uint32_t len) {
    if ((size_t)offset > afs->total_size || (size_t)len > afs->total_size - (size_t)offset) {
        return false;
    }
    if (afs->mem) {
        memcpy(dst, afs->mem + offset, len);
        return true;
    }
    if (afs->fp) {
        if (fseek(afs->fp, (long)offset, SEEK_SET) != 0) return false;
        return fread(dst, 1, len, afs->fp) == len;
    }
    return false;
}

static bool afs_parse(VcriAfs *afs, VcriResult *out_err) {
    uint8_t hdr[8];
    if (!afs_read_raw(afs, 0, hdr, 8)) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }
    /* AFS v1 = "AFS\0", AFS v2 = "AFS " */
    if (hdr[0] != 'A' || hdr[1] != 'F' || hdr[2] != 'S' || (hdr[3] != 0x00 && hdr[3] != ' ')) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    uint32_t count = read_le32(hdr + 4);
    if (count == 0u || count > 65536u) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }
    size_t toc_bytes = (size_t)count * 8u;
    if (8u + toc_bytes > afs->total_size) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    uint8_t *toc = (uint8_t *)malloc(toc_bytes + 8u);
    if (!toc) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return false;
    }
    size_t read_toc = (8u + toc_bytes + 8u <= afs->total_size) ? (toc_bytes + 8u) : toc_bytes;
    if (!afs_read_raw(afs, 8u, toc, (uint32_t)read_toc)) {
        free(toc);
        if (out_err) *out_err = VCRI_ERR_IO;
        return false;
    }

    afs->entries = (VcriAfsEntry *)calloc(count, sizeof(VcriAfsEntry));
    if (!afs->entries) {
        free(toc);
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return false;
    }
    afs->count = count;

    uint32_t first_off = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = read_le32(toc + i * 8u);
        uint32_t sz  = read_le32(toc + i * 8u + 4u);
        afs->entries[i].index = i;
        afs->entries[i].offset = off;
        afs->entries[i].size = sz;
        if (off > 0u && off < first_off) first_off = off;
    }

    /* Optional filename directory table pointer sits either immediately after the TOC
     * (at 8 + count*8) or at first_off - 8 in some v1 archives. */
    uint32_t fn_off = 0, fn_len = 0;
    if (read_toc == toc_bytes + 8u) {
        fn_off = read_le32(toc + toc_bytes);
        fn_len = read_le32(toc + toc_bytes + 4u);
    }
    if ((fn_off == 0u || fn_len < count * 48u) && first_off >= 16u && first_off <= afs->total_size) {
        uint8_t tail_ptr[8];
        if (afs_read_raw(afs, first_off - 8u, tail_ptr, 8u)) {
            uint32_t alt_off = read_le32(tail_ptr);
            uint32_t alt_len = read_le32(tail_ptr + 4u);
            if (alt_off > 0u && alt_len >= count * 48u && (size_t)alt_off + (size_t)alt_len <= afs->total_size) {
                fn_off = alt_off;
                fn_len = alt_len;
            }
        }
    }
    free(toc);

    if (fn_off > 0u && fn_len >= count * 48u && (size_t)fn_off + (size_t)count * 48u <= afs->total_size) {
        uint8_t rec[48];
        for (uint32_t i = 0; i < count; i++) {
            if (!afs_read_raw(afs, fn_off + i * 48u, rec, 48u)) break;
            memcpy(afs->entries[i].name, rec, 32u);
            afs->entries[i].name[32] = '\0';
            afs->entries[i].year   = read_le16(rec + 32u);
            afs->entries[i].month  = read_le16(rec + 34u);
            afs->entries[i].day    = read_le16(rec + 36u);
            afs->entries[i].hour   = read_le16(rec + 38u);
            afs->entries[i].minute = read_le16(rec + 40u);
            afs->entries[i].second = read_le16(rec + 42u);
        }
    }
    return true;
}

VcriAfs *vcri_afs_open_file(const char *path, VcriResult *out_err) {
    if (out_err) *out_err = VCRI_OK;
    if (!path || !path[0]) {
        if (out_err) *out_err = VCRI_ERR_INVALID_ARG;
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    long fsz = ftell(fp);
    if (fsz < 8) {
        fclose(fp);
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return NULL;
    }
    rewind(fp);

    VcriAfs *afs = (VcriAfs *)calloc(1, sizeof(VcriAfs));
    if (!afs) {
        fclose(fp);
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
    afs->fp = fp;
    afs->total_size = (size_t)fsz;
    if (!afs_parse(afs, out_err)) {
        vcri_afs_close(afs);
        return NULL;
    }
    return afs;
}

VcriAfs *vcri_afs_open_mem(const void *data, size_t size, VcriResult *out_err) {
    if (out_err) *out_err = VCRI_OK;
    if (!data || size < 8u) {
        if (out_err) *out_err = VCRI_ERR_INVALID_ARG;
        return NULL;
    }
    VcriAfs *afs = (VcriAfs *)calloc(1, sizeof(VcriAfs));
    if (!afs) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
    afs->mem = (const uint8_t *)data;
    afs->total_size = size;
    if (!afs_parse(afs, out_err)) {
        vcri_afs_close(afs);
        return NULL;
    }
    return afs;
}

void vcri_afs_close(VcriAfs *afs) {
    if (!afs) return;
    if (afs->fp) fclose(afs->fp);
    free(afs->entries);
    free(afs);
}

uint32_t vcri_afs_count(const VcriAfs *afs) {
    return afs ? afs->count : 0u;
}

VcriResult vcri_afs_stat(const VcriAfs *afs, uint32_t index, VcriAfsEntry *out_entry) {
    if (!afs || !out_entry) return VCRI_ERR_INVALID_ARG;
    if (index >= afs->count) return VCRI_ERR_OUT_OF_RANGE;
    *out_entry = afs->entries[index];
    return VCRI_OK;
}

int32_t vcri_afs_find(const VcriAfs *afs, const char *name) {
    if (!afs || !name || !name[0]) return -1;
    for (uint32_t i = 0; i < afs->count; i++) {
        if (afs->entries[i].name[0] && strcasecmp_ascii(afs->entries[i].name, name) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

int32_t vcri_afs_read(VcriAfs *afs, uint32_t index, void *dst, uint32_t length, uint32_t offset) {
    if (!afs || !dst) return VCRI_ERR_INVALID_ARG;
    if (index >= afs->count) return VCRI_ERR_OUT_OF_RANGE;
    const VcriAfsEntry *e = &afs->entries[index];
    if (offset >= e->size) return 0;
    if (length > e->size - offset) length = e->size - offset;
    if (length == 0u) return 0;
    if (!afs_read_raw(afs, e->offset + offset, dst, length)) return VCRI_ERR_IO;
    return (int32_t)length;
}
