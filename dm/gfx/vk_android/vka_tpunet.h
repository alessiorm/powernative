// agl's NDSR networks (agl_ndsr_vr_light: Ocarina of Time) as plain matrices, and their int8 form for an NPU (vka_tpu.c). No Vulkan, no Android: t_tpunet.c tests it.
// A network takes 16x16 patches of the input's luma, `st` texels apart: stage 0 is a 256 -> 256 matrix on the patch, each next one ReLU then 256 -> 256, the last
// 256 -> blk x blk output texels, added to the bilinear picture. In the game's shader each matrix is a sum of two Kronecker products of 16x16 halves (its cooperative
// matrices, 32 lanes of 16 bytes each, 2048 bytes a stage).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define TPN_WEIGHTS 6144   // halves read for the largest network
typedef struct { uint64_t key; int stages, st, blk, off, transposed, gx, gy; } tpn_kind;   // off: the first patch's texel; gx x gy: a workgroup's network texels
static const tpn_kind TPN_KINDS[] = {
    {0xfa3033d05c0a41d6ull, 3, 6, 8, -5, 1, 64, 32}, {0x8df148d58b7cbe8eull, 6, 10, 12, -3, 0, 48, 48}, {0xaad7ea7e5c02f41dull, 6, 8, 12, -4, 0, 48, 48},
    {0x04135bb812a0d66eull, 6, 6, 12, -5, 0, 48, 48}, {0xb106afba1a18faa9ull, 6, 7, 12, -4, 0, 48, 48}, {0x7c511cc23ff85d14ull, 6, 5, 12, -5, 0, 48, 48}};
static const tpn_kind *tpn_find(uint64_t key) { for (unsigned i = 0; i < sizeof TPN_KINDS / sizeof *TPN_KINDS; i++) if (TPN_KINDS[i].key == key) return &TPN_KINDS[i]; return NULL; }
// Stage s: no x 256, row = output. lo, hi: the output's range (int8); bias: the rounding's mean error, taken back
typedef struct { int stages, no[6]; float *m[6], *bias[6], lo[6], hi[6]; } tpn_net;
static void tpn_free(tpn_net *n) { for (int s = 0; s < 6; s++) { free(n->m[s]); free(n->bias[s]); } memset(n, 0, sizeof *n); }
static float tpn_half(uint16_t h) {
    int e = h >> 10 & 31, f = h & 1023; float v = e == 0 ? ldexpf((float)f, -24) : e == 31 ? NAN : ldexpf((float)(f + 1024), e - 25);
    return h & 0x8000 ? -v : v;
}
static void tpn_a(const float *w, float m[16][16]) {
    for (int l = 0; l < 32; l++) { int g = l >> 2, t = 2 * (l & 3); const float *b = w + l * 8;
        for (int i = 0; i < 2; i++) { m[g][t + i] = b[i]; m[g + 8][t + i] = b[2 + i]; m[g][t + 8 + i] = b[4 + i]; m[g + 8][t + 8 + i] = b[6 + i]; } }
}
static void tpn_b(const float *w, float m[16][16], int c) {
    for (int l = 0; l < 32; l++) { int g = c + (l >> 2), t = 2 * (l & 3); const float *b = w + l * 8;
        for (int i = 0; i < 2; i++) { m[t + i][g] = b[i]; m[t + 8 + i][g] = b[2 + i]; } }
}
// The matrices from the shader's weights; 0 when they are not finite, sane numbers (not loaded yet, another layout)
static int tpn_load(const tpn_kind *k, const uint16_t *half, tpn_net *n) {
    memset(n, 0, sizeof *n); n->stages = k->stages;
    float *w = malloc(TPN_WEIGHTS * sizeof *w); if (!w) return 0;
    int used = k->stages * 1024, big = 0, ok = 1;
    for (int i = 0; i < used; i++) { w[i] = tpn_half(half[i]); if (!(fabsf(w[i]) < 64)) ok = 0; big += fabsf(w[i]) > 1e-3f; }
    if (big < used / 2) ok = 0;
    for (int s = 0; ok && s < k->stages; s++) {
        int last = s == k->stages - 1, blk = last ? k->blk : 16, no = n->no[s] = blk * blk; float A[2][16][16], B[2][16][16];
        memset(B, 0, sizeof B);
        for (int b = 0; b < 2; b++) { const float *p = w + s * 1024 + b * 512; tpn_a(p, A[b]); tpn_b(p + 256, B[b], 0); if (!last || k->blk > 8) tpn_b(p + 260, B[b], 8); }
        n->m[s] = calloc((size_t)no * 256, sizeof(float)); n->bias[s] = calloc((size_t)no, sizeof(float));
        if (!n->m[s] || !n->bias[s]) { ok = 0; break; }
        for (int i = 0; i < blk; i++) for (int j = 0; j < blk; j++) for (int p = 0; p < 16; p++) for (int q = 0; q < 16; q++) {
            float v = 0;
            for (int b = 0; b < 2; b++) v += last && k->transposed ? A[b][j][q] * B[b][p][i] : A[b][i][q] * B[b][p][j];
            n->m[s][(i * blk + j) * 256 + p * 16 + q] = v;
        }
    }
    free(w); if (!ok) tpn_free(n);
    return ok;
}
static void tpn_mul(const float *restrict m, int no, const float *restrict x, float *restrict y) {   // y = m x
    for (int i = 0; i < no; i++) { float a[8] = {0}; const float *r = m + i * 256; for (int j = 0; j < 256; j += 8) for (int l = 0; l < 8; l++) a[l] += r[j + l] * x[j + l];
                                   y[i] = a[0] + a[1] + a[2] + a[3] + a[4] + a[5] + a[6] + a[7]; }
}
// a = L L^T in place (lower); 0: not positive definite
static int tpn_chol(double *a, int n) {
    for (int j = 0; j < n; j++) {
        double d = a[j * n + j]; for (int k = 0; k < j; k++) d -= a[j * n + k] * a[j * n + k];
        if (!(d > 0)) return 0;
        a[j * n + j] = d = sqrt(d);
        for (int i = j + 1; i < n; i++) { double v = a[i * n + j]; for (int k = 0; k < j; k++) v -= a[i * n + k] * a[j * n + k]; a[i * n + j] = v / d; }
    }
    return 1;
}
static void tpn_solve(const double *l, int n, double *x) {   // L L^T x = x
    for (int i = 0; i < n; i++) { double v = x[i]; for (int k = 0; k < i; k++) v -= l[i * n + k] * x[k]; x[i] = v / l[i * n + i]; }
    for (int i = n - 1; i >= 0; i--) { double v = x[i]; for (int k = i + 1; k < n; k++) v -= l[k * n + i] * x[k]; x[i] = v / l[i * n + i]; }
}
static float tpn_q(float v, float lo, float hi) { float s = (hi - lo) / 255, r = roundf((v - lo) / s); return lo + s * (r < 0 ? 0 : r > 255 ? 255 : r); }
// One matrix refitted to the inputs it gets (x: ns x 256, rounded already) and rounded to int8 rows, each column's rounding error spread over the columns still to come (GPTQ):
// plain rounding loses about a third of the picture detail the network adds, this less
static int tpn_round(float *m, int no, const float *x, const float *y, int ns) {
    enum { N = 256 }; int ok = 0; double *h = calloc(N * N, 8), *u = calloc(N * N, 8), *t = malloc((size_t)no * N * 8), v[N];
    if (!h || !u || !t) goto out;
    for (int s = 0; s < ns; s++) { const float *a = x + (size_t)s * N; for (int i = 0; i < N; i++) { double ai = a[i]; if (ai != 0) for (int j = 0; j <= i; j++) h[i * N + j] += ai * a[j]; } }
    double mu = 0; for (int i = 0; i < N; i++) mu += h[i * N + i];
    mu = mu / N * 1e-4 + 1e-12;
    for (int i = 0; i < no; i++) for (int j = 0; j < N; j++) t[i * N + j] = mu * m[i * N + j];
    for (int s = 0; s < ns; s++) for (int i = 0; i < no; i++) { double yi = y[(size_t)s * no + i]; const float *a = x + (size_t)s * N; double *r = t + i * N; for (int j = 0; j < N; j++) r[j] += yi * a[j]; }
    for (int i = 0; i < N; i++) h[i * N + i] += mu;
    if (!tpn_chol(h, N)) goto out;
    for (int i = 0; i < no; i++) tpn_solve(h, N, t + i * N);
    for (int c = 0; c < N; c++) { memset(v, 0, sizeof v); v[c] = 1; tpn_solve(h, N, v); for (int i = 0; i < N; i++) u[i * N + c] = v[i]; }   // H^-1
    for (int i = 0; i < N; i++) for (int j = 0; j < i; j++) u[i * N + j] = u[j * N + i] = (u[i * N + j] + u[j * N + i]) / 2;
    if (!tpn_chol(u, N)) goto out;
    for (int i = 0; i < no; i++) {
        double *r = t + i * N, s = 1e-12; for (int j = 0; j < N; j++) s = fmax(s, fabs(r[j]) / 127);
        for (int j = 0; j < N; j++) { double q = round(r[j] / s); q = (q > 127 ? 127 : q < -127 ? -127 : q) * s; m[i * N + j] = (float)q; double e = (r[j] - q) / u[j * N + j];
                                      for (int k = j + 1; k < N; k++) r[k] -= e * u[k * N + j]; }
    }
    ok = 1;
out:
    free(h); free(u); free(t); return ok;
}
// Rounds the network for int8 activations on ns patches (0..1 lumas) of the picture at hand; the input's range is 0..1. 0: out of memory or no usable patches
static int tpn_quant(tpn_net *n, const float *patches, int ns) {
    float *x = malloc((size_t)ns * 256 * 4), *f = malloc((size_t)ns * 256 * 4), *y = malloc((size_t)ns * 256 * 4), *z = malloc((size_t)ns * 256 * 4); int ok = x && f && y && z;
    if (ok) for (size_t i = 0; i < (size_t)ns * 256; i++) { f[i] = patches[i]; x[i] = tpn_q(patches[i], 0, 1); }
    for (int s = 0; ok && s < n->stages; s++) {
        int no = n->no[s], last = s == n->stages - 1; size_t c = (size_t)ns * no;
        for (int i = 0; i < ns; i++) tpn_mul(n->m[s], no, f + i * 256, y + (size_t)i * no);   // y: what the network really gives
        if (!tpn_round(n->m[s], no, x, y, ns)) { ok = 0; break; }
        float mx = 1e-6f; double *b = calloc((size_t)no, 8); if (!b) { ok = 0; break; }
        for (int i = 0; i < ns; i++) { float *o = z + (size_t)i * no; tpn_mul(n->m[s], no, x + i * 256, o); for (int j = 0; j < no; j++) b[j] += y[(size_t)i * no + j] - o[j]; }
        for (int j = 0; j < no; j++) n->bias[s][j] = (float)(b[j] / ns);
        free(b);
        for (size_t i = 0; i < c; i++) { z[i] += n->bias[s][i % no]; mx = fmaxf(mx, last ? fabsf(z[i]) : z[i]); }
        if (last) { n->lo[s] = -mx; n->hi[s] = mx; break; }
        float best = INFINITY, hi = mx;   // the range with the least error: the few largest values are cut
        for (int k = 0; k < 10; k++) { float t = mx * powf(0.8f, (float)k); double e = 0; for (size_t i = 0; i < c; i += 5) { float v = z[i] > 0 ? z[i] : 0, d = tpn_q(v, 0, t) - v; e += d * d; } if (e < best) { best = (float)e; hi = t; } }
        n->lo[s] = 0; n->hi[s] = hi;
        for (size_t i = 0; i < c; i++) { x[i] = tpn_q(z[i] > 0 ? z[i] : 0, 0, hi); f[i] = y[i] > 0 ? y[i] : 0; }
    }
    free(x); free(f); free(y); free(z); return ok;
}
