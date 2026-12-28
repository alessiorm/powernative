// The compiling-shaders screen on Linux: what the Android launcher shows (PrepareScreen.java: same words, count and time left) while the host holds the game at its start to
// make the pipelines of earlier runs (vka_pso.c, DM_VK_PREPARE). Drawn in memory with SDL's software renderer and its built-in 8x8 font, so no font file is needed
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "prepare_screen.h"

int prep_parse(const char *s, prep_state *st) {
    int d, t, l; char more;
    if (!s || sscanf(s, "%d %d %d %c", &d, &t, &l, &more) != 3 || t <= 0 || d < 0) return 0;
    st->done = d < t ? d : t; st->total = t; st->left = l < 0 ? -1 : l;
    return 1;
}
int prep_eta_left(prep_eta *e, double now, const prep_state *st) {
    if (!e->n || now - e->t[(e->n - 1) % PREP_SAMPLES] >= 0.24) { e->t[e->n % PREP_SAMPLES] = now; e->done[e->n % PREP_SAMPLES] = st->done; e->n++; }
    unsigned k = e->n > PREP_SAMPLES ? e->n - PREP_SAMPLES : 0;
    while (k + 1 < e->n && now - e->t[k % PREP_SAMPLES] > PREP_WINDOW) k++;   // the oldest sample in the window
    double dt = now - e->t[k % PREP_SAMPLES]; int made = st->done - e->done[k % PREP_SAMPLES];
    if (st->done >= st->total) return 0;
    if (dt < PREP_FIRST || made <= 0) return -1;
    return (int)(dt * (st->total - st->done) / made + 0.5);
}
static void thousands(int v, char *b, size_t n) { if (v >= 1000) snprintf(b, n, "%d,%03d", v / 1000, v % 1000); else snprintf(b, n, "%d", v); }   // (at most 8,192 keys: DM_VK_PREWARM_MAX)
void prep_count(const prep_state *st, char *buf, size_t n) {
    char a[24], b[24]; thousands(st->done, a, sizeof a); thousands(st->total, b, sizeof b);
    snprintf(buf, n, "%s of %s", a, b);
}
void prep_left(const prep_state *st, char *buf, size_t n) {
    int s = st->left;
    if (s < 0) snprintf(buf, n, "Working out the time left");
    else if (s < 10) snprintf(buf, n, "Almost done");
    else if (s < 60) snprintf(buf, n, "About %d s left", (s + 4) / 5 * 5);
    else snprintf(buf, n, "About %d min left", (s + 30) / 60);
}

// Units of one font pixel, scaled by a whole number to the window
enum { BOX_W = 440, BOX_H = 170 };
static void text(SDL_Renderer *r, float scale, float y, float k, int grey, const char *s) {   // centred at y (units), k times the font's size
    SDL_SetRenderScale(r, scale * k, scale * k);
    SDL_SetRenderDrawColor(r, (Uint8)grey, (Uint8)grey, (Uint8)grey, 255);
    SDL_RenderDebugText(r, (BOX_W / k - 8.0f * (float)strlen(s)) / 2, y / k, s);
    SDL_SetRenderScale(r, scale, scale);
}
int prep_draw(const prep_state *st, int win_w, int win_h, prep_pic *out) {
    memset(out, 0, sizeof *out);
    int sc = win_w / (BOX_W + 20) < win_h / (BOX_H + 20) ? win_w / (BOX_W + 20) : win_h / (BOX_H + 20);
    if (sc < 1) return 0;   // a window too small for the words
    if (sc > 4) sc = 4;
    int w = BOX_W * sc, h = BOX_H * sc;
    uint8_t *px = malloc((size_t)w * h * 4); if (!px) return 0;
    SDL_Surface *sf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
    SDL_Renderer *r = sf ? SDL_CreateSoftwareRenderer(sf) : NULL;
    if (!r) { if (sf) SDL_DestroySurface(sf); free(px); return 0; }
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255); SDL_RenderClear(r);
    float s = (float)sc; SDL_SetRenderScale(r, s, s);
    if (st) {
        char b[64];
        text(r, s, 6, 2, 255, "Compiling shaders");
        SDL_FRect bar = {60, 36, BOX_W - 120, 10}, fill = {62, 38, (BOX_W - 124) * ((float)st->done / (float)st->total), 6};
        SDL_SetRenderDrawColor(r, 70, 70, 70, 255); SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawColor(r, 255, 213, 64, 255); SDL_RenderFillRect(r, &fill);
        prep_count(st, b, sizeof b); text(r, s, 56, 1, 255, b);
        prep_left(st, b, sizeof b); text(r, s, 70, 1, 190, b);
        text(r, s, 92, 1, 150, "Needed once after the game or the GPU driver changes.");
        SDL_FRect k = {(BOX_W - 200) / 2.0f, 112, 200, 24};
        SDL_SetRenderDrawColor(r, 60, 60, 60, 255); SDL_RenderFillRect(r, &k);
        text(r, s, 120, 1, 255, "Skip: Start or Enter");
        text(r, s, 148, 1, 150, "Skipping starts the game now; it may stutter.");
        out->bx = (int)k.x * sc; out->by = (int)k.y * sc; out->bw = (int)k.w * sc; out->bh = (int)k.h * sc;
    } else text(r, s, 60, 2, 255, "Starting the game");
    SDL_RenderPresent(r);   // (the software renderer queues its draws: this writes them into px)
    SDL_DestroyRenderer(r); SDL_DestroySurface(sf);
    out->px = px; out->w = w; out->h = h;
    return 1;
}
int prep_on_skip(const prep_pic *p, int win_w, int win_h, float x, float y) {
    if (p->bw <= 0) return 0;
    float l = (float)((win_w - p->w) / 2 + p->bx), t = (float)((win_h - p->h) / 2 + p->by);
    return x >= l && x < l + (float)p->bw && y >= t && y < t + (float)p->bh;
}
