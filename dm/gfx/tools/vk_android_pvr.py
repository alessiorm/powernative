"""The PowerVR path of the Android Vulkan shader library (Pixel 10 Pro XL, DXT-48): rewrites of the translator's SPIR-V that a PowerVR profile turns on
(game.tsv shader_pvr_lean 1). Its own file so upstream merges of vk_android_spv.py and the translator leave it alone; vk_android_build.py calls pvr_lean after
scale_identity, and this file is one of its VK_FILES (a change builds the library again).

Every rule, its PC measurement and its image risk: bcdec/PVR-UEBERSETZER-2026-12-09.md. Driver facts the rules lean on (vkjson of the Pixel, December 2026):
shaderDenormFlushToZeroFloat32 0, shaderDenormPreserveFloat32 0 (OpExecutionMode DenormFlushToZero is not allowed), shaderSignedZeroInfNanPreserveFloat32 1."""
import collections

from vk_android_spv import (OP_BITCAST, OP_COMPOSITE_EXTRACT, OP_COPY_OBJECT, OP_DECORATE, OP_ENTRY_POINT, OP_EXT_INST, OP_EXT_INST_IMPORT, OP_FADD, OP_FMUL,
                            OP_FUNCTION, OP_FUNCTION_END, OP_LABEL, OP_MEMBER_DECORATE, OP_NAME, OP_SELECT, NO_RESULT_OPS, _remap_operands, string_at)

# the opcodes pvr_lean reads, and the pure ones its dead-code sweep may drop (no side effect, a result id at [2])
OP_FNEGATE, OP_IADD, OP_ISUB, OP_LOGICAL_OR, OP_LOGICAL_AND, OP_IEQUAL, OP_ULESS_THAN, OP_FORD_LESS_THAN = 127, 128, 130, 166, 167, 170, 176, 184
OP_SHIFT_LEFT_LOGICAL, OP_BITWISE_OR, OP_BITWISE_XOR, OP_BITWISE_AND = 196, 197, 198, 199
OP_IS_NAN = 156
OP_FCMP_FIRST, OP_FCMP_LAST = 180, 191   # FOrdEqual … FUnordGreaterThanEqual: (op - 180) // 2 is ==, !=, <, >, <=, >=; odd is unordered
LEAN_PURE = {OP_COMPOSITE_EXTRACT, 80, OP_BITCAST, 126, OP_FNEGATE, OP_IADD, OP_FADD, OP_ISUB, 131, 132, OP_FMUL, 136, *range(164, 201), OP_SELECT, OP_COPY_OBJECT}
GLSL_FABS = 4
GLSL_MINMAX = {37, 40, 79, 80}   # FMin, FMax, NMin, NMax
MINN, NEG_MINN = 0x00800000, 0x80800000   # 2^-126, the smallest normal float, and its negative (bits)
EQ, NE, LT, GT, LE, GE = range(6)
# flush(v) <cmp> 0 for FlushDenormal's flush(v) = |v| < MINN ? 0 : v, as a compare of v itself: (kind, on |v|, constant). Exact for every v (NaN too: the
# unordered bit is kept), so no select is needed. flush(v) < 0 ⇔ v <= -MINN, flush(v) <= 0 ⇔ v < MINN, and so on.
FTZ_VS_ZERO = {EQ: (LT, True, MINN), NE: (GE, True, MINN), LT: (LE, False, NEG_MINN), GT: (GE, False, MINN), LE: (LT, False, MINN), GE: (GT, False, NEG_MINN)}
MIRROR = {EQ: EQ, NE: NE, LT: GT, GT: LT, LE: GE, GE: LE}   # 0 <cmp> x ⇔ x <MIRROR[cmp]> 0


RULES = ('round', 'flush', 'ftzcmp', 'minmax')   # 1 … 4 below; game.tsv shader_pvr_lean 1 is all of them, or a comma list of these names
OPT_IN = ('ftzvar', 'nanminmax')   # not exact, so never part of 1: only by name (bcdec PVR-UEBERSETZER-2026-12-09)


def rules_of(value):
    """shader_pvr_lean's value → the set of rules ('0' or empty: none)"""
    r = {w.strip() for w in value.split(',') if w.strip() not in ('', '0')}
    if '1' in r: r = (r - {'1'}) | set(RULES)
    if r - set(RULES + OPT_IN): raise ValueError(f'shader_pvr_lean: unknown rules {sorted(r - set(RULES + OPT_IN))}, known {RULES + OPT_IN}')
    return r


def pvr_lean(m, rules=RULES):
    """The Switch-exact float rules the translator gained with upstream's 389 commits (December 2026, dm/third_party/ryujinx InstEmitAluHelper.cs) made cheap
    for a PowerVR profile (game.tsv shader_pvr_lean). They were written for Metal; on the DXT-48 their selects and bit tests made Ocarina's terrain pixel shader
    35a02875 50 % longer and its register peak 127 → 137 (pvrdis, the phone's pipeline cache). Each match is exact on the helper's constants:
    1. FPRoundDirected (FADD / FMUL / FFMA .RZ .RM .RP): the nearest result r, moved one ULP by selects whose condition tests "finite and not zero" (an unsigned
       compare with 0x7f7fffff) → r, rounded to nearest as before the merge
    2. FPFlushSigned (the arithmetic's .FTZ with a directed mode): |v| < 2^-126 (bits) ? sign(v) : v → v
    3. FlushDenormal (FSET / FSETP .FTZ): |v| < 1.17549435e-38 ? 0 : v stays where its value is used, but a float compare of it with 0 becomes the same compare
       of v (FTZ_VS_ZERO), one with a normal nonzero constant and OpIsNan read v: exact, so Mario Kart World's 1 / sum NaN the helper fixed stays fixed
    4. FPMinMax (FMNMX's -0 below +0): (a | b) << 1 == 0 ? a | b (or a & b) : min (max) → min (max); against a constant ±0 the translator folds the OR:
       x << 1 == 0 ? ±0 : min (max)(±0, x) → min (max)
    Rules 1, 2 and 4 replace the select by the value it started from (OpCopyObject, or OpBitcast to the select's type). Then the pure instructions left unused
    are removed (and their names and decorations). → selects replaced + compares rewritten"""
    defs, tys, n, body = {}, {}, 0, False
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_FUNCTION: body = True
        elif op == OP_FUNCTION_END: body = False
        elif body and op not in NO_RESULT_OPS and op != OP_LABEL and len(x) > 2: tys[x[2]] = x[1]   # [opcode, result type, result, ...]
        if (op in LEAN_PURE or op == OP_EXT_INST) and len(x) > 3: defs[x[2]] = x
    def ty(v): return tys.get(v) or (m.consts[v][0] if v in m.consts else None)
    def strip(v):   # through bitcasts and copies
        while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
        return v
    def is_op(v, op): return v in defs and defs[v][0] & 0xffff == op
    def cval(v): v = strip(v); return m.consts[v][1][0] if v in m.consts and len(m.consts[v][1]) == 1 else None
    def has_marker(v, depth=0):   # a condition built on FPRoundDirected's "finite and not zero" test: (bits & 0x7fffffff) - 1 <u 0x7f7fffff
        v = strip(v)
        if v not in defs or depth > 6: return False
        if is_op(v, OP_ULESS_THAN) and cval(defs[v][4]) == 0x7f7fffff: return True
        return defs[v][0] & 0xffff in (OP_LOGICAL_AND, OP_LOGICAL_OR, OP_BITWISE_AND, OP_BITWISE_OR) and any(has_marker(o, depth + 1) for o in defs[v][3:5])
    def rounded(v, depth=0):   # FPRoundDirected's result tree → (r, marked), or None: leaves r, r - 1, r + 1 and -0's bits, selects between them
        v = strip(v)
        if v in defs and defs[v][0] & 0xffff in (OP_ISUB, OP_IADD) and cval(defs[v][4]) == 1: return strip(defs[v][3]), False
        if depth < 4 and is_op(v, OP_SELECT):
            c, t, f = defs[v][3:6]
            sides = [None if cval(s) == 0x80000000 else rounded(s, depth + 1) or (strip(s), False) for s in (t, f)]
            rs = {s[0] for s in sides if s}
            if len(rs) == 1: return rs.pop(), has_marker(c) or any(s[1] for s in sides if s)
        return None
    def flushed(x):   # FlushDenormal's select → (v, its FAbs, the constant 2^-126), or None
        c, t, f = x[3:6]
        sc = strip(c)
        if is_op(sc, OP_FORD_LESS_THAN) and cval(defs[sc][4]) == MINN and cval(t) == 0 and ty(f) == x[1]:
            a = defs[sc][3]
            if is_op(a, OP_EXT_INST) and defs[a][4] == GLSL_FABS and strip(defs[a][5]) == strip(f): return f, a, defs[sc][4]
        return None
    def source(x):   # the value a matched select stands for, or None
        c, t, f = x[3:6]
        sc, st, sf = strip(c), strip(t), strip(f)
        r = rounded(x[2])
        if 'round' in rules and r and r[1] and r[0] != x[2]: return r[0]                                                                     # 1
        if 'flush' in rules and is_op(sc, OP_ULESS_THAN) and cval(defs[sc][4]) == 0x00800000 and is_op(st, OP_BITWISE_AND) and cval(defs[st][4]) == 0x80000000:
            a = strip(defs[sc][3])
            if is_op(a, OP_BITWISE_AND) and cval(defs[a][4]) == 0x7fffffff and strip(defs[a][3]) == sf == strip(defs[st][3]): return f   # 2
        if 'minmax' in rules and is_op(sc, OP_IEQUAL) and cval(defs[sc][4]) == 0:
            s = strip(defs[sc][3])
            if is_op(s, OP_SHIFT_LEFT_LOGICAL) and cval(defs[s][4]) == 1:
                o = strip(defs[s][3])
                if is_op(o, OP_BITWISE_OR) and (st == o or is_op(st, OP_BITWISE_AND) and set(map(strip, defs[st][3:5])) == set(map(strip, defs[o][3:5]))): return f   # 4
                if cval(t) in (0, 0x80000000) and is_op(sf, OP_EXT_INST) and defs[sf][4] in GLSL_MINMAX and len(defs[sf]) == 7:   # 4 against ±0: the OR folded away
                    p, q = map(strip, defs[sf][5:7])
                    if {p, q} - {o} and all(cval(z) in (0, 0x80000000) for z in {p, q} - {o}) and o in (p, q): return f
        return None
    flush = {}
    for x in m.ins:
        if x[0] & 0xffff != OP_SELECT or len(x) != 6: continue
        fl = ('ftzcmp' in rules or 'ftzvar' in rules) and flushed(x)
        if fl: flush[x[2]] = fl; continue
        v = source(x)
        if v is None or ty(v) is None: continue
        x[:] = [4 << 16 | (OP_COPY_OBJECT if ty(v) == x[1] else OP_BITCAST), x[1], x[2], v]
        defs[x[2]] = x; n += 1
    for x in [x for x in m.ins if 'ftzcmp' in rules and OP_FCMP_FIRST <= x[0] & 0xffff <= OP_FCMP_LAST and len(x) == 5 and (x[3] in flush) != (x[4] in flush)]:   # 3
        side = 3 if x[3] in flush else 4
        v, fabs, minn = flush[x[side]]
        k, unord, c = divmod((x[0] & 0xffff) - OP_FCMP_FIRST, 2)[0], (x[0] & 0xffff) & 1, cval(x[7 - side])
        if c in (0, 0x80000000):
            kind, on_abs, bound = FTZ_VS_ZERO[k if side == 3 else MIRROR[k]]
            x[:] = [x[0] & 0xffff0000 | OP_FCMP_FIRST + 2 * kind + unord, x[1], x[2], fabs if on_abs else v, minn if bound == MINN else m.add_const(ty(minn), NEG_MINN)]
        elif c is not None and 0 < c & 0x7fffffff < 0x7f800000 and c & 0x7fffffff >= MINN and ty(x[7 - side]) == ty(v): x[side] = v   # a normal constant: flush(v) and v compare alike
        else: continue
        n += 1
    for x in m.ins:   # 3: isnan(flush(v)) is isnan(v) (the unordered compares' NaN test)
        if 'ftzcmp' in rules and x[0] & 0xffff == OP_IS_NAN and len(x) == 4 and x[3] in flush: x[3] = flush[x[3]][0]; n += 1
    if 'ftzvar' in rules:   # 5 (opt-in, not exact): a compare of a flushed value with another variable reads the value unflushed, as before the merge.
        for x in m.ins:      # Differs only where a denormal meets ±0 or another denormal (FSET.FTZ.EQ a, b: true before, false now when a = 1e-40, b = 0)
            if OP_FCMP_FIRST <= x[0] & 0xffff <= OP_FCMP_LAST and len(x) == 5 and (x[3] in flush or x[4] in flush):
                for i in (3, 4):
                    if x[i] in flush: x[i] = flush[x[i]][0]
                n += 1
    if not n: return 0
    remap = {x[2]: x[3] for x in m.ins if x[0] & 0xffff == OP_COPY_OBJECT and x[2] in defs and ty(x[3]) == x[1]}   # the copies' users read the value itself
    for k in remap:
        while remap[k] in remap: remap[k] = remap[remap[k]]
    for x in m.ins:
        if x[0] & 0xffff not in (OP_NAME, OP_DECORATE, OP_MEMBER_DECORATE, OP_ENTRY_POINT): _remap_operands(x, remap)
    while True:   # dead pure instructions out (OpExtInst only GLSL.std.450's, all pure)
        glsl = {x[1] for x in m.ins if x[0] & 0xffff == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}
        def droppable(x): op = x[0] & 0xffff; return len(x) > 3 and x[2] in tys and (op in LEAN_PURE or op == OP_EXT_INST and x[3] in glsl)
        used = collections.Counter()
        for x in m.ins:   # every word may be an id (a literal equal to one only keeps an instruction); a droppable one's own result is not a use
            if x[0] & 0xffff not in (OP_NAME, OP_DECORATE): used.update(x[1:2] + x[3:] if droppable(x) else x[1:])
        dead = {x[2] for x in m.ins if droppable(x) and used[x[2]] == 0}
        if not dead: break
        m.ins = [x for x in m.ins if not (droppable(x) and x[2] in dead) and not ((x[0] & 0xffff) in (OP_NAME, OP_DECORATE) and x[1] in dead)]
    m.index()
    return n
