// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the distribution pass: pavelgajdo/Hokkaido #569 EmitMeshEmulationDistribution)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
// The mesh emulation's helper passes (memu_setup.comp, memu_dist.comp): the batch's records, the arena's control words and the arena (vka_memu_abi.h). See vka_memu.c.
#include "../vka_memu_abi.h"
layout(std430, binding = 0) buffer Rec { uint r[]; };
layout(std430, binding = 1) buffer Ctl { uint ctl[]; };
layout(std430, binding = 2) buffer Arena { uint a[]; };
layout(push_constant) uniform P { uint first, n, cap, safe; } pc;   // the batch's first record, its records, the arena's words, DM_VK_MESH_EMU_SAFE

// The setup and distribution passes share the first record's zeroed cursor. Each
// new batch starts after the previous draws have consumed their arena (MEMU_SETUP).
// Reserve only the alignment gap actually needed. Saturate the requested end so a
// large indirect count can never wrap the cursor and alias another draw's output.
uint allocGroups(inout uint groups, uint stride, uint alignment, uint kind) {
    if (groups == 0u) return 0u;
    uint cursor = pc.first * VKA_MEMU_REC_WORDS + VKA_MEMU_R_CURSOR;
    uint old = atomicAdd(r[cursor], 0u), base, end;
    for (;;) {
        uint pad = (alignment - old % alignment) % alignment;
        base = old + min(pad, ~old);
        end = groups > (~base / stride) ? 0xffffffffu : base + groups * stride;
        uint seen = atomicCompSwap(r[cursor], old, end);
        if (seen == old) break;
        old = seen;
    }
    atomicMax(ctl[VKA_MEMU_CTL_ASKED], end);
    if (end > pc.cap) {
        if (atomicCompSwap(ctl[VKA_MEMU_CTL_CAP], 0u, pc.cap) == 0u) {
            ctl[VKA_MEMU_CTL_BASE] = base;
            ctl[VKA_MEMU_CTL_GROUPS] = groups;
            ctl[VKA_MEMU_CTL_STRIDE] = stride;
            ctl[VKA_MEMU_CTL_BATCH] = pc.n;
            ctl[VKA_MEMU_CTL_KIND] = kind;
        }
        if (pc.n > 1u) atomicMax(ctl[VKA_MEMU_CTL_OVERFLOW], ~pc.n);
        groups = base < pc.cap ? (pc.cap - base) / stride : 0u;
    }
    return groups == 0u ? 0u : base;
}

// Keep vertex and index data in one allocation. Separate allocations could
// strand the whole vertex region if a different draw claimed the tail first.
void place(uint R, uint want) {
    uint flags = r[R + VKA_MEMU_R_FLAGS], vs = r[R + VKA_MEMU_R_VSTRIDE], ps = r[R + VKA_MEMU_R_PSTRIDE], vw = r[R + VKA_MEMU_R_VW], dv = r[R + VKA_MEMU_R_DRAWV];
    r[R + VKA_MEMU_R_WANT] = want;
    bool interleaved = (flags & VKA_MEMU_F_INTERLEAVED) != 0u;
    uint total = want;
    uint fw = r[R + VKA_MEMU_R_FOLW];
    if (fw != 0u && total != 0u) {   // the batch's foliage budget: what is left of it, never past it (taken before the arena, so foliage leaves the rest of the arena alone)
        uint per = max(interleaved ? vs : vs + ps, 1u), cur = pc.first * VKA_MEMU_REC_WORDS + VKA_MEMU_R_FOLIAGE, b = r[cur];
        if (b < fw) b = atomicAdd(r[cur], min(total, fw / per) * per);
        total = b >= fw ? 0u : min(total, (fw - b) / per);
    }
    uint vb = allocGroups(total, interleaved ? vs : vs + ps, interleaved ? vs : vw, (flags & VKA_MEMU_F_TASK) != 0u ? 2u : 0u);
    uint pb = total == 0u ? 0u : vb + (interleaved ? r[R + VKA_MEMU_R_MAXV] * vw : total * vs);
    uint mx = max(min(r[R + VKA_MEMU_R_MAXG], 65535u), 1u);
    uint x = min(total, mx);
    r[R + VKA_MEMU_R_TOTAL] = total; r[R + VKA_MEMU_R_VBASE] = vb; r[R + VKA_MEMU_R_PBASE] = pb;
    r[R + VKA_MEMU_R_MESH_X] = x; r[R + VKA_MEMU_R_MESH_X + 1] = x != 0u ? (total + x - 1u) / x : 1u; r[R + VKA_MEMU_R_MESH_X + 2] = 1u;
    if ((flags & VKA_MEMU_F_INDEXED) != 0u) {
        r[R + VKA_MEMU_R_DRAW] = total * dv; r[R + VKA_MEMU_R_DRAW + 1] = 1u; r[R + VKA_MEMU_R_DRAW + 2] = pb; r[R + VKA_MEMU_R_DRAW + 3] = 0u; r[R + VKA_MEMU_R_DRAW + 4] = 0u;
    } else {
        r[R + VKA_MEMU_R_DRAW] = total * dv; r[R + VKA_MEMU_R_DRAW + 1] = 1u; r[R + VKA_MEMU_R_DRAW + 2] = vs != 0u ? vb / vs * dv : 0u; r[R + VKA_MEMU_R_DRAW + 3] = 0u;
    }
}
