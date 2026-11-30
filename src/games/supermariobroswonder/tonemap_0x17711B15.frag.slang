#version 450
#extension GL_EXT_scalar_block_layout : require

#include "./scene_tonemap.slangi"

// Switch 2 guest tonemap/grade fragment shader 0x17711B15 (Super Mario Bros. Wonder), 1:1 baseline port.
// scene (RGBA16F, in place) + bloom (480x272, mip chain) * mask-driven pow weight -> per-channel piecewise rational curve.
// Vanilla (tone_map_type 0) is the 1:1 port; PsychoV35 (CUSTOM block at the end) replaces the curve with an HDR one.
// The original aliases c3 with u32/f32 views; this reads the same bytes through one float view.

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f_c3
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20; // scene colour
layout(set = 0, binding = 3) uniform sampler2D fs_tex2_28; // bloom
layout(set = 0, binding = 4) uniform sampler2D fs_tex4_d0; // mask (.x)

layout(location = 0) in vec4 in_attr0;
layout(location = 0) out vec4 frag_color0;

void main()
{
    vec2 uv = in_attr0.xy;
    float mask = texture(fs_tex4_d0, uv).x;
    vec3 bloom = texture(fs_tex2_28, uv).rgb;
    vec4 scene = texture(fs_tex2_20, uv);

    // Bloom weight: pow(|bloom|, k) * (1 + w), k and w derived from the mask.
    precise float inv_range = 1.0 / (c3.data[39] - c3.data[38]);
    precise float one_minus_c37 = 1.0 - c3.data[37];
    precise float m = fma(mask, c3.data[35], c3.data[34]) - c3.data[38];
    float m_scaled = m * inv_range;
    // Matches SPIR-V NMax/NMin: NaN becomes 0.
    float t = isnan(m_scaled) ? 0.0 : clamp(m_scaled, 0.0, 1.0);
    precise float w = fma(t, c3.data[36], -c3.data[36]);
    precise float k = fma(w, one_minus_c37, one_minus_c37) + c3.data[37];
    precise float gain = w * c3.data[36];

    precise vec3 lg = log2(abs(bloom));
    precise vec3 e = exp2(k * lg);
    precise vec3 b = vec3(fma(gain, e.x, e.x), fma(gain, e.y, e.y), fma(gain, e.z, e.z));

    precise vec3 x = vec3(
        fma(scene.x, c3.data[12], b.x),
        fma(scene.y, c3.data[12], b.y),
        fma(scene.z, c3.data[12], b.z));

    // Piecewise rational per channel: (x*n0 + n1) / (x*d0 + d1), constant set chosen by x < threshold.
    float threshold = c3.data[24];
    bvec3 low = lessThan(x, vec3(threshold));

    precise vec3 num = vec3(
        fma(x.x, low.x ? c3.data[16] : c3.data[20], low.x ? c3.data[18] : c3.data[22]),
        fma(x.y, low.y ? c3.data[16] : c3.data[20], low.y ? c3.data[18] : c3.data[22]),
        fma(x.z, low.z ? c3.data[16] : c3.data[20], low.z ? c3.data[18] : c3.data[22]));
    precise vec3 den = vec3(
        fma(x.x, low.x ? c3.data[17] : c3.data[21], low.x ? c3.data[19] : c3.data[23]),
        fma(x.y, low.y ? c3.data[17] : c3.data[21], low.y ? c3.data[19] : c3.data[23]),
        fma(x.z, low.z ? c3.data[17] : c3.data[21], low.z ? c3.data[19] : c3.data[23]));

    precise vec3 rcp = vec3(1.0 / den.x, 1.0 / den.y, 1.0 / den.z);
    vec3 vanilla = vec3(num.x * rcp.x, num.y * rcp.y, num.z * rcp.z);

    // ---- CUSTOM: PsychoV35 lightness with the vanilla curve's hue and chroma (HDR) ----
    if (RENODX_TONE_MAP_TYPE == RENODX_TONE_MAP_TYPE_PSYCHOV35) {
        vec3 scene_in = vec3(isnan(x.x) ? 0.0 : max(x.x, 0.0), isnan(x.y) ? 0.0 : max(x.y, 0.0), isnan(x.z) ? 0.0 : max(x.z, 0.0));
        renodx::color::grade::Config grade_config = renodx::color::grade::config::Create(RENODX_TONE_MAP_EXPOSURE, RENODX_TONE_MAP_HIGHLIGHTS, RENODX_TONE_MAP_SHADOWS, RENODX_TONE_MAP_CONTRAST, 0.0, RENODX_TONE_MAP_SATURATION, 0.0, 0.0);
        vec3 graded_in = max(renodx::color::grade::config::ApplyUserColorGrading(scene_in, grade_config), 0.0);
        // Vanilla curve on the graded colour (same constants), clamped to what the SDR window showed.
        bvec3 g_low = lessThan(graded_in, vec3(threshold));
        vec3 g_num = vec3(
            fma(graded_in.x, g_low.x ? c3.data[16] : c3.data[20], g_low.x ? c3.data[18] : c3.data[22]),
            fma(graded_in.y, g_low.y ? c3.data[16] : c3.data[20], g_low.y ? c3.data[18] : c3.data[22]),
            fma(graded_in.z, g_low.z ? c3.data[16] : c3.data[20], g_low.z ? c3.data[18] : c3.data[22]));
        vec3 g_den = vec3(
            fma(graded_in.x, g_low.x ? c3.data[17] : c3.data[21], g_low.x ? c3.data[19] : c3.data[23]),
            fma(graded_in.y, g_low.y ? c3.data[17] : c3.data[21], g_low.y ? c3.data[19] : c3.data[23]),
            fma(graded_in.z, g_low.z ? c3.data[17] : c3.data[21], g_low.z ? c3.data[19] : c3.data[23]));
        vec3 vanilla_graded = clamp(g_num / g_den, 0.0, 1.0);
        vec3 hdr = ApplyPsychoV35(ApplyHueClip(graded_in, vanilla_graded), vanilla_graded);
        if (any(isnan(hdr)) || any(isinf(hdr))) hdr = vanilla_graded;
        // The window is scRGB at 80 nits per unit: the scene is written at game brightness (UI shaders write UI brightness).
        vec3 limited = LimitToPeak(max(hdr, vec3(0.0)), TonemapPeakRatio());
        frag_color0 = vec4(WonderWindowOutput(limited, RENODX_GAME_NITS), scene.w);
        return;
    }
    frag_color0 = vec4(WonderWindowOutput(vanilla, RENODX_GAME_NITS), scene.w);
}
