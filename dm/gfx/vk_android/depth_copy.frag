#version 450
// A single depth sample, with the original sampler and viewport. On older
// Qualcomm drivers the interpolated UV can change discontinuously between
// tiles in a depth-only pass. The profiled screen triangle maps its top left
// to (0,0) and its bottom right to (1,1), even for odd-sized targets.
// nudge: source texels to move by when the target is smaller than the source, as
// a downsampling vertex shader does (its pixel centers fall between two texels,
// where nearest sampling would leave the choice to rounding); 0 for a plain copy.
layout(set=0, binding=256, std140) uniform Support { vec4 rect; vec4 nudge; };
layout(set=0, binding=257) uniform sampler2D sourceDepth;
layout(location=0) in vec4 uv;
void main() {
    vec2 coord = uv.xy;
    if (rect.z != 0.0) {
        coord = (gl_FragCoord.xy - rect.xy) / rect.zw;
        vec2 size = vec2(textureSize(sourceDepth, 0));
        if (any(lessThan(abs(rect.zw), size))) coord += nudge.xy / size;
    }
    gl_FragDepth = texture(sourceDepth, coord).r;
}
