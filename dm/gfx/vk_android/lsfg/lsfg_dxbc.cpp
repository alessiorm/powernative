// SPDX-License-Identifier: GPL-3.0-or-later
//
// C++ bridge calling the vendored DXVK DXBC front end (dm/gfx/vk_android/lsfg/dxbc, zlib/libpng) to translate
// user-supplied Lossless Scaling 4 DXBC compute shaders into SPIR-V in memory on load.
// Binding renumbering stays in lsfg_dll.c so native SPIR-V (LSFG 3) and translated DXBC (LSFG 4) share one layout pass.
#include "lsfg_dxbc.h"

#include <stdlib.h>
#include <string.h>

#include "dxbc_modinfo.h"
#include "dxbc_module.h"
#include "dxbc_reader.h"

int lsfg_dxbc_to_spirv(const uint8_t *dxbc, size_t size, uint32_t **out_words, uint32_t *out_word_count) {
    if (!dxbc || size < 4 || !out_words || !out_word_count) return -1;
    *out_words = NULL;
    *out_word_count = 0;
    try {
        dxvk::DxbcReader reader(reinterpret_cast<const char *>(dxbc), size);
        dxvk::DxbcModule module(reader);
        const dxvk::DxbcModuleInfo info{};
        auto code = module.compile(info, "lsfg");
        const size_t nbytes = code.size();
        if (!nbytes || (nbytes & 3u)) return -1;
        uint32_t *words = static_cast<uint32_t *>(malloc(nbytes));
        if (!words) return -1;
        memcpy(words, code.data(), nbytes);
        *out_words = words;
        *out_word_count = static_cast<uint32_t>(nbytes / sizeof(uint32_t));
        return 0;
    } catch (...) {
        return -1;
    }
}
