// The pipeline cache file and its stamp on disk (dm/gfx/vk_android/vka_pcfile.h; vka_pso.c save_now, pc_open_once): which pairs are read back, and saves that end at any step.
// A child process makes the saves and ends (_exit, stdio unflushed) at its k-th file operation; the parent then reads what is there as the next run does
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static int step, stop_at = -1, syncs; static const char *refuse;   // refuse: a path whose opening fails
static void op(void) { if (step++ == stop_at) _exit(0); }
static FILE *t_fopen(const char *p, const char *m) { op(); return refuse && !strcmp(p, refuse) ? NULL : fopen(p, m); }
static size_t t_fwrite(const void *d, size_t s, size_t n, FILE *f) { size_t r = fwrite(d, s, n / 2, f); fflush(f); op(); return r + fwrite((const char *)d + s * (n / 2), s, n - n / 2, f); }   // (half written)
static int t_fflush(FILE *f) { op(); return fflush(f); }
static int t_fclose(FILE *f) { op(); return fclose(f); }
static int t_rename(const char *a, const char *b) { op(); return rename(a, b); }
static int t_fsync(int fd) { (void)fd; op(); syncs++; return 0; }
#define fopen t_fopen
#define fwrite t_fwrite
#define fflush t_fflush
#define fclose t_fclose
#define rename t_rename
#define fsync t_fsync
#include "../../gfx/vk_android/vka_pcfile.h"
#undef fopen
#undef fwrite
#undef fflush
#undef fclose
#undef rename
#undef fsync

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
enum { LIB = 0x1234, BLOB = 5000 };
static char dir[] = "/tmp/t_pcfile_XXXXXX", path[64], lib[80], ltmp[80], btmp[80];

static uint8_t *blob(int id) { static uint8_t b[BLOB]; for (int i = 0; i < BLOB; i++) b[i] = (uint8_t)(i * 7 + id * 31 + (i >> 8)); return b; }   // cache file number id: all of one size
static uint64_t hash(int id) { return vkpg_hash64(blob(id), BLOB); }
static vkpg_pcache_stamp dev(int id) { static const uint8_t u[16] = {9}; vkpg_pcache_stamp s = {0}; vkpg_pcache_mark(&s, BLOB, 1, 2, u, hash(id)); return s; }
static char *list(uint64_t of, int n, size_t *len) { vka_pck_ent e[8]; for (int i = 0; i < n; i++) e[i] = (vka_pck_ent){(uint64_t)i + 1, 0x100u + (uint64_t)i}; return vka_pck_format(of, 0, NULL, 0, e, (size_t)n, len); }
static int save(vka_pcf_disk *d, int id, int keys, int always, int sync) {
    size_t n; char *l = list(LIB, keys, &n); vkpg_pcache_stamp s = dev(id); int r = vka_pcf_save(d, l, n, blob(id), &s, always, sync, NULL); free(l); return r;
}
static size_t get(const char *p, char *b, size_t cap) { FILE *f = fopen(p, "rb"); if (!f) return 0; size_t n = fread(b, 1, cap, f); fclose(f); return n; }
static void put(const char *p, const void *b, size_t n) { FILE *f = fopen(p, "wb"); if (f) { fwrite(b, 1, n, f); fclose(f); } }
// The next run: the number of the cache file it reads, -1 when it starts empty. *d: what it then knows, as pc_open_once sets it
static int load(vka_pcf_disk *d) {
    static char b[2 * BLOB], t[4096]; size_t n = get(path, b, sizeof b), tl = get(lib, t, sizeof t); int id = -2;
    memset(d, 0, sizeof *d); d->path = path; vkpg_lib_known(&d->lib, tl ? t : NULL, tl);
    if (!n) return -1;
    int c = vka_pcf_check(t, tl, n, vkpg_hash64(b, n)); d->unchecked = c == VKA_PCF_LEGACY;
    vka_pck_stamp s; vka_pck_parse(t, tl, &s); int same = s.lib == LIB; vka_pck_free(&s);
    if (!vka_pcf_reads(c) || !same) return -1;
    for (int i = 0; i < 8; i++) if (n == BLOB && !memcmp(b, blob(i), BLOB)) id = i;
    CHECK(id >= 0, "a file that is none of the saved ones was read");
    if (id >= 0) d->kept = dev(id);
    return id;
}
static void clean(void) { unlink(path); unlink(lib); unlink(ltmp); unlink(btmp); }
static void start(int id) { clean(); vka_pcf_disk d; load(&d); if (id >= 0) CHECK(save(&d, id, 2, 0, 0) & VKA_PCF_WROTE, "save %d", id); }

// The text: what an older host reads of it, and every cut and every flipped bit
static void test_text(void) {
    size_t ll, n; char *l = list(LIB, 3, &ll); vkpg_pcache_stamp old = dev(0); char *t = vka_pcf_seal(l, ll, BLOB, hash(1), &old, &n);
    CHECK(vka_pcf_check(t, n, BLOB, hash(1)) == VKA_PCF_OK && vka_pcf_check(t, n, BLOB, hash(0)) == VKA_PCF_OK, "both files are named");
    CHECK(vka_pcf_check(t, n, BLOB, hash(2)) == VKA_PCF_HASH && vka_pcf_check(t, n, BLOB - 1, hash(1)) == VKA_PCF_SIZE, "another file, another size");
    vka_pck_stamp a, b; vka_pck_parse(l, ll, &a); vka_pck_parse(t, n, &b);   // (vka_pck_parse is the older host's reader, unchanged)
    CHECK(b.lib == LIB && b.table && b.n == 3 && a.n == 3 && !memcmp(a.ent, b.ent, 3 * sizeof *a.ent) && a.dead == b.dead, "an older host reads the new text"); vka_pck_free(&a); vka_pck_free(&b);
    for (size_t c = 0; c < n; c++) for (int id = 1; id < 3; id++) {
        int r = vka_pcf_check(t, c, BLOB, hash(id));
        if (c == 17) CHECK(r == VKA_PCF_LEGACY, "a cut after the first line is the oldest form (known)"); else CHECK(!vka_pcf_reads(r), "cut at %zu: %d", c, r);
    }
    for (size_t i = 0; i < n * 8; i++) for (int id = 1; id < 3; id++) {
        t[i / 8] ^= (char)(1 << (i % 8)); CHECK(!vka_pcf_reads(vka_pcf_check(t, n, BLOB, hash(id))), "bit %zu", i); t[i / 8] ^= (char)(1 << (i % 8));
    }
    char *x = malloc(n + 1); memcpy(x, t, n); x[n] = '\n'; CHECK(vka_pcf_check(x, n + 1, BLOB, hash(1)) == VKA_PCF_DAMAGED, "nothing follows the end line");
    memset(x, 0, n); CHECK(vka_pcf_check(x, n, BLOB, hash(1)) == VKA_PCF_DAMAGED, "zeros"); free(x);
    CHECK(vka_pcf_check(NULL, 0, BLOB, hash(1)) == VKA_PCF_NONE, "no stamp");
    CHECK(vka_pcf_check(l, ll, BLOB, hash(5)) == VKA_PCF_LEGACY && vka_pcf_check(l, 17, BLOB, hash(5)) == VKA_PCF_LEGACY, "both older forms are read as before");
    for (size_t c = 0; c < ll; c++) if (c != 17) CHECK(!vka_pcf_reads(vka_pcf_check(l, c, BLOB, hash(5))), "an older stamp cut at %zu", c);
    { char *y = malloc(ll + 2); memcpy(y, l, ll); y[ll] = '\n'; CHECK(vka_pcf_check(y, ll + 1, BLOB, hash(5)) == VKA_PCF_DAMAGED, "an older stamp with more after it"); free(y); }
    free(t); free(l);
}

static void test_saves(void) {
    vka_pcf_disk d; start(-1); syncs = 0;
    CHECK(load(&d) == -1 && save(&d, 0, 2, 0, 0) == (VKA_PCF_WROTE | VKA_PCF_WROTE_STAMP) && load(&d) == 0, "first save");
    CHECK(save(&d, 0, 2, 0, 0) == VKA_PCF_UNCHANGED, "same file, same stamp: nothing written");
    CHECK(save(&d, 0, 3, 0, 0) == (VKA_PCF_UNCHANGED | VKA_PCF_WROTE_STAMP) && load(&d) == 0, "a shader learned: the stamp alone");
    CHECK(save(&d, 0, 3, 1, 0) == VKA_PCF_WROTE && load(&d) == 0, "always: the file again");
    for (int i = 1; i < 4; i++) { CHECK(save(&d, i, 3, 0, 0) & VKA_PCF_WROTE, "save %d", i); vka_pcf_disk e; CHECK(load(&e) == i, "read back %d", i); }
    CHECK(!syncs, "no save waited for the storage (%d)", syncs);
    CHECK(save(&d, 4, 3, 0, 1) && syncs == 2, "sync asked for: stamp and file (%d)", syncs);
    refuse = ltmp; CHECK(save(&d, 5, 3, 0, 0) == VKA_PCF_FAILED, "the stamp cannot be written"); refuse = NULL;
    { vka_pcf_disk e; CHECK(load(&e) == 4, "the old pair stays"); }
    refuse = btmp; CHECK(save(&d, 5, 3, 0, 0) & VKA_PCF_FAILED, "the file cannot be written"); refuse = NULL;
    { vka_pcf_disk e; CHECK(load(&e) == 4, "the stamp still names the old file"); }
    CHECK(save(&d, 6, 3, 0, 0) & VKA_PCF_WROTE, "the next save"); { vka_pcf_disk e; CHECK(load(&e) == 6, "read back"); }
    syncs = 0; vkpg_pcache_stamp s = dev(7); CHECK(vka_pcf_save(&d, NULL, 0, blob(7), &s, 0, 0, NULL) == VKA_PCF_WROTE && syncs == 1 && access(lib, F_OK), "no list: no stamp, and the file is synced");
    start(0); load(&d); refuse = btmp; CHECK(vka_pcf_save(&d, NULL, 0, blob(7), &s, 0, 0, NULL) == VKA_PCF_FAILED, "no list, the file cannot be written"); refuse = NULL;
    CHECK(load(&d) == 0, "the old pair stays");
    start(0); put(path, blob(7), BLOB); CHECK(load(&d) == -1, "a refused file"); refuse = btmp; s = dev(1); vka_pcf_save(&d, NULL, 0, blob(1), &s, 0, 0, NULL); refuse = NULL;
    CHECK(access(lib, F_OK) == 0 && load(&d) == -1, "its stamp stays, so it is refused again");
    // an older host's stamp would accept any file: the save that replaces it waits, the ones after it do not
    size_t ll; char *l = list(LIB, 2, &ll); put(lib, l, ll); put(path, blob(0), BLOB); free(l);
    CHECK(load(&d) == 0 && d.unchecked, "an older host's pair is read"); syncs = 0;
    CHECK(save(&d, 1, 2, 0, 0) && syncs == 2 && !d.unchecked, "it is replaced with syncs (%d)", syncs); CHECK(save(&d, 2, 2, 0, 0) && syncs == 2, "once");
    // the same with a cache that does not change: the first new stamp waits, the next ones and the next cache do not
    l = list(LIB, 2, &ll); put(lib, l, ll); put(path, blob(0), BLOB); free(l); CHECK(load(&d) == 0 && d.unchecked, "an older host's pair again"); syncs = 0;
    for (int k = 3; k < 7; k++) CHECK(save(&d, 0, k, 0, 0) == (VKA_PCF_UNCHANGED | VKA_PCF_WROTE_STAMP) && syncs == 1, "stamp alone, %d shaders: %d syncs", k, syncs);
    CHECK(save(&d, 1, 6, 0, 0) & VKA_PCF_WROTE && syncs == 1 && load(&d) == 1, "then a new cache (%d syncs)", syncs);
    // a stamp that cannot be written leaves the older one, so the next save still waits
    l = list(LIB, 2, &ll); put(lib, l, ll); put(path, blob(0), BLOB); free(l); load(&d); syncs = 0;
    refuse = ltmp; CHECK(save(&d, 0, 3, 0, 0) == VKA_PCF_FAILED && d.unchecked, "the upgrade fails"); refuse = NULL;
    CHECK(save(&d, 0, 3, 0, 0) & VKA_PCF_WROTE_STAMP && syncs == 1 && !d.unchecked, "and is made by the next save (%d syncs)", syncs);
}

static void test_damage(void) {
    static char b[BLOB]; vka_pcf_disk d; memcpy(b, blob(1), BLOB);
    start(1); put(path, b, BLOB / 2); CHECK(load(&d) == -1, "a cut file");
    start(1); put(path, b, 0); CHECK(load(&d) == -1, "an empty file");
    start(1); memset(b + BLOB / 2, 0, BLOB / 2); put(path, b, BLOB); CHECK(load(&d) == -1, "a file whose end is zeros");
    start(1); put(path, blob(3), BLOB); CHECK(load(&d) == -1, "another file");
    CHECK(save(&d, 2, 2, 0, 0) & VKA_PCF_WROTE && load(&d) == 2, "the next save replaces it");
}

// Saves first.. (then a skipped one) ended at every step, from a pair the run read (from = its number) or a file it refused (from = -1): the next run reads a complete file
// of this chain, or starts empty when there was nothing good to keep, and never the refused file (7)
static void crash(const char *what, int from, void (*prepare)(void), int fail_stamp, int fail_blob) {
    int ended = 0;
    for (int k = 0; !ended; k++) {
        prepare();
        pid_t p = fork();
        if (!p) {
            vka_pcf_disk d; if (load(&d) != from) _exit(3);
            step = 0; stop_at = k;
            save(&d, 1, 2, 0, 0);
            refuse = fail_stamp ? ltmp : fail_blob ? btmp : NULL; save(&d, 2, 3, 0, 0); refuse = NULL;
            save(&d, 2, 4, 0, 0); save(&d, 3, 4, 0, 0);
            _exit(2);
        }
        int st = 0; waitpid(p, &st, 0); CHECK(WIFEXITED(st) && (WEXITSTATUS(st) == 0 || WEXITSTATUS(st) == 2), "%s, step %d: child %x", what, k, st);
        ended = !WIFEXITED(st) || WEXITSTATUS(st) != 0;
        vka_pcf_disk d; int id = load(&d);
        CHECK(id != 7, "%s, step %d: the refused file was read", what, k);
        CHECK(id >= 0 || from < 0, "%s, step %d: nothing read", what, k);
        if (ended) CHECK(id == 3, "%s: the last file (%d)", what, id);
        CHECK(!ended || k > 20, "%s: only %d steps", what, k);
    }
}
static void good(void) { start(0); }
static void none(void) { start(-1); }
static void legacy(void) { clean(); size_t n; char *l = list(LIB, 2, &n); put(lib, l, n); put(path, blob(0), BLOB); free(l); }
static void other_library(void) { clean(); size_t n; char *l = list(0x999, 2, &n); put(lib, l, n); put(path, blob(7), BLOB); free(l); }
static void wrong_file(void) { start(0); put(path, blob(7), BLOB); }
static void no_stamp(void) { clean(); put(path, blob(7), BLOB); }

int main(void) {
    if (!mkdtemp(dir)) return 1;
    snprintf(path, sizeof path, "%s/c.bin", dir); snprintf(lib, sizeof lib, "%s.lib", path); snprintf(ltmp, sizeof ltmp, "%s.lib.tmp", path); snprintf(btmp, sizeof btmp, "%s.tmp", path);
    test_text(); test_saves(); test_damage(); fflush(stdout);
    crash("good pair", 0, good, 0, 0); crash("good pair, a stamp not written", 0, good, 1, 0); crash("good pair, a file not written", 0, good, 0, 1); crash("older host's pair", 0, legacy, 0, 0);
    crash("nothing", -1, none, 0, 0); crash("another library's file", -1, other_library, 0, 0); crash("a file its stamp does not name", -1, wrong_file, 0, 0); crash("a file without a stamp", -1, no_stamp, 0, 0);
    clean(); rmdir(dir);
    if (g_fail) { printf("t_android_pcfile: %d FAILED\n", g_fail); return 1; }
    printf("t_android_pcfile: ok\n");
    return 0;
}
