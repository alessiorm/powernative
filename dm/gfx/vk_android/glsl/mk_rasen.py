# Makes vka_rasen.vert (DM_VK_RASEN_VS, vka_turf.h) from the spirv-cross GLSL of Ocarina of Time Switch 2's lawn mesh shader edeefae4c37b0257 (Foliage.Product.110
# BNSH@0x216000 var0, colour pass): python -I mk_rasen.py <edeefae4c37b0257.mesh (spirv-cross --version 460 --vulkan-semantics)> vka_rasen.vert
# The mesh body (_73, one lane) stays as the game wrote it; only what a lone lane cannot do is replaced (bcdec/GRAS-DIAGNOSE-2026-12-09.md, "Rasen-VS"):
#   subgroupBallot(c) -> this lane's bit, gl_SubgroupLtMask -> 0, subgroupShuffle(x, i) -> x: the lane's blade starts at vertex 0, triangle 0 (its packing prefix 0)
#   gl_WorkGroupID.x -> record >> 4 (16 blades a workgroup, 2 lanes a blade: lane = (record & 15) << 1 | parity)
#   mesh_plane_store(a, v): kept only for the corner this vertex invocation draws (plane word a: vertex (a / 672) * 32 + (a % 672 & 31), word a % 672 >> 5)
#   the far-blade hand-off list (storage cp_s1, c0[122], read by 3fa631a8): no stores; its atomicAdd answers 128 (list full), so the blade is drawn here
#   shared _54 / _59 become private (the triangle list is fixed: see TRI); storage buffers readonly
# Also the lawn's other mesh shader 3fa631a86435d3e8 (BNSH@0x238000 var0; reads 60dd0e6e's other list, 32 blades a workgroup, one lane a blade, 3 vertices and
# one triangle a blade): python -I mk_rasen.py <3fa631a86435d3e8.mesh> vka_rasen_a.vert a
import re, sys
src, dst = sys.argv[1], sys.argv[2]
A = len(sys.argv) > 3 and sys.argv[3] == 'a'   # one lane a blade (3fa631a8)
t = open(src, encoding='utf-8').read()

def sub1(a, b):
    global t
    assert t.count(a) == 1, (a[:80], t.count(a)); t = t.replace(a, b)

# the body: everything up to main()
head, sep, _ = t.partition('\nvoid main()\n')
assert sep
t = head
for e in ('GL_KHR_shader_subgroup_basic', 'GL_KHR_shader_subgroup_shuffle', 'GL_KHR_shader_subgroup_ballot'):
    sub1('#extension %s : require\n' % e, '')
sub1('#version 460\n', '#version 450\n')
t = re.sub(r'\) buffer (cp_s\d|uintPointer|uvec4Pointer)\b', r') readonly buffer \1', t)
# outputs: one vertex
n_out = 0
for m in re.finditer(r'layout\(location = (\d+)\) out vec4 mesh_out(\d+)\[96\];\n', head):
    sub1(m.group(0), 'layout(location = %s) out vec4 o_l%s;\n' % (m.group(1), m.group(2))); n_out += 1
assert n_out == 7
sub1('shared uint _54[1];', 'uint _54[1];')
sub1('shared uint _59[%d];' % (128 if A else 256), 'uint _59[%d];' % (128 if A else 256))
sub1('shared uint mesh_vertex_copy[2016];\n', '')
# the plane store: this corner's words only
m = re.search(r'void mesh_plane_store\(uint (_\d+), uint (_\d+)\)\n\{\n.*?\n\}\n', t, re.S)
assert m and 'mesh_vertex_copy[(' in m.group(0)
t = t.replace(m.group(0), 'void mesh_plane_store(uint a, uint v)\n{\n    if (a < 2016u)\n    {\n        uint r = a % 672u;\n'
              '        if ((a / 672u) * 32u + (r & 31u) == g_want) { g_o[r >> 5u] = v; g_wrote = true; }\n    }\n}\n')
# lone-lane subgroup
n = len(re.findall(r'subgroupBallot\(', t)); assert n == 6, n
t = t.replace('subgroupBallot(', 'rs_ballot(')
n = len(re.findall(r'subgroupShuffle\(', t)); assert n == 1, n
t = t.replace('subgroupShuffle(', 'rs_shuffle(')
assert t.count('gl_SubgroupLtMask') == 2
t = t.replace('gl_SubgroupLtMask', 'uvec4(0u)')
t = t.replace('gl_SubgroupInvocationID', 'g_lane')
assert t.count('gl_WorkGroupID.x') == 1
t = t.replace('gl_WorkGroupID.x', '(g_rec >> 5u)' if A else '(g_rec >> 4u)')
# hand-off list: no stores; the atomic says full
ms = re.findall(r'\n( *)cp_s1_1\._m0\[int\(_\d+\)\] = [^;]*;', t)
assert len(ms) >= 10, len(ms)
t = re.sub(r'\n( *)cp_s1_1\._m0\[int\(_\d+\)\] = [^;]*;', '', t)
t, k = re.subn(r'atomicAdd\(cp_s1_1\._m0\[int\(_\d+\)\], uint\(_\d+\)\)', '128u', t); assert k == 1
assert not re.search(r'cp_s\d_1\._m0\[[^]]*\] = |atomic[A-Z]|subgroup|gl_Subgroup|gl_WorkGroupID|gl_LocalInvocationIndex|mesh_vertex_copy|barrier', t), \
    re.search(r'cp_s\d_1\._m0\[[^]]*\] = |atomic[A-Z]|subgroup|gl_Subgroup|gl_WorkGroupID|gl_LocalInvocationIndex|mesh_vertex_copy|barrier', t).group(0)

globs = '''uint g_lane, g_rec, g_want;
uint g_o[21];
bool g_wrote;
uvec4 rs_ballot(bool c) { return uvec4(c ? 1u << g_lane : 0u, 0u, 0u, 0u); }
float rs_shuffle(float x, uint i) { return x; }
'''
t = t.replace('uint _42 = 0u;\n', globs + 'uint _42 = 0u;\n', 1)

# Before the body: the list's count (c0[121], count at +12 of storage cp_s0, as the body reads it). A record past it skips the body (an indirect draw runs up to
# DM_VK_RASEN_MAX instances; the body itself tests late, ~400 lines in); a count past the limit is not a list (a header the GPU has not written): nothing drawn
front = '''
    {
        int hh = floatBitsToInt(cp_c0_1._m0[121].x);
        uint cnt = cp_s0_1._m0[(hh + 12 - (hh & (-64))) >> 2];
        if (cnt > 138240u || uint(gl_InstanceIndex) >= cnt)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }
'''
assert 'floatBitsToInt(cp_c0_1._m0[121].x) + 12;' in t and 'uintBitsToFloat(cp_s0_1._m0[' in t
main_a = '''
// gl_VertexIndex: corner 0-2 of the blade's one triangle (0, 1, 2); gl_InstanceIndex: the blade record. Blades past the header's count or the limit: outside the clip volume.
void main()
{''' + front + '''    g_rec = uint(gl_InstanceIndex); g_want = min(uint(gl_VertexIndex), 2u); g_wrote = false;
    g_lane = g_rec & 31u;
'''
main = '''
// gl_VertexIndex: one of the blade's 6 vertices (an indexed draw, vka_turf.h VKA_RASEN_IDX: the 4 triangles as the mesh shader lists them, lane 0 of a pair: (0,1,2)
// (1,4,2), lane 1: (1,3,4) (3,5,4); lane 0 writes vertices 0, 3, 4 and lane 1 vertices 1, 2, 5); gl_InstanceIndex: the blade record. Blades past the header's count or
// the limit: all corners outside the clip volume.
void main()
{''' + front + '''    uint k = min(uint(gl_VertexIndex), 5u);
    g_rec = uint(gl_InstanceIndex); g_want = k; g_wrote = false;
    g_lane = ((g_rec & 15u) << 1u) | ((k == 1u || k == 2u || k == 5u) ? 1u : 0u);
    for (int i = 0; i < 21; i++) g_o[i] = 0u;
    g_o[3] = 1065353216u;
    _73();
    if (!g_wrote)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float z = uintBitsToFloat(g_o[2]), w = uintBitsToFloat(g_o[3]);
    gl_Position = vec4(uintBitsToFloat(g_o[0]), uintBitsToFloat(g_o[1]), dm_gl_depth ? fma(z, 0.5, w * 0.5) : z, w);
    o_l0 = vec4(uintBitsToFloat(g_o[4]), 0.0, 0.0, 1.0);
    o_l1 = vec4(uintBitsToFloat(g_o[5]), 0.0, 0.0, 1.0);
    o_l3 = vec4(uintBitsToFloat(g_o[6]), uintBitsToFloat(g_o[7]), uintBitsToFloat(g_o[8]), 1.0);
    o_l4 = vec4(uintBitsToFloat(g_o[9]), uintBitsToFloat(g_o[10]), uintBitsToFloat(g_o[11]), 1.0);
    o_l7 = vec4(uintBitsToFloat(g_o[12]), uintBitsToFloat(g_o[13]), uintBitsToFloat(g_o[14]), 1.0);
    o_l10 = vec4(uintBitsToFloat(g_o[15]), uintBitsToFloat(g_o[16]), uintBitsToFloat(g_o[17]), 1.0);
    o_l11 = vec4(uintBitsToFloat(g_o[18]), uintBitsToFloat(g_o[19]), uintBitsToFloat(g_o[20]), 1.0);
}
'''
if A:
    main = main_a + main[main.index('    for (int i = 0; i < 21; i++)'):]
note = ('// DM_VK_RASEN_VS (vka_turf.h): Ocarina of Time Switch 2\'s lawn mesh shader edeefae4c37b0257 (colour pass; reads foliage_mesh_turf 60dd0e6e\'s list: c0[121],\n'
        '// count at +12, record i at +16 + 48 i, limit 138240) as a vertex shader. Generated by glsl/mk_rasen.py from its spirv-cross GLSL: edit the generator, not this file.\n')
if A:
    note = note.replace('mesh shader edeefae4c37b0257 (colour pass;', 'mesh shader 3fa631a86435d3e8 (colour pass, one triangle a blade, 32 a workgroup;')
    assert '3fa631a8' in note
t = t.replace('#version 450\n', '#version 450\n' + note, 1)
open(dst, 'w', newline='\n').write(t + main)
print('ok', len(t.split('\n')), 'lines', file=sys.stderr)
