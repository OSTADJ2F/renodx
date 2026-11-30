#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0x89A746E7 (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// out = tex * c3[40..43] (per channel). Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20;

layout(location = 0) in vec4 in_attr0;
layout(location = 0) out vec4 frag_color0;

void main()
{
    precise float inv_w = 1.0 / gl_FragCoord.w;
    precise float u = in_attr0.x * gl_FragCoord.w;
    precise float v = in_attr0.y * gl_FragCoord.w;
    vec4 t = texture(fs_tex2_20, vec2(inv_w * u, inv_w * v));

    precise vec4 o = vec4(t.x * c3.data[40], t.y * c3.data[41], t.z * c3.data[42], t.w * c3.data[43]);

    frag_color0 = vec4(WonderWindowOutput(max(o.rgb, vec3(0.0)), RENODX_UI_NITS), o.a);
}
