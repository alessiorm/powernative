# Makes ../vka_nebel_spv.h from the GLSL here (glslc and spirv-val of the NDK's shader-tools): python -I mk_spv_h.py <ndk dir>
import glob, os, struct, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__))
tools = os.path.dirname(glob.glob(os.path.join(sys.argv[1], 'shader-tools', '*', 'glslc*'))[0])
out = ['// SPIR-V of DM_VK_NEBEL\'s fragment shader (vka_nebel_frag) and the depth fog\'s average compute with the sun direction (vka_depthfog_avg2_comp), made by',
       '// glsl/mk_spv_h.py from glsl/vka_nebel.frag and glsl/vka_depthfog_avg.comp (glslc -O --target-env=vulkan1.1, spirv-val clean). Edit the GLSL, not this file.',
       '#pragma once', '#include <stdint.h>']
for src, name in (('vka_nebel.frag', 'vka_nebel_frag'), ('vka_depthfog_avg.comp', 'vka_depthfog_avg2_comp')):
    spv = os.path.join(here, src + '.spv')
    subprocess.check_call([os.path.join(tools, 'glslc'), '-O', '--target-env=vulkan1.1', '-o', spv, os.path.join(here, src)])
    subprocess.check_call([os.path.join(tools, 'spirv-val'), '--target-env', 'vulkan1.1', spv])
    b = open(spv, 'rb').read(); os.remove(spv)
    w = struct.unpack('<%dI' % (len(b) // 4), b)
    out.append('static const uint32_t %s[%d] = {' % (name, len(w)))
    out += ['    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',' for i in range(0, len(w), 8)]
    out.append('};')
open(os.path.join(here, '..', 'vka_nebel_spv.h'), 'w', newline='\n').write('\n'.join(out) + '\n')
print('ok')
