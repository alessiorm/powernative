// SPDX-License-Identifier: MIT
// Pins on the snapshot rings of frame generation under the UI (vka_fgui.c): the bookkeeping alone, no Vulkan (tested on the host, dm/host/tests/t_android_fgpin.c).
//
// The recording thread copies each frame's picture without UI and UI layer (and the DLSS op's motion vectors) into a ring of FGP_NS slots of images of its own; the present
// thread's frame generation reads them in its own submissions. A slot a submission reads is pinned for that submission's command slot (fk) until its fence is done
// (vka_framegen.c polls the fences each frame); the recording thread neither rewrites nor resizes a pinned slot: it takes no copy that frame (counted in held), and the
// frame is generated from the window texture as without snapshots. All calls under the caller's lock (vka_fgui.c g_mu; vka_fgmv.c g_mu for its op ring, NO slots).
#ifndef VKA_FGPIN_H
#define VKA_FGPIN_H
#include <stdint.h>

enum { FGP_NS = 6, FGP_NK = 4, FGP_MAX = 6, FGP_SLOTS = 8 };   // ring slots; frame generation command slots; pins one command slot holds at most; slots a ring can have
enum { FGP_SNAP = 0, FGP_MV = 1, FGP_RINGS = 2 };   // the rings: picture without UI and UI layer (one slot each frame); motion vectors (vka_fgmv.c: its op ring as ring 0)
typedef struct {
    int pins[FGP_RINGS][FGP_SLOTS];   // per slot: the command slots that read it
    struct { unsigned char ring[FGP_MAX], slot[FGP_MAX]; unsigned n; } fk[FGP_NK];   // per command slot: what it pinned (each slot once)
    uint64_t held[FGP_RINGS], full;   // rewrites not taken because the slot was pinned; pins refused because a command slot's list was full
} fgp_state;

// The slot of ring number q (= n + 1; 0 is none)
static inline unsigned fgp_slot(uint64_t q) { return (unsigned)((q - 1) % FGP_NS); }
// Ring number q is still in the ring with margin slots before the recording thread, which has begun n, comes back to it (margin 1: not the slot it writes next)
static inline int fgp_live(uint64_t q, uint64_t n, unsigned margin) { return q && q + FGP_NS > n + margin; }

// Pin a slot for command slot fk; a slot it already holds stays one pin. 0: its list is full (the caller treats the slot as gone)
static inline int fgp_pin(fgp_state *P, unsigned fk, unsigned ring, unsigned slot) {
    fk %= FGP_NK;
    for (unsigned i = 0; i < P->fk[fk].n; i++) if (P->fk[fk].ring[i] == ring && P->fk[fk].slot[i] == slot) return 1;
    if (P->fk[fk].n == FGP_MAX) { P->full++; return 0; }
    P->fk[fk].ring[P->fk[fk].n] = (unsigned char)ring; P->fk[fk].slot[P->fk[fk].n] = (unsigned char)slot; P->fk[fk].n++;
    P->pins[ring][slot]++;
    return 1;
}
// Command slot fk's submission is done (or never went to the queue): its pins go. Returns how many; a second call releases nothing
static inline unsigned fgp_unpin(fgp_state *P, unsigned fk) {
    fk %= FGP_NK; unsigned n = P->fk[fk].n;
    for (unsigned i = 0; i < n; i++) P->pins[P->fk[fk].ring[i]][P->fk[fk].slot[i]]--;
    P->fk[fk].n = 0;
    return n;
}
static inline unsigned fgp_unpin_all(fgp_state *P) { unsigned n = 0; for (unsigned k = 0; k < FGP_NK; k++) n += fgp_unpin(P, k); return n; }
static inline unsigned fgp_pinned(const fgp_state *P) { unsigned n = 0; for (unsigned k = 0; k < FGP_NK; k++) n += P->fk[k].n; return n; }
// The recording thread is about to rewrite a slot: 0 while it is pinned (counted)
static inline int fgp_may_write(fgp_state *P, unsigned ring, unsigned slot) {
    if (!P->pins[ring][slot]) return 1;
    P->held[ring]++;
    return 0;
}
#endif
