// nn::fs: on the real device it goes through the fsp-srv service; the host connects directly to the Mac file system. Mount name → host directory:
//   rom   → $DM_ROMFS (default $DM_ROOT/romfs, read-only; the game parses the storage blocks in it itself)
//   save  → $DM_SAVE (must be set, pointing to this run's copy of the standard save save_ref; if unset, report a failure and abort)
//   temp  → $DM_TEMP (default $DM_ROOT/run/platform/temp)
// Paths look like "rom:/data/x". FileHandle / DirectoryHandle are 8 bytes passed by value, here they store the host fd (FH_OUT) / DIR*.
// Struct layout follows the public Horizon ABI: DirectoryEntry = {char name[0x301], pad[3], s8 type, pad[3], s64 size} (0x310 bytes).
#include "hle.h"
#include "front.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdatomic.h>
#include "romfs_image.h"
#include "nup_image.h"
#include "save_sync.h"

// Every take-over in this file runs on the big host stack (hle_bigstack.c): path buffers are sized by PATH_MAX and one file open takes 6-7 KB of stack, while a game's save thread can have as little as 8 KB (Super Mario 3D World + Bowser's Fury)
#undef HLE_FORCE
#define HLE_FORCE HLE_FORCE_BIG

#define RES_PATH_NOT_FOUND 0x202u      // fs module 2, description 1
#define RES_INVALID_MOUNT_NAME 0x2F6202u // fs module 2, description 6065
#define RES_MOUNT_NAME_EXISTS 0x7802u // fs module 2, description 60
#define RES_PATH_EXISTS    0x402u      // fs module 2, description 2
#define RES_DIR_NOT_EMPTY  0x1002u     // fs module 2, description 8 (ResultDirectoryNotEmpty; Peanuts Native ddaa17800)
#define RES_RENAME_OTHER_FS 0x2F2402u    // fs module 2, description 6034
#define RES_TARGET_NOT_FOUND 0x7D402u   // fs module 2, description 1002
#define RES_INVALID_SIZE 0x2F5C02u
#define RES_EXT_SIZE_TOO_LARGE 0x2F6402u
#define RES_EXT_SIZE_INVALID 0x2F6602u
enum { MODE_READ = 1, MODE_WRITE = 2, MODE_APPEND = 4 };
enum { ENT_DIR = 0, ENT_FILE = 1 };
enum { DIRMODE_DIR = 1, DIRMODE_FILE = 2 };

typedef struct { char name[0x301]; uint8_t pad0[3]; int8_t type; uint8_t pad1[3]; int64_t size; } DirectoryEntry;
_Static_assert(sizeof(DirectoryEntry) == 0x310, "DirectoryEntry layout");

#define MAX_MOUNT 512   // Monster Hunter Rise mounts every add-on content it owns (aoc0 … : 252 licences in the folder) right after the first-boot settings: 16 ended in "mount table full"
// Save transactions (HLE audit items 1–3): on the real device a save can be rolled back as a whole before commit, and after a crash / kill a remount sees only the version from the last Commit.
// Host: at mount, the committed directory commit (= $DM_SAVE) is clonefile'd as a whole tree into the working directory <commit>.work (APFS copy-on-write, nearly zero cost), and the mount points at the working directory,
// all game reads and writes happen in the working directory; Commit = clonefile(work → <commit>.new), then renamex_np(RENAME_SWAP) swaps it atomically with commit, then the swapped-out old version is deleted.
// Killed at any moment, commit is either the old version or the new version, never half-written / a mix of old and new; the next mount discards leftover .work / .new.
// RomFS image (dm/tools/romfs_image.py): DM_ROMFS may name one image file instead of a folder. Its index is read at mount; a file handle is then an entry of the image
// (IMG_HANDLE, bit 58 set, never a valid fd), read with pread at its offset in the one descriptor kept open, and a directory lists its consecutive child entries.
// One file instead of a few hundred thousand copies to an iPhone at full speed: a folder copy of Tears of the Kingdom's 304,000 files ran the phone's file service out of open files
#define IMG_HANDLE(mi, k) ((1ull << 58) | ((uint64_t)(mi) << 32) | (uint64_t)(k))
#define IMG_H(h) (((h) >> 58) == 1)
#define IMG_M(h) ((int)(((h) >> 32) & 0x3ffffff))
#define IMG_K(h) ((uint32_t)(h))
// On Horizon a FileHandle is a pointer to the SDK's FileAccessor, a heap object, so its low bits are clear, and a game may use them: Metroid Prime 4's file device masks
// them off (handle & ~7) before ReadFile, which read image entry 7 as entry 0 (another file, then a null pointer at boot). The guest sees the host's handle shifted
// left by 4, 16-byte aligned as AArch64 heap blocks are (the image flag then lands on bit 62, as before): FH_OUT where a handle goes to the guest, FH_IN in each call that takes one
#define FH_OUT(h) ((uint64_t)(h) << 4)
// Store fd + 1 so an open on descriptor zero never yields a null guest handle.
#define FD_HANDLE(fd) ((uint64_t)(fd) + 1)
static inline int fh_fd(uint64_t h) { return h && h <= 65536 ? (int)(h - 1) : -1; }
#define FH_IN(h) ((uint64_t)(h) >> 4)
typedef struct {
    char name[32]; char dir[1024]; char overlay[4096]; char commit[1024];
    romfs_img *img;                  // non-NULL: dir is a RomFS image file
    int ro;
    int releasable;                  // add-on content and cache storage: Unmount releases the name (mount_releasable)
    int released;                    // a releasable entry after its Unmount: kept for open handles and a later mount of its target, matched by no name (mnt_is)
    _Atomic uint64_t work_gen;       // identity of the working directory behind a transaction
    int txn_root;                    // canonical mount entry for this backing transaction, or -1
    int save;                        // mounted as save data (a transaction, or its read-only fallback): Unmount frees its name (h_fs_Unmount)
    _Atomic int poison;              // failure state belongs to this backing, not to the process
    _Atomic uint64_t first_write_ns;
} mount_t;
static mount_t g_mnt[MAX_MOUNT];   // commit non-empty = transactional save mount
static int g_nmnt;
// Whether entry m is mounted under the n-byte name s; a released entry (host_unmount) is under none
static int mnt_is(const mount_t *m, const char *s, size_t n) { return n && !m->released && strlen(m->name) == n && !strncmp(m->name, s, n); }
// Never truncate a name into an alias of another mount.
static int mount_name_ok(const char *name) {
    return name && *name && strnlen(name, sizeof g_mnt[0].name) < sizeof g_mnt[0].name;
}
static int mnt_named(const mount_t *m, const char *name) { return name && mnt_is(m, name, strlen(name)); }
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_path_lock = PTHREAD_MUTEX_INITIALIZER;
static void path_unlock(pthread_mutex_t **m) { pthread_mutex_unlock(*m); }
#define PATH_LOCK() pthread_mutex_t *path_guard __attribute__((cleanup(path_unlock))) = &g_path_lock; pthread_mutex_lock(path_guard)
static uint8_t g_fmode[65536];              // fd → open mode
static uint64_t g_work_gen;   // issued with the mount lock held
static _Atomic uint64_t g_fgen[65536];
static _Atomic uint16_t g_ftxn[65536];       // fd → 1-based canonical transaction index, or 0
static _Atomic int g_save_writes;           // number of writes on the save mount (shared by the injection point and the commit log)
static pthread_once_t g_save_test_once = PTHREAD_ONCE_INIT;
static int g_save_kill_n, g_save_fail_n, g_save_fail_e;
static void save_test_init(void) {
    const char *k = getenv("DM_TEST_KILL_AT"), *f = getenv("DM_TEST_FS_FAIL");
    g_save_kill_n = k && !strncmp(k, "write:", 6) ? atoi(k + 6) : 0;
    if (f && !strncmp(f, "write:", 6)) { g_save_fail_n = atoi(f + 6); const char *c = strchr(f + 6, ':'); g_save_fail_e = c ? atoi(c + 1) : ENOSPC; }
}
static pthread_rwlock_t g_txn_lock[MAX_MOUNT];
static pthread_once_t g_txn_lock_once = PTHREAD_ONCE_INIT;
static void txn_locks_init(void) { for (int i = 0; i < MAX_MOUNT; i++) pthread_rwlock_init(&g_txn_lock[i], NULL); }
static void txn_unlock(pthread_rwlock_t **m) { if (*m) pthread_rwlock_unlock(*m); }
// Write failures are refused per transaction: on the real device save space is reserved when the save is created, overwrites cannot fail, and the game does not check the return values of WriteFile / SetFileSize either, it Commits as usual after a failure
// (after injecting a failure on the 1st write, the committed save file was 0 bytes). When a host write fails (disk full etc., really possible on iOS):
// if any save write / set-size failed between the last Commit and this Commit, this Commit is refused -- the committed version is unchanged, the working directory is discarded and re-cloned from the committed version,
// and the front end is notified (front_save_failed); the next transaction (the game's next full save rewrite) is attempted as usual and committed if it succeeds. Each backing save records its own first error.
// The same host directory can have several guest mount names, but independent
// save directories must never consume each other's failure state.
static void save_poison_txn(int txn, int e) {
    // Callers use a published, permanent mount slot. Failed fd I/O does not
    // hold the path lock, so it must not read the mutable mount count.
    if (txn < 0 || txn >= MAX_MOUNT) return;
    int z = 0;
    atomic_compare_exchange_strong(&g_mnt[txn].poison, &z, e ? e : EIO);
}
static void save_poison(int e) { // Test helper: poison the first mounted transaction.
    for (int i = 0; i < g_nmnt; i++) if (g_mnt[i].txn_root == i) { save_poison_txn(i, e); return; }
}
static int save_txn_from_path(const char *hp) {
    int best = -1;
    size_t best_n = 0, hp_n = strlen(hp);
    for (int i = 0; i < g_nmnt; i++) {
        if (g_mnt[i].txn_root != i) continue;
        size_t n = strlen(g_mnt[i].dir);
        if (n > best_n && n <= hp_n && !strncmp(hp, g_mnt[i].dir, n) && (hp[n] == '/' || !hp[n])) { best = i; best_n = n; }
    }
    return best;
}
// The default weak implementation only logs (Mac); the iOS front end provides a strong implementation of the same name that shows a native alert. Called on the game thread, the front end switches to the main thread itself
__attribute__((weak)) void front_save_failed(int err) { LOG("front_save_failed(errno=%d): no front end attached (default weak implementation)", err); }
// DM_FSLOG=<file>: each ReadFile logs one TSV line "seconds since boot\tguest path\toffset\tlength\tguest buffer address" (which bytes boot read, for offline reverse lookup against the manifest)
static FILE *g_fslog; static char *g_fdpath[4096]; static pthread_mutex_t g_fslog_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_fslog_once = PTHREAD_ONCE_INIT;
// DM_FSLOG names files of an image mount (a .nup package, a RomFS image) too: their handles carry (mount, entry), not an fd, so the path each entry was opened by
// is kept per mount while the log is on. Opens of different aliases share an image handle, so the latest spelling is used for that entry.
static char **g_imgpath[MAX_MOUNT];
static void fslog_img_open(int mi, int64_t k, const char *path) {
    if (!g_fslog || mi < 0 || mi >= MAX_MOUNT || k < 0 || !g_mnt[mi].img || (uint64_t)k >= g_mnt[mi].img->n) return;
    pthread_mutex_lock(&g_fslog_lock);
    if (!g_imgpath[mi]) g_imgpath[mi] = calloc(g_mnt[mi].img->n, sizeof(char *));
    if (g_imgpath[mi] && (!g_imgpath[mi][k] || strcmp(g_imgpath[mi][k], path))) {
        char *copy = strdup(path);
        if (copy) { free(g_imgpath[mi][k]); g_imgpath[mi][k] = copy; }
    }
    pthread_mutex_unlock(&g_fslog_lock);
}
static const char *fslog_img_path(uint64_t h) {   // under g_fslog_lock
    int mi = IMG_M(h); uint64_t k = IMG_K(h);
    return mi < MAX_MOUNT && g_imgpath[mi] && g_mnt[mi].img && k < g_mnt[mi].img->n && g_imgpath[mi][k] ? g_imgpath[mi][k] : "?";
}
static void fslog_init(void) { const char *e = getenv("DM_FSLOG"); if (e && !(g_fslog = fopen(e, "w"))) die("cannot open DM_FSLOG %s", e); if (g_fslog) setvbuf(g_fslog, NULL, _IOLBF, 0); }   // line-buffered: runs end at the time-limit alarm or a crash, which never flush stdio

static const char *envdir(const char *var, const char *rel, char *buf, size_t n) {
    const char *v = getenv(var);
    if (v) return v;
    snprintf(buf, n, "%s%s/%s", getenv("DM_ROOT") ?: getenv("HOME"), getenv("DM_ROOT") ? "" : "/dm-work", rel); return buf;
}

// Steps that end in a failed write: test injection DM_TEST_FS_FAILAT=<point>[:<count>][,...] -- in a save transaction, mountclone (clone the work directory at mount),
// reclone (reclone after a refused commit), commitsync (fsync of a commit's new version), guestname (write the guest name after a rename), renameback (rename rollback) fail with ENOSPC for the first <count> times (default 1),
// to check "no exit, committed version unchanged, next commit works" (tests/t_fs.c 6). Without the variable it costs one getenv
static int dm_fs_test_fail(const char *pt) {
    static char spec[256]; static int cnt[8]; const char *e = getenv("DM_TEST_FS_FAILAT"); if (!e || !e[0]) return 0;
    if (strcmp(spec, e)) { strlcpy(spec, e, sizeof spec); memset(cnt, 0, sizeof cnt); }   // a new set of injections starts counting from zero
    size_t L = strlen(pt); int k = 0;
    for (const char *q = spec; *q && k < 8; k++) { const char *end = strchr(q, ','); size_t n = end ? (size_t)(end - q) : strlen(q);
        if (n >= L && !strncmp(q, pt, L) && (n == L || q[L] == ':')) { int lim = n > L ? atoi(q + L + 1) : 1; if (cnt[k] < lim) { cnt[k]++; errno = ENOSPC; LOG("DM_TEST_FS_FAILAT: %s fails with ENOSPC (#%d)", pt, cnt[k]); return 1; } return 0; }
        q = end ? end + 1 : q + n; }
    return 0;
}
static int in_txn_dir(const char *hp) { return save_txn_from_path(hp); }
static int rm_tree(const char *p), rm_guest_tree(const char *p);
// Commit durability. A commit stages a fresh copy (.new, only changed files for an additive FUSE commit); the swap that makes it the save is a rename (or, on shared storage, a journal of renames whose marker
// is fsynced). Without the copy's data on the storage first, a power loss or a forced restart (the phone held off, a kernel reset) after the swap could leave the save as
// files of the right names and sizes with their data never written: zeros, or nothing. So every file and folder of .new is fsynced before the swap, and the folder holding
// the save after it. A filesystem that cannot sync (EINVAL, ENOTSUP, EROFS) is taken as it is; a file whose fsync fails otherwise (EIO, ENOSPC) refuses the commit
static int sync_ok(int r) { return !r || errno == EINVAL || errno == ENOTSUP || errno == EROFS; }
static void sync_one(const char *p) { int fd = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC); if (fd >= 0) { fsync(fd); close(fd); } }   // a folder: best effort
static void sync_dir_of(const char *p) { char d[1100]; snprintf(d, sizeof d, "%s", p); char *s = strrchr(d, '/'); if (s && s != d) { *s = 0; sync_one(d); } else sync_one(s ? "/" : "."); }
static int sync_tree(const char *p) {
    struct stat st; if (lstat(p, &st)) return -1;
    if (S_ISLNK(st.st_mode)) return 0;
    if (!S_ISDIR(st.st_mode)) { int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; int r = fsync(fd), e = errno; close(fd); errno = e; return sync_ok(r) ? 0 : -1; }
    DIR *d = opendir(p); if (!d) return -1;
    struct dirent *e; char c[1100]; int rc = 0;
    while (!rc && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(c, sizeof c, "%s/%s", p, e->d_name) >= (int)sizeof c) { errno = ENAMETOOLONG; rc = -1; break; }
        rc = sync_tree(c);
    }
    int er = errno; closedir(d); sync_one(p); errno = er; return rc;
}
// Whether a save swap journal (plat_rename_swap's file-level fallback: <save>.pend1 / .pend2) stands beside the save
static int swap_journal_left(const char *b) {
    char m[1100]; snprintf(m, sizeof m, "%s.pend1", b); if (!access(m, F_OK) || (errno != ENOENT && errno != ENOTDIR)) return 1;
    snprintf(m, sizeof m, "%s.pend2", b); return !access(m, F_OK) || (errno != ENOENT && errno != ENOTDIR);
}
// Whether a package spec names an NX archive by its name ("<file>.nx[:<selector>]"); for messages only: the open goes by the file's magic
static int nx_named(const char *spec) {
    char file[1100], sel[128]; size_t L;
    return nup_split(spec, file, sizeof file, sel, sizeof sel) && (L = strlen(file)) >= 3 && !strcmp(file + L - 3, ".nx");
}
// Reads and checks a RomFS image's header and index; NULL (and a red line) when it is not a complete image. A NUP container package
// ("<file>.nup[:<selector>]", nup_image.h, android/NUP.md) and an NX archive's snapshot ("<file>.nx[:<selector>]", nx_image.h, android/NX.md) open as an image too
static romfs_img *img_open(const char *path) {
    if (nup_is_spec(path)) {
        char why[400] = ""; romfs_img *m = nup_image_open(path, why, sizeof why);
        if (m && nx_image_is(m)) { nx_aux *a = m->aux;
            LOG("fs NX %s: %llu entries, %llu files; the archive (generation %llu) has %llu blocks, %llu of them ZSTD (decoded per block when read, cache %llu MiB)", path,
                (unsigned long long)m->n, (unsigned long long)a->nf, (unsigned long long)a->generation, (unsigned long long)a->nblk, (unsigned long long)a->nzblk, (unsigned long long)(a->budget >> 20)); }
        else if (m) LOG("fs NUP %s: %llu entries, %llu compressed files (decompressed when opened, cache %llu MiB)", path, (unsigned long long)m->n,
                   (unsigned long long)((nup_aux *)m->aux)->nz, (unsigned long long)(((nup_aux *)m->aux)->budget >> 20));
        else LOG("[RED] fs %s %s: %s (errno=%d)", nx_named(path) ? "NX" : "NUP", path, why, errno);
        return m;
    }
    romfs_img *m = romfs_image_open(path);
    if (m) LOG("fs RomFS image %s: %llu entries", path, (unsigned long long)m->n);
    else LOG("[RED] fs RomFS image %s is not a complete image (copied in part? errno=%d)", path, errno);
    if (m && m->damaged) LOG("[RED] fs RomFS image %s: damaged files %llu: the image marks them as failing a hash check when it was made; a crash or a wrong picture may come from their bytes", path, (unsigned long long)m->damaged);
    return m;
}
// The entry a path names in an image: each component is a binary search of its directory's children, which the packer sorted by name (bytes, a shorter prefix first)
static int64_t img_find(const romfs_img *m, const char *rest) {
    uint64_t k = 0;
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t len = end - rest;
        if (!(len == 1 && rest[0] == '.')) {
            if (m->e[k].type) { errno = ENOTDIR; return -1; }
            uint64_t lo = m->e[k].a, hi = lo + m->e[k].b; int found = 0;
            while (lo < hi) {
                uint64_t mid = lo + (hi - lo) / 2; const img_ent *x = &m->e[mid];
                int c = memcmp(m->names + x->name, rest, x->nlen < len ? x->nlen : len);
                if (!c) c = (x->nlen > len) - (x->nlen < len);
                if (!c) { k = mid; found = 1; break; }
                if (c < 0) lo = mid + 1; else hi = mid;
            }
            if (!found) { errno = ENOENT; return -1; }
        }
        rest = end;
    }
    return (int64_t)k;
}
// Horizon's file system accessor turns each backslash in a path into a slash before it normalizes the path (FileSystemAccessor::SetUpPath, InitializeWithReplaceBackslash),
// on every mount but the PC host's: Metroid Prime 4 (SDK 19) names its RomFS files rom:\StartupUI.pak. Each guest path resolver takes p through here first: p itself, or
// its copy in buf with slashes (a path too long for buf is left as it is, and is not found)
static const char *fwd_slashes(const char *p, char *buf, size_t n) {
    if (!p || !strchr(p, '\\') || strlen(p) >= n) return p;
    size_t i = 0; for (; p[i]; i++) buf[i] = p[i] == '\\' ? '/' : p[i];
    buf[i] = 0; return buf;
}
static int norm_rest(const char *rest, char *out, size_t n);
static const char *normalize_rest(const char *rest, char *out, size_t n);
static int rom_overlay_path(const mount_t *m, const char *rest, char *out, size_t n);
// A path on an image mount: returns 1 with the mount in *mi and the entry in *k (-1 with errno set when there is none); 0 for a path on any other mount, or one an overlay folder (DM_ROMFS_OVERLAY) has, which then opens as a host file
static int img_path(const char *p, int *mi, int64_t *k) {
    PATH_LOCK(); char fwd[1024]; p = fwd_slashes(p, fwd, sizeof fwd); const char *c = p ? strchr(p, ':') : NULL; if (!c) return 0;
    size_t ln = c - p;
    for (int i = 0; i < g_nmnt; i++) {
        if (!mnt_is(&g_mnt[i], p, ln)) continue;
        if (!g_mnt[i].img) return 0;
        char normed[1024]; const char *rest = normalize_rest(c + 1, normed, sizeof normed); *mi = i;
        if (!rest) { *k = -1; return 1; }
        char ov[1024]; if (g_mnt[i].overlay[0] && rom_overlay_path(&g_mnt[i], rest, ov, sizeof ov)) return 0;
        *k = img_find(g_mnt[i].img, rest); return 1;
    }
    return 0;
}
static void save_old_names(const char *from, const char *to);
// Some NX program snapshots contain a copy of program zero with one
// program-specific file. Only a profile that declares this layout may
// recover the separate tree. Check every path and block reference first.
static int nx_program_tree(romfs_img *m, const romfs_img *base, const char *path) {
    if (!nx_image_is(m) || !nx_image_is(base) || m->n != base->n) return 0;
    const nx_aux *a = m->aux, *b = base->aux;
    struct stat s, t;
    if (a->generation != b->generation || fstat(m->fd, &s) || fstat(base->fd, &t) ||
        s.st_dev != t.st_dev || s.st_ino != t.st_ino) return 0;
    int64_t own = img_find(m, path);
    if (own <= 0 || !m->e[own].type || a->nf < 2) return 0;
    if (m->e[0].a != base->e[0].a || m->e[0].b != base->e[0].b) return 0;
    for (uint64_t i = 1; i < m->n; i++) {
        const img_ent *x = m->e+i, *y = base->e+i;
        if (x->type != y->type || x->nlen != y->nlen ||
            memcmp(m->names+x->name, base->names+y->name, x->nlen)) return 0;
        if (!x->type) {
            if (x->a != y->a || x->b != y->b) return 0;
            continue;
        }
        if (x->flags != IMG_ENT_NX || y->flags != IMG_ENT_NX) return 0;
        const nx_file *f = a->f+x->a, *g = b->f+y->a;
        int same = f->size == g->size && f->nblk == g->nblk &&
                   (!f->nblk || !memcmp(a->refs+f->ref, b->refs+g->ref, sizeof(uint32_t)*f->nblk));
        if (i == (uint64_t)own ? same : !same) return 0;
    }
    // The verified image is breadth-first. Leave the file indices stable
    // and narrow each ancestor's child range, for both lookup and listing.
    uint64_t child = (uint64_t)own;
    for (uint64_t i = child; i-- > 0;) {
        img_ent *d = m->e+i;
        if (!d->type && child >= d->a && child < d->a+d->b) {
            d->a = child; d->b = 1; child = i;
        }
    }
    return 1;
}

static void separate_program_tree(romfs_img *m, const char *dir) {
    const char *own = DM_GAME_ROMFS_PROGRAM_FILE;
    if (!*own || !nx_image_is(m) || m->n < 3) return;
    const char *active = getenv("DM_ROMFS"), *base = getenv("DM_ROMFS_PROGRAM_0");
    if (!active || strcmp(active, dir) || !nup_is_spec(base) || !strcmp(base, dir)) return;
    char why[400] = "";
    romfs_img *original = nup_image_open(base, why, sizeof why);
    if (!original) return;
    if (nx_program_tree(m, original, own))
        LOG("fs NX: separate program RomFS (%s), duplicated program 0 files stay on their own mount", own);
    romfs_image_close(original);
}

// soft: game files that cannot be opened answer "target not found" with a [RED] line instead of stopping the host (add-on content: the game runs without that DLC)
// releasable: Unmount releases the name (add-on content, cache storage: mount_releasable)
static Result mount_impl(const char *name, const char *dir, int ro, int txn, int soft, int save, int releasable, const char *overlay) {
    if (!mount_name_ok(name)) return RES_INVALID_MOUNT_NAME;
    pthread_once(&g_txn_lock_once, txn_locks_init);
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int back = -1;
    for (int i = 0; i < g_nmnt; i++) {
        if (mnt_named(&g_mnt[i], name)) {
            // A second writable save mount cannot take ownership of an active name.
            if (txn) {
                pthread_mutex_unlock(&g_lock);
                return RES_MOUNT_NAME_EXISTS;
            }
            // A releasable mount under a name in use: the same target again is harmless, another one is refused (MountNameAlreadyExists), as on Horizon
            if (releasable || save) {
                const char *backing = g_mnt[i].commit[0] ? g_mnt[i].commit : g_mnt[i].dir;
                Result r = !strcmp(backing, dir) && g_mnt[i].ro == ro ? RES_OK : RES_PATH_EXISTS;
                pthread_mutex_unlock(&g_lock); return r;
            }
            pthread_mutex_unlock(&g_lock); return RES_OK;
        }
        if (releasable && !txn && g_mnt[i].released && g_mnt[i].releasable && g_mnt[i].ro == ro && !g_mnt[i].commit[0] && !strcmp(g_mnt[i].dir, dir)) back = i;
    }
    // A releasable mount of a target an Unmount released takes its entry back (the entry and any open image stayed for handles left open), so cycling does not grow the table
    if (back >= 0) {
        strlcpy(g_mnt[back].name, name, sizeof g_mnt[0].name);
        strlcpy(g_mnt[back].overlay, overlay ? overlay : "", sizeof g_mnt[back].overlay);
        g_mnt[back].released = 0;
        pthread_mutex_unlock(&g_lock);
        if (!ro) mkdir(dir, 0755);
        LOG("fs mount %s: → %s (%sthe entry it had before its unmount)", name, dir, ro ? "read-only, " : "");
        return RES_OK;
    }
    // A save takes an entry an Unmount freed (h_fs_Unmount: only save entries are ever freed), unless a mounted entry still shares that entry's transaction (txn_root):
    // a game that mounts and unmounts its save again and again then keeps one entry instead of filling the table. Other mounts are never unmounted: they always append
    int s = g_nmnt;
    for (int f = 0; save && f < g_nmnt && s == g_nmnt; f++) {
        if (g_mnt[f].name[0]) continue;
        int used = 0; for (int j = 0; j < g_nmnt && !used; j++) used = g_mnt[j].name[0] && g_mnt[j].txn_root == f;
        if (!used) s = f;
    }
    if (s == g_nmnt && g_nmnt >= MAX_MOUNT) die("mount table full");
    strlcpy(g_mnt[s].name, name, sizeof g_mnt[0].name);
    g_mnt[s].ro = ro; g_mnt[s].overlay[0] = 0; g_mnt[s].commit[0] = 0;
    g_mnt[s].txn_root = -1; g_mnt[s].save = save; g_mnt[s].releasable = releasable; g_mnt[s].released = 0;
    atomic_store(&g_mnt[s].work_gen, ++g_work_gen);
    atomic_store(&g_mnt[s].poison, 0);
    atomic_store(&g_mnt[s].first_write_ns, 0);
    if (overlay) strlcpy(g_mnt[s].overlay, overlay, sizeof g_mnt[s].overlay);
    // The transaction directory cannot be set up (leftovers cannot be cleared / clone failed, which really happens on a full disk): do not exit; mount the committed directory read-only -- saves still read, every write fails, commits are no-ops, the committed version is untouched, and the front end is told
    // (each of these three failures used to call die: with the phone's storage full the game exited as soon as it mounted its saves)
    int txn_err = 0, k = 0;
    while (txn && k < g_nmnt && (strcmp(g_mnt[k].commit, dir) || !g_mnt[k].name[0])) k++;   // (an unmounted entry's transaction is not taken up again: a new mount starts from the committed save)
    if (txn && k < g_nmnt) {   // a second name for a save already mounted (account and device save data are one host save): it shares that transaction, whose pending writes a new clone would drop
        strlcpy(g_mnt[s].commit, g_mnt[k].commit, sizeof g_mnt[0].commit); strlcpy(g_mnt[s].dir, g_mnt[k].dir, sizeof g_mnt[0].dir);
        g_mnt[s].txn_root = g_mnt[k].txn_root;
    } else if (txn) {
        char work[1100], neu[1100]; snprintf(work, sizeof work, "%s.work", dir); snprintf(neu, sizeof neu, "%s.new", dir);
        plat_swap_recover(dir);   // a commit killed inside the file-level swap that stands in for RENAME_EXCHANGE on shared storage is finished (plat_rename_swap)
        mkdir(dir, 0755);
        save_old_names(dir, dir);   // after the cloud's save came in (it may hold such names too), and under the locks the cloud sender's clone takes (dm_fs_clone_committed)
        const char *why = NULL;
        // A journal the recovery could not finish (its [RED] line says why) still names <save>.new: clearing that copy below would leave the save as the half-swapped
        // mix for good. Both stay as they are, and the save mounts read-only
        if (swap_journal_left(dir)) { errno = EBUSY; why = "an unfinished save swap journal is left beside it (the line above says why; the save and its .new are kept as they are)"; }
        else if (!access(work, F_OK) && rm_tree(work)) why = "cannot clear the work directory left over from last time";
        else if (!access(neu, F_OK) && rm_tree(neu)) why = "cannot clear the .new left over from last time";
        else if (dm_fs_test_fail("mountclone") || plat_clone_tree(dir, work))   // ENOTSUP: HFS+ and exFAT can neither clone nor swap directories (RENAME_SWAP), so no transaction can work on them
            why = errno == ENOTSUP ? "the save folder's filesystem cannot clone directories (save transactions need APFS: set DM_SAVE to a folder on an APFS volume)" : "cloning the work directory failed";
        if (why) { txn_err = errno ? errno : EIO; g_mnt[s].ro = 1; strlcpy(g_mnt[s].dir, dir, sizeof g_mnt[0].dir);
            LOG("[RED] save transaction: %s (%s, errno=%d) -- mounting the committed directory %s read-only instead: saves cannot be written this session, the committed version is unchanged", why, work, txn_err, dir); }
        else {
            strlcpy(g_mnt[s].commit, dir, sizeof g_mnt[0].commit);
            g_mnt[s].txn_root = s;
            atomic_store(&g_mnt[s].poison, 0);
            atomic_store(&g_mnt[s].first_write_ns, 0);
            strlcpy(g_mnt[s].dir, work, sizeof g_mnt[0].dir); }
    } else strlcpy(g_mnt[s].dir, dir, sizeof g_mnt[0].dir);
    g_mnt[s].img = NULL;
    struct stat ist;
    if (ro && !save) {   // game files: a RomFS folder, or a RomFS image file in its place
        // A path that is neither is a stale or mistyped one (an old run command still naming the RomFS folder a rebuild replaced with RomFS.img): stop here, not at the game's
        // first failed read (Echoes of Wisdom crashed 0.3 s after nnMain, GitHub issue #615). Add-on content and system data check their own paths before they mount
        const char *bad = NULL;
        if (nup_is_spec(dir)) { if (!(g_mnt[s].img = img_open(dir))) bad = nx_named(dir) ? "cannot be used as an NX package (the log line above says why)" : "cannot be used as a NUP package (the log line above says why)"; }
        else if (stat(dir, &ist) || !(S_ISDIR(ist.st_mode) || S_ISREG(ist.st_mode))) bad = "are missing: neither a folder nor a RomFS image";
        else if (S_ISREG(ist.st_mode) && !(g_mnt[s].img = img_open(dir))) bad = "are not a complete RomFS image";
        if (!bad && g_mnt[s].img) separate_program_tree(g_mnt[s].img, dir);
        if (bad && soft) {
            pthread_mutex_unlock(&g_lock);
            LOG("[RED] fs mount %s: the files %s %s: answered \"target not found\"", name, dir, bad);
            return RES_TARGET_NOT_FOUND;
        }
        if (bad) die("the game files %s (%s:) %s%s", dir, name, bad, strstr(bad, "missing") ? " (the rom mount is DM_ROMFS, or $DM_ROOT/romfs when DM_ROMFS is unset)" : "");
    }
    int reused = s < g_nmnt; if (!reused) g_nmnt++;
    char shown[sizeof g_mnt[0].dir]; strlcpy(shown, txn ? g_mnt[s].dir : dir, sizeof shown); int ov = g_mnt[s].overlay[0] != 0;   // read under the lock: an Unmount and a later mount may take the entry again
    pthread_mutex_unlock(&g_lock);
    if (txn_err) front_save_failed(txn_err);
    if (!ro && !txn) mkdir(dir, 0755);
    LOG("fs mount %s: → %s%s%s%s", name, shown, ro || txn_err ? " (read-only)" : txn ? " (transactional save: work directory, swapped in atomically on Commit)" : "", ov ? " (overlay first)" : "", reused ? " (an unmounted entry taken again)" : "");
    return RES_OK;
}
static Result mount_ex(const char *name, const char *dir, int ro, int txn, int soft) {
    return mount_impl(name, dir, ro, txn, soft, txn, 0, NULL);
}
static Result mount(const char *name, const char *dir, int ro) { return mount_ex(name, dir, ro, 0, 0); }

// Add-on content and cache storage under a name the game gives back. On Horizon Unmount releases the name and the next mount under it gets the target it names: Pokémon Friends'
// AocVersionCheker mounts each add-on as "AVCtitle", reads its AocVersion/AocVersion_<label>.json and unmounts it, and Taiko no Tatsujin: Rhythm Festival's plugin mounts cache
// storage index 1, unmounts it, and mounts index 2 under the same name. The host's table keeps its entries, as an open image file names its entry by index (IMG_HANDLE): Unmount
// marks a releasable entry released (host_unmount; it keeps its name for the log, and no name lookup matches it, mnt_is), and a later mount of the same target and mode takes that
// entry back under the same lock (mount_impl), so cycling indices does not grow the table. A different target under a name still in use is refused with RES_PATH_EXISTS, as on Horizon.
// Add-on content mounts soft: files that no longer open answer "target not found"
static Result mount_releasable(const char *name, const char *dir, int ro, int soft) { return mount_impl(name, dir, ro, 0, soft, 0, 1, NULL); }
// Unmount of a host mount, under one lock: 0 when the name is not in the host's table (h_fs_Unmount may then release an SDK-owned mount with no host lock held), else 1.
// A releasable entry is released (the entry and any open image stay, so handles left open still read); a save releases its name and invalidates write handles when its last alias closes
int dm_account_users(void);   // hle_account.c (a weak single-user form below)
static int host_unmount(const char *name) {
    char released[sizeof g_mnt[0].dir] = "";
    int found = 0;
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmnt && !found; i++)
        if (mnt_named(&g_mnt[i], name)) {
            found = 1;
            mount_t *m = &g_mnt[i];
            if (m->releasable) { m->released = 1; strlcpy(released, m->dir, sizeof released); }
            if (m->save) {
                strlcpy(released, m->commit[0] ? m->commit : m->dir, sizeof released);
                m->name[0] = 0;
                int txn = m->txn_root;
                if (txn < 0) continue;
                int j = 0;
                while (j < g_nmnt && (!g_mnt[j].name[0] || g_mnt[j].txn_root != txn)) j++;
                if (j == g_nmnt) {
                    pthread_rwlock_wrlock(&g_txn_lock[txn]);
                    atomic_store(&g_mnt[txn].work_gen, ++g_work_gen);
                    pthread_rwlock_unlock(&g_txn_lock[txn]);
                }
            }
        }
    pthread_mutex_unlock(&g_lock);
    if (released[0]) LOG("fs unmount %s: released (%s)", name, released);
    return found;
}

// APFS is case-insensitive by default, Horizon paths are case-sensitive: every component is looked up exactly by guest name.
// Ordinary host names are unchanged; only when a name collides on the host is a separate physical name chosen, with the guest name stored in an xattr.
// clonefile preserves xattr, so save Commit/remount needs no separate mapping table; enumeration must not leak physical aliases.
#define FS_GUEST_NAME "org.d2rmobile.guest-name"   // the name this host has always used: existing saves carry it, so it is kept
static int guest_name(const char *parent, const char *physical, char *out, size_t n) {
    // Only the physical names chosen on a case collision (.dm-case-N) carry the xattr (set_guest_name writes it only when the physical name differs from the guest name); any other physical name is the guest name,
    // so no per-entry getxattr is needed -- that was one system call per entry when listing, seconds for the 216,000 entries Engage walks in RomFS at boot
    if (strncmp(physical, ".dm-case-", 9)) { strlcpy(out, physical, n); return 1; }
    char p[1280]; snprintf(p, sizeof p, "%s/%s", parent, physical);
    ssize_t k = plat_getxattr(p, FS_GUEST_NAME, out, n - 1);
    if (k >= 0) { out[k] = 0; return 1; }
    if (errno != PLAT_ENOATTR) return 0;
    strlcpy(out, physical, n); return 1;
}
// Name index of immutable read-only directories such as RomFS: guest name → physical name, sorted by guest name. A read-only save may see a later commit and scans live,
// so each directory's index is built once at its first lookup and stays valid. The entry-by-entry comparison below calls getxattr on every entry of the parent directory for each path component:
// Engage's voice bank directories have 38,000 entries, and walking the whole RomFS at boot (9,680 directories) took about 17 s of black screen on the Mac and longer on the phone;
// in play every audio file Wwise opened also took tens of milliseconds, all while holding the global path lock. Callers all hold PATH_LOCK (like host_path_ex), so the index takes no lock of its own.
typedef struct { const char *guest, *phys; } name_ent;
typedef struct dir_index { struct dir_index *next; uint64_t hash; char *path; size_t n; name_ent *e; char *pool; } dir_index;
#define DIR_INDEX_SLOTS 8192
static dir_index *g_dir_index[DIR_INDEX_SLOTS];
static uint64_t fnv1a(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ull; } return h; }
static int name_ent_cmp(const void *a, const void *b) { return strcmp(((const name_ent *)a)->guest, ((const name_ent *)b)->guest); }
// Returns NULL when it cannot be built (the directory cannot be opened, reading an entry's xattr fails); the caller then takes the original path
static const dir_index *dir_index_get(const char *dir) {
    uint64_t h = fnv1a(dir); dir_index **slot = &g_dir_index[h % DIR_INDEX_SLOTS];
    for (dir_index *x = *slot; x; x = x->next) if (x->hash == h && !strcmp(x->path, dir)) return x;
    DIR *d = opendir(dir); if (!d) return NULL;
    // First gather the names into one pool (a physical name is stored separately only when it differs from the guest name), with offsets in off[]; they become pointers once the pool stops growing
    size_t n = 0, cap = 64, plen = 0, pcap = 4096; size_t (*off)[2] = malloc(cap * sizeof *off); char *pool = malloc(pcap);
    if (!off || !pool) die("directory index allocation failed");
    struct dirent *e; char guest[0x301]; int ok = 1;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!guest_name(dir, e->d_name, guest, sizeof guest)) { ok = 0; break; }
        size_t gl = strlen(guest) + 1, same = !strcmp(guest, e->d_name), pl = same ? 0 : strlen(e->d_name) + 1;
        if (n == cap && !(off = realloc(off, (cap *= 2) * sizeof *off))) die("directory index allocation failed");
        while (plen + gl + pl > pcap) if (!(pool = realloc(pool, pcap *= 2))) die("directory index allocation failed");
        off[n][0] = plen; memcpy(pool + plen, guest, gl); plen += gl;
        off[n][1] = same ? off[n][0] : plen; if (!same) { memcpy(pool + plen, e->d_name, pl); plen += pl; }
        n++;
    }
    closedir(d);
    if (!ok) { free(off); free(pool); return NULL; }
    dir_index *x = calloc(1, sizeof *x); if (!x || !(x->path = strdup(dir)) || !(x->e = malloc((n ? n : 1) * sizeof *x->e))) die("directory index allocation failed");
    for (size_t i = 0; i < n; i++) { x->e[i].guest = pool + off[i][0]; x->e[i].phys = pool + off[i][1]; }
    free(off); qsort(x->e, n, sizeof *x->e, name_ent_cmp);
    x->hash = h; x->n = n; x->pool = pool; x->next = *slot; *slot = x;
    return x;
}
static int path_component(char *parent, size_t n, const char *name, int create, int ro) {
    if (ro && !create) {
        const dir_index *x = dir_index_get(parent);
        if (x) {
            name_ent key = {name, NULL}; const name_ent *hit = bsearch(&key, x->e, x->n, sizeof *x->e, name_ent_cmp);
            if (!hit) { errno = ENOENT; return 0; }
            size_t len = strlen(parent), k = strlen(hit->phys);
            if (len + k + 2 > n) { errno = ENAMETOOLONG; return 0; }
            parent[len] = '/'; memcpy(parent + len + 1, hit->phys, k + 1); return 1;
        }
    }
    DIR *d = opendir(parent); if (!d) return 0;
    struct dirent *e; char physical[0x301] = "", guest[0x301];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!guest_name(parent, e->d_name, guest, sizeof guest)) { closedir(d); return 0; }
        if (!strcmp(guest, name)) { strlcpy(physical, e->d_name, sizeof physical); break; }
    }
    closedir(d);
    if (!physical[0]) {
        if (!create) { errno = ENOENT; return 0; }
        strlcpy(physical, name, sizeof physical);
        char p[1280]; struct stat st;
        snprintf(p, sizeof p, "%s/%s", parent, physical);
        if (!lstat(p, &st)) { // the exact guest name does not exist, but APFS matched the physical name to another entry
            unsigned i = 0;
            do { snprintf(physical, sizeof physical, ".dm-case-%u", ++i);
                 snprintf(p, sizeof p, "%s/%s", parent, physical); } while (!lstat(p, &st));
        }
        if (errno != ENOENT) return 0;
    }
    size_t len = strlen(parent), k = strlen(physical);
    if (len + k + 2 > n) { errno = ENAMETOOLONG; return 0; }
    parent[len] = '/'; memcpy(parent + len + 1, physical, k + 1); return 1;
}
static int root_path(const char *root, const char *rest, char *out, size_t n) {
    strlcpy(out, root, n);
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t k = end - rest; char part[0x301];
        if (k >= sizeof part) { errno = ENAMETOOLONG; return 0; }
        memcpy(part, rest, k); part[k] = 0;
        if (!strcmp(part, "..")) { errno = ENOENT; return 0; }
        if (strcmp(part, ".") && !path_component(out, n, part, 0, 1)) return 0;   // overlay roots are all RomFS, read-only
        rest = end;
    }
    return 1;
}
static int rom_overlay_path(const mount_t *m, const char *rest, char *out, size_t n) {
    char *roots = strdup(m->overlay);
    if (!roots) die("rom overlay path allocation failed");
    char *save = NULL;
    for (char *root = strtok_r(roots, ":", &save); root; root = strtok_r(NULL, ":", &save)) {
        char candidate[1024];
        if (root_path(root, rest, candidate, sizeof candidate) && !access(candidate, F_OK)) {
            strlcpy(out, candidate, n); free(roots); return 1;
        }
    }
    int found = !m->img && root_path(m->dir, rest, out, n) && !access(out, F_OK);   // an image base is looked up by img_path
    free(roots);
    if (found) return 1;
    errno = ENOENT; return 0;
}
// The path after the mount name is normalized lexically as Horizon's PathNormalizer does: "." is dropped, ".." goes up one level, and going above the root is an error (ResultDirectoryUnobtainable on hardware, reported here as not found).
// Metroid Dread's stream sound paths are "rom:/system/snd/../../sounds/streams/...": ".." used to be reported as not found, and Atk's stream load task got an unexpected error code and aborted (main+0x1225a8c)
static int norm_rest(const char *rest, char *out, size_t n) {
    size_t len = 0; out[0] = 0;
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t k = end - rest;
        if (k == 2 && rest[0] == '.' && rest[1] == '.') {
            if (!len) { errno = ENOENT; return 0; }
            while (len && out[len - 1] != '/') len--;
            if (len) len--;
            out[len] = 0;
        } else if (!(k == 1 && rest[0] == '.')) {
            if (len + 1 + k + 1 > n) { errno = ENAMETOOLONG; return 0; }
            out[len++] = '/'; memcpy(out + len, rest, k); len += k; out[len] = 0;
        }
        rest = end;
    }
    return 1;
}
// Normalize a forward-slash guest path suffix after ':': returns rest unchanged when it has no dot components, out when normalized, or NULL with errno set on error.
static const char *normalize_rest(const char *rest, char *out, size_t n) {
    if (!strstr(rest, "/.") && strcmp(rest, ".") && strcmp(rest, "..") && strncmp(rest, "./", 2) && strncmp(rest, "../", 3))
        return rest;
    return norm_rest(rest, out, n) ? out : NULL;
}
// create only allows the last component to not exist yet; intermediate directories still need an exact match.
static int host_path_ex(const char *p, char *out, size_t n, int *ro, int create) {
    char fwd[1024]; p = fwd_slashes(p, fwd, sizeof fwd); const char *c = p ? strchr(p, ':') : NULL;
    if (!c || c == p) { errno = ENOENT; return 0; }
    size_t ln = c - p;
    for (int i = 0; i < g_nmnt; i++) {
        if (!mnt_is(&g_mnt[i], p, ln)) continue;
        if (ro) *ro = g_mnt[i].ro;
        char normed[1024]; const char *rest = normalize_rest(c + 1, normed, sizeof normed);
        if (!rest) return 0;
        if (g_mnt[i].overlay[0] && !create) return rom_overlay_path(&g_mnt[i], rest, out, n);
        strlcpy(out, g_mnt[i].dir, n);
        while (*rest) {
            while (*rest == '/') rest++;
            if (!*rest) break;
            const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
            size_t k = end - rest; char part[0x301];
            if (k >= sizeof part) { errno = ENAMETOOLONG; return 0; }
            memcpy(part, rest, k); part[k] = 0;
            if (!strcmp(part, "..")) { errno = ENOENT; return 0; }
            const char *next = end; while (*next == '/') next++;
            if (strcmp(part, ".") && !path_component(out, n, part, create && !*next, g_mnt[i].ro && !g_mnt[i].save)) return 0;
            rest = end;
        }
        return 1;
    }
    errno = ENOENT; return 0;
}
static int host_path(const char *p, char *out, size_t n, int *ro) { return host_path_ex(p, out, n, ro, 0); }
static int set_guest_name(const char *hp, const char *path) {
    char fwd[1024]; path = fwd_slashes(path, fwd, sizeof fwd);
    const char *end = path + strlen(path); while (end > path && end[-1] == '/') end--;
    const char *start = end; while (start > path && start[-1] != '/' && start[-1] != ':') start--;
    char guest[0x301]; size_t k = end - start;
    if (k >= sizeof guest) { errno = ENAMETOOLONG; return -1; }
    memcpy(guest, start, k); guest[k] = 0;
    const char *physical = strrchr(hp, '/') + 1;
    if (strcmp(physical, guest)) return plat_setxattr(hp, FS_GUEST_NAME, guest, strlen(guest));
    if (!plat_removexattr(hp, FS_GUEST_NAME) || errno == PLAT_ENOATTR) return 0;
    return -1;
}
// Hosts before fwd_slashes took a backslash in a save path as part of the name: save:\savedata0.bin is the file "\savedata0.bin", and save:\dir\f the file "\dir\f" in the save's root.
// Such a name can no longer be reached, so the save reads as empty. At each mount of a committed save, every entry with one moves to the name the game asks for today: entries in from go to
// to, folders on the way are made, and a folder that already exists there is merged. A rename keeps the contents and is atomic, and a kill partway is finished by the next mount, so this needs
// no transaction and no record of what was done. An entry whose new name is taken (the game wrote a new save since), or that would leave its folder (".."), stays as it is.
static void save_old_names(const char *from, const char *to) {
    DIR *d = opendir(from); if (!d) return;
    char **names = NULL; size_t count = 0, cap = 0; struct dirent *e;   // read first: a directory that changes while it is read can skip entries
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (count == cap) { char **w = realloc(names, (cap = cap ? cap * 2 : 16) * sizeof *names); if (!w) break; names = w; }
        if (!(names[count] = strdup(e->d_name))) break;
        count++;
    }
    closedir(d);
    int same = !strcmp(from, to);
    for (size_t i = 0; i < count; i++) {
        char src[1280], dst[1280], guest[0x301], part[0x301] = ""; struct stat st, ds;
        snprintf(src, sizeof src, "%s/%s", from, names[i]);
        if (lstat(src, &st) || !guest_name(from, names[i], guest, sizeof guest)) continue;
        int isdir = S_ISDIR(st.st_mode);
        if (same && !strchr(guest, '\\')) { if (isdir) save_old_names(src, src); continue; }   // nearly every entry: no lookup in a folder that may be large
        strlcpy(dst, to, sizeof dst);
        int ok = 1;
        for (const char *s = guest; ok && *s; ) {
            while (*s == '\\') s++;
            size_t k = strcspn(s, "\\"); if (!k) break;
            memcpy(part, s, k); part[k] = 0; s += k;
            while (*s == '\\') s++;
            ok = strcmp(part, ".") && strcmp(part, "..") && path_component(dst, sizeof dst, part, 1, 0);
            if (ok && *s) {   // a folder on the way
                if (!lstat(dst, &ds)) ok = S_ISDIR(ds.st_mode);
                else ok = !mkdir(dst, 0755) && !set_guest_name(dst, part);
            }
        }
        if (!ok) LOG("save: %s stays as it is: it has no place under today's path rules", src);
        else if (lstat(dst, &ds)) {
            if (rename(src, dst) || set_guest_name(dst, part)) LOG("save: %s could not become %s (errno=%d)", src, dst, errno);
            else { LOG("save: %s is now %s (a name from a host before backslashes separated paths)", src, dst); if (isdir) save_old_names(dst, dst); }
        } else if (isdir && S_ISDIR(ds.st_mode)) { save_old_names(src, dst); rmdir(src); }   // rmdir refuses a folder that still holds an entry that stayed
        else LOG("save: %s stays as it is: %s already exists (the game cannot see the old one)", src, dst);
    }
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}
static Result err_res(const char *op, const char *path) {
    if (errno == ENOENT || errno == ENOTDIR) { if (g_flag.fs) LOG("fs %s not found: %s", op, path); return RES_PATH_NOT_FOUND; }   // Logged under DM_FS=1 (the game often probes with "not found", not logged by default)
    if (errno == EEXIST) return RES_PATH_EXISTS;
    LOG("fs %s %s failed errno=%d", op, path, errno); return RES_FAIL;
}
// Cap repeated read-only write errors: a save manager retrying failed writes in a tight loop (e.g. after ENOSPC or non-APFS fallback) can otherwise flood the log
static _Atomic uint64_t g_ro_write_logs;
static void log_ro_write(const char *path) {
    uint64_t k = atomic_fetch_add(&g_ro_write_logs, 1);
    if (k < 8) LOG("fs write to a read-only mount: %s", path);
    else if (k == 8) LOG("fs write to a read-only mount: %s (suppressing further messages)", path);
}
// Name resolution shares one lock with create/rename/enumerate, aliases and xattr are published to the guest together.
#define HP_EX(path, create) PATH_LOCK(); char hp[1024]; int ro = 0; if (!host_path_ex(path, hp, sizeof hp, &ro, create)) return err_res("path", path)
#define HP(path) HP_EX(path, 0)
#define RW() if (ro) { log_ro_write(hp); return RES_FAIL; }
// Create directory / create file: if the target exists, answer "already exists" as a writable mount would -- that is the only failure the game understands (the original save storage never fails to write); with a generic failure it carries on with a null handle
#define RW_CREATE() if (ro) { if (!access(hp, F_OK)) return RES_PATH_EXISTS; log_ro_write(hp); return RES_FAIL; }

// ---------- Mount ----------
HLE_FORCE("_ZN2nn2fs22QueryMountRomCacheSizeEPm", "fsp-srv; rom reads the host directory directly, the cache gets only the minimum size", Result, h_fs_QueryRomCache, size_t *out) { *out = 0x1000; return RES_OK; }
HLE_FORCE("_ZN2nn2fs8MountRomEPKcPvm", "fsp-srv; rom → host RomFS directory", Result, h_fs_MountRom, const char *name, void *cache, size_t sz) { dm_thread_service_request();
    (void)cache; (void)sz; char b[1024];
    return mount_impl(name, envdir("DM_ROMFS", "romfs", b, sizeof b), 1, 0, 0, 0, 0, getenv("DM_ROMFS_OVERLAY"));
}
// SDK 19+ overloads with a program index after the name (Metroid Prime 4: Beyond; a Switch 2 Edition's program 1, which reads program 0's RomFS too: Super Mario Bros. Wonder
// mounts its own as "content" and the original's as "conorig"). Index n mounts DM_ROMFS_PROGRAM_<n> (a directory or a RomFS / .nup / .nx spec, as DM_ROMFS; an .nx names
// another program's RomFS inside the main program's snapshot as "<file>.nx:<selector>/program<n>/romfs", nx_image.h); without one, the active program
// uses DM_ROMFS, and another index fails as a missing target, rather than mounting this program's files under the other's name (PR #1639 upstream)
HLE_FORCE("_ZN2nn2fs8MountRomEPKciPvm", "fsp-srv; rom of program index n → DM_ROMFS_PROGRAM_<n> (DM_ROMFS for the active program)", Result, h_fs_MountRomIdx, const char *name, int idx, void *cache, size_t sz) {
    char key[64]; snprintf(key, sizeof key, "DM_ROMFS_PROGRAM_%d", idx);
    const char *dir = getenv(key);
    if (dir && *dir) {
        dm_thread_service_request();
        const char *overlay = idx == (int)(DM_GAME_PROGRAM_ID & 0xff) ? getenv("DM_ROMFS_OVERLAY") : NULL;
        return mount_impl(name, dir, 1, 0, 0, 0, 0, overlay);
    }
    // The active program's index (the low byte of its program ID) falls back to DM_ROMFS.
    // The launcher supplies explicit paths for sibling indices, including shared RomFS packages.
    if (idx == (int)(DM_GAME_PROGRAM_ID & 0xff)) return h_fs_MountRom(name, cache, sz);
    LOG("[RED] fs::MountRom(%s, program index %d): %s is unset", name, idx, key);
    return RES_TARGET_NOT_FOUND;
}
HLE_FORCE("_ZN2nn2fs22QueryMountRomCacheSizeEPmi", "fsp-srv; the cache gets only the minimum size (overload with a program index)", Result, h_fs_QueryRomCacheIdx, size_t *out, int idx) { (void)idx; return h_fs_QueryRomCache(out); }
// Add-on content (DLC) RomFS: DM_AOC_DIR/<index>/, extracted from the player's DLC NSPs by the packing script; mounted read-only, using the directory index like rom.
// The owned index list is reported by the aoc calls in hle_misc.c from the same directory; the game only mounts indices it was given, and a missing directory answers "target not found" (fs 2-1002, as on hardware without that DLC)
// The cache a Query…CacheSize asks for is, on Horizon, the RomFS's file table as RomFsFileSystem::GetRequiredWorkingMemorySize sizes it: the directory and file hash tables (4 bytes a bucket)
// and entries (0x18 / 0x20 bytes plus the name, padded to 4). The host reads the files directly and needs no cache, but games take it from heaps sized for the real answer:
// Mario Kart 8 Deluxe mounts its add-on content (two files) with a cache from its 0x3130-byte AocHeap, and with a 4 KB answer the decryption buffer that follows came back null (main+0x87376c).
static size_t romfs_buckets(size_t n) {   // the hash table size of the RomFS builder: 3 below 3 entries, odd below 19, else the next number with no prime factor up to 17
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    while (!(n % 2 && n % 3 && n % 5 && n % 7 && n % 11 && n % 13 && n % 17)) n++;
    return n;
}
static void romfs_tables(const char *dir, size_t *ndir, size_t *dbytes, size_t *nfile, size_t *fbytes, int depth) {
    DIR *d = opendir(dir); struct dirent *e; char hp[1280], g[256];
    if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !guest_name(dir, e->d_name, g, sizeof g)) continue;
        size_t name = (strlen(g) + 3) & ~(size_t)3;
        if (e->d_type == DT_DIR) {
            ++*ndir; *dbytes += 0x18 + name;
            if (depth < 64 && snprintf(hp, sizeof hp, "%s/%s", dir, e->d_name) < (int)sizeof hp) romfs_tables(hp, ndir, dbytes, nfile, fbytes, depth + 1);
        } else { ++*nfile; *fbytes += 0x20 + name; }
    }
    closedir(d);
}
static size_t romfs_work_size(const char *dir) {
    size_t ndir = 1, dbytes = 0x18, nfile = 0, fbytes = 0;   // the root directory has an entry with an empty name
    struct stat st;
    if (nup_is_spec(dir) || (!stat(dir, &st) && S_ISREG(st.st_mode))) {
        romfs_img *m = img_open(dir);
        if (!m) return 0x1000;
        for (uint64_t k = 1; k < m->n; k++) {
            const img_ent *e = &m->e[k]; size_t name = (e->nlen + 3) & ~(size_t)3;
            if (e->type) { nfile++; fbytes += 0x20 + name; }
            else { ndir++; dbytes += 0x18 + name; }
        }
        romfs_image_close(m);
    } else romfs_tables(dir, &ndir, &dbytes, &nfile, &fbytes, 0);
    return 4 * romfs_buckets(ndir) + dbytes + 4 * romfs_buckets(nfile) + fbytes;
}
static int aoc_dir(char *dir, size_t n, int index) {
    const char *base = getenv("DM_AOC_DIR"); struct stat st;
    // <index>.nup: a NUP container (or a link to one) holding the add-on as an addon package; the mount picks it by index (nup_image.h "aoc/<index>").
    // A link whose target is fd:<n>/<name> names the launcher's descriptor of a .nup used where it is (nup_image.h nup_fd_spec): nothing is at that target
    for (int x = 0; x < 3; x++) {   // .nup, .nsp (a plaintext NSP is read as a NUP file, nsp_toc.h) or .nx (an NX archive's add-on snapshot, nx_image.h)
        const char *ext = x == 2 ? "nx" : x ? "nsp" : "nup";
        if (!(base && *base && snprintf(dir, n, "%s/%d.%s", base, index, ext) < (int)n)) break;
        if (!stat(dir, &st) && S_ISREG(st.st_mode)) return snprintf(dir, n, "%s/%d.%s:aoc/%d", base, index, ext, index) < (int)n;
        char t[512]; ssize_t L = readlink(dir, t, sizeof t - 1); int fd;
        if (L > 0 && (t[L] = 0, nup_fd_spec(t, &fd) > 0)) return snprintf(dir, n, "%s:aoc/%d", t, index) < (int)n;
    }
    if (base && *base && snprintf(dir, n, "%s/%d.img", base, index) < (int)n && !stat(dir, &st) && S_ISREG(st.st_mode)) return 1;
    return base && *base && snprintf(dir, n, "%s/%d", base, index) < (int)n && !stat(dir, &st) && S_ISDIR(st.st_mode);
}
// Whether add-on content <index> can be mounted: its DM_AOC_DIR entry is there and, for a .nup or a RomFS image, opens as an image (a .nup: an addon package of that
// index with a RomFS, nup_image.h "aoc/<index>"; an image: complete). hle_misc.c aoc_load reports only these as owned, so a DLC that cannot be read is one [RED] line and
// the game runs as on hardware without it: a launcher link to a .nup without that add-on stopped the game with a FATAL at its mount (Forgejo #30, docs/reference/packing.md)
int dm_aoc_usable(int index) {
    char dir[1024]; struct stat st; const char *base = getenv("DM_AOC_DIR");
    if (!aoc_dir(dir, sizeof dir, index)) {
        LOG("[RED] aoc: add-on content %d in DM_AOC_DIR=%s is neither a folder, a RomFS image, a .nup, a .nsp nor a .nx that is there: the game runs without it", index, base ? base : "unset");
        return 0;
    }
    if (nup_is_spec(dir) || (!stat(dir, &st) && S_ISREG(st.st_mode))) {
        romfs_img *m = img_open(dir);   // a red line says why when it does not open
        if (!m) { LOG("[RED] aoc: add-on content %d (%s) cannot be read (the line above says why): the game runs without it", index, dir); return 0; }
        romfs_image_close(m);
    } else if (stat(dir, &st)) {   // neither a package spec nor a path that is there: a link to the launcher's descriptor of a file whose name no reader takes
        // (it does not end in ".nup", ".nsp" or ".nx", e.g. "DLC.NSP"). It counted as owned and then did not mount
        LOG("[RED] aoc: add-on content %d (%s) is neither a package, a RomFS image nor a folder that is there: the game runs without it", index, dir); return 0;
    }
    return 1;
}
HLE_FORCE("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", "fsp-srv; add-on content reads the host directory directly, the cache is the size of its RomFS file table", Result, h_fs_QueryAocCache, size_t *out, int index) {
    char dir[1024];
    *out = aoc_dir(dir, sizeof dir, index) ? romfs_work_size(dir) : 0x1000;   // an index the host does not have: the earlier minimum; the mount then fails
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs17MountAddOnContentEPKciPvm", "fsp-srv; add-on content → DM_AOC_DIR/<index> (read-only)", Result, h_fs_MountAoc, const char *name, int index, void *cache, size_t sz) {
    (void)cache; (void)sz; char dir[1024];
    if (!aoc_dir(dir, sizeof dir, index)) {
        LOG("fs mount add-on content %s: index %d does not exist (DM_AOC_DIR=%s)", name, index, getenv("DM_AOC_DIR") ? getenv("DM_AOC_DIR") : "unset");
        return RES_TARGET_NOT_FOUND;
    }
    char key[40]; snprintf(key, sizeof key, "DM_AOC_OVERLAY_%d", index);
    return mount_impl(name, dir, 1, 0, 1, 0, 1, getenv(key));
}
// System data archives are firmware content, which the host does not have. The two Mii model archives are the host's stand-in, one directory of files in their shared layout with
// every part blank (hle_mii.c dm_mii_standin), written into <DM_TEMP>_sysdata/mii and mounted read-only: the Switch's MiiModel, 0100000000000802 (Mario Kart 8 Deluxe mounts it as
// MiiResource: and builds Mii heads from it at boot, for the title screen's demo race), and the Switch 2's, 0400000000000849 (Nintendo Switch Sports Resort mounts it as MiiResource:;
// refused, the game went on with an empty Mii resource and, minutes later in two-player Avioneta, read its texture file's part sizes through a null pointer, main+0x1cdcfb4 under
// main+0x1cd2e30). Any other archive answers "target not found", as for a title that is not installed
#define SYSDATA_MIIMODEL 0x0100000000000802ull
#define SYSDATA_MIIMODEL_SW2 0x0400000000000849ull
#define SYSDATA_MIIMODEL_SW2_NX 0x0400000000000802ull  // Switch 2 Mario Kart 8 Deluxe mounts the NX-format archive
int dm_mii_standin(const char *dir);
// The host's own files kept for every game across runs: $DM_SYSTEM_DIR (default $DM_ROOT/run/platform/system; Android: the launcher's DM_ROOT, <external files>/root): the Miis
// AppendMii made, in host/MiiDatabase.dat (hle_mii.c). A console's own system data and Mii database are not read from it here
const char *dm_system_dir(char *buf, size_t n) { return envdir("DM_SYSTEM_DIR", "run/platform/system", buf, n); }
static int sysdata_dir(char *dir, size_t n, uint64_t id) {
    char t[1024];
    if ((id != SYSDATA_MIIMODEL && id != SYSDATA_MIIMODEL_SW2 && id != SYSDATA_MIIMODEL_SW2_NX) || snprintf(dir, n, "%s_sysdata/mii", envdir("DM_TEMP", "run/platform/temp", t, sizeof t)) >= (int)n) return 0;
    return dm_mii_standin(dir);
}
HLE_FORCE("_ZN2nn2fs29QueryMountSystemDataCacheSizeEPmNS_3ncm12SystemDataIdE", "fsp-srv; system data reads the host directory directly, the cache is the size of its RomFS file table", Result, h_fs_QuerySysDataCache, size_t *out, uint64_t id) {
    char dir[1024];
    *out = sysdata_dir(dir, sizeof dir, id) ? romfs_work_size(dir) : 0x1000;
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvm", "fsp-srv; system data: the host's stand-in for the Switch's and the Switch 2's Mii model data, nothing else", Result, h_fs_MountSysData, const char *name, uint64_t id, void *cache, size_t sz) {
    (void)cache; (void)sz; char dir[1024];
    if (!sysdata_dir(dir, sizeof dir, id)) { LOG("[RED] fs mount system data %s: the host has no %016llx", name, (unsigned long long)id); return RES_TARGET_NOT_FOUND; }
    return mount(name, dir, 1);
}
static int host_mounted(const char *name) {
    PATH_LOCK();
    for (int i = 0; name && i < g_nmnt; i++) if (mnt_named(&g_mnt[i], name)) return 1;
    return 0;
}
// ---------- Mounts in the SDK's own table ----------
// A mount call the host does not take over (nn::fs::MountRamDisk) runs in the SDK and registers in the SDK's own table, which the host's file calls did not consult: every path on such a
// mount was "path not found". Nintendo Switch Sports Resort (04008E001F098000) mounts its VoiceText speech data as the RAM disk "vtapi" and aborted at boot on GetEntryType("vtapi:/VoiceText")
// (Result 0x202, main+0x414dbc). A path whose mount name the host does not hold but the SDK's IsMounted does goes to the SDK's own call (guest_sym: the module's definition, not the host's
// take-over), and the handles it opens are listed, so the calls that take them go to the SDK too. The host's own handles (an fd or an image entry shifted by FH_OUT, a dirh_t pointer) never
// enter the list, and a path on a host mount never asks the SDK. No host lock is held across an SDK call: the SDK takes its own locks
#define SDK_HANDLES 256
static uint64_t g_sdk_h[SDK_HANDLES];                      // file and directory handles the SDK opened (FileAccessor / DirectoryAccessor pointers); 0 = a free slot
static _Atomic int g_sdk_nh;                               // how many: 0 skips the lookup in every host file call
static pthread_mutex_t g_sdk_h_lock = PTHREAD_MUTEX_INITIALIZER;
static int sdk_handle_known(uint64_t h) {
    if (!h || !atomic_load(&g_sdk_nh)) return 0;
    pthread_mutex_lock(&g_sdk_h_lock);
    int found = 0; for (int i = 0; i < SDK_HANDLES && !found; i++) found = g_sdk_h[i] == h;
    pthread_mutex_unlock(&g_sdk_h_lock);
    return found;
}
static int sdk_handle_add(uint64_t h) {   // 0 when the list is full
    pthread_mutex_lock(&g_sdk_h_lock);
    int i = 0; while (i < SDK_HANDLES && g_sdk_h[i]) i++;
    if (i < SDK_HANDLES) { g_sdk_h[i] = h; atomic_fetch_add(&g_sdk_nh, 1); }
    pthread_mutex_unlock(&g_sdk_h_lock);
    return i < SDK_HANDLES;
}
static void sdk_handle_forget(uint64_t h) {
    pthread_mutex_lock(&g_sdk_h_lock);
    for (int i = 0; i < SDK_HANDLES; i++) if (g_sdk_h[i] == h) { g_sdk_h[i] = 0; atomic_fetch_sub(&g_sdk_nh, 1); break; }
    pthread_mutex_unlock(&g_sdk_h_lock);
}
static int sdk_mounted(const char *name) {
    int (*is_mounted)(const char *) = guest_sym("_ZN2nn2fs9IsMountedEPKc");
    return name && is_mounted && is_mounted(name);
}
static int path_mount_name(const char *path, char *name, size_t n) {   // the mount name, the part before ':' as in FindFileSystem; 0 without one
    const char *c = path ? strchr(path, ':') : NULL;
    if (!c || (size_t)(c - path) >= n) return 0;
    memcpy(name, path, (size_t)(c - path)); name[c - path] = 0;
    return 1;
}
// The SDK's own definition of sym when path is on a mount only the SDK holds, else NULL (the host's call goes on as before)
static void *sdk_path_call(const char *path, const char *sym) {
    char name[0x30];
    if (!path_mount_name(path, name, sizeof name) || host_mounted(name) || !sdk_mounted(name)) return NULL;
    void *f = guest_sym(sym);
    if (!f) LOG("[RED] fs %s is on the SDK's mount %s, but the SDK defines no %s", path, name, sym);
    return f;
}
// The SDK's own definition of sym for a handle the SDK opened (sdk_handle_known); NULL is reported, and the caller fails the call: the host's own code would take the SDK's pointer for its own handle
static void *sdk_handle_sym(uint64_t h, const char *sym) {
    void *f = guest_sym(sym);
    if (!f) LOG("[RED] fs handle %#llx is the SDK's, but the SDK defines no %s", (unsigned long long)h, sym);
    return f;
}
// After the SDK opened a file or a directory: list its handle, or close it in the SDK when the list is full
static Result sdk_opened(Result r, uint64_t *out, const char *close_sym) {
    if (r != RES_OK || sdk_handle_add(*out)) return r;
    LOG("[RED] fs: more than %d handles open on the SDK's own mounts, the open fails", SDK_HANDLES);
    void (*close_h)(uint64_t) = guest_sym(close_sym);
    if (close_h) close_h(*out);
    *out = 0; return RES_FAIL;
}
#define SDK_PATH(path, sym, type, ...) do { __typeof__(type) sdk_f = (__typeof__(type))sdk_path_call(path, sym); if (sdk_f) return sdk_f(__VA_ARGS__); } while (0)
#define SDK_HANDLE(h, sym, type, fail, ...) do { if (sdk_handle_known(h)) { __typeof__(type) sdk_f = (__typeof__(type))sdk_handle_sym(h, sym); return sdk_f ? sdk_f(__VA_ARGS__) : (fail); } } while (0)
// IsMounted: the original SDK checks its own mount table, which the host's mounts never enter. Engage (IL2CPP) uses it to check whether "rom:" is mounted before opening a file; a "no" fails with an invalid-parameter error (0x57) and global-metadata.dat cannot be opened
HLE_FORCE("_ZN2nn2fs9IsMountedEPKc", "fsp-srv; looks up the host mount table, then the SDK's own (a RAM disk)", int, h_fs_IsMounted, const char *name) { return host_mounted(name) || sdk_mounted(name); }   // bool in w0: 1 / 0
// IsPathMounted / GetPathLengthMax: the SDK's C library (nnmusl) checks every path with them before it calls nn::fs (sdk+0x8ef50, under open / stat / opendir), and the original SDK answers from
// its own empty mount table. Ace Attorney Investigations Collection (Unity 2022 IL2CPP): File.Exists → SystemNative_Stat → stat → open failed with no nn::fs call at all, so Addressables
// never found StreamingAssets/aa/settings.json and the game crashed on a null asset (main+0x31100ec; found by armyja, GitHub issue #18). The mount name is the part before ':', as in FindFileSystem
HLE_FORCE("_ZN2nn2fs13IsPathMountedEPKc", "fsp-srv; looks up the host mount table, then the SDK's own (a RAM disk)", int, h_fs_IsPathMounted, const char *path) {   // bool in w0: 1 / 0
    const char *c = path ? strchr(path, ':') : NULL;
    {   PATH_LOCK();
        for (int i = 0; c && i < g_nmnt; i++) if (mnt_is(&g_mnt[i], path, (size_t)(c - path))) return 1;
    }
    char name[0x30];   // the SDK is asked with no host lock held
    if (path_mount_name(path, name, sizeof name) && sdk_mounted(name)) return 1;
    if (g_flag.fs) LOG("fs path not mounted: %s", path ? path : "(null)");
    return 0;
}
// The length limits nnmusl checks next (sdk+0x8f17c..0x8f254): Horizon's 0x300 bytes for paths and entry names, and no separate UTF-16 limit (false skips that check)
HLE_FORCE("_ZN2nn2fs16GetPathLengthMaxEPmPKc", "fsp-srv; every host mount takes Horizon's 0x300-byte paths", Result, h_fs_GetPathLengthMax, uint64_t *out, const char *path) {
    (void)path; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21GetEntryNameLengthMaxEPmPKc", "fsp-srv; every host mount takes Horizon's 0x300-byte entry names", Result, h_fs_GetEntryNameLengthMax, uint64_t *out, const char *path) {
    (void)path; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21GetUtf16PathLengthMaxEPbPmPKc", "fsp-srv; host mounts have no UTF-16 path limit", Result, h_fs_GetUtf16PathLengthMax, uint8_t *limited, uint64_t *out, const char *path) {
    (void)path; *limited = 0; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs26GetUtf16EntryNameLengthMaxEPbPmPKc", "fsp-srv; host mounts have no UTF-16 entry name limit", Result, h_fs_GetUtf16EntryNameLengthMax, uint8_t *limited, uint64_t *out, const char *path) {
    (void)path; *limited = 0; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21MountTemporaryStorageEPKc", "fsp-srv; temporary storage → host directory", Result, h_fs_MountTemp, const char *name) {
    char b[1024]; return mount(name, envdir("DM_TEMP", "run/platform/temp", b, sizeof b), 0);
}
// Cache storage (Tears of the Kingdom; its first list call opened fsp-srv and aborted in sm::Initialize): storage <index> is the host folder <temporary storage>_cache<index>,
// created when it is created or mounted. The list reports none (a fresh console), so the game creates its storage at every boot; creating an existing one succeeds
static const char *cache_dir(int index, char *b, size_t n) { char t[1024]; snprintf(b, n, "%s_cache%d", envdir("DM_TEMP", "run/platform/temp", t, sizeof t), index); return b; }
HLE_FORCE("_ZN2nn2fs20OpenCacheStorageListEPNS0_22CacheStorageListHandleE", "fsp-srv; cache storage list: reports none", Result, h_fs_OpenCacheList, void *h) { (void)h; return RES_OK; }
HLE_FORCE("_ZN2nn2fs20ReadCacheStorageListEPiPNS0_16CacheStorageInfoENS0_22CacheStorageListHandleEi", "fsp-srv; cache storage list: reports none", Result, h_fs_ReadCacheList,
          int *n, void *info, uint64_t h, int max) { (void)info; (void)h; (void)max; *n = 0; return RES_OK; }
HLE_FORCE("_ZN2nn2fs21CloseCacheStorageListENS0_22CacheStorageListHandleE", "fsp-srv; cache storage list", void, h_fs_CloseCacheList, uint64_t h) { (void)h; }
HLE_FORCE("_ZN2nn2fs18CreateCacheStorageEill", "fsp-srv; cache storage → host directory", Result, h_fs_CreateCache, int index, int64_t size, int64_t journal) {
    char b[1100]; LOG("fs create cache storage %d (%lld bytes, journal %lld) → %s", index, (long long)size, (long long)journal, cache_dir(index, b, sizeof b)); mkdir(b, 0755); return RES_OK;
}
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKci", "fsp-srv; cache storage → host directory", Result, h_fs_MountCache, const char *name, int index) {
    char b[1100]; cache_dir(index, b, sizeof b); mkdir(b, 0755); return mount_releasable(name, b, 0, 0);
}
HLE_FORCE("_ZN2nn2fs18DeleteCacheStorageEi", "fsp-srv; cache storage → deletes the host directory", Result, h_fs_DeleteCache, int index) {
    PATH_LOCK();
    char b[1100];
    return rm_guest_tree(cache_dir(index, b, sizeof b)) && errno != ENOENT ? err_res("delete cache", b) : RES_OK;
}
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKc", "fsp-srv; cache storage 0 → host directory (SDK 11 one-argument form, Monster Hunter Rise)", Result, h_fs_MountCache0, const char *name) { return h_fs_MountCache(name, 0); }
int dm_account_save_dir(const void *uid, const char *base, char *out, size_t cap);
// Default fallback when neither an ExtendSaveData record nor control.nacp names a save size:
// 256 MB data and 16 MB journal (not equal: games such as Little Busters! Converted Edition compute
// usable save space as size - journal, which evaluated to 0 MB when both were 256 MB).
#define SAVE_FALLBACK_SIZE    ((int64_t)(256 << 20))
#define SAVE_FALLBACK_JOURNAL ((int64_t)(16 << 20))
#define SAVE_EXT_UNIT         ((int64_t)(1 << 20))   // nn::fs::SaveDataExtensionUnitSize (1 MiB)
int dm_control_read(off_t off, void *data, size_t size) {
    const char *path = getenv("DM_CONTROL_NACP");
    if (path && *path) {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return -1;
        ssize_t n = pread(fd, data, size, off);
        close(fd);
        return n >= 0 && (size_t)n == size ? 0 : -1;
    }
    const char *rom = getenv("DM_ROMFS");
    if (!rom || !*rom || nup_is_spec(rom)) return -1;
    char dir[1024], file[1100];
    if (strlcpy(dir, rom, sizeof dir) >= sizeof dir) return -1;
    size_t len = strlen(dir);
    while (len > 1 && dir[len - 1] == '/') dir[--len] = 0;
    char *last = strrchr(dir, '/');
    if (last) last[1] = 0;
    else dir[0] = 0;
    for (int i = 0; i < 2; i++) {
        snprintf(file, sizeof file, "%s%scontrol.nacp", dir, i ? "control/" : "");
        int fd = open(file, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = pread(fd, data, size, off);
        close(fd);
        if (n >= 0 && (size_t)n == size) return 0;
    }
    return -1;
}

static int nacp_size_pair(off_t off, int64_t *size, int64_t *journal) {
    int64_t values[2];
    if (dm_control_read(off, values, sizeof values) || values[0] <= 0 || values[1] < 0) return -1;
    *size = values[0];
    *journal = values[1];
    return 0;
}
// Maximum save size declared by control.nacp (0x3148/0x3150 account, 0x3158/0x3160 device).
// Returns 1 for an explicit max (clamped >= base so a partial NACP never puts max below base),
// 0 for the base NACP size when max is 0 (non-extendable beyond base), or -1 when NACP declares neither.
static int save_size_nacp_max(int device, int64_t *size, int64_t *journal) {
    int64_t bs = 0, bj = 0, ms = 0, mj = 0;
    int have_base = !nacp_size_pair(device ? 0x3090 : 0x3080, &bs, &bj);
    int have_max = !nacp_size_pair(device ? 0x3158 : 0x3148, &ms, &mj);
    if (!have_base && !have_max) return -1;
    if (have_max) {
        *size = have_base && bs > ms ? bs : ms;
        *journal = have_base && bj > mj ? bj : mj;
        return 1;
    }
    *size = bs; *journal = bj;
    return 0;
}
static int save_size_path(char *out, size_t cap, int device, const void *uid) {
    const char *d = getenv("DM_SAVE");
    if (!d || !*d) return -1;
    char base[1024], dd[1024];
    if (strlcpy(base, d, sizeof base) >= sizeof base) return -1;
    size_t base_len = strlen(base);
    while (base_len > 1 && base[base_len - 1] == '/') base[--base_len] = 0;
    dm_account_save_dir(device ? NULL : uid, base, dd, sizeof dd);
    int len = snprintf(out, cap, "%s%s.size", dd, device && dm_game_imports("_ZN2nn2fs13MountSaveData") ? "_device" : "");
    return len < 0 || (size_t)len >= cap ? -1 : 0;
}
static int save_size_read_locked(const char *p, int64_t *size, int64_t *journal) {
    FILE *f = fopen(p, "r");
    long long s = 0, j = 0; char extra = 0;
    int ok = f && fscanf(f, "%lld %lld %c", &s, &j, &extra) == 2 && s > 0 && j >= 0 && !ferror(f);
    if (f) fclose(f);
    if (!ok) return -1;
    *size = (int64_t)s; *journal = (int64_t)j; return 0;
}
static int save_size_put_locked(const char *p, int device, int64_t size, int64_t journal) {
    char t[1200];
    if (snprintf(t, sizeof t, "%s.tmp", p) >= (int)sizeof t) {
        LOG("[RED] fs %s save: size record path is too long (%s)", device ? "device" : "account", p);
        return -1;
    }
    FILE *f = fopen(t, "w"); int bad = 0, err = 0;
    if (!f || fprintf(f, "%lld %lld\n", (long long)size, (long long)journal) < 0 || fflush(f) || fsync(fileno(f))) {
        bad = 1; err = errno;
    }
    if (f && fclose(f) && !bad) { bad = 1; err = errno; }
    if (!bad && rename(t, p)) { bad = 1; err = errno; }
    if (!bad) sync_dir_of(p);
    if (bad) {
        LOG("[RED] fs %s save: cannot record its size in %s (%s)", device ? "device" : "account", p, strerror(err));
        unlink(t);
        return -1;
    }
    return 0;
}
// Current save size under g_lock: at least control.nacp's base (or fallback 256 MB / 16 MB),
// grown monotonically by any valid .size record beside DM_SAVE.
static void save_size_current_locked(const char *p, int device, int64_t *size, int64_t *journal, const char **from) {
    int64_t bs = 0, bj = 0, rs = 0, rj = 0;
    int have_base = !nacp_size_pair(device ? 0x3090 : 0x3080, &bs, &bj);
    if (!have_base) { bs = SAVE_FALLBACK_SIZE; bj = SAVE_FALLBACK_JOURNAL; }
    int have_rec = p && !save_size_read_locked(p, &rs, &rj);
    if (have_rec && (rs > bs || rj > bj || (rs == bs && rj == bj))) {
        *size = rs > bs ? rs : bs;
        *journal = rj > bj ? rj : bj;
        if (from) *from = "its record";
    } else {
        *size = bs; *journal = bj;
        if (from) *from = have_base ? "the control data" : "no record and no control data: 256 MB / 16 MB";
    }
}
static Result save_size_get(int64_t *size, int64_t *journal, int device, const void *uid) {
    char p[1100]; const char *path = save_size_path(p, sizeof p, device, uid) ? NULL : p;
    int64_t s = 0, j = 0; const char *from = NULL;
    pthread_mutex_lock(&g_lock);
    save_size_current_locked(path, device, &s, &j, &from);
    pthread_mutex_unlock(&g_lock);
    if (size) *size = s;
    if (journal) *journal = j;
    LOG("fs %s save data size: %lld bytes, journal %lld (%s)", device ? "device" : "account", (long long)s, (long long)j, from);
    return RES_OK;
}
// Follows Horizon's ExtendApplicationSaveData + ExtendSaveDataIfNeeded:
// checks NACP max bounds (ResultExtensionSizeTooLarge), grows monotonically per dimension
// without shrinking (so e.g. journal=0 keeps the current journal), requires 1 MiB alignment on
// each growing dimension (ResultExtensionSizeInvalid), and fails if persisting the record fails.
// Horizon fs ResultTargetLocked (module 2, description 7) gives the caller a retryable result.
static Result save_store_result(int status) {
    if (status == SS_LOCK_BUSY) return 0xe02u;
    LOG("[RED] save store: cannot acquire save ownership (errno=%d)", errno);
    return RES_FAIL;
}

static void save_store_release_token(uint64_t *token) { save_store_release(*token); }

static Result save_size_extend(int device, const void *uid, int64_t size, int64_t journal) {
    if (size < 0 || journal < 0) return RES_INVALID_SIZE;
    char p[1100];
    if (save_size_path(p, sizeof p, device, uid)) {
        LOG("[RED] fs extend %s save data: DM_SAVE is unset or too long, cannot record size", device ? "device" : "account");
        return RES_FAIL;
    }
    int64_t max_s = 0, max_j = 0;
    if (save_size_nacp_max(device, &max_s, &max_j) >= 0 && (size > max_s || journal > max_j)) {
        LOG("fs extend %s save data (%lld bytes, journal %lld) exceeds max (%lld, %lld)",
            device ? "device" : "account", (long long)size, (long long)journal, (long long)max_s, (long long)max_j);
        return RES_EXT_SIZE_TOO_LARGE;
    }
    char store[1024];
    if (device) {
        const char *base = getenv("DM_SAVE");
        if (!base || strlcpy(store, base, sizeof store) >= sizeof store) return RES_FAIL;
    } else {
        size_t len = strlen(p) - strlen(".size");
        if (len >= sizeof store) return RES_FAIL;
        memcpy(store, p, len);
        store[len] = 0;
    }
    uint64_t token __attribute__((cleanup(save_store_release_token))) = 0;
    int status = save_store_acquire_temp(store, &token);
    if (status != SS_LOCK_OK) return save_store_result(status);
    pthread_mutex_lock(&g_lock);
    int64_t cur_s = 0, cur_j = 0;
    save_size_current_locked(p, device, &cur_s, &cur_j, NULL);
    if (size <= cur_s && journal <= cur_j) {
        pthread_mutex_unlock(&g_lock);
        LOG("fs extend %s save data to %lld bytes (journal %lld): already %lld / %lld",
            device ? "device" : "account", (long long)size, (long long)journal, (long long)cur_s, (long long)cur_j);
        return RES_OK;
    }
    if ((size > cur_s && size % SAVE_EXT_UNIT) || (journal > cur_j && journal % SAVE_EXT_UNIT)) {
        pthread_mutex_unlock(&g_lock);
        LOG("fs extend %s save data to %lld bytes (journal %lld): not aligned to 1 MiB",
            device ? "device" : "account", (long long)size, (long long)journal);
        return RES_EXT_SIZE_INVALID;
    }
    int64_t new_s = size > cur_s ? size : cur_s;
    int64_t new_j = journal > cur_j ? journal : cur_j;
    int bad = save_size_put_locked(p, device, new_s, new_j);
    pthread_mutex_unlock(&g_lock);
    if (bad) return RES_FAIL;
    LOG("fs extend %s save data to %lld bytes (journal %lld)", device ? "device" : "account", (long long)new_s, (long long)new_j);
    return RES_OK;
}
// Save data size (Monster Hunter Rise, SDK 11; Little Busters! Converted Edition, SDK 8): an extended size recorded by ExtendSaveData, else the application's control data
// (UserAccountSaveDataSize / UserAccountSaveDataJournalSize, s64 at 0x3080 / 0x3088), else 256 MB data + 16 MB journal
HLE_FORCE("_ZN2nn2fs15GetSaveDataSizeEPlS1_RKNS_7account3UidE", "fsp-srv; save data size from ExtendSaveData record or control.nacp", Result, h_fs_SaveSize, int64_t *size, int64_t *journal, const void *uid) {
    return save_size_get(size, journal, 0, uid);
}
// The largest account save data the game may extend to (Octopath Traveler 0, SDK 19: Unreal's save system asks before its first save, about 13 minutes in; the SDK's version read the
// fsp-srv object the host never made, SIGSEGV at GetSaveDataSizeMax+0xbc): UserAccountSaveDataSizeMax / JournalSizeMax (s64 at 0x3148 / 0x3150, clamped >= base), else
// UserAccountSaveDataSize / JournalSize (0x3080 / 0x3088) when the title declares no separate max, else 256 MB data + 16 MB journal
HLE_FORCE("_ZN2nn2fs18GetSaveDataSizeMaxEPlS1_", "fsp-srv; largest save data size from control.nacp", Result, h_fs_SaveSizeMax, int64_t *size, int64_t *journal) {
    int64_t s = 0, j = 0;
    int m = save_size_nacp_max(0, &s, &j);
    const char *from = m == 1 ? "the control data's max" : m == 0 ? "the control data's base size" : "no control data: 256 MB / 16 MB";
    if (m < 0) { s = SAVE_FALLBACK_SIZE; j = SAVE_FALLBACK_JOURNAL; }
    if (size) *size = s;
    if (journal) *journal = j;
    LOG("fs save data size max: %lld bytes, journal %lld (%s)", (long long)s, (long long)j, from);
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs19GetCacheStorageSizeEPlS1_i", "fsp-srv; cache storage size: 256 MB data + 256 MB journal", Result, h_fs_CacheSize, int64_t *size, int64_t *journal, int index) {
    (void)index; if (size) *size = 256 << 20; if (journal) *journal = 256 << 20; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs16GetFreeSpaceSizeEPlPKc", "fsp-srv; free space of a mount: 256 MB (the host directory has no size limit of its own)", Result, h_fs_FreeSpace, int64_t *out, const char *path) {
    (void)path; if (out) *out = 256 << 20; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs14ExtendSaveDataERKNS_7account3UidEll", "fsp-srv; record the account save extension", Result, h_fs_ExtendSave, const void *uid, int64_t size, int64_t journal) {
    return save_size_extend(0, uid, size, journal);
}
// Each user's save directory (hle_account.c dm_account_save_dir): the first user's (the fixed Uid every earlier run had) is DM_SAVE, so its save stays where it was; another
// user's is DM_SAVE_user_<uid>, made by EnsureSaveData. 1 when it is DM_SAVE. The weak forms are the single user's, for programs that link this file without hle_account.c
// (the fs unit tests); the host's strong ones replace them
__attribute__((weak)) int dm_account_save_dir(const void *uid, const char *base, char *out, size_t cap) { (void)uid; snprintf(out, cap, "%s", base); return 1; }
__attribute__((weak)) int dm_account_users(void) { return 1; }
static int user_save_dir(const void *uid, char *dd, size_t cap) {
    const char *d = getenv("DM_SAVE");
    if (!d) die("DM_SAVE is not set: point it at a writable copy of a save directory");
    char b[1024]; strlcpy(b, d, sizeof b); size_t L = strlen(b); while (L > 1 && b[L - 1] == '/') b[--L] = 0;   // strip trailing slashes (.work / .new are appended at the same level)
    return dm_account_save_dir(uid, b, dd, cap);
}
static int user_save_exists(const void *uid) {   // the first user's save exists from the game's point of view (made at mount, as before); another user's once EnsureSaveData made it
    char dd[1024]; if (user_save_dir(uid, dd, sizeof dd)) return 1;
    struct stat st; return stat(dd, &st) == 0 && S_ISDIR(st.st_mode);
}
HLE_FORCE("_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE", "fsp-srv; the user's save directory (the first user's is made at mount time)", Result, h_fs_EnsureSave, const void *uid) {
    char dd[1024];
    if (!user_save_dir(uid, dd, sizeof dd) && mkdir(dd, 0755) == 0) LOG("fs save data of another user made: %s", dd);
    return RES_OK;
}
// Another application's save data (Tears of the Kingdom asks by application ID and would mount it read-only): the host keeps only this game's own saves, one per user
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; only this game's own save data exists, a user's once made", int, h_fs_SaveExisting, uint64_t app, const void *uid) {
    if (!app) app = DM_GAME_PROGRAM_ID;
    int r = app == DM_GAME_PROGRAM_ID && user_save_exists(uid);
    LOG("fs asks whether save data exists: program %016llx → %s", (unsigned long long)app, app != DM_GAME_PROGRAM_ID ? "another program, no" : r ? "this game, yes" : "this game, not for this user yet");
    return r;
}
HLE_FORCE("_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; mount this program's committed save read-only", Result, h_fs_MountSaveRO, const char *name, uint64_t app, const void *uid) {
    if (!app) app = DM_GAME_PROGRAM_ID;
    dm_thread_service_request();
    const char *base = getenv("DM_SAVE");
    if (app != DM_GAME_PROGRAM_ID || !base || !*base) return RES_TARGET_NOT_FOUND;
    char dir[1024]; struct stat st;
    user_save_dir(uid, dir, sizeof dir);
    if (stat(dir, &st) || !S_ISDIR(st.st_mode)) return RES_TARGET_NOT_FOUND;
    return mount_impl(name, dir, 1, 0, 0, 1, 0, NULL);
}
HLE_FORCE("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", "fsp-srv; save data → the user's host directory (DM_SAVE for the first user)", Result, h_fs_MountSave, const char *name, const void *uid) { dm_thread_service_request();
    if (!mount_name_ok(name)) return RES_INVALID_MOUNT_NAME;
    // No default directory: silently landing on a directory with no characters distorts the "character select" measurement (this once caused a misjudgment). Runs always use a fresh copy of save_ref
    char dd[1024];
    int primary = user_save_dir(uid, dd, sizeof dd);
    int status = primary ? save_sync_mount(dd, DM_GAME_ID) : save_store_acquire(dd);
    if (status != SS_LOCK_OK) return save_store_result(status);
    return mount_ex(name, dd, 0, 1, 0);
}
// Device save data: one save for the console instead of one per user. Animal Crossing: New Horizons keeps its island there (3.0.3's main mounts no account save data at all); the host
// has one player, so it is the host save directory with its transaction, as the account save. Its size and extension follow the account save's.
// A game that mounts both is given two saves, as on Horizon: the device save is <DM_SAVE>_device, a transaction of its own. Mario Kart 8 Deluxe mounts CommonSave (device) and then
// UserSave (account, main+0x8b0c84), and at boot its save manager deletes CommonSave:/userdata.dat (main+0x8b1910, through its file device's DeleteFile); in one shared directory that
// was UserSave's own userdata.dat, so every boot started a new save. Decided by main's imports: of the games on hand only this one imports both, and ACNH's islands stay where they are
HLE_FORCE("_ZN2nn2fs19MountDeviceSaveDataEPKc", "fsp-srv; device save data → the host save directory (one player, as the account save), or a save of its own when main mounts account save data too", Result, h_fs_MountDeviceSave, const char *name) { dm_thread_service_request();
    if (!mount_name_ok(name)) return RES_INVALID_MOUNT_NAME;
    if (!dm_game_imports("_ZN2nn2fs13MountSaveData")) return h_fs_MountSave(name, NULL);
    const char *d = getenv("DM_SAVE");
    if (!d) die("DM_SAVE is not set: point it at a writable copy of a save directory");
    char dd[1024]; strlcpy(dd, d, sizeof dd); size_t L = strlen(dd); while (L > 1 && dd[L - 1] == '/') dd[--L] = 0;
    int status = save_sync_mount(dd, DM_GAME_ID);
    if (status != SS_LOCK_OK) return save_store_result(status);
    strlcat(dd, "_device", sizeof dd);
    return mount_ex(name, dd, 0, 1, 0);
}
HLE_FORCE("_ZN2nn2fs21GetDeviceSaveDataSizeEPlS1_", "fsp-srv; device save data size from control data or extension", Result, h_fs_DeviceSaveSize, int64_t *size, int64_t *journal) { return save_size_get(size, journal, 1, NULL); }
HLE_FORCE("_ZN2nn2fs20ExtendDeviceSaveDataEll", "fsp-srv; record the device save extension", Result, h_fs_ExtendDeviceSave, int64_t size, int64_t journal) { return save_size_extend(1, NULL, size, journal); }
// The restore flag marks save data the system restored from a backup (cloud save data backup), which a game may check once and then clear with the commit option below; the host never restores
HLE_FORCE("_ZN2nn2fs22GetSaveDataRestoreFlagEPbPKc", "fsp-srv; save data restored from a backup: never", Result, h_fs_RestoreFlag, uint8_t *out, const char *name) { (void)name; *out = 0; return RES_OK; }
static _Atomic uint64_t g_save_commits;   // number of successful commits (used by the front end when going to background to wait for "the game's current save has been committed")
uint64_t dm_fs_commit_count(void) { return atomic_load(&g_save_commits); }
// The cloud sender's copy of a committed save (save_sync.c): a Commit holds both locks for its clone and swap, so the clone taken under them is one whole committed version
int dm_fs_snapshot_committed(const char *save, const char *snap) {
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int r = ss_snapshot_committed_unlocked(save, snap), e = errno;
    pthread_mutex_unlock(&g_lock);
    errno = e; return r;
}
// Deduplicate repeated commit failures on the same .new path (e.g. a leftover directory the app lacks permission to remove) so a retry loop does not flood the log. Caller holds g_lock.
enum { COMMIT_ERR_NONE = 0, COMMIT_ERR_CLEAR, COMMIT_ERR_CLONE, COMMIT_ERR_SWAP, COMMIT_ERR_JOURNAL };
#define COMMIT_ERR_MAX 32
typedef struct {
    char path[1100];
    int kind, err;
    uint64_t count, next_log;
} commit_err_t;
static commit_err_t g_commit_err[COMMIT_ERR_MAX];
static int g_ncommit_err;
static commit_err_t *commit_err_find(const char *path, int create) {
    for (int i = 0; i < g_ncommit_err; i++)
        if (!strcmp(g_commit_err[i].path, path)) return &g_commit_err[i];
    if (!create || g_ncommit_err >= COMMIT_ERR_MAX) return NULL;
    commit_err_t *e = &g_commit_err[g_ncommit_err++];
    memset(e, 0, sizeof *e);
    strlcpy(e->path, path, sizeof e->path);
    return e;
}
static void commit_err_emit(const char *path, int kind, int err) {
    if (kind == COMMIT_ERR_CLEAR) LOG("[RED] save commit: cannot clear the %s left over errno=%d (committed version unchanged)", path, err);
    else if (kind == COMMIT_ERR_CLONE) LOG("[RED] save commit: clonefile %s failed errno=%d (committed version unchanged)", path, err);
    else if (kind == COMMIT_ERR_JOURNAL) LOG("[RED] save commit: an unfinished save swap journal is left beside the save: refused, the save and its %s are kept until a recovery succeeds", path);
    else LOG("[RED] save commit: atomic swap failed errno=%d (committed version unchanged)", err);
}
static void commit_err_log(const char *path, int kind, int err) {
    commit_err_t *e = commit_err_find(path, 1);
    if (!e) { commit_err_emit(path, kind, err); return; }
    if (e->count && e->kind == kind && e->err == err) {
        if (++e->count == e->next_log) {
            LOG("[RED] save commit: %s still failing (errno=%d, %llu times so far)", path, err, (unsigned long long)e->count);
            e->next_log = e->next_log <= UINT64_MAX / 10 ? e->next_log * 10 : UINT64_MAX;
        }
        return;
    }
    if (e->count > 1) LOG("save commit: %s previous error (errno=%d) occurred %llu times", path, e->err, (unsigned long long)e->count);
    e->kind = kind; e->err = err; e->count = 1; e->next_log = 10;
    commit_err_emit(path, kind, err);
}
static void commit_err_clear(const char *path) {
    commit_err_t *e = commit_err_find(path, 0);
    if (!e || !e->count) return;
    if (e->count > 1) LOG("save commit: %s cleared after %llu failed attempts (last errno=%d)", path, (unsigned long long)e->count, e->err);
    e->kind = COMMIT_ERR_NONE; e->err = 0; e->count = 0; e->next_log = 0;
}
// Both Commit overloads share this transaction engine. Caller holds the path
// and mount locks; front-end failure notification is delivered after unlocking.
static Result commit_mount_locked(int i, int *notify_error) {
    int txn = g_mnt[i].txn_root;
    if (txn < 0 || txn >= g_nmnt) return RES_FAIL;
    pthread_once(&g_txn_lock_once, txn_locks_init);
    pthread_rwlock_wrlock(&g_txn_lock[txn]);
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = &g_txn_lock[txn];
    uint64_t tc1 = plat_clock_ns(CLOCK_MONOTONIC), tw0 = atomic_exchange(&g_mnt[txn].first_write_ns, 0);
    int perr = atomic_exchange(&g_mnt[txn].poison, 0);
    if (perr) {                                                         // a write failed in this transaction: refuse the commit, discard the working directory
        char torn[512] = ""; size_t tl = 0; DIR *d0 = opendir(g_mnt[i].dir); struct dirent *e0;   // record files truncated to 0 bytes (the damage that would enter the save if committed as usual)
        while (d0 && (e0 = readdir(d0))) {
            if (e0->d_name[0] == '.') continue;
            char sub[1300]; snprintf(sub, sizeof sub, "%s/%s", g_mnt[i].dir, e0->d_name); DIR *d1 = opendir(sub); struct dirent *e1;
            while (d1 && (e1 = readdir(d1))) { char f[1600]; struct stat st; snprintf(f, sizeof f, "%s/%s", sub, e1->d_name);
                if (e1->d_name[0] != '.' && !stat(f, &st) && S_ISREG(st.st_mode) && !st.st_size && tl + strlen(e0->d_name) + strlen(e1->d_name) + 3 < sizeof torn)
                    tl += snprintf(torn + tl, sizeof torn - tl, " %s/%s", e0->d_name, e1->d_name); }
            if (d1) closedir(d1);
        }
        if (d0) closedir(d0);
        int nopen = 0; uint16_t token = (uint16_t)(txn + 1);
        for (int k = 0; k < 65536; k++) nopen += atomic_load(&g_ftxn[k]) == token;   // these handles point into the deleted old working directory after re-cloning
        // First clone the committed version into a sibling temporary directory; once that succeeds, atomically swap it with the tainted work directory and delete the swapped-out one. If any step fails, do not exit: the work directory stays and the "tainted" mark is put back
        // (the next commit is refused again and recloning is retried); the committed version is unchanged (before, the work directory was deleted first and then recloned, and a failed clone called die, so with a full disk the process exited and the work directory was gone)
        char re[1100]; snprintf(re, sizeof re, "%s.re", g_mnt[i].dir); int rerr = 0;
        if (!access(re, F_OK) && rm_tree(re)) rerr = errno ? errno : EIO;
        else if (dm_fs_test_fail("reclone") || plat_clone_tree(g_mnt[i].commit, re)) { rerr = errno ? errno : EIO; rm_tree(re); }
        else if (plat_rename_swap(re, g_mnt[i].dir)) { rerr = errno ? errno : EIO; rm_tree(re); }
        else { atomic_store(&g_mnt[txn].work_gen, ++g_work_gen); rm_tree(re); }   // invalidate descriptors into the swapped-out work tree
        if (rerr) { save_poison_txn(txn, perr); LOG("[RED] save transaction: recloning the work directory failed errno=%d -- the work directory is left as it is and stays tainted (the next commit is refused again and retries), the committed version is unchanged", rerr); }
        LOG("[RED] save commit refused: a save write failed in this transaction errno=%d (0-byte files in the work directory: %s); the committed version is unchanged, the work directory %s%s", perr, tl ? torn + 1 : "none", rerr ? "could not be recloned (see the previous line)" : "was recloned from the committed version", nopen ? "; [RED] save files are still open" : "");
        *notify_error = perr;
        return RES_FAIL;
    }
    char neu[1100]; snprintf(neu, sizeof neu, "%s.new", g_mnt[i].commit);
    Result r = RES_OK; int partial = 0;
    if (swap_journal_left(g_mnt[i].commit)) plat_swap_recover(g_mnt[i].commit);   // a swap an earlier commit of this run left part way: finished first, never its .new cleared
    if (swap_journal_left(g_mnt[i].commit)) { commit_err_log(neu, COMMIT_ERR_JOURNAL, EBUSY); r = RES_FAIL; }   // a game can retry thousands of times (Peanuts Native 209d302b3)
    else if (!access(neu, F_OK) && rm_tree(neu)) { commit_err_log(neu, COMMIT_ERR_CLEAR, errno); r = RES_FAIL; }
    else if (plat_stage_save(g_mnt[i].dir, g_mnt[i].commit, neu, &partial)) { commit_err_log(neu, COMMIT_ERR_CLONE, errno); r = RES_FAIL; }
    else if (dm_fs_test_fail("commitsync") || sync_tree(neu)) { LOG("[RED] save commit: the new version %s could not be written to the storage (fsync errno=%d; committed version unchanged)", neu, errno); rm_tree(neu); r = RES_FAIL; }
    else if (plat_publish_save(neu, g_mnt[i].commit, partial)) {
        int e = errno;
        if (swap_journal_left(g_mnt[i].commit)) LOG("[RED] save commit: the file-level swap stopped part way errno=%d: %s and its journal are kept, the next start (or commit) finishes it", e, neu);
        else { commit_err_log(neu, COMMIT_ERR_SWAP, e); rm_tree(neu); }
        r = RES_FAIL;
    } else { sync_dir_of(g_mnt[i].commit); sync_one(g_mnt[i].commit); rm_tree(neu); }   // the swap on the storage before the old version (swapped out into .new) goes
    // Timing readouts (integer microseconds, no floating point): how long the clone + atomic swap took; how long in total from this transaction's first save write to the end of the commit (the game writing files + the commit; 0 = no save write in this transaction)
    static int n; if (r == RES_OK) { commit_err_clear(neu); uint64_t tc2 = plat_clock_ns(CLOCK_MONOTONIC);
        LOG("save commit #%d: %s swapped atomically into %s (%d save writes so far) (clone + swap %llu us, since this transaction's first write %llu us)", ++n, g_mnt[i].dir, g_mnt[i].commit, atomic_load(&g_save_writes),
            (unsigned long long)((tc2 - tc1) / 1000), (unsigned long long)(tw0 ? (tc2 - tw0) / 1000 : 0)); atomic_fetch_add(&g_save_commits, 1);
        save_sync_committed();   // wakes the cloud sender, which clones the committed save through dm_fs_snapshot_committed above (save_sync.h)
    }
    return r;
}
HLE_FORCE("_ZN2nn2fs6CommitEPKc", "fsp-srv; transactional save: the whole work directory tree is cloned, then swapped atomically with the committed directory (renamex_np RENAME_SWAP)", Result, h_fs_Commit, const char *name) { dm_thread_service_request();
    if (!mount_name_ok(name)) return RES_INVALID_MOUNT_NAME;
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int i = 0; while (i < g_nmnt && !mnt_named(&g_mnt[i], name)) i++;
    if (i == g_nmnt || !g_mnt[i].commit[0]) { pthread_mutex_unlock(&g_lock); return RES_OK; }   // non-transactional mount: nothing to commit
    int notify_error = 0; Result r = commit_mount_locked(i, &notify_error);
    pthread_mutex_unlock(&g_lock);
    if (notify_error) front_save_failed(notify_error);
    return r;
}
// A mount list is atomic only when every name addresses the same host backing
// transaction. Validate the whole list first. Independent save trees cannot be
// swapped atomically together, so refuse them without publishing either tree.
// Writable mounts without a transaction (cache / temporary storage, journaled on
// Horizon) are already on disk: skipped, as the single-name Commit returns OK.
HLE_FORCE("_ZN2nn2fs6CommitEPKPKci", "fsp-srv; commit a validated mount list sharing one host save transaction; independent multi-save commits are unsupported", Result, h_fs_CommitList, const char *const *names, int count) { dm_thread_service_request();
    if (count < 0 || count > MAX_MOUNT || (count && !names)) return RES_FAIL;
    if (!count) return RES_OK;
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int target = -1, notify_error = 0; Result r = RES_FAIL;
    for (int k = 0; k < count; k++) {
        if (!mount_name_ok(names[k])) goto out;
        int i = 0; while (i < g_nmnt && !mnt_named(&g_mnt[i], names[k])) i++;
        if (i == g_nmnt || g_mnt[i].ro) goto out;
        if (!g_mnt[i].commit[0]) continue;
        if (target >= 0 && (strcmp(g_mnt[target].commit, g_mnt[i].commit) || strcmp(g_mnt[target].dir, g_mnt[i].dir))) {
            LOG("[RED] Commit mount list spans independent host saves; refused without a partial commit");
            goto out;
        }
        if (target < 0) target = i;
    }
    r = target < 0 ? RES_OK : commit_mount_locked(target, &notify_error);
out:
    pthread_mutex_unlock(&g_lock);
    if (notify_error) front_save_failed(notify_error);
    return r;
}
// The overload with a CommitOption (Animal Crossing: New Horizons 3.0.3): its only flag clears the restore flag, which the host never sets
HLE_FORCE("_ZN2nn2fs6CommitEPKcRKNS0_12CommitOptionE", "fsp-srv; same as Commit (the option only clears the restore flag)", Result, h_fs_CommitOpt, const char *name, const void *opt) { (void)opt; return h_fs_Commit(name); }
// SDK 11's old name: CommitSaveData(mount name) is the later Commit (Metroid Dread)
HLE_FORCE("_ZN2nn2fs14CommitSaveDataEPKc", "fsp-srv; same as Commit (SDK 11's old name)", Result, h_fs_CommitSaveData, const char *name) { return h_fs_Commit(name); }
// Unmount of a host mount (host_unmount): a save's name is freed, so the next MountSaveData under it mounts that user's save (Super Mario Bros. Wonder unmounts "save" and mounts it again
// for the user whose save file it opens: a permanent table kept the first user's save under the name, and every user's save file was the first user's). What was not committed
// is dropped, as on Horizon. An add-on content or cache storage mount's name is released (mount_releasable: a game may mount the next add-on or cache storage index under it),
// with any number of users. Other host mounts (rom) stay: their table entries are permanent, as before. The freed entry is taken by the next save
// mount (mount_impl), so a game that mounts and unmounts its save again and again does not fill the table.
// A mount call the host does not take over runs in the SDK and registers in the SDK's own table (nn::fs::MountRamDisk), and only the SDK can release it. Paper Mario: The
// Thousand-Year Door unmounts its "cache" RAM disk, frees the buffer and mounts it again, which with the entry left behind failed with MountNameAlreadyExists and aborted
// (main+0x303b74, GitHub issue #1012). The SDK's Unmount aborts on a name it does not hold, hence its IsMounted first; a name in neither table stays a no-op. No host lock is
// held across the SDK's calls, which take the SDK's own locks and free guest memory
HLE_FORCE("_ZN2nn2fs7UnmountEPKc", "fsp-srv; host mounts: an add-on content or cache storage mount releases its name, a save name is freed and its last alias drops uncommitted writes, others stay; a mount in the SDK's own table (RAM disk) is released there", void, h_fs_Unmount, const char *name) {
    if (!name || host_unmount(name)) return;
    int (*sdk_is_mounted)(const char *) = guest_sym("_ZN2nn2fs9IsMountedEPKc");
    void (*sdk_unmount)(const char *) = guest_sym("_ZN2nn2fs7UnmountEPKc");
    if (!sdk_is_mounted || !sdk_unmount || !sdk_is_mounted(name)) return;
    LOG("fs unmount %s: in the SDK's own mount table, released there", name);
    sdk_unmount(name);
}

// ---------- Files ----------
// With DM_FS: the host's time in open(2) and pread(2) for the game, one line every 2 s while it reads (how much of a load the files take; on Android's shared storage each
// open goes through FUSE)
static _Atomic uint64_t g_fst_open_n, g_fst_open_ns, g_fst_read_n, g_fst_read_ns, g_fst_read_b, g_fst_last;
static void fs_stat_note(int read, uint64_t t0, uint64_t bytes) {
    uint64_t t = now_ns(), dt = t - t0;
    if (read) { atomic_fetch_add(&g_fst_read_n, 1); atomic_fetch_add(&g_fst_read_ns, dt); atomic_fetch_add(&g_fst_read_b, bytes); }
    else { atomic_fetch_add(&g_fst_open_n, 1); atomic_fetch_add(&g_fst_open_ns, dt); }
    uint64_t last = atomic_load(&g_fst_last);
    if (g_flag.fs && t - last > 2000000000ull && atomic_compare_exchange_strong(&g_fst_last, &last, t))
        LOG("[fs] up to %.1f s: %llu opens %.0f ms, %llu reads %.1f MB %.0f ms (host time in open / pread, all threads)", (t - g_t0_ns) / 1e9,
            (unsigned long long)atomic_load(&g_fst_open_n), atomic_load(&g_fst_open_ns) / 1e6, (unsigned long long)atomic_load(&g_fst_read_n),
            atomic_load(&g_fst_read_b) / 1048576.0, atomic_load(&g_fst_read_ns) / 1e6);
}
// Cumulative, for the [longframe] line's attribution (hle_nvn.c): the host's time in open(2) and pread(2) for the game, all threads
void dm_fs_time(uint64_t *open_ns, uint64_t *read_ns, uint64_t *read_bytes) {
    if (open_ns) *open_ns = atomic_load(&g_fst_open_ns); if (read_ns) *read_ns = atomic_load(&g_fst_read_ns); if (read_bytes) *read_bytes = atomic_load(&g_fst_read_b);
}

// A RomFS image file named *.zs that does not begin with a zstd frame (or a skippable frame) cannot be decompressed. Such a file is served as the substitute the profile key
// romfs_substitute names for it (<damaged path>=<substitute path> pairs, image paths without the mount; DM_ROMFS_SUBST replaces the profile's list), else answered "path not found", as a file
// the dump lacks; one [RED] line names it. Ocarina of Time (Switch 2), the NUP at hand: Tex/CmnTex_Map_Soil_FairyFountain_Floor_D_Nrm.bntx.zs, Tex/Rock_WaterTemple_Gate_M_01_Nrm.bntx.zs and
// Tex/RBake_Scene_GanonStage_G_2_1_d0_t0.bntx.zs begin with 12 KB of zeros (the container's SHA-256 of them matches: they were so when it was packed; whether a retail copy has them is not known). Served as stored, the fairy fountain model that uses
// the first (Model/Land_FairyFountain_Base_A.Land_FairyFountain_Base_A_01.bfres) failed to load, and the OptimizeChangeBanc thread (main+0xf7a0) asked for it again about 22 times a second for
// the whole session: its pass over the 852 entries of the area never ended "all done", so it never went back to its 16 ms sleep (one core, ~980 ms/s, on the Mac and the iPad), and a
// ParallelDecompThread decompressed the 2.4 MB model each time (~750 ms/s). "Not found" fails the model the same way (the game then asks for the .bntx, also missing); the game's own 1x1 flat
// normal map (Tex/Dummy_Flat_Normal_CmnTex_Chara_DetailMap_Nrm.bntx.zs) in its place loads the model once, and both threads go idle: Mac CPU 412% -> 180% (medians of 5-minute runs).
// Checked once per entry, at its first open or entry type (4 bytes); DM_ROMFS_ZSTD_CHECK=0 serves such files as stored
#define IMG_ENT_ZCHECKED 0x10   // in memory only: the zstd head check has run for this entry
#define IMG_ENT_BADZSTD  0x20   // in memory only: ... and found no zstd frame at the start
#ifndef DM_GAME_ROMFS_SUBST
#define DM_GAME_ROMFS_SUBST ""
#endif
static int subst_name(const char *path, const char **donor, int *dlen) {   // the substitute romfs_substitute (or DM_ROMFS_SUBST) names for a damaged path, without the mount: 0 when none
    const char *c = strchr(path, ':'), *rest = c ? c + 1 : path, *s = getenv("DM_ROMFS_SUBST");
    while (*rest == '/') rest++;
    if (!s) s = DM_GAME_ROMFS_SUBST;
    size_t rl = strlen(rest);
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        const char *end = s + strcspn(s, " \t"), *eq = memchr(s, '=', (size_t)(end - s));
        if (eq && (size_t)(eq - s) == rl && !memcmp(s, rest, rl)) { *donor = eq + 1; *dlen = (int)(end - eq - 1); return 1; }
        s = end;
    }
    return 0;
}
static int64_t img_subst(mount_t *m, const char *path, const char **donor, int *dlen) {   // the substitute entry for a damaged path (-1: none named, or not in the image)
    const char *d0; int dl0;
    if (!subst_name(path, &d0, &dl0)) return -1;
    if (donor) { *donor = d0; *dlen = dl0; }
    char d[1024]; snprintf(d, sizeof d, "/%.*s", dl0, d0);
    int64_t k = img_find(m->img, d);
    return k > 0 && m->img->e[k].type ? k : -1;
}
static int zstd_check_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_ROMFS_ZSTD_CHECK"); on = !(e && *e == '0'); } return on; }
static int zstd_head_bad(const uint8_t h[4]) {   // neither a zstd frame nor a skippable frame begins here
    uint32_t mg = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    return mg != 0xFD2FB528u && (mg & 0xFFFFFFF0u) != 0x184D2A50u;
}
// The same check for a game file in a folder (a read-only mount: the RomFS folder, an overlay): a *.zs whose first 4 bytes are no zstd frame is answered as a damaged image
// entry is, with the same [RED] line (served as the substitute, a file of the same mount, when the profile names one; else "not found"). Before, a folder served it as it was and
// only the game's own decompression failed, with no line from the host (Donkey Kong Bananza logs "LoadResult = 5" for such a model, then reads its null result). It does not
// find a file cut short after a good first block (the frame is not walked). Returns the descriptor to use: fd itself, the substitute's (fd closed), or -1 (fd closed).
// Called with the path lock held (host_path)
static int folder_zcheck(int fd, const struct stat *st, const char *path) {
    size_t pl = strlen(path);
    if (!zstd_check_on() || pl <= 3 || strcmp(path + pl - 3, ".zs") || st->st_size < 4) return fd;
    uint8_t h[4];
    if (pread(fd, h, 4, 0) != 4 || !zstd_head_bad(h)) return fd;
    close(fd);
    const char *d = NULL; int dl = 0, sfd = -1;
    if (subst_name(path, &d, &dl)) {
        const char *c = strchr(path, ':');
        char sp[1024], shp[1024]; snprintf(sp, sizeof sp, "%.*s:/%.*s", c ? (int)(c - path) : 0, path, dl, d);
        if (host_path(sp, shp, sizeof shp, NULL)) sfd = open(shp, O_RDONLY);
    }
    static atomic_int n;
    if (atomic_fetch_add(&n, 1) < 64) {
        if (sfd >= 0) LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): served as %.*s (romfs_substitute)", path, h[0], h[1], h[2], h[3], dl, d);
        else LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): answered \"not found\"%s (DM_ROMFS_ZSTD_CHECK=0 serves it as stored)%s", path, h[0], h[1], h[2], h[3],
                 d ? ", its substitute is not in the folder" : "", h[0] | h[1] | h[2] | h[3] ? "" : "; it begins with zeros: a copy that stopped or was cut, copy the game files again");
    }
    return sfd;
}
// The entry to serve for entry k: k itself, a damaged file's substitute, or -1 (answered "not found")
static int64_t img_serve(mount_t *m, int64_t k, const char *path) {
    img_ent *ent = &m->img->e[k];
    const char *nm = m->img->names + ent->name;
    if (!ent->type || ent->nlen <= 3 || memcmp(nm + ent->nlen - 3, ".zs", 3)) return k;   // other files keep their flags as they are
    uint8_t f = __atomic_load_n(&ent->flags, __ATOMIC_ACQUIRE);
    if (f & IMG_ENT_ZCHECKED) return f & IMG_ENT_BADZSTD ? img_subst(m, path, NULL, NULL) : k;
    const char *d = NULL; int dl = 0;
    int64_t sub = img_subst(m, path, &d, &dl);
    if (sub >= 0) {
        LOG("[RED] fs %s is a known damaged file: served as %.*s (romfs_substitute)", path, dl, d);
        __atomic_fetch_or(&ent->flags, (uint8_t)(IMG_ENT_ZCHECKED | IMG_ENT_BADZSTD), __ATOMIC_RELEASE);
        return sub;
    }
    int bad = 0; int64_t r = k;
    if (zstd_check_on() && ent->b >= 4) {
        uint8_t h[4];
        int got_header = 0;
        if (ent->flags & IMG_ENT_NX) got_header = nx_read(m->img, (uint64_t)k, 0, h, 4) == 4;   // an NX file: its first block (checked; a failed read says why)
        else if (f & IMG_ENT_LZ4B) got_header = nup_lz4b_read(m->img, ent->a, 0, h, sizeof h);
        else if (m->img->aux && (ent->flags & IMG_ENT_ZSTD)) {
            char why[400] = "";
            const uint8_t *zbytes = nup_z_get(m->img, ent->a, why, sizeof why);
            if (zbytes) {
                memcpy(h, zbytes, 4);
                nup_z_put(m->img, ent->a);
                got_header = 1;
            }
        } else {
            got_header = romfs_image_read(m->img->fd, h, 4, (off_t)ent->a);
        }
        if (got_header) {
            bad = zstd_head_bad(h);
            if (bad) {
                d = NULL; dl = 0; r = img_subst(m, path, &d, &dl);
                if (r >= 0) LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): served as %.*s (romfs_substitute)", path, h[0], h[1], h[2], h[3], dl, d);
                else LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): answered \"not found\"%s (DM_ROMFS_ZSTD_CHECK=0 serves it as stored)", path, h[0], h[1], h[2], h[3], d ? ", its substitute is not in the image" : "");
            }
        }
    }
    __atomic_fetch_or(&ent->flags, (uint8_t)(IMG_ENT_ZCHECKED | (bad ? IMG_ENT_BADZSTD : 0)), __ATOMIC_RELEASE);
    return r;
}
// Xbox button labels (DM_XBOX_LABELS=1, below h_fs_GetFileOpenMode): a font archive the game opens is served patched from memory; -1 when it is not one or the patch did not apply
static int labels_open(const char *path, int mode);
HLE_FORCE("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", "fsp-srv → open(2)", Result, h_fs_OpenFile, uint64_t *out, const char *path, int mode) { dm_thread_service_request();
    Result (*sdk_open)(uint64_t *, const char *, int) = sdk_path_call(path, "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci");
    if (sdk_open) return sdk_opened(sdk_open(out, path, mode), out, "_ZN2nn2fs9CloseFileENS0_10FileHandleE");
    int mi; int64_t k; uint64_t fst0 = now_ns();
    pthread_once(&g_fslog_once, fslog_init);
    { int lf = labels_open(path, mode); if (lf >= 0) { g_fmode[lf] = (uint8_t)mode; *out = FH_OUT(FD_HANDLE(lf)); return RES_OK; } }
    if (img_path(path, &mi, &k)) {
        if (k < 0) return err_res("open", path);
        if (!g_mnt[mi].img->e[k].type) return RES_PATH_NOT_FOUND;
        if (mode & (MODE_WRITE | MODE_APPEND)) { log_ro_write(path); return RES_FAIL; }
        img_ent *ent = &g_mnt[mi].img->e[k];   // a damaged file is named once, at its first open
        if ((ent->flags & IMG_ENT_DAMAGED) && !(__atomic_fetch_or(&ent->flags, IMG_ENT_REPORTED, __ATOMIC_RELAXED) & IMG_ENT_REPORTED))
            LOG("[RED] fs %s is marked damaged in its image (it failed a hash check when the image was made); its bytes may be wrong", path);
        if ((k = img_serve(&g_mnt[mi], k, path)) < 0) return RES_PATH_NOT_FOUND;
        ent = &g_mnt[mi].img->e[k];
        if (ent->flags & IMG_ENT_ZSTD) {   // a compressed file of a NUP package: decompressed now, held until CloseFile
            char why[400] = "";
            if (!nup_z_get(g_mnt[mi].img, ent->a, why, sizeof why)) { LOG("[RED] fs %s: cannot decompress it from %s: %s", path, ((nup_aux *)g_mnt[mi].img->aux)->what, why); return RES_FAIL; }
        }
        *out = FH_OUT(IMG_HANDLE(mi, k));
        fslog_img_open(mi, k, path);   // DM_FSLOG names image files
        if (g_flag.fs) LOG("fs open [%.2fs] %s mode=%d → image entry %lld", (now_ns() - g_t0_ns) / 1e9, path, mode, (long long)k);
        return RES_OK;
    }
    HP(path);
    if (mode & (MODE_WRITE | MODE_APPEND)) RW();
    int fd = open(hp, (mode & (MODE_WRITE | MODE_APPEND)) ? ((mode & MODE_READ) ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (fd < 0) return err_res("open", hp);
    struct stat st; fstat(fd, &st);
    if (S_ISDIR(st.st_mode)) { close(fd); return RES_PATH_NOT_FOUND; }
    if (ro && (fd = folder_zcheck(fd, &st, path)) < 0) return RES_PATH_NOT_FOUND;   // a damaged *.zs game file (above)
    if (fd >= (int)sizeof g_fmode) die("fd beyond the table");
    g_fmode[fd] = (uint8_t)mode; *out = FH_OUT(FD_HANDLE(fd));
    { const char *c = strchr(path, ':'); size_t ln = c ? (size_t)(c - path) : 0; uint16_t token = 0;
      for (int i = 0; c && i < g_nmnt; i++) if (mnt_is(&g_mnt[i], path, ln) && g_mnt[i].txn_root >= 0) { token = (uint16_t)(g_mnt[i].txn_root + 1); break; }
      atomic_store(&g_fgen[fd], token ? atomic_load(&g_mnt[token - 1].work_gen) : 0);
      atomic_store(&g_ftxn[fd], token); }
    if (g_fslog && fd < 4096) { pthread_mutex_lock(&g_fslog_lock); free(g_fdpath[fd]); g_fdpath[fd] = strdup(path); pthread_mutex_unlock(&g_fslog_lock); }
    fs_stat_note(0, fst0, 0);
    if (g_flag.fs) LOG("fs open [%.2fs] %s mode=%d → fd %d", (now_ns() - g_t0_ns) / 1e9, path, mode, fd);
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", "fsp-srv → pread(2)", Result, h_fs_ReadFile, size_t *out, uint64_t h, int64_t off, void *buf, size_t sz) { dm_thread_service_request();
    SDK_HANDLE(h, "_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", Result (*)(size_t *, uint64_t, int64_t, void *, size_t), RES_FAIL, out, h, off, buf, sz);
    h = FH_IN(h);
    if (!IMG_H(h) && fh_fd(h) < 0) { *out = 0; return RES_FAIL; }
    size_t got = 0; int reprep = 0, fd = fh_fd(h), nxdone = 0; int64_t base = 0; uint64_t fst0 = now_ns();
    if (IMG_H(h)) {   // an image entry: read the image's descriptor at the entry's offset, never past its end
        const img_ent *x = &g_mnt[IMG_M(h)].img->e[IMG_K(h)];
        fd = g_mnt[IMG_M(h)].img->fd; base = (int64_t)x->a;
        sz = off < 0 || (uint64_t)off >= x->b ? 0 : (size_t)(x->b - off) < sz ? (size_t)(x->b - off) : sz;
        if (x->flags & IMG_ENT_NX) {   // a file of an NX archive: its blocks, read and checked per call (nx_image.h; a failed read is one [RED] line there)
            dm_guest_write_prepare(buf, sz);
            int64_t r = sz ? nx_read(g_mnt[IMG_M(h)].img, IMG_K(h), (uint64_t)off, buf, sz) : 0;
            if (r < 0) { *out = 0; return RES_FAIL; }
            got = (size_t)r; nxdone = 1;
        } else if (x->flags & IMG_ENT_LZ4B) {
            dm_guest_write_prepare(buf, sz);
            romfs_img *m = g_mnt[IMG_M(h)].img;
            if (sz && !nup_lz4b_read(m, x->a, (uint64_t)off, buf, sz)) {
                LOG("[RED] fs ReadFile: invalid LZ4B extent in %s (entry %llu)", ((nup_aux *)m->aux)->what, (unsigned long long)IMG_K(h));
                *out = 0;
                return RES_FAIL;
            }
            got = sz; nxdone = 1;
        } else if (x->flags & IMG_ENT_ZSTD) {   // a compressed NUP file: its decompressed bytes, held by the open (one more reference for this read, in case the game reads a closed handle)
            romfs_img *m = g_mnt[IMG_M(h)].img; char why[400] = ""; uint64_t f0 = now_ns();
            const uint8_t *src = nup_z_get(m, x->a, why, sizeof why);
            if (!src) { LOG("[RED] fs ReadFile: cannot decompress a file of %s: %s", ((nup_aux *)m->aux)->what, why); return RES_FAIL; }
            dm_guest_write_prepare(buf, sz);
            memcpy(buf, src + off, sz);
            nup_z_put(m, x->a);
            *out = sz; fs_stat_note(1, f0, sz);
            return RES_OK;
        }
    }
    if (!nxdone) fst0 = now_ns();
    if (!nxdone) dm_guest_write_prepare(buf, sz);   // The destination may be a texture pool page write-protected by the graphics layer: a kernel write to a read-only page returns EFAULT instead of page-faulting, so unprotect and mark dirty first
    while (!nxdone && got < sz) {
        ssize_t r = pread(fd, (uint8_t *)buf + got, sz - got, base + off + got);
        if (r < 0) { if (errno == EINTR) continue;
            // The graphics layer write-protects tracked pages again after each upload (nvn_dirty.c), so a page made writable above can be read-only again by the time pread
            // writes it: a plain write would fault into the tracker's handler, a system call gets EFAULT. Prepare the rest again (unprotect, mark dirty) and read on. Monster Train 2
            // at 60 fps lost one read this way in two of three runs on the Mac (0x2c000 bytes of pool pages, protection read-only), never at 30 fps, where uploads come half as often
            if (errno == EFAULT && reprep++ < 8) {
                static _Atomic int once; if (!once++) LOG("[fs] ReadFile into %p+%#zx: the destination was write-protected again during the read, prepared again at +%#zx (first case)", buf, sz, got);
                dm_guest_write_prepare((uint8_t *)buf + got, sz - got); continue; }
            if (errno == EFAULT) {   // the destination is not writable host memory: say where, with the protection of its VM region
                int e = errno; uint64_t ra = (uint64_t)(uintptr_t)((uint8_t *)buf + got), rs = 0; int prot = -1;
                int kr = plat_mem_region((uint64_t)(uintptr_t)((uint8_t *)buf + got), &ra, &rs, &prot);
                LOG("[RED] fs ReadFile into %p+%#zx failed at +%#zx (EFAULT): VM region %#lx+%#lx protection %d%s", buf, sz, got, (unsigned long)ra, (unsigned long)rs, !kr ? prot : -1, !kr ? "" : " (none)");
                errno = e; }
            return err_res("pread", "fd"); }
        if (r == 0) break;
        got += r;
    }
    *out = got;
    fs_stat_note(1, fst0, got);
    if (g_fslog) { pthread_mutex_lock(&g_fslog_lock);
        static int hash_on = -1; if (hash_on < 0) hash_on = getenv("DM_FSLOG_HASH") != NULL;   // DM_FSLOG_HASH=1: append a column with the FNV-1a 64 of the content read (to compare whether the bytes read from two resource packs match)
        uint64_t fh = 0xcbf29ce484222325ull; if (hash_on) for (size_t i = 0; i < got; i++) fh = (fh ^ ((uint8_t *)buf)[i]) * 0x100000001b3ull;
        if (hash_on) fprintf(g_fslog, "%.4f\t%s\t%lld\t%zu\t%p\t%016llx\n", (now_ns() - g_t0_ns) / 1e9, IMG_H(h) ? fslog_img_path(h) : fd < 4096 && g_fdpath[fd] ? g_fdpath[fd] : "?", (long long)off, got, buf, (unsigned long long)fh);
        else fprintf(g_fslog, "%.4f\t%s\t%lld\t%zu\t%p\n", (now_ns() - g_t0_ns) / 1e9, IMG_H(h) ? fslog_img_path(h) : fd < 4096 && g_fdpath[fd] ? g_fdpath[fd] : "?", (long long)off, got, buf);
        pthread_mutex_unlock(&g_fslog_lock); }
    if (g_flag.fs) {   // Read metering: print a line every 64 MiB accumulated or every 1000 reads
        static uint64_t n, bytes, next_b = 64 << 20; static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&m); n++; bytes += got;
        if (bytes >= next_b || n % 1000 == 0) { LOG("fs read total: %llu reads %.1f MiB (this one: fd %d offset %#llx length %#zx)", n, bytes / 1048576.0, fd, off, got); if (bytes >= next_b) next_b += 64 << 20; }
        pthread_mutex_unlock(&m);
    }
    return RES_OK;
}
// The path lock serializes OpenFile with a rollback. The transaction lock
// keeps that same working directory in place through each write or resize.
static int txn_write_enter(int fd, pthread_rwlock_t **guard, int *stale) {
    uint16_t token = atomic_load(&g_ftxn[fd]);
    int txn = token ? token - 1 : -1;
    if (txn >= 0) {
        *guard = &g_txn_lock[txn];
        pthread_rwlock_rdlock(*guard);
        *stale = atomic_load(&g_fgen[fd]) != atomic_load(&g_mnt[txn].work_gen);
    }
    return txn;
}
HLE_FORCE("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", "fsp-srv → pwrite(2)", Result, h_fs_WriteFile, uint64_t h, int64_t off, const void *buf, size_t sz, const void *opt) { dm_thread_service_request();
    SDK_HANDLE(h, "_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", Result (*)(uint64_t, int64_t, const void *, size_t, const void *), RES_FAIL, h, off, buf, sz, opt);
    h = FH_IN(h);
    int fd = fh_fd(h); if (fd < 0) return RES_FAIL;
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = NULL;
    int stale = 0, txn = txn_write_enter(fd, &txn_guard, &stale);
    if (stale) return RES_FAIL;
    (void)opt; size_t put = 0;
    if (txn >= 0) {                                                     // Save write injection point (for deterministic regression; only writes on the save mount are counted)
        pthread_once(&g_save_test_once, save_test_init);
        int n = atomic_fetch_add(&g_save_writes, 1) + 1;
        { uint64_t z = 0; atomic_compare_exchange_strong(&g_mnt[txn].first_write_ns, &z, plat_clock_ns(CLOCK_MONOTONIC)); }
        if (g_save_kill_n && n == g_save_kill_n) { LOG("DM_TEST_KILL_AT: save write #%d, calling _exit (simulates being killed mid-write)", n); _exit(9); }
        if (g_save_fail_n && n == g_save_fail_n) { LOG("DM_TEST_FS_FAIL: save write #%d returns failure errno=%d", n, g_save_fail_e); errno = g_save_fail_e; save_poison_txn(txn, g_save_fail_e); return err_res("pwrite (injected)", "fd"); }
    }
    while (put < sz) {
        ssize_t r = pwrite(fd, (const uint8_t *)buf + put, sz - put, off + put);
        if (r < 0) { if (errno == EINTR) continue; if (txn >= 0) save_poison_txn(txn, errno); return err_res("pwrite", "fd"); }
        if (r == 0) { errno = ENOSPC; if (txn >= 0) save_poison_txn(txn, ENOSPC); return err_res("pwrite (wrote 0 bytes)", "fd"); }   // This used to loop forever here
        put += r;
    }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", "fsp-srv → fstat(2)", Result, h_fs_GetFileSize, int64_t *out, uint64_t h) { dm_thread_service_request();
    SDK_HANDLE(h, "_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", Result (*)(int64_t *, uint64_t), RES_FAIL, out, h);
    uint64_t guest_h = h; h = FH_IN(h);
    if (!h) {
        static atomic_int n; if (atomic_fetch_add(&n, 1) < 8) LOG("[RED] fs GetFileSize: null file handle (the guest passed %#llx): the open before it handed none back, or the game lost it", (unsigned long long)guest_h);
        return RES_FAIL; }
    if (IMG_H(h)) { *out = (int64_t)g_mnt[IMG_M(h)].img->e[IMG_K(h)].b; return RES_OK; }
    int fd = fh_fd(h); if (fd < 0) return RES_FAIL;
    struct stat st; if (fstat(fd, &st)) return err_res("fstat", "fd");
    *out = st.st_size; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", "fsp-srv → ftruncate(2)", Result, h_fs_SetFileSize, uint64_t h, int64_t sz) { dm_thread_service_request();
    SDK_HANDLE(h, "_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", Result (*)(uint64_t, int64_t), RES_FAIL, h, sz);
    h = FH_IN(h);
    int fd = fh_fd(h); if (fd < 0) return RES_FAIL;
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = NULL;
    int stale = 0, txn = txn_write_enter(fd, &txn_guard, &stale);
    if (stale) return RES_FAIL;
    if (!ftruncate(fd, sz)) return RES_OK;
    if (txn >= 0) save_poison_txn(txn, errno);
    return err_res("ftruncate", "fd");
}
HLE_FORCE("_ZN2nn2fs9FlushFileENS0_10FileHandleE", "fsp-srv; host writes are already in the page cache, flushing is a no-op", Result, h_fs_FlushFile, uint64_t h) { dm_thread_service_request();
    SDK_HANDLE(h, "_ZN2nn2fs9FlushFileENS0_10FileHandleE", Result (*)(uint64_t), RES_FAIL, h);
    (void)h; return RES_OK; }
HLE_FORCE("_ZN2nn2fs9CloseFileENS0_10FileHandleE", "fsp-srv → close(2)", void, h_fs_CloseFile, uint64_t h) { dm_thread_service_request();
    if (sdk_handle_known(h)) {   // forgotten first: the SDK frees the accessor, and its address may come back from the next open
        sdk_handle_forget(h);
        void (*sdk_close)(uint64_t) = sdk_handle_sym(h, "_ZN2nn2fs9CloseFileENS0_10FileHandleE");
        if (sdk_close) sdk_close(h);
        return;
    }
    h = FH_IN(h);
    if (h && IMG_H(h)) {   // an image entry holds no descriptor; a compressed NUP file gives back the bytes its open held
        const img_ent *x = &g_mnt[IMG_M(h)].img->e[IMG_K(h)];
        if (x->flags & IMG_ENT_ZSTD) nup_z_put(g_mnt[IMG_M(h)].img, x->a);
        return; }
    if (!h) return;   // the null handle after a failed open (see ReadFile): do not touch fd 0
    int fd = fh_fd(h); if (fd < 0) return;
    g_fmode[fd] = 0; atomic_store(&g_fgen[fd], 0); atomic_store(&g_ftxn[fd], 0);
    close(fd); }
HLE_FORCE("_ZN2nn2fs15GetFileOpenModeENS0_10FileHandleE", "fsp-srv; the open mode is recorded by the host", int, h_fs_GetFileOpenMode, uint64_t h) {
    SDK_HANDLE(h, "_ZN2nn2fs15GetFileOpenModeENS0_10FileHandleE", int (*)(uint64_t), 0, h);
    h = FH_IN(h); int fd = fh_fd(h); return IMG_H(h) ? MODE_READ : fd >= 0 ? g_fmode[fd] : 0; }

// ---------- Xbox button labels (DM_XBOX_LABELS=1; off by default) ----------
// The button prompts are drawn with Nintendo's NinDev-HardKey font: U+E0E0..E0E3 are A, B, X, Y. With an Xbox-style pad the labels on the buttons are the other way
// round (A bottom, B right, X left, Y top), so these prompts name the wrong button. This swaps the drawings of A with B and X with Y, nothing else: what the buttons
// do stays the same. The font is not shipped: it is patched from the game's own files when the game opens a font archive (<mount>:/Font/*.bfarc.zs; Donkey Kong Bananza's content:/Font/Font.Nin_Ounce_NVN2.bfarc.zs), in memory.
// The archive (zstd, a SARC inside) holds its fonts as BFTTF: an 8-byte header and an OpenType font, all XOR'ed with a 4-byte key. Each font is found by its masked
// "OTTO" signature, unmasked, checked for the four characters (cmap), patched in place (CFF CharStrings and hmtx swapped, the same sizes; checksums again) and masked
// again; the archive's size does not change, so its own tables stay valid. The result is served as a zstd frame of raw blocks from a memfd
#ifdef DM_NUP_ZSTD
#include <sys/mman.h>
unsigned long long ZSTD_getFrameContentSize(const void *src, size_t src_size);
static const uint8_t LB_KEY[4] = {0xa6, 0x01, 0x85, 0x02};
static uint32_t lb_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t lb_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void lb_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t lb_sum(const uint8_t *p, size_t n) {   // an OpenType checksum: big-endian words, the tail padded with zeros
    uint32_t s = 0; for (size_t i = 0; i < n; i += 4) { uint8_t w[4] = {0}; memcpy(w, p + i, n - i < 4 ? n - i : 4); s += lb_be32(w); } return s;
}
static int lb_table(const uint8_t *f, size_t n, const char *tag, uint32_t *off, uint32_t *len, size_t *rec) {
    uint16_t nt = lb_be16(f + 4);
    for (uint16_t i = 0; i < nt && 12 + 16u * (i + 1u) <= n; i++) {
        const uint8_t *r = f + 12 + 16 * i;
        if (!memcmp(r, tag, 4)) { *off = lb_be32(r + 8); *len = lb_be32(r + 12); if (rec) *rec = (size_t)(r - f); return *off <= n && *len <= n - *off; }
    }
    return 0;
}
static int lb_gid(const uint8_t *f, size_t n, uint32_t cp) {   // the glyph of a character (cmap format 4 or 12), 0 when none
    uint32_t co, cl; if (!lb_table(f, n, "cmap", &co, &cl, NULL) || cl < 4) return 0;
    const uint8_t *c = f + co; uint16_t ns = lb_be16(c + 2);
    for (uint16_t i = 0; i < ns && 4 + 8u * (i + 1u) <= cl; i++) {
        uint32_t so = lb_be32(c + 4 + 8 * i + 4); if (so + 8 > cl) continue;
        const uint8_t *t = c + so; uint16_t fmt = lb_be16(t);
        if (fmt == 12 && so + 16 <= cl) {
            uint32_t ng = lb_be32(t + 12);
            for (uint32_t g = 0; g < ng && so + 16 + 12 * (g + 1) <= cl; g++) {
                const uint8_t *e = t + 16 + 12 * g; uint32_t a = lb_be32(e), b = lb_be32(e + 4);
                if (cp >= a && cp <= b) return (int)(lb_be32(e + 8) + cp - a);
            }
        } else if (fmt == 4) {
            uint16_t sx = lb_be16(t + 6) / 2; const uint8_t *ends = t + 14, *starts = ends + 2 * sx + 2, *deltas = starts + 2 * sx, *ranges = deltas + 2 * sx;
            if (so + 16 + 8u * sx > cl) continue;
            for (uint16_t k = 0; k < sx; k++) {
                uint16_t e = lb_be16(ends + 2 * k), st = lb_be16(starts + 2 * k); if (cp < st || cp > e) continue;
                uint16_t d = lb_be16(deltas + 2 * k), ro = lb_be16(ranges + 2 * k);
                if (!ro) return (uint16_t)(cp + d);
                const uint8_t *gp = ranges + 2 * k + ro + 2 * (cp - st); if (gp + 2 > c + cl) return 0;
                uint16_t g = lb_be16(gp); return g ? (uint16_t)(g + d) : 0;
            }
        }
    }
    return 0;
}
static int lb_index(const uint8_t *p, const uint8_t *end, uint16_t *count, uint8_t *osz, const uint8_t **offs, const uint8_t **data, const uint8_t **after) {   // a CFF INDEX
    if (p + 2 > end) return 0;
    *count = lb_be16(p);
    if (!*count) { *after = p + 2; return 1; }
    if (p + 3 > end) return 0;
    *osz = p[2];
    if (*osz < 1 || *osz > 4) return 0;
    *offs = p + 3; *data = *offs + (*count + 1) * *osz - 1; if (*data + 1 > end) return 0;
    uint32_t last = 0; for (int b = 0; b < *osz; b++) last = last << 8 | (*offs)[*count * *osz + b];
    *after = *data + last; return *after <= end;
}
static uint32_t lb_off(const uint8_t *offs, uint8_t osz, uint32_t k) { uint32_t v = 0; for (int b = 0; b < osz; b++) v = v << 8 | offs[k * osz + b]; return v; }
static int lb_charstrings(const uint8_t *cff, size_t n, uint32_t *at) {   // the Top DICT's CharStrings offset (operator 17)
    const uint8_t *end = cff + n, *offs, *data, *after; uint16_t cnt; uint8_t osz;
    const uint8_t *p = cff + cff[2];
    if (!lb_index(p, end, &cnt, &osz, &offs, &data, &after)) return 0;   // Name INDEX
    if (!lb_index(after, end, &cnt, &osz, &offs, &data, &after) || !cnt) return 0;   // Top DICT INDEX
    const uint8_t *d = data + lb_off(offs, osz, 0), *de = data + lb_off(offs, osz, 1); long ops[48]; int no = 0;
    while (d < de) {
        uint8_t b = *d++;
        if (b >= 32 && b <= 246) { if (no < 48) ops[no++] = b - 139; }
        else if (b >= 247 && b <= 250) { if (no < 48) ops[no++] = (b - 247) * 256 + *d + 108; d++; }
        else if (b >= 251 && b <= 254) { if (no < 48) ops[no++] = -(b - 251) * 256 - *d - 108; d++; }
        else if (b == 28) { if (no < 48) ops[no++] = (int16_t)lb_be16(d); d += 2; }
        else if (b == 29) { if (no < 48) ops[no++] = (int32_t)lb_be32(d); d += 4; }
        else if (b == 30) { while (d < de && (*d & 0x0f) != 0x0f && (*d & 0xf0) != 0xf0) d++; d++; if (no < 48) ops[no++] = 0; }
        else { if (b == 12) d++; else if (b == 17 && no) { *at = (uint32_t)ops[no - 1]; return *at < n; } no = 0; }
    }
    return 0;
}
static int lb_swap_font(uint8_t *f, size_t n, int pairs) {   // 1 when this is the button font and its pairs were swapped (pairs: 1 A/B, 2 X/Y)
    if (n < 12 || memcmp(f, "OTTO", 4)) return 0;
    int g[4]; for (int i = 0; i < 4; i++) if (!(g[i] = lb_gid(f, n, 0xE0E0 + (uint32_t)i))) return 0;
    uint32_t co, cl, ho, hl, eo, el, ao, al; size_t crec, hrec, arec;
    if (!lb_table(f, n, "CFF ", &co, &cl, &crec) || !lb_table(f, n, "hmtx", &ho, &hl, &hrec) || !lb_table(f, n, "hhea", &eo, &el, NULL) || el < 36
        || !lb_table(f, n, "head", &ao, &al, &arec) || al < 12) return 0;
    uint16_t nhm = lb_be16(f + eo + 34); for (int i = 0; i < 4; i++) if ((uint32_t)g[i] >= nhm || 4u * (uint32_t)g[i] + 4 > hl) return 0;
    uint8_t *cff = f + co; uint32_t csat; if (!lb_charstrings(cff, cl, &csat)) return 0;
    const uint8_t *offs, *data, *after; uint16_t cnt; uint8_t osz;
    if (!lb_index(cff + csat, cff + cl, &cnt, &osz, &offs, &data, &after)) return 0;
    for (int i = 0; i < 4; i++) if (g[i] >= cnt) return 0;
    uint32_t total = lb_off(offs, osz, cnt) - 1; uint8_t *nd = malloc(total ? total : 1); uint32_t *no = malloc(sizeof *no * (cnt + 1u)); if (!nd || !no) { free(nd); free(no); return 0; }
    uint32_t pos = 0;
    for (uint32_t k = 0; k < cnt; k++) {
        uint32_t src = k;
        if (pairs & 1) src = k == (uint32_t)g[0] ? (uint32_t)g[1] : k == (uint32_t)g[1] ? (uint32_t)g[0] : src;
        if (pairs & 2) src = k == (uint32_t)g[2] ? (uint32_t)g[3] : k == (uint32_t)g[3] ? (uint32_t)g[2] : src;
        uint32_t a = lb_off(offs, osz, src) - 1, b = lb_off(offs, osz, src + 1) - 1; no[k] = pos; memcpy(nd + pos, data + 1 + a, b - a); pos += b - a;
    }
    no[cnt] = pos;
    uint8_t *wo = (uint8_t *)(uintptr_t)offs;
    for (uint32_t k = 0; k <= cnt; k++) { uint32_t v = no[k] + 1; for (int b = osz - 1; b >= 0; b--) { wo[k * osz + b] = (uint8_t)v; v >>= 8; } }
    memcpy((uint8_t *)(uintptr_t)data + 1, nd, total); free(nd); free(no);
    uint8_t *hm = f + ho, t[4];
    for (int i = 0; i < 4; i += 2) if (pairs >> (i / 2) & 1) { memcpy(t, hm + 4 * g[i], 4); memcpy(hm + 4 * g[i], hm + 4 * g[i + 1], 4); memcpy(hm + 4 * g[i + 1], t, 4); }
    lb_put32(f + ao + 8, 0);
    lb_put32(f + crec + 4, lb_sum(f + co, cl)); lb_put32(f + hrec + 4, lb_sum(f + ho, hl)); lb_put32(f + arec + 4, lb_sum(f + ao, al));
    lb_put32(f + ao + 8, 0xB1B0AFBAu - lb_sum(f, n));
    return 1;
}
static int lb_patch_archive(uint8_t *a, size_t n, int pairs) {   // the button fonts patched in place: their number
    uint8_t sig[4]; for (int i = 0; i < 4; i++) sig[i] = (uint8_t)("OTTO"[i] ^ LB_KEY[i]);
    int done = 0;
    for (size_t p = 8; p + 4 <= n; p++) {
        if (memcmp(a + p, sig, 4)) continue;
        size_t s = p - 8; uint8_t h[8]; for (int i = 0; i < 8; i++) h[i] = a[s + i] ^ LB_KEY[i & 3];
        uint32_t len = lb_be32(h + 4); if (len < 12 || len > n - p) continue;
        uint8_t *f = malloc(len); if (!f) continue;
        for (uint32_t i = 0; i < len; i++) f[i] = a[p + i] ^ LB_KEY[i & 3];
        if (lb_swap_font(f, len, pairs)) { for (uint32_t i = 0; i < len; i++) a[p + i] = f[i] ^ LB_KEY[i & 3]; done++; p += len - 1; }
        free(f);
    }
    return done;
}
// The pairs to swap: A/B and X/Y with the face buttons by position; X/Y alone when A and B already go by label (DM_PAD_LABELLED=2: the confirm / cancel swap);
// none with all four by label (DM_PAD_LABELLED=1), where the game's own letters already match
static int labels_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DM_XBOX_LABELS"), *pl = getenv("DM_PAD_LABELLED"); int lab = pl ? atoi(pl) : 0;
        on = e && atoi(e) > 0 ? (lab == 1 ? 0 : lab == 2 ? 2 : 3) : 0;
        if (on) LOG("Xbox button labels on (DM_XBOX_LABELS): font archives are patched as the game opens them (%s)", on == 2 ? "X / Y; A and B go by label" : "A / B and X / Y");
    }
    return on;
}
static __thread int g_labels_busy;
// An anonymous file for the patched archive: a memfd on Linux and Android; elsewhere (the Mac host has no memfd_create) an unlinked temporary file
static int lb_anon_fd(void) {
#ifdef __linux__
    return memfd_create("xbox-labels", MFD_CLOEXEC);
#else
    const char *td = getenv("TMPDIR"); char t[1024];
    if (snprintf(t, sizeof t, "%s/xbox-labels-XXXXXX", td && *td ? td : "/tmp") >= (int)sizeof t) return -1;
    int fd = mkstemp(t); if (fd < 0) return -1;
    unlink(t); fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
#endif
}
// Donkey Kong Bananza's decoration draw distance (DM_DKB_DECO): ClusteredRendering places the procedural decoration (grass, weeds, flowers, small rocks) on the voxel
// surfaces. ClusteredRendering/ModelSettings.alsarc.zs (zstd, a SARC of one BYML per model) gives each model its FarClipDistance (100 to 700), and SystemSettings.alsarc.zs
// how far past the view's edges it keeps placing (HorizontalFrustumExpansionPctg, VerticalFrustumExpansionPctg; 50). Below 100 % both shrink, the margin as 15 + (pct-50)*0.6
// (50 % -> 15). Found by upstream nxnative (Decoration distance) and dkb-pc-recomp (runtime/draw_distance.c, GPL-3.0): at 50 % about 45 % fewer objects a frame.
// The files are patched as the game opens them and served like the button fonts above; the dump is never changed
static int deco_pct(void) {
    static int p = -1;
    if (p < 0) {
        const char *e = getenv("DM_DKB_DECO"); int v = e && *e ? atoi(e) : 100;
        if (v == 1) v = 50;   // the game page's switch (game.tsv option row): on = 50 %
        if (v != 100 && (v < 25 || v > 400)) { LOG("[RED] DM_DKB_DECO=%s: must be 25..400 (percent; 1 = 50); the game's own decoration distance stays", e); v = 100; }
        if (v != 100) LOG("DKB decoration draw distance %d %% (DM_DKB_DECO): ClusteredRendering settings are patched as the game opens them", v);
        p = v;
    }
    return p;
}
#include "dkb_deco.h"
static int labels_open(const char *path, int mode) {
    if (g_labels_busy || (mode & (MODE_WRITE | MODE_APPEND))) return -1;
    size_t pl = strlen(path); int deco = -1;   // deco: 0 ModelSettings, 1 SystemSettings (DM_DKB_DECO); -1 the button fonts
    if (pl > 40 && strstr(path, "ClusteredRendering/") && deco_pct() != 100)
        deco = !strcmp(path + pl - 24, "/ModelSettings.alsarc.zs") ? 0 : !strcmp(path + pl - 25, "/SystemSettings.alsarc.zs") ? 1 : -1;
    if (deco < 0 && (!labels_on() || pl < 9 || strcmp(path + pl - 9, ".bfarc.zs") || !strstr(path, "/Font/"))) return -1;   // content:/Font/Font.Nin_Ounce_NVN2.bfarc.zs
    if (deco == 1 && deco_pct() > 100) return -1;   // a longer distance keeps the game's margins
    const char *what = deco >= 0 ? "DKB decoration distance" : "Xbox button labels";
    g_labels_busy = 1; int fd = -1; uint8_t *z = NULL, *a = NULL, *o = NULL; uint64_t h = 0; int64_t zn = 0;
    if (h_fs_OpenFile(&h, path, MODE_READ) != RES_OK) goto out;
    if (h_fs_GetFileSize(&zn, h) != RES_OK || zn <= 0 || !(z = malloc((size_t)zn))) { h_fs_CloseFile(h); goto out; }
    size_t got = 0; Result r = h_fs_ReadFile(&got, h, 0, z, (size_t)zn); h_fs_CloseFile(h);
    if (r != RES_OK || got != (size_t)zn) goto out;
    unsigned long long an = ZSTD_getFrameContentSize(z, (size_t)zn);
    if (an == 0 || an >= (1ull << 31) || !(a = malloc((size_t)an))) { LOG("[RED] %s: %s has no usable size in its zstd frame: served as it is", what, path); goto out; }
    size_t dn = ZSTD_decompress(a, (size_t)an, z, (size_t)zn);
    if (ZSTD_isError(dn) || dn != an) { LOG("[RED] %s: %s does not decompress (%s): served as it is", what, path, ZSTD_isError(dn) ? ZSTD_getErrorName(dn) : "short"); goto out; }
    int nf = deco >= 0 ? dd_patch_archive(a, dn, deco_pct(), deco) : lb_patch_archive(a, dn, labels_on());
    if (!nf) { if (deco >= 0) LOG("[RED] %s: %s is not the archive expected (game update?): served as it is", what, path); else LOG("%s: no button font in %s", what, path); goto out; }
    size_t nb = (dn + 131071) / 131072, on = 4 + 1 + 8 + nb * 3 + dn, w = 0; if (!(o = malloc(on))) goto out;   // a zstd frame of raw blocks
    o[0] = 0x28; o[1] = 0xb5; o[2] = 0x2f; o[3] = 0xfd; o[4] = 0xe0; w = 5;   // magic; single segment, an 8-byte content size
    for (int i = 0; i < 8; i++) o[w++] = (uint8_t)((unsigned long long)dn >> (8 * i));
    for (size_t b = 0; b < nb; b++) {
        size_t len = dn - b * 131072 < 131072 ? dn - b * 131072 : 131072; uint32_t hd = (uint32_t)(len << 3) | (b + 1 == nb ? 1u : 0u);
        o[w++] = (uint8_t)hd; o[w++] = (uint8_t)(hd >> 8); o[w++] = (uint8_t)(hd >> 16); memcpy(o + w, a + b * 131072, len); w += len;
    }
    fd = lb_anon_fd();
    if (fd < 0 || fd >= (int)sizeof g_fmode) { if (fd >= 0) close(fd); fd = -1; goto out; }
    for (size_t put = 0; put < w;) { ssize_t k = write(fd, o + put, w - put); if (k <= 0) { close(fd); fd = -1; goto out; } put += (size_t)k; }
    if (deco >= 0) LOG("DKB decoration distance %d %%: %s served with %d value(s) changed", deco_pct(), path, nf);
    else LOG("Xbox button labels: %s served with %s swapped in %d font(s)", path, labels_on() == 2 ? "X/Y" : "A/B and X/Y", nf);
out:
    free(z); free(a); free(o); g_labels_busy = 0;
    return fd;
}
#else
static int labels_open(const char *path, int mode) { (void)path; (void)mode; return -1; }
#endif

// ---------- Path operations ----------
HLE_FORCE("_ZN2nn2fs10CreateFileEPKcl", "fsp-srv → open(O_CREAT|O_EXCL)+ftruncate", Result, h_fs_CreateFile, const char *path, int64_t sz) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs10CreateFileEPKcl", Result (*)(const char *, int64_t), path, sz);
    int mi; int64_t k; if (img_path(path, &mi, &k)) return k >= 0 ? RES_PATH_EXISTS : RES_FAIL;   // as RW_CREATE answers on a read-only folder
    HP_EX(path, 1); RW_CREATE();
    int fd = open(hp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return err_res("create", hp);
    int rc = ftruncate(fd, sz); int e = errno; close(fd);
    if (!rc && set_guest_name(hp, path)) { rc = -1; e = errno; }
    if (rc) unlink(hp);
    errno = e; return rc ? err_res("create", hp) : RES_OK;
}
HLE_FORCE("_ZN2nn2fs10DeleteFileEPKc", "fsp-srv → unlink(2)", Result, h_fs_DeleteFile, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs10DeleteFileEPKc", Result (*)(const char *), path);
    HP(path); RW();
    if (!unlink(hp)) return RES_OK;
    // A directory is not a file to Horizon (save data keeps them in separate tables): DeleteFile finds no file there, answers PathNotFound and changes nothing.
    // unlink(2) of a directory gives EISDIR on Linux and Android (EPERM on Apple systems), which err_res would answer as a generic failure
    int e = errno; struct stat st;
    if ((e == EPERM || e == EISDIR) && !lstat(hp, &st) && S_ISDIR(st.st_mode)) { if (g_flag.fs) LOG("fs unlink of a directory, not found as a file: %s", path); return RES_PATH_NOT_FOUND; }
    errno = e; return err_res("unlink", hp); }
HLE_FORCE("_ZN2nn2fs15CreateDirectoryEPKc", "fsp-srv → mkdir(2)", Result, h_fs_CreateDirectory, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs15CreateDirectoryEPKc", Result (*)(const char *), path);
    int mi; int64_t k; if (img_path(path, &mi, &k)) return k >= 0 ? RES_PATH_EXISTS : RES_FAIL;
    HP_EX(path, 1); RW_CREATE();
    if (mkdir(hp, 0755)) return err_res("mkdir", hp);
    if (set_guest_name(hp, path)) { int e = errno; rmdir(hp); errno = e; return err_res("mkdir name", hp); }
    return RES_OK; }
// Delete one directory entry: a directory with its tree, anything else (a symlink too, never followed) with unlink. lstat, not d_type: a filesystem may report DT_UNKNOWN
static int rm_entry(const char *c) {
    struct stat st; if (lstat(c, &st)) return -1;
    return S_ISDIR(st.st_mode) ? rm_tree(c) : unlink(c);
}
// The next entry of a directory, without . and ..: NULL at its end with errno 0, NULL with errno set when reading failed (readdir answers both with NULL; only errno tells them apart)
static struct dirent *dir_next(DIR *d) {
    struct dirent *e;
    do { errno = 0; e = readdir(d); } while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
    return e;
}
// Stops at the first child that fails and returns -1 with its errno (or the directory read's); rmdir only once every child is gone
static int empty_dir(const char *p) {
    struct stat st; if (lstat(p, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }   // a symlink to a directory is not entered: opendir would follow it and empty its target
    DIR *d = opendir(p); if (!d) return -1;
    struct dirent *e; char c[1024]; int rc = 0;
    while ((e = dir_next(d))) {
        if (snprintf(c, sizeof c, "%s/%s", p, e->d_name) >= (int)sizeof c) { errno = ENAMETOOLONG; break; }
        if ((rc = rm_entry(c))) break;   // keep the first failure, before readdir can clear errno
    }
    int err = errno; closedir(d);
    if (rc || err) { errno = err; return -1; }
    return 0;
}
static int rm_tree(const char *p) { return empty_dir(p) ? -1 : rmdir(p); }

// host_path_ex has resolved repeated separators and dot components. A mounted
// working directory must survive deletion so the next create and commit work.
static int mount_root(const char *hp) {
    for (int i = 0; i < g_nmnt; i++)
        if (!g_mnt[i].released && !strcmp(g_mnt[i].dir, hp)) return 1;
    return 0;
}
static int rm_guest_tree(const char *hp) { return mount_root(hp) ? empty_dir(hp) : rm_tree(hp); }
HLE_FORCE("_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc", "fsp-srv → recursive delete (only inside writable mounts)", Result, h_fs_DeleteDirRec, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc", Result (*)(const char *), path);
    HP(path); RW(); return rm_guest_tree(hp) ? err_res("rmtree", hp) : RES_OK;
}
// empty a directory and keep the directory itself (13 Sentinels)
HLE_FORCE("_ZN2nn2fs25CleanDirectoryRecursivelyEPKc", "fsp-srv → recursively deletes the directory's contents and keeps the directory (only inside writable mounts)", Result, h_fs_CleanDirRec, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs25CleanDirectoryRecursivelyEPKc", Result (*)(const char *), path);
    HP(path); RW();
    return empty_dir(hp) ? err_res("cleandir", hp) : RES_OK;
}
// file data cache (a global read cache in the fs process): the host reads through the page cache and leaves the buffer unused
HLE_FORCE("_ZN2nn2fs25EnableGlobalFileDataCacheEPvm", "fsp-srv global read cache; unused by the host", void, h_fs_EnableGlobalCache, void *buf, size_t sz) { (void)buf; (void)sz; }
// the same cache for one file (SDK 11, Big Brain Academy: Brain vs. Brain; the game does not read the result)
HLE_FORCE("_ZN2nn2fs29EnableIndividualFileDataCacheEPKcPvm", "fsp-srv read cache for one file; unused by the host", Result, h_fs_EnableFileCache, const char *path, void *buf, size_t sz) {
    (void)path; (void)buf; (void)sz; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs30DisableIndividualFileDataCacheEPKc", "fsp-srv read cache for one file; unused by the host", void, h_fs_DisableFileCache, const char *path) { (void)path; }
HLE_FORCE("_ZN2nn2fs26DisableGlobalFileDataCacheEv", "fsp-srv global read cache; unused by the host (DRAGON QUEST XI S's nninitStartup turns it off again after its start-up thread)", void, h_fs_DisableGlobalCache, void) {}
// SDK 11 (Metroid Dread): delete an empty directory
HLE_FORCE("_ZN2nn2fs15DeleteDirectoryEPKc", "fsp-srv → rmdir(2) (the directory must be empty)", Result, h_fs_DeleteDir, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs15DeleteDirectoryEPKc", Result (*)(const char *), path);
    HP(path); RW();
    if (mount_root(hp)) {
        DIR *d = opendir(hp); if (!d) return err_res("rmdir", hp);
        int e = dir_next(d) ? ENOTEMPTY : errno;
        closedir(d);
        if (!e) return RES_OK;
        if (e == ENOTEMPTY) return RES_DIR_NOT_EMPTY;
        errno = e; return err_res("rmdir", hp);
    }
    if (!rmdir(hp)) return RES_OK;
    return errno == ENOTEMPTY || errno == EEXIST ? RES_DIR_NOT_EMPTY : err_res("rmdir", hp);   // POSIX allows either for a directory with entries
}
static Result rename_entry(const char *from, const char *to, const char *sym) {
    // Horizon compares guest mount names even when two mounts share a host directory.
    const char *from_sep = strchr(from, ':'), *to_sep = strchr(to, ':');
    if (from_sep && from_sep != from && to_sep && to_sep != to) {
        size_t from_len = (size_t)(from_sep - from), to_len = (size_t)(to_sep - to);
        if (from_len != to_len || memcmp(from, to, from_len)) return RES_RENAME_OTHER_FS;
    }

    if (from_sep && to_sep) SDK_PATH(from, sym, Result (*)(const char *, const char *), from, to);
    HP(from); RW(); char hp2[1024];
    if (mount_root(hp)) { errno = EBUSY; return err_res("rename mount root", hp); }
    if (!host_path_ex(to, hp2, sizeof hp2, NULL, 1)) return err_res("rename path", to);
    if (!access(hp2, F_OK)) return RES_PATH_EXISTS;
    if (rename(hp, hp2)) return err_res("rename", hp);
    if (dm_fs_test_fail("guestname") || set_guest_name(hp2, to)) { int e = errno ? errno : EIO;
        if (dm_fs_test_fail("renameback") || rename(hp2, hp)) {   // the rollback fails too: the file stays at the new path with wrong guest-name metadata; do not exit -- inside a transactional save, this transaction's commit is refused (committed version unchanged; recloning restores it)
            int from_txn = in_txn_dir(hp), to_txn = in_txn_dir(hp2);
            LOG("[RED] fs rename: writing the name metadata failed and so did the rollback errno=%d: %s stays at the new path%s", errno, hp2, from_txn >= 0 || to_txn >= 0 ? ", the affected save commit(s) will be refused" : "");
            if (from_txn >= 0) save_poison_txn(from_txn, e);
            if (to_txn >= 0 && to_txn != from_txn) save_poison_txn(to_txn, e);
        }
        errno = e; return err_res("rename name", hp2); }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs10RenameFileEPKcS2_", "fsp-srv → rename(2)", Result, h_fs_RenameFile, const char *from, const char *to) { dm_thread_service_request(); return rename_entry(from, to, "_ZN2nn2fs10RenameFileEPKcS2_"); }
// The Great Ace Attorney Chronicles (SDK 10) imports it; a directory carries its guest name the same way as a file
HLE_FORCE("_ZN2nn2fs15RenameDirectoryEPKcS2_", "fsp-srv → rename(2) of a directory", Result, h_fs_RenameDir, const char *from, const char *to) { dm_thread_service_request(); return rename_entry(from, to, "_ZN2nn2fs15RenameDirectoryEPKcS2_"); }
HLE_FORCE("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", "fsp-srv → stat(2)", Result, h_fs_GetEntryType, int32_t *out, const char *path) { dm_thread_service_request();
    SDK_PATH(path, "_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", Result (*)(int32_t *, const char *), out, path);
    int mi; int64_t k;
    if (img_path(path, &mi, &k)) { if (k < 0) return err_res("stat", path); if (img_serve(&g_mnt[mi], k, path) < 0) return RES_PATH_NOT_FOUND; *out = g_mnt[mi].img->e[k].type ? ENT_FILE : ENT_DIR; return RES_OK; }   // a damaged .zs without a substitute is "not found" here too (img_serve)
    HP(path); struct stat st;
    if (stat(hp, &st)) return err_res("stat", hp);
    *out = S_ISDIR(st.st_mode) ? ENT_DIR : ENT_FILE; return RES_OK;
}

// ---------- Directories ----------
typedef struct {
    DIR *d; char path[1024]; DIR *od; char opath[1024];
    const romfs_img *img; uint64_t img_first, img_count, img_pos;
    DirectoryEntry *snap; int64_t nsnap, psnap;
    const char **snap_sorted;
    int mode;
} dirh_t;
static int cstr_ptr_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}
static int snap_has_name(const dirh_t *h, const char *s, size_t len) {
    if (!h->snap_sorted) return 0;
    size_t lo = 0, hi = (size_t)h->nsnap;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const char *m = h->snap_sorted[mid];
        int c = strncmp(m, s, len);
        if (!c) c = (m[len] != '\0');
        if (!c) return 1;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return 0;
}
static int img_dir_has_name(const romfs_img *m, uint64_t first, uint64_t count, const char *name) {
    size_t len = strlen(name);
    uint64_t lo = first, hi = first + count;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        const img_ent *x = &m->e[mid];
        int c = memcmp(m->names + x->name, name, x->nlen < len ? x->nlen : len);
        if (!c) c = (x->nlen > len) - (x->nlen < len);
        if (!c) return 1;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return 0;
}
typedef struct { const char *name; size_t at; } name_at;
static int name_at_cmp(const void *a, const void *b) {
    const name_at *x = a, *y = b; int c = strcmp(x->name, y->name);
    return c ? c : (x->at > y->at) - (x->at < y->at);
}
// The first of each name in names[0..n), in the order they came (overlay folders, then the base); returns how many are left. One sort: a scan of the names so far
// for each name was quadratic, 722 million comparisons and 3.6 s of OpenDirectory under the path lock for a folder of 38,000 entries (synthetic; Engage's voice bank folders are this size), with DM_ROMFS_OVERLAY set
static size_t names_first(char (*names)[0x301], size_t n) {
    name_at *by = malloc((n ? n : 1) * sizeof *by); uint8_t *again = calloc(n ? n : 1, 1);
    if (!by || !again) die("rom overlay directory snapshot allocation failed");
    for (size_t i = 0; i < n; i++) by[i] = (name_at){names[i], i};
    qsort(by, n, sizeof *by, name_at_cmp);
    for (size_t k = 1; k < n; k++) if (!strcmp(by[k].name, by[k - 1].name)) again[by[k].at] = 1;
    size_t m = 0;
    for (size_t i = 0; i < n; i++) if (!again[i]) { if (m != i) memcpy(names[m], names[i], sizeof names[0]); m++; }
    free(again); free(by);
    return m;
}
// 0, or -1 with errno set when a folder of the overlay cannot be read: nothing is kept. rest is already forward-slash and parent-normalized.
// For an image base, only the physical overlay layers are materialized into h->snap; the sorted image child run is attached to h->img and streamed without copying or per-child lookups.
static int dir_snapshot(dirh_t *h, const mount_t *m, const char *rest) {
    char *roots = strdup(m->overlay);
    size_t cap = 64; char (*names)[0x301] = malloc(cap * sizeof *names);
    const char **all = calloc(65, sizeof *all);
    char *parent = malloc(1024), *guest = malloc(0x301), *rel = malloc(2048), *resolved = malloc(1024);
    if (!roots || !names || !all || !parent || !guest || !rel || !resolved) die("rom overlay directory snapshot allocation failed");
    size_t nn = 0; int nr = 0, err = 0;
    if (!m->img) all[nr++] = m->dir;
    char *save = NULL;
    for (char *root = strtok_r(roots, ":", &save); root && nr < 65; root = strtok_r(NULL, ":", &save)) all[nr++] = root;
    for (int ri = nr - 1; ri >= 0; ri--) {
        if (!root_path(all[ri], rest, parent, 1024)) continue;
        DIR *x = opendir(parent);
        if (!x) { if (errno == ENOENT || errno == ENOTDIR) continue; err = errno; break; }
        for (;;) {
            errno = 0;
            struct dirent *e = readdir(x);
            if (!e) { err = errno; break; }
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (!guest_name(parent, e->d_name, guest, 0x301)) continue;
            if (nn == cap && !(names = realloc(names, (cap *= 2) * sizeof *names))) die("rom overlay directory snapshot allocation failed");
            strlcpy(names[nn++], guest, sizeof names[0]);
        }
        closedir(x);
        if (err) break;
    }
    if (!err && nn) {
        nn = names_first(names, nn);
        h->snap = calloc(nn, sizeof *h->snap); h->nsnap = (int64_t)nn;
        if (!h->snap) die("rom overlay directory snapshot allocation failed");
        for (size_t j = 0; j < nn; j++) {
            strlcpy(h->snap[j].name, names[j], sizeof h->snap[j].name);
            snprintf(rel, 2048, "%s/%s", rest, names[j]);
            struct stat st;
            if (rom_overlay_path(m, rel, resolved, 1024) && !stat(resolved, &st)) {
                h->snap[j].type = S_ISDIR(st.st_mode) ? ENT_DIR : ENT_FILE;
                h->snap[j].size = S_ISDIR(st.st_mode) ? 0 : st.st_size;
            }
        }
    }
    if (!err && m->img) {
        int64_t dk = img_find(m->img, rest);
        if (dk >= 0 && !m->img->e[dk].type) {
            h->img = m->img; h->img_first = m->img->e[dk].a; h->img_count = m->img->e[dk].b; h->img_pos = 0;
            if (nn) {
                h->snap_sorted = malloc(nn * sizeof *h->snap_sorted);
                if (!h->snap_sorted) die("rom overlay directory snapshot allocation failed");
                for (size_t j = 0; j < nn; j++) h->snap_sorted[j] = h->snap[j].name;
                qsort(h->snap_sorted, nn, sizeof *h->snap_sorted, cstr_ptr_cmp);
            }
        }
    }
    free(resolved); free(rel); free(guest); free(parent); free(all); free(names); free(roots);
    if (err) { errno = err; return -1; }
    return 0;
}
HLE_FORCE("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", "fsp-srv → opendir(3)", Result, h_fs_OpenDirectory, uint64_t *out, const char *path, int mode) { dm_thread_service_request();
    Result (*sdk_open)(uint64_t *, const char *, int) = sdk_path_call(path, "_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci");
    if (sdk_open) return sdk_opened(sdk_open(out, path, mode), out, "_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE");
    if (!path) { errno = EINVAL; return RES_FAIL; }
    char fwd[1024], normed[1024], norm_path[1024];
    const char *p = fwd_slashes(path, fwd, sizeof fwd), *c = strchr(p, ':'), *rest = NULL, *open_path = p;
    if (c) {
        rest = normalize_rest(c + 1, normed, sizeof normed);
        if (!rest) return err_res("opendir", path);
        if (rest != c + 1) {
            if (snprintf(norm_path, sizeof norm_path, "%.*s:%s", (int)(c - p), p, rest) >= (int)sizeof norm_path) {
                errno = ENAMETOOLONG; return err_res("opendir", path);
            }
            open_path = norm_path;
        }
    }
    int mi; int64_t k;
    if (img_path(open_path, &mi, &k)) {   // an image directory: its children are one immutable run in the image index, streamed by cursor without allocating a snapshot
        if (k >= 0 && g_mnt[mi].img->e[k].type) errno = ENOTDIR, k = -1;
        if (k < 0) return err_res("opendir", path);
        const romfs_img *m = g_mnt[mi].img; const img_ent *x = &m->e[k];
        dirh_t *h = calloc(1, sizeof *h);
        if (!h) return err_res("directory allocation", path);
        h->img = m; h->img_first = x->a; h->img_count = x->b; h->mode = mode; strlcpy(h->path, open_path, sizeof h->path);
        *out = (uint64_t)h; return RES_OK;
    }
    HP(open_path); DIR *d = opendir(hp);
    if (!d) return err_res("opendir", hp);
    dirh_t *h = calloc(1, sizeof *h);
    if (!h) { int e = errno; closedir(d); errno = e; return err_res("directory allocation", hp); }
    h->d = d; strlcpy(h->path, hp, sizeof h->path); h->mode = mode;
    if (c) for (int i = 0; i < g_nmnt; i++) if (g_mnt[i].overlay[0] && mnt_is(&g_mnt[i], p, (size_t)(c - p))) {
        if (dir_snapshot(h, &g_mnt[i], rest)) { int err = errno; closedir(d); free(h); errno = err; return err_res("opendir", hp); }
        closedir(d); h->d = NULL;
        break;
    }
    *out = (uint64_t)h; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", "fsp-srv → readdir(3)", Result, h_fs_ReadDirectory, int64_t *count, DirectoryEntry *ents, uint64_t hh, int64_t max) { dm_thread_service_request();
    SDK_HANDLE(hh, "_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", Result (*)(int64_t *, DirectoryEntry *, uint64_t, int64_t), RES_FAIL, count, ents, hh, max);
    if (!hh) { *count = 0; return RES_FAIL; }
    PATH_LOCK(); dirh_t *h = (dirh_t *)hh; int64_t n = 0; struct dirent *e;
    if (!h->d) {
        while (n < max && h->psnap < h->nsnap) {
            DirectoryEntry *src = &h->snap[h->psnap++];
            if (!(h->mode & (src->type == ENT_DIR ? DIRMODE_DIR : DIRMODE_FILE))) continue;
            ents[n++] = *src;
        }
        while (n < max && h->img && h->img_pos < h->img_count) {
            const img_ent *c = &h->img->e[h->img_first + h->img_pos++];
            if (!(h->mode & (c->type ? DIRMODE_FILE : DIRMODE_DIR))) continue;
            size_t l = c->nlen < sizeof ents[0].name ? c->nlen : sizeof ents[0].name - 1;
            if (snap_has_name(h, h->img->names + c->name, l)) continue;
            DirectoryEntry *o = &ents[n++]; memset(o, 0, sizeof *o);
            memcpy(o->name, h->img->names + c->name, l);
            o->type = c->type ? ENT_FILE : ENT_DIR; o->size = c->type ? (int64_t)c->b : 0;
        }
        *count = n; return RES_OK;
    }
    int dfd = dirfd(h->d);
    while (n < max && (e = readdir(h->d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        // a directory's type comes from d_type without stat; files need a size, taken with fstatat relative to the directory fd (following links, like the old stat)
        struct stat st; int isdir;
        if (e->d_type == DT_DIR) isdir = 1;
        else { if (fstatat(dfd, e->d_name, &st, 0)) continue; isdir = S_ISDIR(st.st_mode); }
        if (!(h->mode & (isdir ? DIRMODE_DIR : DIRMODE_FILE))) continue;
        DirectoryEntry *o = &ents[n++]; memset(o, 0, sizeof *o);
        if (!guest_name(h->path, e->d_name, o->name, sizeof o->name)) { char c[1280]; snprintf(c, sizeof c, "%s/%s", h->path, e->d_name); *count = n - 1; return err_res("directory name", c); }
        o->type = isdir ? ENT_DIR : ENT_FILE; o->size = isdir ? 0 : st.st_size;
    }
    *count = n; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", "fsp-srv → closedir(3)", void, h_fs_CloseDirectory, uint64_t hh) { dm_thread_service_request();
    if (sdk_handle_known(hh)) {   // forgotten first, as in CloseFile
        sdk_handle_forget(hh);
        void (*sdk_close)(uint64_t) = sdk_handle_sym(hh, "_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE");
        if (sdk_close) sdk_close(hh);
        return;
    }
    if (!hh) return;   // the game also closes after a failed open (handle 0): nothing to do in the original either
    dirh_t *h = (dirh_t *)hh; if (h->d) closedir(h->d); if (h->od) closedir(h->od); free(h->snap_sorted); free(h->snap); free(h);
}

// ---------- Overloads from newer SDKs (SDK 16: MountRom without a cache, ReadFile without the bytes-read output / with read options, directory entry count) ----------
HLE_FORCE("_ZN2nn2fs8MountRomEPKc", "fsp-srv; rom → host RomFS directory (overload without the cache arguments)", Result, h_fs_MountRom1, const char *name) { return h_fs_MountRom(name, NULL, 0); }
// ReadFile without the bytes-read output: the read must be complete; a short read (past the end of file) is returned as a failure
HLE_FORCE("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", "fsp-srv → pread(2), must read in full", Result, h_fs_ReadFileExact, uint64_t h, int64_t off, void *buf, size_t sz) {
    size_t got = 0; Result r = h_fs_ReadFile(&got, h, off, buf, sz);
    if (r != RES_OK) return r;
    if (got != sz) { LOG("fs ReadFile short read: fd %d offset %lld wanted %zu got %zu", fh_fd(FH_IN(h)), (long long)off, sz, got); return RES_FAIL; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE", "fsp-srv → pread(2) (overload with read options, which the host ignores)", Result, h_fs_ReadFileOpt,
          size_t *out, uint64_t h, int64_t off, void *buf, size_t sz, const void *opt) { (void)opt; return h_fs_ReadFile(out, h, off, buf, sz); }
// With read options and no bytes-read output: must read in full, like h_fs_ReadFileExact. Unhooked, the SDK's own reads the host's handle as a FileAccessor* (SD GUNDAM G GENERATION CROSS RAYS)
HLE_FORCE("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvmRKNS0_10ReadOptionE", "fsp-srv → pread(2), must read in full (overload with read options, which the host ignores)", Result, h_fs_ReadFileExactOpt,
          uint64_t h, int64_t off, void *buf, size_t sz, const void *opt) { (void)opt; return h_fs_ReadFileExact(h, off, buf, sz); }
HLE_FORCE("_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", "fsp-srv; directory entry count (filtered by the mode given at open, read position untouched)", Result, h_fs_DirCount, int64_t *out, uint64_t hh) { dm_thread_service_request();
    SDK_HANDLE(hh, "_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", Result (*)(int64_t *, uint64_t), RES_FAIL, out, hh);
    PATH_LOCK(); dirh_t *h = (dirh_t *)hh; int64_t n = 0;
    if (!h->d) {
        int want = h->mode & (DIRMODE_DIR | DIRMODE_FILE);
        if (want) {
            for (int64_t i = 0; i < h->nsnap; i++)
                if (want & (h->snap[i].type == ENT_DIR ? DIRMODE_DIR : DIRMODE_FILE)) n++;
            if (h->img) {
                if (want == (DIRMODE_DIR | DIRMODE_FILE)) {
                    int64_t dup = 0;
                    for (int64_t i = 0; i < h->nsnap; i++)
                        dup += img_dir_has_name(h->img, h->img_first, h->img_count, h->snap[i].name);
                    n += (int64_t)h->img_count - dup;
                } else {
                    for (uint64_t i = 0; i < h->img_count; i++) {
                        const img_ent *c = &h->img->e[h->img_first + i];
                        if (!(want & (c->type ? DIRMODE_FILE : DIRMODE_DIR))) continue;
                        size_t l = c->nlen < sizeof((DirectoryEntry *)0)->name ? c->nlen : sizeof((DirectoryEntry *)0)->name - 1;
                        if (snap_has_name(h, h->img->names + c->name, l)) continue;
                        n++;
                    }
                }
            }
        }
        *out = n; return RES_OK;
    }
    DIR *d = opendir(h->path); if (!d) return err_res("opendir", h->path);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[1280]; snprintf(c, sizeof c, "%s/%s", h->path, e->d_name);
        struct stat st; if (stat(c, &st)) continue;
        if (h->mode & (S_ISDIR(st.st_mode) ? DIRMODE_DIR : DIRMODE_FILE)) n++;
    }
    closedir(d); *out = n; return RES_OK;
}
// Whether the user's save data exists: the first user's directory is created at mount time, so from the game's point of view it always exists; another user's once
// EnsureSaveData made it. A game asks before it offers to make one (Super Mario Bros. Wonder keeps a save file per user)
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE", "fsp-srv; save data exists: the first user's always, another user's once made (returns bool)", unsigned, h_fs_SaveExists, const void *uid) { return (unsigned)h_fs_SaveExisting(DM_GAME_PROGRAM_ID, uid); }
// File system access log and thread priority: on the real device both ask fsp-srv (the access log switch lives in the service); the host has no access log and priority does not affect pread
HLE_FORCE("_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE", "fsp-srv; file read priority, ignored by the host", void, h_fs_SetPrio, int prio) { (void)prio; }
HLE_FORCE("_ZN2nn2fs6detail18IsEnabledAccessLogEj", "fsp-srv; access log always off (returns bool)", unsigned, h_fs_AccessLogMask, unsigned mask) { (void)mask; return 0; }
HLE_FORCE("_ZN2nn2fs6detail18IsEnabledAccessLogEv", "fsp-srv; access log always off (returns bool)", unsigned, h_fs_AccessLog, void) { return 0; }

// BCAT is a title's read-only delivery cache. The guest uses fixed-size directory and file names
// and sees the imported payloads, independent of its account and device saves.
#define BCAT_NAME_SIZE 32
#define RES_BCAT_DENIED 0x107Au      // 2122-0008: internet request denied
typedef struct { char name[BCAT_NAME_SIZE]; int64_t size; uint8_t digest[16]; } bcat_entry;
_Static_assert(sizeof(bcat_entry) == 0x38, "BCAT directory entry ABI");

static int bcat_root(void) {
    const char *dir = getenv("DM_BCAT_DIR");
    char path[PATH_MAX];
    if (!dir || !*dir) {
        const char *root = getenv("DM_ROOT"), *home = getenv("HOME");
        if (!root && !home) return -1;
        int n = snprintf(path, sizeof path, "%s%s/bcat/%016llX", root ? root : home,
                         root ? "" : "/dm-work", (unsigned long long)DM_GAME_PROGRAM_ID);
        if (n < 0 || (size_t)n >= sizeof path) return -1;
        dir = path;
    }
    return open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static int bcat_component(const char *name, size_t len, int directory) {
    if (!len || len >= BCAT_NAME_SIZE || name[len - 1] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || (!directory && c == '.')) continue;
        return 0;
    }
    return 1;
}

static int bcat_open_dir(const char *name, size_t len) {
    if (!bcat_component(name, len, 1)) return -1;
    int root = bcat_root();
    if (root < 0) return -1;
    char part[BCAT_NAME_SIZE] = {0};
    memcpy(part, name, len);
    int fd = openat(root, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(root);
    return fd;
}

// BCAT uses the MD5 of the payload for its directory entries.
static void bcat_md5_block(uint32_t hash[4], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const unsigned shifts[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    uint32_t words[16];
    memcpy(words, block, sizeof words);   // the host targets are little-endian
    uint32_t a = hash[0], b = hash[1], c = hash[2], d = hash[3];
    for (unsigned i = 0; i < 64; i++) {
        uint32_t f;
        unsigned j;
        switch (i / 16) {
        case 0: f = (b & c) | (~b & d); j = i; break;
        case 1: f = (d & b) | (~d & c); j = 5 * i + 1; break;
        case 2: f = b ^ c ^ d; j = 3 * i + 5; break;
        default: f = c ^ (b | ~d); j = 7 * i; break;
        }
        uint32_t x = a + f + k[i] + words[j % 16];
        unsigned s = shifts[i / 16][i % 4];
        a = d; d = c; c = b; b += (x << s) | (x >> (32 - s));
    }
    hash[0] += a; hash[1] += b; hash[2] += c; hash[3] += d;
}

static int bcat_md5(int fd, uint8_t digest[16]) {
    uint32_t hash[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint8_t buf[4096];
    off_t off = 0;
    size_t tail = 0;
    for (;;) {
        ssize_t n = pread(fd, buf + tail, sizeof buf - tail, off);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) break;
        off += n;
        size_t used = tail + (size_t)n, full = used & ~(size_t)63;
        for (size_t i = 0; i < full; i += 64) bcat_md5_block(hash, buf + i);
        tail = used - full;
        memmove(buf, buf + full, tail);
    }
    size_t padded = tail < 56 ? 64 : 128;
    memset(buf + tail, 0, padded - tail);
    buf[tail] = 0x80;
    uint64_t bits = (uint64_t)off * 8;
    memcpy(buf + padded - 8, &bits, 8);
    for (size_t i = 0; i < padded; i += 64) bcat_md5_block(hash, buf + i);
    memcpy(digest, hash, 16);
    return 0;
}

HLE_FORCE("_ZN2nn4bcat10InitializeEv", "initialize local BCAT storage", void, h_bcat_Init, void) {}
HLE_FORCE("_ZN2nn4bcat25MountDeliveryCacheStorageEv", "open the title's local delivery cache", Result, h_bcat_Mount, void) {
    int fd = bcat_root();
    if (fd < 0) return RES_FAIL;
    close(fd);
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat27UnmountDeliveryCacheStorageEv", "release the local delivery cache", void, h_bcat_Unmount, void) {}
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgressC1Ev", "initialize BCAT sync progress", void, h_bcat_ProgCtor, Result *self) {
    *self = RES_BCAT_DENIED;
}
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgressD1Ev", "release BCAT sync progress", void, h_bcat_ProgDtor, Result *self) { (void)self; }
HLE_FORCE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressE", "resolve BCAT sync from the local cache", Result, h_bcat_Sync, Result *progress) {
    *progress = h_bcat_Mount() == RES_OK ? RES_OK : RES_BCAT_DENIED;
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressEPKc", "resolve BCAT directory sync from the local cache",
          Result, h_bcat_SyncDir, Result *progress, const char *name) {
    int fd = name ? bcat_open_dir(name, strnlen(name, BCAT_NAME_SIZE)) : -1;
    *progress = fd < 0 ? RES_BCAT_DENIED : RES_OK;
    if (fd >= 0) close(fd);
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgress6UpdateEv", "local BCAT sync completes when requested", void, h_bcat_ProgUpdate, void *self) { (void)self; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress9GetStatusEv", "local BCAT sync status: Done", int, h_bcat_ProgStatus, const void *self) { (void)self; return 9; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress9GetResultEv", "local BCAT sync result", Result, h_bcat_ProgResult, const Result *self) { return *self; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress13GetWholeTotalEv", "bytes to download for local BCAT sync", int64_t, h_bcat_ProgTotal, const void *self) {
    (void)self;
    return 0;
}
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress18GetWholeDownloadedEv", "bytes downloaded by local BCAT sync", int64_t, h_bcat_ProgDownloaded, const void *self) {
    return h_bcat_ProgTotal(self);
}

HLE_FORCE("_ZN2nn4bcat31EnumerateDeliveryCacheDirectoryEPiPNS0_13DirectoryNameEi", "list the title's delivery directories",
          Result, h_bcat_Enumerate, int *out, char (*names)[BCAT_NAME_SIZE], int capacity) {
    *out = 0;
    int fd = bcat_root();
    if (fd < 0) return RES_PATH_NOT_FOUND;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return RES_FAIL; }
    struct dirent *e;
    while (*out < capacity && (e = readdir(dir))) {
        size_t n = strlen(e->d_name);
        struct stat st;
        if (!bcat_component(e->d_name, n, 1) ||
            fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(st.st_mode)) continue;
        memset(names[*out], 0, BCAT_NAME_SIZE);
        memcpy(names[(*out)++], e->d_name, n);
    }
    closedir(dir);
    return RES_OK;
}

HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectoryC1Ev", "initialize a local delivery directory", void, h_bcat_DirCtor, DIR **self) { *self = NULL; }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory5CloseEv", "close a local delivery directory", void, h_bcat_DirClose, DIR **self) {
    if (*self) { closedir(*self); *self = NULL; }
}
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectoryD1Ev", "release a local delivery directory", void, h_bcat_DirDtor, DIR **self) { h_bcat_DirClose(self); }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory4OpenEPKc", "open a local delivery directory", Result, h_bcat_DirOpen, DIR **self, const char *name) {
    int fd = name ? bcat_open_dir(name, strnlen(name, BCAT_NAME_SIZE)) : -1;
    if (fd < 0) return RES_PATH_NOT_FOUND;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return RES_FAIL; }
    h_bcat_DirClose(self);
    *self = dir;
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory4OpenERKNS0_13DirectoryNameE", "open a local delivery directory by name",
          Result, h_bcat_DirOpenName, DIR **self, const char *name) { return h_bcat_DirOpen(self, name); }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory4ReadEPiPNS0_27DeliveryCacheDirectoryEntryEi", "read delivery file names, sizes and digests",
          Result, h_bcat_DirRead, DIR **self, int *out, bcat_entry *entries, int capacity) {
    *out = 0;
    if (!*self) return RES_FAIL;
    struct dirent *e;
    while (*out < capacity && (e = readdir(*self))) {
        size_t n = strlen(e->d_name);
        if (!bcat_component(e->d_name, n, 0) || e->d_name[0] == '.') continue;
        int fd = openat(dirfd(*self), e->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) continue;
        struct stat st;
        bcat_entry entry = {0};
        int valid = !fstat(fd, &st) && S_ISREG(st.st_mode) && !bcat_md5(fd, entry.digest);
        close(fd);
        if (!valid) continue;
        memcpy(entry.name, e->d_name, n);
        entry.size = st.st_size;
        entries[(*out)++] = entry;
    }
    return RES_OK;
}

HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory8GetCountEv", "count files in a delivery directory",
          int, h_bcat_DirCount, DIR **self) {
    if (!*self) return 0;
    int fd = openat(dirfd(*self), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return 0;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return 0; }
    int count = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        struct stat st;
        if (e->d_name[0] != '.' && bcat_component(e->d_name, strlen(e->d_name), 0) &&
            !fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode)) count++;
    }
    closedir(dir);
    return count;
}

HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFileC1Ev", "initialize a local delivery file", void, h_bcat_FileCtor, int *self) { *self = -1; }
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile5CloseEv", "close a local delivery file", void, h_bcat_FileClose, int *self) {
    if (*self >= 0) { close(*self); *self = -1; }
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFileD1Ev", "release a local delivery file", void, h_bcat_FileDtor, int *self) { h_bcat_FileClose(self); }

static Result bcat_open_file(int *self, const char *dir, size_t dir_len, const char *file) {
    if (!bcat_component(file, strnlen(file, BCAT_NAME_SIZE), 0)) return RES_PATH_NOT_FOUND;
    int root = bcat_open_dir(dir, dir_len);
    if (root < 0) return RES_PATH_NOT_FOUND;
    int fd = openat(root, file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    close(root);
    if (fd < 0) return RES_PATH_NOT_FOUND;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return RES_PATH_NOT_FOUND; }
    h_bcat_FileClose(self);
    *self = fd;
    return RES_OK;
}

HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4OpenEPKc", "open a read-only delivery file by path",
          Result, h_bcat_FileOpen, int *self, const char *path) {
    if (!path) return RES_PATH_NOT_FOUND;
    if (*path == '/') path++;
    const char *sep = strchr(path, '/');
    Result ret = sep ? bcat_open_file(self, path, (size_t)(sep - path), sep + 1) : RES_PATH_NOT_FOUND;
    NET_TRACE("bcat::FileOpen %.63s -> %#x", path, ret);
    return ret;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4OpenERKNS0_13DirectoryNameERKNS0_8FileNameE", "open a read-only delivery file by name",
          Result, h_bcat_FileOpenName, int *self, const char *dir, const char *file) {
    Result ret = bcat_open_file(self, dir, strnlen(dir, BCAT_NAME_SIZE), file);
    NET_TRACE("bcat::FileOpen %.31s/%.31s -> %#x", dir, file, ret);
    return ret;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile7GetSizeEv", "size of a delivery file", int64_t, h_bcat_FileSize, int *self) {
    struct stat st;
    return fstat(*self, &st) ? 0 : st.st_size;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4ReadEPmlPvm", "read bytes from a delivery file", Result, h_bcat_FileRead,
          int *self, size_t *out, int64_t off, void *buf, size_t size) {
    *out = 0;
    ssize_t n;
    do { n = pread(*self, buf, size, off); } while (n < 0 && errno == EINTR);
    if (n < 0) return RES_FAIL;
    *out = (size_t)n;
    return RES_OK;
}
typedef struct { uint8_t bytes[16]; } bcat_digest;
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile9GetDigestEv", "MD5 digest of a delivery file", bcat_digest, h_bcat_FileDigest, int *self) {
    bcat_digest digest = {0};
    bcat_md5(*self, digest.bytes);
    return digest;
}

#if PLAT_ANDROID
static int g_bcat_local_gifts;
static const char *g_bcat_online_host;
int dm_bcat_local_gifts(void) { return g_bcat_local_gifts; }
const char *dm_bcat_online_host(void) { return g_bcat_online_host; }

static int bcat_has_bundle(const char *directory, const char *file, int record_size) {
    if (!strcmp(file, "*")) {
        DIR *dir = NULL;
        if (h_bcat_DirOpen(&dir, directory) != RES_OK) return 0;
        struct dirent *e;
        int count = 0, valid = 0;
        while ((e = readdir(dir))) {
            struct stat st;
            if (e->d_name[0] == '.' || !bcat_component(e->d_name, strlen(e->d_name), 0) ||
                fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
            count++;
            valid = st.st_size == record_size;
        }
        h_bcat_DirClose(&dir);
        return count == 1 && valid;
    }
    int fd = -1;
    if (bcat_open_file(&fd, directory, strlen(directory), file) != RES_OK) return 0;
    int64_t size = h_bcat_FileSize(&fd);
    h_bcat_FileClose(&fd);
    return size > 0 && size % record_size == 0;
}

void dm_bcat_prepare_local_gifts(module_t *m) {
    if (m->nro || strcmp(m->name, "main")) return;
#ifdef DM_GAME_LOCAL_BCAT
    static const struct {
        const char *build, *directory, *file;
        int record_size;
        const char *host;
#ifdef DM_GAME_CATALOG
    } all[][DM_WIDTH_LOCAL_BCAT] = DM_GAME_LOCAL_BCAT;
    __auto_type deliveries = all[DM_INDEX_LOCAL_BCAT];
    size_t count = DM_GAME_NLOCAL_BCAT;
#else
    } deliveries[] = DM_GAME_LOCAL_BCAT;
    size_t count = sizeof deliveries / sizeof deliveries[0];
#endif
    for (size_t i = 0; i < count; i++) {
        if (strcmp(m->build_id, deliveries[i].build) ||
            !bcat_has_bundle(deliveries[i].directory, deliveries[i].file, deliveries[i].record_size)) continue;
        g_bcat_local_gifts = 1;
        g_bcat_online_host = deliveries[i].host;
        LOG("BCAT: local delivery cache is available");
        return;
    }
#endif

    // Z-A 2.0.2's Mystery Gift request list reaches the publisher login before BCAT.
    // With local gift data, set the login's state to complete and take its existing
    // success callback. The account and clock shims below that path use host data.
    const size_t offset = 0x191f2c4;
    static const uint32_t expected[] = {0xb9405268, 0x71000d1f, 0x54000a00};
    static const uint32_t completed[] = {0x52800048, 0xb9005268, 0x14000034};
    if (DM_GAME_PROGRAM_ID != 0x0100F43008C44000ull ||
        strcmp(m->build_id, "b1f12fd919eae86ab8a978317677e64b") ||
        m->text_end < offset + sizeof expected || !bcat_has_bundle("normal", "distribution_internet", 0x2c8)) return;
    uint8_t *code = m->base + offset;
    if (memcmp(code, expected, sizeof expected)) {
        LOG("[RED] BCAT: Z-A Mystery Gift login instructions differ from the registered build");
        return;
    }
    memcpy(code, completed, sizeof completed);
    __builtin___clear_cache((char *)code, (char *)code + sizeof completed);
    g_bcat_local_gifts = 1;
    LOG("BCAT: local Mystery Gift is available");
}
#endif
