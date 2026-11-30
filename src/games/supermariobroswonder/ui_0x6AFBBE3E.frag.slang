#version 450

#include "./display_output.slangi"

// Switch 2 guest UI fragment shader 0x6AFBBE3E (Super Mario Bros. Wonder), 1:1 port plus UI brightness at the end.
// Layer from in_attr1.z; a = texture alpha; g = a < 0.54 ? a * 2 : 1; f = a < 0.54 ? 0 : (a - 0.5) * 2. Two paths on in_attr0.w > 0.
// The original aliases c3/c4 with u32/f32 views; this reads the same bytes through one float view each.
// Output scaled for the 80 nit scRGB window.

layout(set = 0, binding = 4, scalar) uniform fs_cbuf_block_4f_c3
{
    float data[16384];
} c3;

layout(set = 0, binding = 5, scalar) uniform fs_cbuf_block_4f_c4
{
    float data[16384];
} c4;

layout(set = 0, binding = 6) uniform sampler2DArray fs_tex2_20;

layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1;
layout(location = 0) out vec4 frag_color0;

void main()
{
    // Layer: round-to-even, NaN -> 0, clamp to 16 bits.
    float layer_r = roundEven(in_attr1.z);
    float layer = float(uint(isnan(layer_r) ? 0.0 : clamp(layer_r, 0.0, 65535.0)) & 0xFFFFu);
    float a = texture(fs_tex2_20, vec3(in_attr1.x, in_attr1.y, layer)).w;

    if (a <= 0.0) discard;

    bool lt = a < 0.54;
    precise float f = lt ? 0.0 : (a - 0.5) * 2.0;

    vec3 rgb;
    float alpha;
    float g = lt ? a * 2.0 : 1.0;
    if (in_attr0.w > 0.0) {
        // c4[0] == 0 selects the constant (0, 1) pair instead of the c3 values.
        bool unset = floatBitsToUint(c4.data[0]) == 0u;
        precise float a_out = in_attr0.w * (g * c3.data[19]);
        precise vec3 k = vec3(
            fma(unset ? 1.0 : c3.data[16], f, unset ? 0.0 : c3.data[20]),
            fma(unset ? 1.0 : c3.data[17], f, unset ? 0.0 : c3.data[21]),
            fma(unset ? 1.0 : c3.data[18], f, unset ? 0.0 : c3.data[22]));
        rgb = k * in_attr0.xyz;
        alpha = a_out;
    } else {
        precise float a_out = in_attr0.w * -(g * c3.data[27]);
        precise vec3 k = vec3(fma(f, c3.data[24], c3.data[28]), fma(f, c3.data[25], c3.data[29]), fma(f, c3.data[26], c3.data[30]));
        rgb = in_attr0.xyz * k;
        alpha = a_out;
    }

    frag_color0 = vec4(WonderWindowOutput(max(rgb, vec3(0.0)), RENODX_UI_NITS), alpha);
}
