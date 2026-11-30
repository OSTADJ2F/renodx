#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0xE7DB07E4 (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// Three textures multiplied; alpha is a min/max chain of the three texture alphas selected by c3 flag bits 7 and 15.
// rgb = (t0.rgb * t1.rgb * t2.rgb) * c3[0..2] + c3[4..6]; a = saturate(chain * c3[3] + c3[7]).
// The original aliases c3 with u32/f32 views; this reads the same bytes through one float view.
// Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20;
layout(set = 0, binding = 3) uniform sampler2D fs_tex2_28;
layout(set = 0, binding = 4) uniform sampler2D fs_tex2_30;

layout(location = 1) in vec4 in_attr1;
layout(location = 2) in vec4 in_attr2;
layout(location = 3) in vec4 in_attr3;
layout(location = 0) out vec4 frag_color0;

void main()
{
    uint flags = floatBitsToUint(c3.data[32]);
    vec4 t0 = texture(fs_tex2_20, in_attr1.xy);
    vec4 t1 = texture(fs_tex2_28, in_attr2.xy);
    vec4 t2 = texture(fs_tex2_30, in_attr3.xy);

    float m = (flags & 128u) != 0u ? min(t0.w, t1.w) : max(t0.w, t1.w);
    m = (flags & 32768u) != 0u ? min(t2.w, m) : max(t2.w, m);

    precise vec3 prod = vec3(t0.x * t1.x, t0.y * t1.y, t0.z * t1.z);
    prod = vec3(prod.x * t2.x, prod.y * t2.y, prod.z * t2.z);
    precise vec3 rgb = vec3(
        fma(prod.x, c3.data[0], c3.data[4]),
        fma(prod.y, c3.data[1], c3.data[5]),
        fma(prod.z, c3.data[2], c3.data[6]));
    precise float a = fma(m, c3.data[3], c3.data[7]);
    // Matches SPIR-V NMax/NMin: NaN becomes 0.
    a = isnan(a) ? 0.0 : clamp(a, 0.0, 1.0);

    frag_color0 = vec4(WonderWindowOutput(max(rgb, vec3(0.0)), RENODX_UI_NITS), a);
}
