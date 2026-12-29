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
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#elif defined(_WIN32)
#include <windows.h>
typedef CRITICAL_SECTION VcriAfsMtx;
static bool afs_mtx_init(VcriAfsMtx *m)    { InitializeCriticalSection(m); return true; }
static void afs_mtx_destroy(VcriAfsMtx *m) { DeleteCriticalSection(m); }
static void afs_mtx_lock(VcriAfsMtx *m)    { EnterCriticalSection(m); }
static void afs_mtx_unlock(VcriAfsMtx *m)  { LeaveCriticalSection(m); }
#else
#include <pthread.h>
typedef pthread_mutex_t VcriAfsMtx;
static bool afs_mtx_init(VcriAfsMtx *m)    { return pthread_mutex_init(m, NULL) == 0; }
static void afs_mtx_destroy(VcriAfsMtx *m) { pthread_mutex_destroy(m); }
static void afs_mtx_lock(VcriAfsMtx *m)    { pthread_mutex_lock(m); }
static void afs_mtx_unlock(VcriAfsMtx *m)  { pthread_mutex_unlock(m); }
#endif

#if !defined(__vita__) || defined(VITACRI_HOST_ONLY)
static bool afs_fseek64(FILE *fp, uint64_t offset, int whence) {
#if defined(_WIN32)
    return _fseeki64(fp, (__int64)offset, whence) == 0;
#else
    return fseeko(fp, (off_t)offset, whence) == 0;
#endif
}

static int64_t afs_ftell64(FILE *fp) {
#if defined(_WIN32)
    return (int64_t)_ftelli64(fp);
#else
    return (int64_t)ftello(fp);
#endif
}
#endif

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

static uint32_t hash_name_ci(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint32_t)(unsigned char)tolower((unsigned char)*s++);
        h *= 16777619u;
    }
    return h;
}

struct VcriAfs {
    FILE          *fp;
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    SceUID         vita_fd;
#endif
    const uint8_t *mem;
    uint64_t       total_size;
    VcriAfsEntry  *entries;
    uint32_t       count;
    /* O(1) open-addressed case-insensitive hash table for vcri_afs_find */
    uint32_t      *ht_slots;
    uint32_t       ht_mask;
    uint64_t       cur_pos;
    bool           pos_valid;
#if !defined(__vita__) || defined(VITACRI_HOST_ONLY)
    VcriAfsMtx     mtx;
    bool           mtx_ok;
#endif
};

static void afs_build_name_hash(VcriAfs *afs) {
    uint32_t named = 0u;
    for (uint32_t i = 0; i < afs->count; i++) {
        if (afs->entries[i].name[0]) named++;
    }
    if (named == 0u) return;

    uint32_t cap = 16u;
    while (cap < named * 2u && cap < 0x40000000u) cap <<= 1;
    uint32_t *slots = (uint32_t *)malloc((size_t)cap * sizeof(uint32_t));
    if (!slots) return;
    for (uint32_t i = 0; i < cap; i++) slots[i] = UINT32_MAX;

    uint32_t mask = cap - 1u;
    for (uint32_t i = 0; i < afs->count; i++) {
        const char *name = afs->entries[i].name;
        if (!name[0]) continue;
        uint32_t pos = hash_name_ci(name) & mask;
        for (uint32_t probe = 0; probe < cap; probe++) {
            uint32_t cur = slots[pos];
            if (cur == UINT32_MAX) {
                slots[pos] = i;
                break;
            }
            /* Preserve first occurrence on duplicate names */
            if (strcasecmp_ascii(afs->entries[cur].name, name) == 0) {
                break;
            }
            pos = (pos + 1u) & mask;
        }
    }
    afs->ht_slots = slots;
    afs->ht_mask  = mask;
}

static bool afs_read_raw(VcriAfs *afs, uint64_t offset, void *dst, uint32_t len) {
    if (offset > afs->total_size || (uint64_t)len > afs->total_size - offset) {
        return false;
    }
    if (afs->mem) {
        memcpy(dst, afs->mem + (size_t)offset, len);
        return true;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    if (afs->vita_fd >= 0) {
        uint8_t *out = (uint8_t *)dst;
        uint32_t rem = len;
        uint64_t cur = offset;
        while (rem > 0u) {
            int got = sceIoPread(afs->vita_fd, out, rem, (SceOff)cur);
            if (got <= 0) return false;
            out += (uint32_t)got;
            cur += (uint32_t)got;
            rem -= (uint32_t)got;
        }
        return true;
    }
#else
    if (afs->fp) {
        if (afs->mtx_ok) afs_mtx_lock(&afs->mtx);
        bool ok = true;
        if (!afs->pos_valid || afs->cur_pos != offset) {
            if (!afs_fseek64(afs->fp, offset, SEEK_SET)) {
                afs->pos_valid = false;
                ok = false;
            } else {
                afs->cur_pos = offset;
                afs->pos_valid = true;
            }
        }
        if (ok) {
            if (fread(dst, 1, len, afs->fp) != len) {
                afs->pos_valid = false;
                ok = false;
            } else {
                afs->cur_pos += len;
            }
        }
        if (afs->mtx_ok) afs_mtx_unlock(&afs->mtx);
        return ok;
    }
#endif
    return false;
}

static bool afs_parse(VcriAfs *afs, VcriResult *out_err) {
    uint8_t hdr[8];
    if (!afs_read_raw(afs, 0u, hdr, 8u)) {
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
    uint64_t toc_bytes = (uint64_t)count * 8u;
    if (afs->total_size < 8u || toc_bytes > afs->total_size - 8u) {
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return false;
    }

    uint8_t *toc = (uint8_t *)malloc((size_t)toc_bytes + 8u);
    if (!toc) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return false;
    }
    uint64_t read_toc = (toc_bytes + 8u <= afs->total_size - 8u) ? (toc_bytes + 8u) : toc_bytes;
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
        uint32_t off = read_le32(toc + (size_t)i * 8u);
        uint32_t sz  = read_le32(toc + (size_t)i * 8u + 4u);
        if ((uint64_t)off > afs->total_size || (uint64_t)sz > afs->total_size - (uint64_t)off) {
            free(toc);
            if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
            return false;
        }
        afs->entries[i].index  = i;
        afs->entries[i].offset = off;
        afs->entries[i].size   = sz;
        if (off > 0u && off < first_off) first_off = off;
    }

    /* Optional filename directory table pointer sits either immediately after the TOC
     * (at 8 + count*8) or at first_off - 8 in some v1 archives. */
    uint64_t fn_need = (uint64_t)count * 48u;
    uint32_t fn_off = 0u, fn_len = 0u;
    if (read_toc == toc_bytes + 8u) {
        fn_off = read_le32(toc + (size_t)toc_bytes);
        fn_len = read_le32(toc + (size_t)toc_bytes + 4u);
    }
    if ((fn_off == 0u || (uint64_t)fn_len < fn_need) &&
        first_off >= 16u && (uint64_t)first_off <= afs->total_size) {
        uint8_t tail_ptr[8];
        if (afs_read_raw(afs, (uint64_t)first_off - 8u, tail_ptr, 8u)) {
            uint32_t alt_off = read_le32(tail_ptr);
            uint32_t alt_len = read_le32(tail_ptr + 4u);
            if (alt_off > 0u &&
                (uint64_t)alt_len >= fn_need &&
                (uint64_t)alt_off <= afs->total_size &&
                (uint64_t)alt_len <= afs->total_size - (uint64_t)alt_off) {
                fn_off = alt_off;
                fn_len = alt_len;
            }
        }
    }
    free(toc);

    if (fn_off > 0u &&
        (uint64_t)fn_len >= fn_need &&
        (uint64_t)fn_off <= afs->total_size &&
        fn_need <= afs->total_size - (uint64_t)fn_off) {
        /* Bulk read entire filename directory table in 1 read (up to 65536 * 48 = 3 MiB) */
        uint8_t *fntab = (uint8_t *)malloc((size_t)fn_need);
        if (fntab) {
            if (afs_read_raw(afs, (uint64_t)fn_off, fntab, (uint32_t)fn_need)) {
                for (uint32_t i = 0; i < count; i++) {
                    const uint8_t *rec = fntab + (size_t)i * 48u;
                    memcpy(afs->entries[i].name, rec, 32u);
                    afs->entries[i].name[32] = '\0';
                    afs->entries[i].year   = read_le16(rec + 32u);
                    afs->entries[i].month  = read_le16(rec + 34u);
                    afs->entries[i].day    = read_le16(rec + 36u);
                    afs->entries[i].hour   = read_le16(rec + 38u);
                    afs->entries[i].minute = read_le16(rec + 40u);
                    afs->entries[i].second = read_le16(rec + 42u);
                }
                afs_build_name_hash(afs);
            }
            free(fntab);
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

    VcriAfs *afs = (VcriAfs *)calloc(1, sizeof(VcriAfs));
    if (!afs) {
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    /* Always use native SceUID + stateless sceIoPread on Vita (no FILE*, no afs->mtx!) */
    afs->vita_fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (afs->vita_fd < 0) {
        free(afs);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    SceOff fsz = sceIoLseek(afs->vita_fd, 0, SCE_SEEK_END);
    if (fsz < 8) {
        vcri_afs_close(afs);
        if (out_err) *out_err = (fsz < 0) ? VCRI_ERR_IO : VCRI_ERR_BAD_FORMAT;
        return NULL;
    }
    afs->total_size = (uint64_t)fsz;
    if (!afs_parse(afs, out_err)) {
        vcri_afs_close(afs);
        return NULL;
    }
    return afs;
#else
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        free(afs);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    setvbuf(fp, NULL, _IOFBF, 32768);
    if (!afs_fseek64(fp, 0u, SEEK_END)) {
        fclose(fp);
        free(afs);
        if (out_err) *out_err = VCRI_ERR_IO;
        return NULL;
    }
    int64_t fsz = afs_ftell64(fp);
    if (fsz < 8) {
        fclose(fp);
        free(afs);
        if (out_err) *out_err = VCRI_ERR_BAD_FORMAT;
        return NULL;
    }
    rewind(fp);

    afs->fp = fp;
    afs->total_size = (uint64_t)fsz;
    afs->cur_pos = 0u;
    afs->pos_valid = true;
    afs->mtx_ok = afs_mtx_init(&afs->mtx);
    if (!afs->mtx_ok) {
        vcri_afs_close(afs);
        if (out_err) *out_err = VCRI_ERR_NO_MEM;
        return NULL;
    }
    if (!afs_parse(afs, out_err)) {
        vcri_afs_close(afs);
        return NULL;
    }
    return afs;
#endif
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
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    afs->vita_fd = -1;
#endif
    afs->mem = (const uint8_t *)data;
    afs->total_size = (uint64_t)size;
    if (!afs_parse(afs, out_err)) {
        vcri_afs_close(afs);
        return NULL;
    }
    return afs;
}

void vcri_afs_close(VcriAfs *afs) {
    if (!afs) return;
#if defined(__vita__) && !defined(VITACRI_HOST_ONLY)
    if (afs->vita_fd >= 0) sceIoClose(afs->vita_fd);
#endif
    if (afs->fp) fclose(afs->fp);
#if !defined(__vita__) || defined(VITACRI_HOST_ONLY)
    if (afs->mtx_ok) afs_mtx_destroy(&afs->mtx);
#endif
    free(afs->ht_slots);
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
    if (afs->ht_slots) {
        uint32_t mask = afs->ht_mask;
        uint32_t pos = hash_name_ci(name) & mask;
        for (uint32_t probe = 0; probe <= mask; probe++) {
            uint32_t idx = afs->ht_slots[pos];
            if (idx == UINT32_MAX) return -1;
            if (strcasecmp_ascii(afs->entries[idx].name, name) == 0) {
                return (int32_t)idx;
            }
            pos = (pos + 1u) & mask;
        }
        return -1;
    }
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
    if (length > (uint32_t)INT32_MAX) length = (uint32_t)INT32_MAX;
    if (length == 0u) return 0;
    if (!afs_read_raw(afs, (uint64_t)e->offset + (uint64_t)offset, dst, length)) return VCRI_ERR_IO;
    return (int32_t)length;
}
