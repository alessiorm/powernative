// SPDX-License-Identifier: MIT
// Frame generation under the UI (vka_fgui.c) on LSFG's chain: when its input may be the picture without UI, and whether the generated frames of a pair are shown when the
// composite after them fails. The decisions alone, no Vulkan (tested on the host, dm/host/tests/t_android_fgpost.c).
//
// LSFG generates from whatever is in its input. With the picture without UI there, the generated frames have no UI until vka_fgui_post puts C's UI layer over them (or
// repeats C across a change between the two kinds of input). So the picture without UI is the input only while that composite can run: its pipelines, the slot's buffers
// and the views of the chain's inputs exist (vka_fgui_post_can, made before the choice, nothing recorded). A composite that fails after all (or a readiness check that
// fails) turns the picture without UI off until the chain is made again (one log line). If the composite of a pair that needs it fails, the pair's generated frames are
// not shown: frames without UI, or frames where C was to be repeated, are never presented. A pair that only ran the scene cut guard keeps them: they were generated from
// the picture with its UI. Native FG (vka_fgmv.c) composites inside its own resolve and drops its frames itself, so this applies to LSFG only.
#ifndef VKA_FGPOST_H
#define VKA_FGPOST_H
#include <stddef.h>

// The input for this frame: the picture without UI only when it is there (want) and, on LSFG's chain (lsfg), the composite is ready
static inline int fgpost_use_pre(int want, int lsfg, int ready) { return want && (!lsfg || ready); }
// Whether vka_fgui_post runs for the pair: generated frames, and C's UI layer to put over them, a cut check, or a forced repeat of C
static inline int fgpost_needs_post(size_t ng, int use_pre, int cut, int force) { return ng && (use_pre || cut || force); }
// The generated frames shown after the composite ran (post_ok its result): all of them, or none when it failed for the UI layer or a forced repeat
static inline size_t fgpost_keep(size_t ng, int use_pre, int cut, int force, int post_ok) {
    if (!fgpost_needs_post(ng, use_pre, cut, force) || post_ok) return ng;
    return use_pre || force ? 0 : ng;
}
#endif
