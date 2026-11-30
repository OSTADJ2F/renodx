#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0x5BE0A6A2 (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// rgb = tex.rgb * c3[0..2] + c3[4..6]; a = saturate(tex.a * c3[3] + c3[7]). Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20;

layout(location = 1) in vec4 in_attr1;
layout(location = 0) out vec4 frag_color0;

void main()
{
    precise float inv_w = 1.0 / gl_FragCoord.w;
    precise float u = in_attr1.x * gl_FragCoord.w;
    precise float v = in_attr1.y * gl_FragCoord.w;
    vec4 t = texture(fs_tex2_20, vec2(inv_w * u, inv_w * v));

    precise vec3 rgb = vec3(
        fma(t.x, c3.data[0], c3.data[4]),
        fma(t.y, c3.data[1], c3.data[5]),
        fma(t.z, c3.data[2], c3.data[6]));
    precise float a = fma(t.w, c3.data[3], c3.data[7]);
    // Matches SPIR-V NMax/NMin: NaN becomes 0.
    a = isnan(a) ? 0.0 : clamp(a, 0.0, 1.0);

    frag_color0 = vec4(WonderWindowOutput(max(rgb, vec3(0.0)), RENODX_UI_NITS), a);
}
