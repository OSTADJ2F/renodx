#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0x50F75EB6 (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// t0 (fs_tex2_20) is desaturated by c3[72], raised to c3[73], shaped by a cubic Bezier (control c3[74]) per channel,
// then mapped through a 3-stop gradient per channel (R: c3[4], c3[12], c3[8]; G: c3[5], c3[13], c3[9];
// B: c3[6], c3[14], c3[10]) and tinted by in_attr0.rgb. rgb = min(t1.rgb, graded); a = min(t1.a, t0.a * in_attr0.w).
// Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 2, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 3) uniform sampler2D fs_tex2_20;
layout(set = 0, binding = 4) uniform sampler2D fs_tex2_28;

layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1;
layout(location = 2) in vec4 in_attr2;
layout(location = 0) out vec4 frag_color0;

// Cubic Bezier through 0, q, 1 - q, 1 evaluated at x, saturated (NaN becomes 0 like SPIR-V NMax/NMin).
float BezierSat(float x, float q)
{
    precise float omx = 1.0 - x;
    precise float x2 = x * x;
    precise float w = fma(x, -omx, omx);
    precise float xw = x * w;
    precise float t3 = x2 * 3.0;
    precise float v = fma(x, -t3, t3);
    precise float p1 = xw * q;
    precise float v2 = fma(v, -q, v);
    precise float s = fma(p1, 3.0, v2);
    precise float r = fma(x, x2, s);
    return isnan(r) ? 0.0 : clamp(r, 0.0, 1.0);
}

// Piecewise-linear 3-stop gradient: s = 2 * value in [0, 2]; lo -> mid for s in [0, 1], mid -> hi for s in [1, 2].
float Gradient3(float s, float lo, float mid, float hi)
{
    precise float a = fma(clamp(s, 0.0, 1.0), mid - lo, lo);
    precise float b = fma(hi - mid, clamp(s - 1.0, 0.0, 1.0), mid);
    return fma(b - a, clamp(floor(s), 0.0, 1.0), a);
}

void main()
{
    vec4 t0 = texture(fs_tex2_20, in_attr1.xy);
    vec4 t1 = texture(fs_tex2_28, in_attr2.xy);

    precise float luma = fma(t0.z, 0.114, fma(t0.y, 0.587, t0.x * 0.299));
    float sat = c3.data[72];
    precise vec3 c = vec3(
        fma(luma - t0.x, sat, t0.x),
        fma(luma - t0.y, sat, t0.y),
        fma(luma - t0.z, sat, t0.z));

    float gamma = c3.data[73];
    float q = c3.data[74];
    float r = BezierSat(exp2(log2(abs(c.x)) * gamma), q);
    float g = BezierSat(exp2(log2(abs(c.y)) * gamma), q);
    float b = BezierSat(exp2(log2(abs(c.z)) * gamma), q);

    precise vec3 graded = vec3(
        Gradient3(r * 2.0, c3.data[4], c3.data[12], c3.data[8]) * in_attr0.x,
        Gradient3(g * 2.0, c3.data[5], c3.data[13], c3.data[9]) * in_attr0.y,
        Gradient3(b * 2.0, c3.data[6], c3.data[14], c3.data[10]) * in_attr0.z);

    vec3 rgb = min(t1.xyz, graded);
    float a = min(t1.w, t0.w * in_attr0.w);

    frag_color0 = vec4(WonderWindowOutput(max(rgb, vec3(0.0)), RENODX_UI_NITS), a);
}
