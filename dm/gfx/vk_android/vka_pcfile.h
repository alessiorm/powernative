// The pipeline cache file and its stamp on disk (vka_pso.c pc_open_once and save_now), free of Vulkan so dm/host/tests/t_android_pcfile.c drives the same code. A save does
// not wait for the storage (no fsync: on a microSD card it took seconds, docs/reference/rendering.md "A pipeline cache replacement can lose its contents after power
// loss"), so what is read is checked instead. The stamp <cache>.lib (vka_pckeep.h) also names the cache files it belongs to:
//   <library id, 16 hex digits>
//   keep 1 dead <stale shaders> shaders <n> blobs <b>
//   <key> <entry hash>                (n lines)
//   blob <size> <hash, 16 hex digits> (b lines, 1 or 2: the file this save writes, then the good one it replaces)
//   end <hash of the text before this line, 16 hex digits>
// An older host reads the first n + 2 lines and ignores the rest. The stamp is written before the cache and names the old file too, so a process that ends between the two
// renames leaves a pair that matches; any other mix (a file cut, zeroed or of another save after a power loss) does not match and is not read
#ifndef VKA_PCFILE_H
#define VKA_PCFILE_H
#include "vka_pckeep.h"
#include "vka_psogate.h"

enum {
    VKA_PCF_OK,        // the stamp names this file
    VKA_PCF_LEGACY,    // a complete stamp of an older host, which names no file: read as that host did
    VKA_PCF_NONE,      // no stamp
    VKA_PCF_DAMAGED,   // neither form is complete
    VKA_PCF_SIZE,      // no file of this size in it
    VKA_PCF_HASH,      // one of this size, with other contents
};
static inline int vka_pcf_reads(int c) { return c == VKA_PCF_OK || c == VKA_PCF_LEGACY; }
static inline const char *vka_pcf_why(int c) {
    return c == VKA_PCF_DAMAGED ? "its stamp is damaged" : c == VKA_PCF_SIZE ? "its size is not the one its stamp names" : c == VKA_PCF_HASH ? "its contents are not the ones its stamp names" : "";
}

// Strict readers over [*p, e): 1 and *p moved past what was read, else 0
static inline int vka_pcf_hex_(const char **p, const char *e, uint64_t *v) {   // 16 lowercase hex digits
    if (e - *p < 16) return 0;
    uint64_t x = 0;
    for (int i = 0; i < 16; i++) { char c = (*p)[i]; int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; if (d < 0) return 0; x = x << 4 | (uint64_t)d; }
    *p += 16; *v = x; return 1;
}
static inline int vka_pcf_dec_(const char **p, const char *e, uint64_t *v) {
    const char *q = *p; uint64_t x = 0;
    for (; q < e && *q >= '0' && *q <= '9' && q - *p < 19; q++) x = x * 10 + (uint64_t)(*q - '0');
    if (q == *p) return 0;
    *p = q; *v = x; return 1;
}
static inline int vka_pcf_lit_(const char **p, const char *e, const char *s) { size_t n = strlen(s); if ((size_t)(e - *p) < n || memcmp(*p, s, n)) return 0; *p += n; return 1; }

// What the stamp t (n bytes) says of a cache file of `size` bytes with hash `hash`
static inline int vka_pcf_check(const char *t, size_t n, uint64_t size, uint64_t hash) {
    if (!t || !n) return VKA_PCF_NONE;
    const char *p = t, *e = t + n; uint64_t v, h, dead, cnt, blobs;
    if (!vka_pcf_hex_(&p, e, &v) || !vka_pcf_lit_(&p, e, "\n")) return VKA_PCF_DAMAGED;
    if (p == e) return VKA_PCF_LEGACY;   // the library alone, the oldest form
    if (!vka_pcf_lit_(&p, e, "keep 1 dead ") || !vka_pcf_dec_(&p, e, &dead) || !vka_pcf_lit_(&p, e, " shaders ") || !vka_pcf_dec_(&p, e, &cnt)) return VKA_PCF_DAMAGED;
    int legacy = vka_pcf_lit_(&p, e, "\n");
    if (!legacy && (!vka_pcf_lit_(&p, e, " blobs ") || !vka_pcf_dec_(&p, e, &blobs) || !vka_pcf_lit_(&p, e, "\n") || blobs < 1 || blobs > 2)) return VKA_PCF_DAMAGED;
    for (uint64_t i = 0; i < cnt; i++)
        if (!vka_pcf_hex_(&p, e, &v) || !vka_pcf_lit_(&p, e, " ") || !vka_pcf_hex_(&p, e, &h) || !vka_pcf_lit_(&p, e, "\n")) return VKA_PCF_DAMAGED;
    if (legacy) return p == e ? VKA_PCF_LEGACY : VKA_PCF_DAMAGED;
    int res = VKA_PCF_SIZE;
    for (uint64_t i = 0; i < blobs; i++) {
        if (!vka_pcf_lit_(&p, e, "blob ") || !vka_pcf_dec_(&p, e, &v) || !vka_pcf_lit_(&p, e, " ") || !vka_pcf_hex_(&p, e, &h) || !vka_pcf_lit_(&p, e, "\n")) return VKA_PCF_DAMAGED;
        if (v == size && res != VKA_PCF_OK) res = h == hash ? VKA_PCF_OK : VKA_PCF_HASH;
    }
    size_t body = (size_t)(p - t);
    if (!vka_pcf_lit_(&p, e, "end ") || !vka_pcf_hex_(&p, e, &h) || !vka_pcf_lit_(&p, e, "\n") || p != e || h != vkpg_hash64(t, body)) return VKA_PCF_DAMAGED;
    return res;
}

// vka_pck_format's text (len bytes) with the files it belongs to: size / hash, and the kept one when it is valid. malloc'd; *out its length
static inline char *vka_pcf_seal(const char *list, size_t len, uint64_t size, uint64_t hash, const vkpg_pcache_stamp *kept, size_t *out) {
    const char *l1 = list ? memchr(list, '\n', len) : NULL, *l2 = l1 ? memchr(l1 + 1, '\n', len - (size_t)(l1 + 1 - list)) : NULL;
    if (!l2) return NULL;
    int two = kept && kept->valid;
    size_t cap = len + 192, at = (size_t)(l2 - list); char *t = malloc(cap); if (!t) return NULL;
    memcpy(t, list, at); size_t o = at;
    o += (size_t)snprintf(t + o, cap - o, " blobs %d", two ? 2 : 1);
    memcpy(t + o, l2, len - at); o += len - at;
    o += (size_t)snprintf(t + o, cap - o, "blob %llu %016llx\n", (unsigned long long)size, (unsigned long long)hash);
    if (two) o += (size_t)snprintf(t + o, cap - o, "blob %llu %016llx\n", (unsigned long long)kept->size, (unsigned long long)kept->hash);
    o += (size_t)snprintf(t + o, cap - o, "end %016llx\n", (unsigned long long)vkpg_hash64(t, o));
    *out = o; return t;
}

// What this run knows of the files on disk. kept: the cache file it read and the driver took, or the last one it wrote; not valid after a file was refused, so no stamp ever
// names a refused one. unchecked: the stamp there was not checked against a file (an older host's, which would vouch for any, or one whose
// cache file is gone)
// pace: the cache data is written so (NULL: at once); set for each save
typedef struct { const char *path; vkpg_pcache_stamp kept; vkpg_lib_stamp lib; int unchecked; const vkpg_pace *pace; } vka_pcf_disk;

enum { VKA_PCF_WROTE = 1, VKA_PCF_WROTE_STAMP = 2, VKA_PCF_UNCHANGED = 4, VKA_PCF_FAILED = 8 };   // vka_pcf_save's result bits
// One save: the stamp (list: vka_pck_format's text), then the cache data unless it is the file already there (always: also then). dev: data's size, device and hash.
// sync waits for the storage; without a list nothing could check the file later, and an older host's stamp would accept any file, so those saves (list NULL, unchecked) wait too
static inline int vka_pcf_save(vka_pcf_disk *d, const char *list, size_t len, const void *data, const vkpg_pcache_stamp *dev, int always, int sync, vkpg_write_ns *t) {
    char sp[1100], st[1200], bt[1100]; snprintf(sp, sizeof sp, "%s.lib", d->path); snprintf(st, sizeof st, "%s.lib.tmp", d->path); snprintf(bt, sizeof bt, "%s.tmp", d->path);
    int same = vkpg_pcache_unchanged(&d->kept, dev->size, dev->vendor, dev->device, dev->uuid, dev->hash), res = 0;
    size_t n = 0; char *txt = vka_pcf_seal(list, len, dev->size, dev->hash, same ? NULL : &d->kept, &n);
    if (!txt || d->unchecked) sync = 1;
    int named = txt != NULL, s = named ? vkpg_lib_sync(&d->lib, sp, st, txt, n, sync, t) : 0;
    free(txt);
    if (s < 0) return VKA_PCF_FAILED;   // the pair on disk still matches: it stays, and the next save tries again
    if (named) d->unchecked = 0;         // the stamp there is ours now, also when the cache is not written below: later saves need no sync
    if (s > 0) res |= VKA_PCF_WROTE_STAMP;
    if (same && !always) return res | VKA_PCF_UNCHANGED;
    if (!vkpg_write_paced(d->path, bt, data, dev->size, sync, d->pace, t)) return res | VKA_PCF_FAILED;   // the stamp names the kept file too
    if (!named) vkpg_lib_sync(&d->lib, sp, st, NULL, 0, 0, t);   // the old stamp does not name the new file: removed, but only now, so a save that fails before leaves the pair as it was
    d->kept = *dev; d->unchecked = 0;
    return res | VKA_PCF_WROTE;
}
#endif
