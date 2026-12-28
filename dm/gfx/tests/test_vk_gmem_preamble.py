"""Tests for preamble_raw_loads (vk_android_spv.py): uniform preamble pool lookups,
checked straight-line fast path, SSA vector-scratch forwarding, and safe fallback on
miss or zero sink for straight-line vertex shaders reading raw global memory."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[0] / 'tools'))
sys.path.insert(0, str(HERE))
import vk_android_spv as spv  # noqa: E402
from test_vk_gmem_cache import vector_locals  # noqa: E402
from test_vk_gmem_helpers import ADDR, AT, BELOW, FIND_NEW, XSEARCH, XSTEPS, pool_table, word_at  # noqa: E402

M = 0xffffffff
GLSL_TOOL = shutil.which('glslc') or shutil.which('glslangValidator')
SPIRV_VAL = shutil.which('spirv-val')
SPIRV_OPT = shutil.which('spirv-opt')


def _compile_glsl(src, stage='vert', env='vulkan1.2'):
    with tempfile.TemporaryDirectory() as t:
        d = Path(t)
        src_p, spv_p = d / f's.{stage}', d / 's.spv'
        src_p.write_text(src, encoding='utf-8')
        cmd = (['glslc', f'-fshader-stage={stage}', f'--target-env={env}', str(src_p), '-o', str(spv_p)]
               if shutil.which('glslc') else ['glslangValidator', '-V', '--target-env', env, str(src_p), '-o', str(spv_p)])
        r = subprocess.run(cmd, capture_output=True, text=True)
        assert r.returncode == 0, f'{cmd}:\n{r.stdout}\n{r.stderr}'
        return spv_p.read_bytes()


def _spv_tool(cmd, data):
    with tempfile.TemporaryDirectory() as t:
        d = Path(t)
        p = d / 'm.spv'
        p.write_bytes(data)
        r = subprocess.run([a.replace('@IN@', str(p)).replace('@OUT@', str(d / 'o.spv')) for a in cmd], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr


def _sg(v): return v - (1 << 32) if v & 0x80000000 else v


_BIN = {
    128: lambda a, b: (a + b) & M, 130: lambda a, b: (a - b) & M, 132: lambda a, b: (a * b) & M,
    194: lambda a, b: (a & M) >> (b & 31), 196: lambda a, b: ((a & M) << (b & 31)) & M,
    197: lambda a, b: (a | b) & M, 198: lambda a, b: (a ^ b) & M, 199: lambda a, b: (a & b) & M,
    166: lambda a, b: a or b, 167: lambda a, b: a and b,
    170: lambda a, b: a == b, 171: lambda a, b: a != b,
    172: lambda a, b: (a & M) > (b & M), 174: lambda a, b: (a & M) >= (b & M),
    176: lambda a, b: (a & M) < (b & M), 177: lambda a, b: _sg(a) < _sg(b),
    178: lambda a, b: (a & M) <= (b & M),
}
_EXT = {
    38: lambda o: min(_sg(o[0]), _sg(o[1])) & M,   # GLSL.std.450 SMin
    39: lambda o: min(o[0] & M, o[1] & M),         # GLSL.std.450 UMin
}


def run_vs(m, table, buffers, inputs=None, phys_word=word_at, table_binding=0):
    """Run a vertex shader module in a lightweight SPIR-V interpreter.

    Returns (outputs_dict, phys_reads_list, buf_reads_list, stats_dict).
    """
    inputs = inputs or {}
    res_by_id = {r['id']: r for r in m.resources()}
    loc_of = {vid: d[spv.DEC_LOCATION][0] for vid, d in m.decos.items() if spv.DEC_LOCATION in d}
    bi_of = {vid: d[spv.DEC_BUILTIN][0] for vid, d in m.decos.items() if spv.DEC_BUILTIN in d}
    helper_fns = set()
    for x in m.ins:
        if x[0] & 0xffff == spv.OP_FUNCTION and x[2] != m.entry_function():
            a, e = m.function_range(x[2])
            if any((y[0] & 0xffff) == spv.OP_CONVERT_U_TO_PTR for y in m.ins[a:e + 1]):
                helper_fns.add(x[2])
    def zero_of(ty):
        return (0,) * m.types[ty][3] if m.op(ty) == spv.OP_TYPE_VECTOR else 0
    glob = {i: (v[0] if len(v) == 1 else tuple(v)) for i, (_, v) in m.consts.items()}
    for x in m.ins:
        op = x[0] & 0xffff
        if op in (41, 42): glob[x[2]] = (op == 41)
        elif op == spv.OP_SPEC_CONSTANT_FALSE: glob[x[2]] = False
        elif op == spv.OP_CONSTANT_NULL: glob[x[2]] = zero_of(x[1])
        elif op == spv.OP_CONSTANT_COMPOSITE: glob[x[2]] = tuple(glob[c] for c in x[3:])
    mem = {}
    for x in m.ins:
        if x[0] & 0xffff == spv.OP_FUNCTION: break
        if x[0] & 0xffff != spv.OP_VARIABLE: continue
        vid, sc = x[2], x[3]
        if sc == spv.SC_PRIVATE:
            glob[vid] = ('priv', vid); mem[('priv', vid)] = glob[x[4]] if len(x) > 4 else 0
        elif sc == spv.SC_OUTPUT:
            glob[vid] = ('out', ('loc', loc_of[vid]) if vid in loc_of else ('bi', bi_of.get(vid, vid)))
        elif sc == spv.SC_INPUT:
            glob[vid] = ('in', ('loc', loc_of[vid]) if vid in loc_of else ('bi', bi_of.get(vid, vid)))
        elif vid in res_by_id:
            glob[vid] = ('res', res_by_id[vid]['binding'])
    outputs, phys_reads, buf_reads, stats, steps = {}, [], [], {'helper_calls': 0, 'table_reads': 0}, [0]

    def read_buf(binding, idxs):
        if binding == table_binding:
            stats['table_reads'] += 1
            return table[idxs[-1]]
        buf_reads.append((binding, idxs))
        return buffers.get(binding, {}).get(idxs[-1], 0)

    def call(f, args):
        if f in helper_fns: stats['helper_calls'] += 1
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        val = dict(glob)
        labels = {x[1]: k for k, x in enumerate(body) if x[0] & 0xffff == spv.OP_LABEL}
        for x, v in zip([x for x in body if x[0] & 0xffff == spv.OP_FUNCTION_PARAMETER], args): val[x[2]] = v
        k = next(i for i, x in enumerate(body) if x[0] & 0xffff == spv.OP_LABEL)
        blk = prev = None
        while True:
            steps[0] += 1; assert steps[0] < 2_000_000, 'interpreter: step limit'
            x = body[k]; op = x[0] & 0xffff; k += 1
            if op == spv.OP_LABEL: prev, blk = blk, x[1]; continue
            if op in (spv.OP_SELECTION_MERGE, spv.OP_LOOP_MERGE, 0, 8, 317): continue
            if op == spv.OP_PHI: val[x[2]] = next(val[v] for v, p in zip(x[3::2], x[4::2]) if p == prev); continue
            if op == spv.OP_VARIABLE: val[x[2]] = ('loc', (x[2], steps[0])); mem[val[x[2]]] = val[x[4]] if len(x) > 4 else 0; continue
            if op == spv.OP_BRANCH: k = labels[x[1]]; continue
            if op == spv.OP_BRANCH_CONDITIONAL: k = labels[x[2] if val[x[1]] else x[3]]; continue
            if op == spv.OP_RETURN_VALUE: return val[x[1]]
            if op == spv.OP_RETURN: return None
            if op == spv.OP_STORE:
                p, v = val[x[1]], val[x[2]]
                if p[0] == 'out': outputs[p[1]] = v
                else: mem[p] = v
                continue
            r = x[2]
            if op == spv.OP_LOAD:
                p = val[x[3]]
                if p[0] == 'res':
                    val[r] = read_buf(p[1], p[2] if len(p) > 2 else (0,))
                elif p[0] == 'phys':
                    phys_reads.append(p[1])
                    val[r] = tuple(phys_word(p[1] + 4 * j) for j in range(m.types[x[1]][3])) if m.op(x[1]) == spv.OP_TYPE_VECTOR else phys_word(p[1])
                elif p[0] == 'in': val[r] = inputs.get(p[1], zero_of(x[1]))
                else: val[r] = mem.get(p, 0)
            elif op in (spv.OP_ACCESS_CHAIN, spv.OP_IN_BOUNDS_ACCESS_CHAIN):
                b, idxs = val[x[3]], tuple(val[i] for i in x[4:])
                val[r] = b if b[0] == 'phys' else (b[0], b[1], (b[2] if len(b) > 2 else ()) + idxs) if b[0] in ('res', 'out', 'in') else (b[0], b[1], idxs)
            elif op == spv.OP_FUNCTION_CALL: val[r] = call(x[3], [val[i] for i in x[4:]])
            elif op == spv.OP_COPY_OBJECT: val[r] = val[x[3]]
            elif op == spv.OP_BITCAST:
                v, dst = val[x[3]], x[1]
                val[r] = ((v[0] & M) | ((v[1] & M) << 32)) if isinstance(v, tuple) and m.op(dst) == spv.OP_TYPE_INT and m.types[dst][2] == 64 else v
            elif op == spv.OP_CONVERT_U_TO_PTR: val[r] = ('phys', val[x[3]])
            elif op == 151: p = (val[x[3]] & M) * (val[x[4]] & M); val[r] = (p & M, (p >> 32) & M)
            elif op == spv.OP_COMPOSITE_CONSTRUCT: val[r] = tuple(val[i] for i in x[3:])
            elif op == spv.OP_COMPOSITE_EXTRACT:
                v = val[x[3]]
                for ci in x[4:]: v = v[ci]
                val[r] = v
            elif op == 77: val[r] = val[x[3]][val[x[4]]]
            elif op == 78: v = list(val[x[3]]); v[val[x[5]]] = val[x[4]]; val[r] = tuple(v)
            elif op == 154: val[r] = any(val[x[3]])
            elif op == 155: val[r] = all(val[x[3]])
            elif op == 168: val[r] = not val[x[3]]
            elif op == spv.OP_SELECT: val[r] = val[x[4]] if val[x[3]] else val[x[5]]
            elif op == spv.OP_EXT_INST:
                ei, ops = x[4], [val[i] for i in x[5:]]
                if ei in _EXT: val[r] = _EXT[ei](ops)
                else: raise AssertionError(f'interpreter: ext inst {ei}')
            elif op in _BIN: val[r] = _BIN[op](val[x[3]], val[x[4]])
            else: raise AssertionError(f'interpreter: opcode {op} ({x})')
    call(m.entry_function(), [])
    return outputs, phys_reads, buf_reads, stats


VS_HEAD = '''#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(set = 0, binding = 0, std430) readonly buffer Map { uint w[]; } map;
layout(set = 0, binding = 1, std430) readonly buffer Ptrs { uint w[]; } ptrs;
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Word { uint v; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Vec2 { uvec2 v; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Vec4 { uvec4 v; };
'''

LAST_FIND_V = '''    uint sel = @LAST@; int le = int(sel) * 8;
    if (!all(bvec2(@AT_LE@, @BELOW_LE@))) {
        sel = uint(raw_find(lo, hi)); @LAST@ = sel; int fs = int(sel) * 8;
        if (!@BELOW_FS@) { @MISS@ }
    }
    int f = int(sel) * 8;'''.replace('@AT_LE@', AT.format(e='le')).replace('@BELOW_LE@', BELOW.format(e='le')).replace('@BELOW_FS@', BELOW.format(e='fs'))

HELPERS_8D = f'''
uint g_last, g_lastv4, g_lastv2; uint g_vec[3];
int raw_find(uint lo, uint hi) {{
    uint chunk = (hi << 11) | (lo >> 21), hint = map.w[(chunk & 8191u) * 8u + 6u], hidx = hint & 8191u;
    if (all(bvec3(hidx != 0u, (hint >> 13) == chunk, hi < 256u))) return int(hidx);
    int i0 = 0;
{XSEARCH}
    return i{XSTEPS};
}}
uint gload(uint lo, uint hi) {{
{LAST_FIND_V.replace('@LAST@', 'g_last').replace('@MISS@', 'return 0u;')}
{ADDR}
    return Word(packUint2x32(uvec2(hl, hh))).v;
}}
uint gloadv4(uint lo, uint hi) {{
{LAST_FIND_V.replace('@LAST@', 'g_lastv4').replace('@MISS@', 'g_vec[0] = 0u; g_vec[1] = 0u; g_vec[2] = 0u; return 0u;')}
{ADDR}
    uvec4 v = Vec4(packUint2x32(uvec2(hl, hh))).v; g_vec[0] = v.y; g_vec[1] = v.z; g_vec[2] = v.w; return v.x;
}}
uint gloadv2(uint lo, uint hi) {{
{LAST_FIND_V.replace('@LAST@', 'g_lastv2').replace('@MISS@', 'g_vec[0] = 0u; return 0u;')}
{ADDR}
    uvec2 v = Vec2(packUint2x32(uvec2(hl, hh))).v; g_vec[0] = v.y; return v.x;
}}
'''

HELPER_CLASSIC = f'''
uint g_last;
uint gload(uint lo, uint hi) {{
{FIND_NEW.replace('@RET@', ' 0u')}
{ADDR}
    return Word(packUint2x32(uvec2(hl, hh))).v;
}}
'''


def _build_vs(src, run_cache=True):
    """Compile GLSL vertex shader and run promote_locals, loop_pool_search, optional cache_raw_loads, and preamble_raw_loads."""
    m = spv.Module(_compile_glsl(src, 'vert'))
    u32 = m.add_type(spv.OP_TYPE_INT, 32, 0); z0 = m.add_const(u32, 0)
    z0_idx = next(k for k, x in enumerate(m.ins) if (x[0] & 0xffff) == spv.OP_CONSTANT and x[2] == z0)
    first_v = next((k for k, x in enumerate(m.ins) if (x[0] & 0xffff) == spv.OP_VARIABLE), z0_idx)
    if z0_idx > first_v: m.ins.insert(first_v, m.ins.pop(z0_idx))
    for x in m.ins:
        if (x[0] & 0xffff) == spv.OP_VARIABLE and x[3] == spv.SC_PRIVATE and len(x) == 4 and m.names.get(x[2], '').startswith('g_last'):
            x.append(z0); x[0] = 5 << 16 | spv.OP_VARIABLE
    m.index(); vector_locals(m); spv.promote_locals(m); spv.loop_pool_search(m)
    table_id = next(r['id'] for r in m.resources() if r['binding'] == 0)
    info = {}
    if run_cache: spv.cache_raw_loads(m, {table_id}, info)
    before = spv.Module(m.data())
    n = spv.preamble_raw_loads(m, {table_id}, info)
    return before, spv.Module(m.data()), n


@unittest.skipUnless(GLSL_TOOL and SPIRV_VAL, 'needs glslc/glslangValidator and spirv-val')
class GmemPreambleTests(unittest.TestCase):
    def _assert_valid(self, mod):
        rc, out = _spv_tool(['spirv-val', '--target-env', 'vulkan1.3', '@IN@'], mod.data())
        self.assertEqual(rc, 0, f'spirv-val failed:\n{out}')
        if SPIRV_OPT:
            rc, out = _spv_tool(['spirv-opt', '--target-env=vulkan1.3', '--validate-after-all', '--simplify-instructions', '@IN@', '-o', '@OUT@'], mod.data())
            self.assertEqual(rc, 0, f'spirv-opt failed:\n{out}')

    def test_classic_and_spaced_runs(self):
        """Classic pre-8d62601f helper with contiguous/spaced runs, neighbor-chunk hints, binary search, and capped_end."""
        src = VS_HEAD + HELPER_CLASSIC + '''
layout(location = 0) out uvec4 out0; layout(location = 1) out uvec4 out1;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1], l1 = blo + 4u, l2 = blo + 16u, l3 = blo + 32u;
    uint h1 = bhi + (l1 < blo ? 1u : 0u), h2 = bhi + (l2 < blo ? 1u : 0u), h3 = bhi + (l3 < blo ? 1u : 0u);
    out0 = uvec4(gload(blo, bhi), gload(l1, h1), gload(l2, h2), gload(l3, h3));
    uint clo = ptrs.w[2], chi = ptrs.w[3], c1 = clo + 4u, ch1 = chi + (c1 < clo ? 1u : 0u);
    out1 = uvec4(gload(clo, chi), gload(c1, ch1), 0u, 1u);
}'''
        before, after, n = _build_vs(src)
        self.assertGreater(n, 0); self._assert_valid(after)
        table, pools, _ = pool_table(300)
        s151, _, d151 = pools[150]; s152 = pools[151][0]
        table[151 * 8 + 2:151 * 8 + 4] = [s152 & M, s152 >> 32]; pools[150] = (s151, s152, d151)
        su, eu, du = 0x55_0001_0000, 0x55_0002_0000, 0x2_1000_0000
        table[301 * 8:301 * 8 + 6] = [su & M, su >> 32, eu & M, eu >> 32, du & M, du >> 32]
        so, eo, do_ = 0x55_0001_8000, 0x55_0002_0000, 0x3_2000_0000   # overlaps entry 301 -> tests capped_end
        table[302 * 8:302 * 8 + 6] = [so & M, so >> 32, eo & M, eo >> 32, do_ & M, do_ >> 32]
        hinted = lambda a: (table[((a >> 21) & 8191) * 8 + 6] >> 13) == ((a >> 21) & 0x7ffff) and (table[((a >> 21) & 8191) * 8 + 6] & 8191)
        p200_s, p200_e, _ = pools[199]
        self.assertFalse(hinted(p200_s)); self.assertTrue(hinted(p200_s + 0x200000))
        self.assertFalse(hinted(p200_e - 0x100)); self.assertTrue(hinted(p200_e - 0x200000))
        for a, b, fast in [(p200_s, p200_s + 0x200000, True), (p200_e - 0x100, p200_s + 64, True),
                           (p200_s + 0x200000, pools[1][0], True), (su, su + 0x100, True),
                           (so - 16, so, False), (s152 - 16, p200_s, False), (0, p200_s, False), (p200_e - 16, 0xdeadbeef, False)]:
            bufs = {1: {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32}}
            got, _, _, st = run_vs(after, table, bufs)
            self.assertEqual(got, run_vs(before, table, bufs)[0], f'a={a:#x} b={b:#x}')
            if fast: self.assertEqual(st['helper_calls'], 0, f'expected fast path for a={a:#x} b={b:#x}')
            else: self.assertGreater(st['helper_calls'], 0, f'expected fallback for a={a:#x} b={b:#x}')
        # Verify neighbor-chunk hints (chunk + 1 and chunk - 1) resolve without running the 13-step binary search.
        _, _, _, st_nb_next = run_vs(after, table, {1: {0: p200_s & M, 1: p200_s >> 32, 2: p200_s & M, 3: p200_s >> 32}})
        _, _, _, st_nb_prev = run_vs(after, table, {1: {0: (p200_e - 0x100) & M, 1: (p200_e - 0x100) >> 32, 2: (p200_e - 0x100) & M, 3: (p200_e - 0x100) >> 32}})
        _, _, _, st_bsearch = run_vs(after, table, {1: {0: su & M, 1: su >> 32, 2: su & M, 3: su >> 32}})
        self.assertLess(st_nb_next['table_reads'], st_bsearch['table_reads'] - 20)
        self.assertLess(st_nb_prev['table_reads'], st_bsearch['table_reads'] - 20)

    def test_8d62601f_cached_strided_coalescing(self):
        """8d62601f RawV4 + scalar with strided record coalescing base + (idx + c) * 16 + off, idx wrap guard, and zero Private in fast path."""
        src = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0; layout(location = 1) out uvec4 out1; layout(location = 2) out uvec4 out2;
void main() {
    uint b0l = ptrs.w[0], b0h = ptrs.w[1], b1l = ptrs.w[2], b1h = ptrs.w[3];
    uint hdr = gloadv4(b0l, b0h), idx0 = (hdr & 0xfu) + uint(gl_VertexIndex), ml0, mh0, ml1, mh1;
    umulExtended(idx0, 16u, mh0, ml0); uint a0l = b1l + ml0, a0h = b1h + mh0 + (a0l < b1l ? 1u : 0u);
    uint v0 = gloadv4(a0l, a0h), x1 = g_vec[0], x2 = g_vec[1], x3 = g_vec[2];
    umulExtended(idx0 + 2u, 16u, mh1, ml1); uint a1l = b1l + ml1, a1h = b1h + mh1 + (a1l < b1l ? 1u : 0u);
    uint v1 = gloadv4(a1l, a1h), y1 = g_vec[0];
    uint a2l = a1l + 12u, a2h = a1h + (a2l < a1l ? 1u : 0u), w2 = gload(a2l, a2h);
    uint a3l = b0l + 16u, a3h = b0h + (a3l < b0l ? 1u : 0u), w3 = gload(a3l, a3h);
    out0 = uvec4(v0, x1, x2, x3); out1 = uvec4(v1, y1, w2, w3); out2 = uvec4(hdr, g_vec[1], g_vec[2], 0u);
}'''
        before, after, n = _build_vs(src)
        self.assertEqual(n, 5); self._assert_valid(after)
        a, e = after.function_range(after.entry_function()); body = after.ins[a:e + 1]
        lbls = [i for i, x in enumerate(body) if (x[0] & 0xffff) == spv.OP_LABEL]
        priv_vars = {vid for vid, (_, sc) in after.vars.items() if sc == spv.SC_PRIVATE}
        self.assertFalse(any((x[0] & 0xffff) == spv.OP_ACCESS_CHAIN and x[3] in priv_vars for x in body[lbls[-4]:lbls[-3]]))
        table, pools, sink = pool_table(80); p0, p1 = pools[10][0], pools[50][0]
        hdr_lo = word_at(p0 + pools[10][2]) & 0xf
        vid_wrap = (0xffffffff - hdr_lo) & M   # makes idx0 = 0xffffffff so idx0 + 2u wraps 32 bits
        for b0, b1, vid, fast in [(p0, p1, 0, True), (p0, p0 + 0x1000, 3, True),
                                  (p0, p1, vid_wrap, False), (p0, pools[50][1] - 32, 0, False), (0, p1, 0, False)]:
            bufs = {1: {0: b0 & M, 1: b0 >> 32, 2: b1 & M, 3: b1 >> 32}}
            got, phys, _, st = run_vs(after, table, bufs, {('bi', 42): vid})
            self.assertEqual(got, run_vs(before, table, bufs, {('bi', 42): vid})[0])
            if fast: self.assertEqual(st['helper_calls'], 0)
            else:
                self.assertGreater(st['helper_calls'], 0)
                # Chained raw-load miss (b0 == 0): speculative fast path reads only sink, never a garbage address.
                if b0 == 0: self.assertTrue(all(addr >= 0x10_0000_0000 or sink <= addr < sink + 4096 for addr in phys))

    def test_unrewritten_mixed_rawv4_rawv2_partial_overwrite(self):
        """Below GMEM_CACHE_MIN_CALLS: mixed RawV4 + RawV2 partially overwrites g_vec[0] while keeping g_vec[1..2]."""
        src = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint a0 = gloadv4(ptrs.w[0], ptrs.w[1]), b0 = gloadv2(ptrs.w[2], ptrs.w[3]);
    out0 = uvec4(a0 ^ b0, g_vec[0], g_vec[1], g_vec[2]);
}'''
        before, after, n = _build_vs(src)
        self.assertEqual(n, 2); self._assert_valid(after)
        table, pools, _ = pool_table(40); p0, p1 = pools[5][0], pools[25][0]
        for a, b, fast in [(p0, p1, True), (p0, p0 + 16, True), (p0, 0, False), (0, p1, False), (0, 0, False)]:
            bufs = {1: {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32}}
            got, _, _, st = run_vs(after, table, bufs)
            self.assertEqual(got, run_vs(before, table, bufs)[0])
            self.assertEqual(st['helper_calls'] == 0, fast)

    def test_4gib_physical_low_word_wrap_guard(self):
        """Coalesced physical base near 4 GiB (0x11ffffffc0 + offsets 0x0, 0x30, 0x50, 0x90) falls back instead of wrapping."""
        src = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1];
    uint l1 = blo + 0x30u, h1 = bhi + (l1 < blo ? 1u : 0u);
    uint l2 = blo + 0x50u, h2 = bhi + (l2 < blo ? 1u : 0u);
    uint l3 = blo + 0x90u, h3 = bhi + (l3 < blo ? 1u : 0u);
    out0 = uvec4(gloadv4(blo, bhi), gloadv4(l1, h1), gloadv4(l2, h2), gloadv4(l3, h3) ^ g_vec[2]);
}'''
        before, after, n = _build_vs(src)
        self.assertEqual(n, 4); self._assert_valid(after)
        table, _, _ = pool_table(0)
        gs, ge, ps = 0x20_0000_0000, 0x20_0040_0000, 0x11_ffff_f000
        dl = (ps - gs) & 0xffffffff_ffffffff
        table[8:14] = [gs & M, gs >> 32, ge & M, ge >> 32, dl & M, dl >> 32]
        for ga, fast in ((gs + 0xf00, True), (gs + 0xf80, False), (gs + 0xfc0, False)):
            bufs = {1: {0: ga & M, 1: ga >> 32}}
            got, _, _, st = run_vs(after, table, bufs)
            self.assertEqual(got, run_vs(before, table, bufs)[0], f'guest={ga:#x}')
            self.assertEqual(st['helper_calls'] == 0, fast, f'guest={ga:#x}')

    def test_ext_inst_hoist_and_dependency(self):
        """OpExtInst (GLSL.std.450 UMin): propagates dependence to refuse buffer indexing, and hoists base-pointer indices."""
        src_dep = VS_HEAD + HELPER_CLASSIC + '''
layout(set = 0, binding = 2, std430) readonly buffer Small { uint w[]; } small;
layout(location = 0) out uvec4 out0;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1], l1 = blo + 4u, l2 = blo + 8u, l3 = blo + 12u;
    uint r0 = gload(blo, bhi), r1 = gload(l1, bhi + (l1 < blo ? 1u : 0u));
    uint r2 = gload(l2, bhi + (l2 < blo ? 1u : 0u)), r3 = gload(l3, bhi + (l3 < blo ? 1u : 0u));
    out0 = uvec4(small.w[min(r0, 7u)], r1, r2, r3);
}'''
        before, after, n = _build_vs(src_dep)
        self.assertEqual(n, 0); self.assertEqual(before.data(), after.data())
        src_hoist = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint slot = min(uint(gl_VertexIndex), 1u) * 2u;
    uint blo = ptrs.w[slot], bhi = ptrs.w[slot + 1u];
    out0 = uvec4(gloadv4(blo, bhi), g_vec[0], g_vec[1], g_vec[2]);
}'''
        b2, a2, n2 = _build_vs(src_hoist, run_cache=False)
        self.assertEqual(n2, 1); self._assert_valid(a2)
        table, pools, _ = pool_table(40); p0, p1 = pools[5][0], pools[25][0]
        bufs = {1: {0: p0 & M, 1: p0 >> 32, 2: p1 & M, 3: p1 >> 32}}
        for vid in (0, 1, 5):
            got, _, _, st = run_vs(a2, table, bufs, {('bi', 42): vid})
            self.assertEqual(got, run_vs(b2, table, bufs, {('bi', 42): vid})[0])
            self.assertEqual(st['helper_calls'], 0)
        # OpVectorExtractDynamic (opcode 77): refuse vector/index dependence and hoist dynamic vector indexing.
        for expr in ('uvec4(r0, 0u, 1u, 2u)[uint(gl_VertexIndex) & 3u]', 'uvec4(0u, 1u, 2u, 3u)[r0 & 3u]'):
            src_vd = VS_HEAD + HELPER_CLASSIC + f'''
layout(set = 0, binding = 2, std430) readonly buffer Small {{ uint w[]; }} small;
layout(location = 0) out uvec4 out0;
void main() {{ uint r0 = gload(ptrs.w[0], ptrs.w[1]); out0 = uvec4(small.w[{expr}], r0, 0u, 1u); }}'''
            bv, av, nv = _build_vs(src_vd, run_cache=False)
            self.assertEqual(nv, 0); self.assertEqual(bv.data(), av.data())
        src_vh = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint slot = uvec4(0u, 2u, 0u, 2u)[uint(gl_VertexIndex) & 3u];
    out0 = uvec4(gloadv4(ptrs.w[slot], ptrs.w[slot + 1u]), g_vec[0], g_vec[1], g_vec[2]);
}'''
        b3, a3, n3 = _build_vs(src_vh, run_cache=False)
        self.assertEqual(n3, 1); self._assert_valid(a3)
        for vid in (0, 1, 2, 3):
            got, _, _, st = run_vs(a3, table, bufs, {('bi', 42): vid})
            self.assertEqual(got, run_vs(b3, table, bufs, {('bi', 42): vid})[0])
            self.assertEqual(st['helper_calls'], 0)

    def test_regression_no_speculative_dependent_buffer_read(self):
        """Regression #2: raw-load result indexing a storage buffer or image sample is refused (zero OOB reads)."""
        src_buf = VS_HEAD + HELPER_CLASSIC + '''
layout(set = 0, binding = 2, std430) readonly buffer Small { uint w[]; } small;
layout(location = 0) out uvec4 out0;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1], l1 = blo + 4u, l2 = blo + 8u, l3 = blo + 12u;
    uint r0 = gload(blo, bhi), r1 = gload(l1, bhi + (l1 < blo ? 1u : 0u));
    uint r2 = gload(l2, bhi + (l2 < blo ? 1u : 0u)), r3 = gload(l3, bhi + (l3 < blo ? 1u : 0u));
    out0 = uvec4(small.w[r0], r1, r2, r3);
}'''
        before, after, n = _build_vs(src_buf)
        self.assertEqual(n, 0); self.assertEqual(before.data(), after.data())
        table, _, sink = pool_table(10)
        bufs = {1: {0: 0, 1: 0}, 2: {0: 11, 1: 22, 2: 33, 3: 44, 4: 55}}
        out, _, breads, _ = run_vs(after, table, bufs, phys_word=lambda a: 6 if a == sink else word_at(a))
        self.assertEqual([idxs[-1] for b, idxs in breads if b == 2], [0])
        self.assertEqual(out[('loc', 0)][0], 11)
        src_img = VS_HEAD + HELPER_CLASSIC + '''
layout(set = 0, binding = 2) uniform sampler2D tex; layout(location = 0) out vec4 out0;
void main() { out0 = textureLod(tex, vec2(float(gload(ptrs.w[0], ptrs.w[1])), 0.5), 0.0); }'''
        b2, a2, n2 = _build_vs(src_img, run_cache=False)
        self.assertEqual(n2, 0); self.assertEqual(b2.data(), a2.data())

    def test_regression_zero_and_wrapping_sink_zero_bad_physical_reads(self):
        """Regression #3: entry 0 sink = (0, 0) or near 4 GiB wrap performs zero invalid physical reads."""
        src_cached = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1];
    uint l1 = blo + 0x30u, l2 = blo + 0x90u, l3 = blo + 0xc0u;
    out0 = uvec4(gloadv4(blo, bhi), gloadv4(l1, bhi + (l1 < blo ? 1u : 0u)),
                 gloadv4(l2, bhi + (l2 < blo ? 1u : 0u)), gloadv4(l3, bhi + (l3 < blo ? 1u : 0u)) ^ g_vec[0]);
}'''
        src_raw = VS_HEAD + HELPERS_8D + '''
layout(location = 0) out uvec4 out0;
void main() {
    uint blo = ptrs.w[0], bhi = ptrs.w[1], l1 = blo + 0x30u;
    out0 = uvec4(gloadv4(blo, bhi), gloadv4(l1, bhi + (l1 < blo ? 1u : 0u)), g_vec[0], g_vec[2]);
}'''
        for sink_lo, sink_hi in [(0, 0), (0xffffffe0, 0x7)]:
            table, pools, _ = pool_table(20); table[6], table[7] = sink_lo, sink_hi
            for label, src in [('cached', src_cached), ('raw', src_raw)]:
                before, after, n = _build_vs(src)
                self.assertGreater(n, 0, label); self._assert_valid(after)
                got, phys_reads, _, st = run_vs(after, table, {1: {0: 0xdead0000, 1: 0x99}})
                self.assertEqual(phys_reads, [], f'{label} sink=({sink_lo:#x},{sink_hi:#x}): saw {[hex(x) for x in phys_reads]}')
                self.assertEqual(got[('loc', 0)], (0, 0, 0, 0))
                self.assertGreater(st['helper_calls'], 0)
                p0 = pools[5][0]; bufs_in = {1: {0: p0 & M, 1: p0 >> 32}}
                got_in, phys_in, _, _ = run_vs(after, table, bufs_in)
                self.assertEqual(got_in, run_vs(before, table, bufs_in)[0])
                self.assertTrue(all(a >= 0x10_0000_0000 for a in phys_in))

    def test_refusals(self):
        """Non-qualifying vertex and compute shaders stay byte-for-byte unchanged."""
        H = VS_HEAD + HELPER_CLASSIC
        H8 = VS_HEAD + HELPERS_8D
        cases = {
            'subgroup': '#version 450\n#extension GL_KHR_shader_subgroup_vote : require\n' + VS_HEAD.split('\n', 1)[1] + HELPER_CLASSIC +
                        'layout(location=0) out uvec4 o; void main(){ o = uvec4(subgroupAny(gload(ptrs.w[0], ptrs.w[1]) != 0u) ? 1u : 0u, 0u, 0u, 1u); }',
            'branching': H + 'layout(location=0) out uvec4 o; void main(){ uint v=0u; if(gl_VertexIndex>0) v=gload(ptrs.w[0], ptrs.w[1]); o=uvec4(v,0u,0u,1u); }',
            'mem_write': H + 'layout(set=0,binding=2,std430) buffer B{uint w[];} b; layout(location=0) out uvec4 o; void main(){ uint v=gload(ptrs.w[0], ptrs.w[1]); b.w[0]=v; o=uvec4(v,0u,0u,1u); }',
            'output_read': H + 'layout(location=0) out uvec4 o; void main(){ o = uvec4(gload(ptrs.w[0], ptrs.w[1]), o.y, 0u, 1u); }',
            'unknown_private': H + 'uint g_x = 0u; layout(location=0) out uvec4 o; void main(){ g_x = gload(ptrs.w[0], ptrs.w[1]); o = uvec4(g_x, 0u, 0u, 1u); }',
            'scratch_read_before_write': H8 + 'layout(location=0) out uvec4 o; void main(){ uint b = g_vec[0]; o = uvec4(gloadv4(ptrs.w[0], ptrs.w[1]), b, g_vec[1], g_vec[2]); }',
            'partial_scratch_read': H8 + 'layout(location=0) out uvec4 o; void main(){ o = uvec4(gloadv2(ptrs.w[0], ptrs.w[1]), g_vec[0], g_vec[1], 0u); }',
            'extra_non_raw_call': H + 'uint p1(uint x){ return x+1u; } layout(location=0) out uvec4 o; void main(){ o = uvec4(p1(gload(ptrs.w[0], ptrs.w[1])), 0u, 0u, 1u); }',
            'function_local_array': H + 'layout(location=0) out uvec4 o; void main(){ uint t[2]; t[0]=gload(ptrs.w[0], ptrs.w[1]); t[1]=7u; o=uvec4(t[gl_VertexIndex&1],0u,0u,1u); }',
            'tainted_base_ptr': H + 'layout(location=0) out uvec4 o; void main(){ uint lo = gload(ptrs.w[0], ptrs.w[1]); o = uvec4(gload(lo, ptrs.w[1]), 0u, 0u, 1u); }',
        }
        for name, src in cases.items():
            before, after, n = _build_vs(src, run_cache=False)
            self.assertEqual(n, 0, f'{name} must be refused')
            self.assertEqual(before.data(), after.data(), f'{name} must stay byte-for-byte unchanged')
        comp = ('#version 450\nlayout(local_size_x=1) in;\n' + VS_HEAD.split('\n', 1)[1] + HELPER_CLASSIC +
                'layout(set=0,binding=2,std430) buffer O{uint w[];} ob; void main(){ ob.w[0]=gload(ptrs.w[0], ptrs.w[1]); }')
        m = spv.Module(_compile_glsl(comp, 'comp')); spv.promote_locals(m); spv.loop_pool_search(m)
        raw = m.data(); tid = next(r['id'] for r in m.resources() if r['binding'] == 0)
        self.assertEqual(spv.preamble_raw_loads(m, {tid}), 0); self.assertEqual(m.data(), raw)


if __name__ == '__main__':
    unittest.main()
