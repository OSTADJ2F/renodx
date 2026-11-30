#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0x815B3AA2 (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// Two textures multiplied; alpha is min (c3 flag bit 7 set) or max of the two texture alphas. Drawn with an alpha-max
// blend, so only rgb is scaled.
// rgb = (t0.rgb * t1.rgb) * c3[0..2] + c3[4..6]; a = saturate(minmax * c3[3] + c3[7]).
// The original aliases c3 with u32/f32 views; this reads the same bytes through one float view.
// Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20;
layout(set = 0, binding = 3) uniform sampler2D fs_tex2_28;

layout(location = 1) in vec4 in_attr1;
layout(location = 2) in vec4 in_attr2;
layout(location = 0) out vec4 frag_color0;

void main()
{
    uint flags = floatBitsToUint(c3.data[32]);
    vec4 t0 = texture(fs_tex2_20, in_attr1.xy);
    vec4 t1 = texture(fs_tex2_28, in_attr2.xy);

    float m = (flags & 128u) != 0u ? min(t0.w, t1.w) : max(t0.w, t1.w);

    precise vec3 prod = vec3(t0.x * t1.x, t0.y * t1.y, t0.z * t1.z);
    precise vec3 rgb = vec3(
        fma(prod.x, c3.data[0], c3.data[4]),
        fma(prod.y, c3.data[1], c3.data[5]),
        fma(prod.z, c3.data[2], c3.data[6]));
    precise float a = fma(m, c3.data[3], c3.data[7]);
    // Matches SPIR-V NMax/NMin: NaN becomes 0.
    a = isnan(a) ? 0.0 : clamp(a, 0.0, 1.0);

    frag_color0 = vec4(WonderWindowOutput(max(rgb, vec3(0.0)), RENODX_UI_NITS), a);
}
