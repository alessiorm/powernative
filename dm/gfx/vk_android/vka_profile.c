// DM_PROFILE=1 (read once, default off): the diagnostic recording. pace_tick (vka_perf.c) hands each game frame to vka_profile_tick, which only reads counters that run anyway
// (no GPU timestamps, no GPUPROF: AGENTS.md rule 5) and puts one row in a ring. Thread dm-profile empties the ring once a second into
// <app files>/profile/<title>-<date>-<time>/ : frames.csv (a row a frame), sys.csv (a row a second: thermal, headroom, clocks), run.json (build, device, every DM_* env).
// tools/diagnose/diagnose.py fetches the folder and writes the report. Columns of frames.csv (times in ms, counters as the change since the row before):
//   t_s,frame,dt_ms,gpu_ms,span_ms,rec_ms,cpu_ms,draws,wb_ms,wbpend_ms,sync_ms,pipes,tex_new,tex_new_ms
// dt: time since the last row; gpu / span: GPU busy and recording-start-to-GPU-end of the same frame, 10 frames late so filled in later (-1: not known);
// rec / cpu: the replay worker's recording time and its CPU time; wb / wbpend: writeback-fault waits (all, and those on a still unsubmitted fence, nvn_dirty.c);
// sync: the game's sync waits (nvn_queue.inc, timed while DM_PROFILE is on); pipes: pipelines made; tex_new: new images and their ms on the replay thread
#include "vka.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
extern _Atomic uint64_t vka_pipes_total;
uint64_t vka_frame(void); uint64_t now_ns(void); uint64_t vka_floor_span_of(uint64_t f); double mtl_gpu_ms(uint64_t f); void mtl_stats(uint64_t *passes, uint64_t *draws);
void vka_worker_waits(uint64_t *room_ns, uint64_t *sub_ns); uint64_t vka_worker_sub_cpu(void); void vka_tex_new_stats(uint64_t *n, uint64_t *ns);
uint64_t nvn_dirty_wait_totals(uint64_t *pend_ns); uint64_t nvn_sync_wait_total(void);
int pace_thermal(float *headroom); void pace_cpu(char *b, size_t n); void pace_gpu(char *b, size_t n);   // vka_perf.c

enum { RING = 8192, LATE = 12 };   // the writer stays LATE rows behind: a row's GPU time arrives 10 frames after it
typedef struct { uint64_t f; float dt, gpu, span, rec, cpu, wb, wbp, sy, tex_ms; uint32_t draws, pipes, tex_n; double t; } row;
static row g_r[RING]; static _Atomic uint64_t g_head, g_tail; static int g_on = -1;
static char g_dir[1100]; static uint64_t g_t0;

static void mkdirs(char *p) { for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0777); *s = '/'; } mkdir(p, 0777); }
static void js(FILE *f, const char *s) { fputc('"', f); for (; *s; s++) { if (*s == '"' || *s == '\\') fputc('\\', f); if ((unsigned char)*s >= 32) fputc(*s, f); } fputc('"', f); }
static void run_json(void) {
    char p[1200]; snprintf(p, sizeof p, "%s/run.json", g_dir); FILE *f = fopen(p, "w"); if (!f) return;
    const char *c = getenv("DM_BUILD_COMMIT"); fprintf(f, "{\"title\":"); js(f, DM_GAME_ID); fprintf(f, ",\"commit\":"); js(f, c ? c : ""); fprintf(f, ",\"device\":"); js(f, V.props.deviceName);
    fprintf(f, ",\"unix_start\":%lld,\"env\":{", (long long)time(NULL));
    int n = 0; for (char **e = environ; e && *e; e++) if (!strncmp(*e, "DM_", 3)) { char *q = strchr(*e, '='); if (!q) continue; char k[128]; snprintf(k, sizeof k, "%.*s", (int)(q - *e), *e); fprintf(f, n++ ? "," : ""); js(f, k); fputc(':', f); js(f, q + 1); }
    fprintf(f, "}}\n"); fclose(f);
}
static void *writer(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-profile");
    char p[1200]; snprintf(p, sizeof p, "%s/frames.csv", g_dir); FILE *fr = fopen(p, "w"); snprintf(p, sizeof p, "%s/sys.csv", g_dir); FILE *sy = fopen(p, "w"); if (!fr || !sy) return NULL;
    fputs("t_s,frame,dt_ms,gpu_ms,span_ms,rec_ms,cpu_ms,draws,wb_ms,wbpend_ms,sync_ms,pipes,tex_new,tex_new_ms\n", fr); fputs("t_s,thermal,headroom,cpu_mhz,gpu_mhz\n", sy);
    for (;;) {
        sleep(1);
        uint64_t h = atomic_load(&g_head), t = atomic_load(&g_tail);
        for (; t + LATE < h; t++) { const row *r = &g_r[t % RING];
            fprintf(fr, "%.3f,%llu,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%.2f,%.2f,%.2f,%u,%u,%.2f\n", r->t, (unsigned long long)r->f, r->dt, r->gpu, r->span, r->rec, r->cpu, r->draws, r->wb, r->wbp, r->sy, r->pipes, r->tex_n, r->tex_ms); }
        atomic_store(&g_tail, t); fflush(fr);
        float hr; int th = pace_thermal(&hr); char cp[160], gp[48]; pace_cpu(cp, sizeof cp); pace_gpu(gp, sizeof gp);
        fprintf(sy, "%.1f,%d,%.2f,%s,%s\n", (now_ns() - g_t0) / 1e9, th, (double)hr, cp, gp); fflush(sy);   // (cp holds spaces, no commas)
    }
}
static void start(void) {
    const char *e = getenv("DM_PROFILE"); g_on = e && atoi(e) != 0; if (!g_on) return;
    const char *c = getenv("DM_CTL"); char base[1024]; snprintf(base, sizeof base, "%s", c && *c ? c : getenv("HOME") ? getenv("HOME") : "/data/local/tmp/x");   // as vka_ctl.c: ctl.txt's folder
    char *s = strrchr(base, '/'); if (s) *s = 0;
    time_t tt = time(NULL); struct tm tm; localtime_r(&tt, &tm);
    snprintf(g_dir, sizeof g_dir, "%s/profile/%s-%04d%02d%02d-%02d%02d%02d", base, DM_GAME_ID, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    mkdirs(g_dir); run_json(); g_t0 = now_ns();
    pthread_t th; if (pthread_create(&th, NULL, writer, NULL)) { g_on = 0; return; }
    pthread_detach(th);
    VLOG("profile: DM_PROFILE=1 writes %s", g_dir);
}
void vka_profile_tick(void) {
    if (g_on < 0) start();
    if (!g_on) return;
    static uint64_t lf, pn, prec, pcpu, pdr, ppi, ptn, ptns, pwb, pwp, psy; static int have;
    uint64_t f = vka_frame(), now = now_ns(); if (f == lf) return;   // (one row a game frame)
    uint64_t dr = 0, rec = 0, tn = 0, tns = 0, wbp, wb = nvn_dirty_wait_totals(&wbp), sy = nvn_sync_wait_total(), cpu = vka_worker_sub_cpu(), pi = atomic_load_explicit(&vka_pipes_total, memory_order_relaxed);
    mtl_stats(NULL, &dr); vka_worker_waits(NULL, &rec); vka_tex_new_stats(&tn, &tns);
    uint64_t h = atomic_load_explicit(&g_head, memory_order_relaxed);
    if (have && h - atomic_load_explicit(&g_tail, memory_order_acquire) < RING - 1) {
        row *r = &g_r[h % RING];
        *r = (row){ .f = f, .dt = (now - pn) / 1e6f, .gpu = -1, .span = -1, .rec = (rec - prec) / 1e6f, .cpu = (cpu - pcpu) / 1e6f, .wb = (wb - pwb) / 1e6f, .wbp = (wbp - pwp) / 1e6f,
                    .sy = (sy - psy) / 1e6f, .tex_ms = (tns - ptns) / 1e6f, .draws = (uint32_t)(dr - pdr), .pipes = (uint32_t)(pi - ppi), .tex_n = (uint32_t)(tn - ptn), .t = (now - g_t0) / 1e9 };
        if (f > 10 && h >= 10) { uint64_t g = f - 10; row *o = &g_r[(h - 10) % RING]; double gm = mtl_gpu_ms(g); uint64_t sp = vka_floor_span_of(g);
            if (o->f == g) { if (gm > 0) o->gpu = (float)gm; if (sp) o->span = sp / 1e6f; } }
        atomic_store_explicit(&g_head, h + 1, memory_order_release);
    }
    have = 1; lf = f; pn = now; prec = rec; pcpu = cpu; pdr = dr; ppi = pi; ptn = tn; ptns = tns; pwb = wb; pwp = wbp; psy = sy;
}
