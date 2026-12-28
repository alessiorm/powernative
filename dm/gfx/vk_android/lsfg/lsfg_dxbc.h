// SPDX-License-Identifier: GPL-3.0-or-later
//
// Lossless Scaling 4 ships its frame generation shaders as DXBC (the RCDATA resources at the base IDs) instead of the native SPIR-V
// pairs (+49) Lossless Scaling 3 had. C bridge to the vendored DXVK DXBC front end (dm/gfx/vk_android/lsfg/dxbc, zlib/libpng) for lsfg_dll.c.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Compiles one DXBC container to SPIR-V words allocated with malloc (caller owns and frees with free()).
// Returns 0 on success (with *out_words and *out_word_count set), non-zero on failure.
// Bindings are left as DXVK emitted them; lsfg_dll.c renumbers them in (set, binding) order for lsfg_chain.c.
int lsfg_dxbc_to_spirv(const uint8_t *dxbc, size_t size, uint32_t **out_words, uint32_t *out_word_count);

#ifdef __cplusplus
}
#endif
