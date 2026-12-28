// Frame generation under the UI on LSFG's chain (dm/gfx/vk_android/vka_fgpost.h, used by vka_framegen.c): the picture without UI is the input only while its composite
// is ready, and the generated frames of a pair are not shown when the composite it needs fails.
// 1. The truth table of the three calls.
// 2. A model of the frame loop as vka_framegen.c runs it: the composite's readiness and each composite's result vary (a fault from a frame on, sticky as vka_fgui.c keeps
//    it until the chain is made again), the picture without UI comes and goes. Checked: no frame without UI is ever shown without its composite, no pair whose input
//    kind changed is shown generated without its repeat, a cut-only failure keeps its frames, and after a fault the input stays the picture with UI until a rebuild.
#include <stdio.h>
#include <stdlib.h>
#include "../../gfx/vk_android/vka_fgpost.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void table(void) {
    for (int want = 0; want < 2; want++) for (int lsfg = 0; lsfg < 2; lsfg++) for (int ready = 0; ready < 2; ready++)
        CHECK(fgpost_use_pre(want, lsfg, ready) == (want && (!lsfg || ready)), "use_pre want %d lsfg %d ready %d", want, lsfg, ready);
    CHECK(!fgpost_use_pre(1, 1, 0), "LSFG: not ready -> the picture with UI");
    CHECK(fgpost_use_pre(1, 0, 0), "Native FG: its own composite, the readiness of this one does not matter");
    for (size_t ng = 0; ng < 4; ng++) for (int pre = 0; pre < 2; pre++) for (int cut = 0; cut < 2; cut++) for (int force = 0; force < 2; force++) for (int ok = 0; ok < 2; ok++) {
        int needs = fgpost_needs_post(ng, pre, cut, force);
        CHECK(needs == (ng && (pre || cut || force)), "needs ng %zu pre %d cut %d force %d", ng, pre, cut, force);
        size_t keep = fgpost_keep(ng, pre, cut, force, ok);
        if (!needs || ok) CHECK(keep == ng, "kept when not needed or done: ng %zu pre %d cut %d force %d ok %d -> %zu", ng, pre, cut, force, ok, keep);
        else if (pre || force) CHECK(keep == 0, "dropped when the UI layer or the repeat failed: pre %d force %d -> %zu", pre, force, keep);
        else CHECK(keep == ng, "cut-only failure keeps the frames: -> %zu", keep);
    }
}

// The frame loop: in_pre[] as vka_framegen.c keeps it (each chain input holds the picture without UI or not), force when the two inputs of a pair differ
static void model(unsigned seed) {
    srand(seed);
    int in_pre[2] = {0, 0}, dead = 0; unsigned long shown_noui = 0, shown_force = 0, dropped = 0, frames = 0;
    for (unsigned long count = 0; count < 20000; count++, frames++) {
        if (rand() % 500 == 0) dead = 0;   // the chain made again: vka_fgui_post_reset
        int fault_ready = rand() % 300 == 0, fault_post = rand() % 300 == 0;   // a readiness check or a composite that fails this frame
        int want = rand() % 10 != 0, cut = rand() % 2, ng = rand() % 4 ? 1 + rand() % 3 : 0;
        int ready = !dead && !fault_ready; if (want && !ready) dead = 1;   // (vka_fgui_post_can fails: sticky, as vka_fgui.c keeps it)
        int pre = fgpost_use_pre(want, 1, ready);
        CHECK(!pre || !dead, "picture without UI chosen after a fault (count %lu)", count);
        int pa = (int)((count + 1) & 1), pc = (int)(count & 1), force = count >= 1 && in_pre[pa] != pre;
        in_pre[pc] = pre;
        int needs = fgpost_needs_post((size_t)ng, pre, cut, force), ok = 1;
        if (needs) { ok = !dead && !fault_post; if (!ok) dead = 1; }
        size_t keep = fgpost_keep((size_t)ng, pre, cut, force, ok);
        if (keep && pre && !ok) shown_noui++;
        if (keep && force && !ok) shown_force++;
        if (ng && !keep) dropped++;
        if (keep && !needs) CHECK(!pre && !force, "frames shown without the composite they need (count %lu)", count);
    }
    CHECK(!shown_noui && !shown_force, "seed %u: %lu frames without UI and %lu unrepeated changes shown", seed, shown_noui, shown_force);
    CHECK(dropped > 0, "seed %u: the model never failed a composite (%lu frames)", seed, frames);
}

int main(void) {
    table();
    for (unsigned s = 1; s <= 8; s++) model(s);
    printf("t_android_fgpost: %d failed\n", fails);
    return fails != 0;
}
