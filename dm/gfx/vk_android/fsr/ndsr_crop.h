// The input rectangle of a neural upscaler stand-in's pass (ndsr_easu.comp, ndsr_sgsr.comp; vka_draw.c ndsr_rects): every tap stays inside it, as a clamp-to-edge sampler
// keeps taps inside the texture. Outside the rectangle the texture holds other content (a dynamic resolution's unused part, another view), which a filter must not blend
// in: a 2x bilinear scale of a rectangle at a nonzero origin otherwise took a quarter of the texel beside it into its first pixel. Where the rectangle is the whole texture
// the result is the sampler's own clamp. The includer defines NDSR_CROP_TEX (its sampler) and NDSR_CROP_RECT (a vec4: the rectangle's origin and size in texels) first
ivec2 ndsr_lo() { return ivec2(NDSR_CROP_RECT.xy); }
ivec2 ndsr_hi() { return ivec2(NDSR_CROP_RECT.xy + NDSR_CROP_RECT.zw) - 1; }
// A bilinear sample's coordinate (0..1 of the texture) held between the rectangle's outer texel centres: per axis exactly what clamp-to-edge gives at the rectangle's border
highp vec2 ndsr_crop_uv(highp vec2 uv) {
    highp vec2 ts = vec2(textureSize(NDSR_CROP_TEX, 0));
    return clamp(uv * ts, NDSR_CROP_RECT.xy + 0.5, NDSR_CROP_RECT.xy + NDSR_CROP_RECT.zw - 0.5) / ts;
}
// textureGather's footprint at p (0..1 of the texture): texels (i, j) to (i + 1, j + 1) with (i, j) = floor(p * size - 0.5)
highp ivec2 ndsr_gather_at(highp vec2 p) { return ivec2(floor(p * vec2(textureSize(NDSR_CROP_TEX, 0)) - 0.5)); }
bool ndsr_gather_inside(highp vec2 p) { highp ivec2 i = ndsr_gather_at(p); return all(greaterThanEqual(i, ndsr_lo())) && all(lessThanEqual(i + 1, ndsr_hi())); }
// The gather's four texels in its order (x: (i, j + 1), y: (i + 1, j + 1), z: (i + 1, j), w: (i, j)), each clamped into the rectangle; component c of each
vec4 ndsr_gather_fetch(highp vec2 p, int c) {
    highp ivec2 i = ndsr_gather_at(p), lo = ndsr_lo(), hi = ndsr_hi();
    return vec4(texelFetch(NDSR_CROP_TEX, clamp(i + ivec2(0, 1), lo, hi), 0)[c], texelFetch(NDSR_CROP_TEX, clamp(i + ivec2(1, 1), lo, hi), 0)[c],
                texelFetch(NDSR_CROP_TEX, clamp(i + ivec2(1, 0), lo, hi), 0)[c], texelFetch(NDSR_CROP_TEX, clamp(i, lo, hi), 0)[c]);
}
// textureGather of component c (a constant) at p, the hardware's where its footprint lies inside the rectangle, else the clamped fetches
#define NDSR_GATHER(p, c) (ndsr_gather_inside(p) ? textureGather(NDSR_CROP_TEX, p, c) : ndsr_gather_fetch(p, c))
