# Makes ../vka_nebel_spv.h, ../vka_pano_spv.h and ../vka_grass_spv.h, and the vka_depthfog_frag array of ../vka_depthfog_spv.h, from the GLSL here (glslc and spirv-val of the NDK's
# shader-tools): python -I mk_spv_h.py <ndk dir>
import glob, os, re, struct, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__))
tools = os.path.dirname(glob.glob(os.path.join(sys.argv[1], 'shader-tools', '*', 'glslc*'))[0])
NL = '\n'


def spv_words(src):
    spv = os.path.join(here, src + '.spv')
    subprocess.check_call([os.path.join(tools, 'glslc'), '-O', '--target-env=vulkan1.1', '-o', spv, os.path.join(here, src)])
    subprocess.check_call([os.path.join(tools, 'spirv-val'), '--target-env', 'vulkan1.1', spv])
    b = open(spv, 'rb').read()
    os.remove(spv)
    return struct.unpack('<%dI' % (len(b) // 4), b)


def arr(name, w):
    return (['static const uint32_t %s[%d] = {' % (name, len(w))]
            + ['    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',' for i in range(0, len(w), 8)] + ['};'])


out = ['// SPIR-V of DM_VK_NEBEL\'s fragment shader (vka_nebel_frag) and the depth fog\'s average compute with the sun direction (vka_depthfog_avg2_comp), made by',
       '// glsl/mk_spv_h.py from glsl/vka_nebel.frag and glsl/vka_depthfog_avg.comp (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
       '#pragma once', '#include <stdint.h>']
for src, name in (('vka_nebel.frag', 'vka_nebel_frag'), ('vka_depthfog_avg.comp', 'vka_depthfog_avg2_comp')):
    out += arr(name, spv_words(src))
open(os.path.join(here, '..', 'vka_nebel_spv.h'), 'w', newline=NL).write(NL.join(out) + NL)

pano = ['// SPIR-V of the panorama picture compute shader (vka_pano_cap_comp) for vka_pano.h (DM_OOT_PANO), made by glsl/mk_spv_h.py from glsl/vka_pano_cap.comp',
        '// (glslc -O --target-env=vulkan1.1, spirv-val clean): one thread per texel of the 2048x384 picture gathers from the scene. Edit the GLSL, not this file.',
        '#pragma once', '#include <stdint.h>'] + arr('vka_pano_cap_comp', spv_words('vka_pano_cap.comp'))
open(os.path.join(here, '..', 'vka_pano_spv.h'), 'w', newline=NL).write(NL.join(pano) + NL)

grass = ['// SPIR-V of the instanced grass (vka_grass.h, DM_OOT_GRASS): vka_grass_vert_spv and vka_grass_frag_spv (=1), vka_grass_scr_* (=3, from the frame), made by glsl/mk_spv_h.py from glsl/vka_grass.vert',
         '// and glsl/vka_grass.frag (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
         '#pragma once', '#include <stdint.h>'] + arr('vka_grass_vert_spv', spv_words('vka_grass.vert')) + arr('vka_grass_frag_spv', spv_words('vka_grass.frag'))
grass += arr('vka_grass_scr_vert_spv', spv_words('vka_grass_scr.vert')) + arr('vka_grass_scr_frag_spv', spv_words('vka_grass_scr.frag'))
grass += arr('vka_grass_b_comp_spv', spv_words('vka_grass_b.comp')) + arr('vka_grass_b_vert_spv', spv_words('vka_grass_b.vert')) + arr('vka_grass_b_frag_spv', spv_words('vka_grass_b.frag'))   # DM_VK_GRASS_B
grass += arr('vka_grass_c_comp_spv', spv_words('vka_grass_c.comp')) + arr('vka_grass_c_vert_spv', spv_words('vka_grass_c.vert')) + arr('vka_grass_c_frag_spv', spv_words('vka_grass_c.frag'))   # DM_VK_GRASS_C
grass += arr('vka_turf_vert_spv', spv_words('vka_turf.vert'))   # DM_VK_TURF_VS (vka_turf.h)
open(os.path.join(here, '..', 'vka_grass_spv.h'), 'w', newline=NL).write(NL.join(grass) + NL)

rasen = ['// SPIR-V of DM_VK_RASEN_VS (vka_turf.h): the lawn mesh shader edeefae4c37b0257 as a vertex shader (vka_rasen_vert_spv; 3fa631a8: vka_rasen_a_vert_spv), made by',
         '// glsl/mk_spv_h.py from glsl/vka_rasen.vert / vka_rasen_a.vert (themselves made by glsl/mk_rasen.py; glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the generator, not this file.',
         '#pragma once', '#include <stdint.h>'] + arr('vka_rasen_vert_spv', spv_words('vka_rasen.vert')) + arr('vka_rasen_a_vert_spv', spv_words('vka_rasen_a.vert'))
rasen += (arr('vka_rasen_cs_comp_spv', spv_words('vka_rasen_cs.comp')) + arr('vka_rasen_cs_vert_spv', spv_words('vka_rasen_cs.vert'))
          + arr('vka_rasen_a_cs_comp_spv', spv_words('vka_rasen_a_cs.comp')) + arr('vka_rasen_a_cs_vert_spv', spv_words('vka_rasen_a_cs.vert')))   # DM_VK_RASEN_CS
rasen += arr('vka_rasen_cs2_comp_spv', spv_words('vka_rasen_cs2.comp')) + arr('vka_rasen_a_cs2_comp_spv', spv_words('vka_rasen_a_cs2.comp'))   # DM_VK_RASEN_GREG
open(os.path.join(here, '..', 'vka_rasen_spv.h'), 'w', newline=NL).write(NL.join(rasen) + NL)

ug = ['// SPIR-V of DM_VK_UG_VS (vka_turf.h): the undergrowth mesh shaders leaf fed302d791a4ba43, leaf_near ecead5cd0569091f and stalk 604134a5262ff670 as vertex shaders',
      '// (vka_ug_leaf_vert_spv, vka_ug_leafnear_vert_spv, vka_ug_stalk_vert_spv), made by glsl/mk_spv_h.py from glsl/vka_ug_*.vert (themselves made by glsl/mk_rasen.py ... leaf / leafnear /',
      '// stalk; glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the generator, not this file.',
      '#pragma once', '#include <stdint.h>'] + arr('vka_ug_leaf_vert_spv', spv_words('vka_ug_leaf.vert'))
ug += arr('vka_ug_leafnear_vert_spv', spv_words('vka_ug_leafnear.vert')) + arr('vka_ug_stalk_vert_spv', spv_words('vka_ug_stalk.vert'))
ug += sum((arr('vka_ug_%s_cs_comp_spv' % u, spv_words('vka_ug_%s_cs.comp' % u)) + arr('vka_ug_%s_cs_vert_spv' % u, spv_words('vka_ug_%s_cs.vert' % u))
           for u in ('leaf', 'leafnear', 'stalk')), [])   # DM_VK_UG_CS
open(os.path.join(here, '..', 'vka_ug_spv.h'), 'w', newline=NL).write(NL.join(ug) + NL)

impo = ['// SPIR-V of the impostor cards (vka_impostor.h, DM_OOT_IMPOSTOR), made by glsl/mk_spv_h.py from glsl/vka_impostor.vert and glsl/vka_impostor.frag',
        '// (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
        '#pragma once', '#include <stdint.h>'] + arr('vka_impostor_vert_spv', spv_words('vka_impostor.vert')) + arr('vka_impostor_frag_spv', spv_words('vka_impostor.frag'))
open(os.path.join(here, '..', 'vka_impostor_spv.h'), 'w', newline=NL).write(NL.join(impo) + NL)

vrsd = ['// SPIR-V of DM_VK_VRS_DIST rate-image compute (vka_vrsdist_comp, vka_draw.c "Fragment shading rate by distance"), made by glsl/mk_spv_h.py from',
        '// glsl/vka_vrsdist.comp (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
        '#pragma once', '#include <stdint.h>'] + arr('vka_vrsdist_comp', spv_words('vka_vrsdist.comp'))
open(os.path.join(here, '..', 'vka_vrsdist_spv.h'), 'w', newline=NL).write(NL.join(vrsd) + NL)

fern = ['// SPIR-V of the far layer (vka_fern.h, DM_VK_FERN_CACHE), made by glsl/mk_spv_h.py from glsl/vka_fern.comp, vka_fern_put.vert and vka_fern_put.frag',
        '// (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
        '#pragma once', '#include <stdint.h>'] + arr('vka_fern_comp_spv', spv_words('vka_fern.comp')) + arr('vka_fern_vert_spv', spv_words('vka_fern_put.vert'))     + arr('vka_fern_frag_spv', spv_words('vka_fern_put.frag'))
open(os.path.join(here, '..', 'vka_fern_spv.h'), 'w', newline=NL).write(NL.join(fern) + NL)

# The old depth fog: only its fragment shader's array (its source stands in the header's comment too, and as vka_depthfog.frag here)
dfp = os.path.join(here, '..', 'vka_depthfog_spv.h')
t = open(dfp, encoding='utf-8').read()
m = re.search(r'static const uint32_t vka_depthfog_frag\[\d+\] = \{.*?\};', t, re.S)
t = t[:m.start()] + NL.join(arr('vka_depthfog_frag', spv_words('vka_depthfog.frag'))) + t[m.end():]
for a, b in (('* 1024.0, pv * 192.0', '* 2048.0, pv * 384.0'), ('& 1023, clamp(i0.y + o.y, 0, 191)', '& 2047, clamp(i0.y + o.y, 0, 383)'),
             ('pano;   // 1024x192 equirect', 'pano;   // 2048x384 equirect (sprint 2)')):
    t = t.replace(a, b)
open(dfp, 'w', encoding='utf-8', newline=NL).write(t)
print('ok')

own = ['// SPIR-V of DM_VK_TURF_OWN\'s list thickener (vka_turf_own.h), made by glsl/mk_spv_h.py from glsl/vka_turf_own.comp (glslc -O --target-env=vulkan1.1,',
       '// spirv-val clean). Edit the GLSL, not this file.', '#pragma once', '#include <stdint.h>'] + arr('vka_turf_own_comp_spv', spv_words('vka_turf_own.comp'))
open(os.path.join(here, '..', 'vka_turf_own_spv.h'), 'w', newline=NL).write(NL.join(own) + NL)
