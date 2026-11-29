#version 450
#extension GL_EXT_scalar_block_layout : require

#include "./scene_tonemap.slangi"

// Switch 2 guest tonemap/grade fragment shader 0xAEC40BDD (Hyrule Warriors: Age of Imprisonment).
// scene (R11G11B10F, 1600x900) -> optional chromatic-aberration blur -> exposure -> optional glare add
// -> vignette -> optional levels -> log-encode -> 32^3 grade LUT -> * c5[34]. Display-linear output.
// Vanilla (tone_map_type 0) is the 1:1 port; PsychoV35 (CUSTOM block at the end) replaces the LUT result with an HDR one.
// c1 holds the chromatic-aberration weight table (3 vec4 rows per entry); c5 holds the post-process parameters.
// The original aliases c1/c5 with u32/f32/u32x2 views; this reads the same bytes through one float view each.

layout(set = 0, binding = 2, scalar) uniform fs_cbuf_block_4f_c1
{
    float data[16384];
} c1;

layout(set = 0, binding = 3, scalar) uniform fs_cbuf_block_4f_c5
{
    float data[16384];
} c5;

layout(set = 0, binding = 4) uniform sampler2D fs_tex2_20; // scene colour
layout(set = 0, binding = 5) uniform sampler2D fs_tex2_28; // 800x450 glare/bloom add
layout(set = 0, binding = 6) uniform sampler2D fs_tex2_30; // 4x1 R32F auto exposure
layout(set = 0, binding = 7) uniform sampler3D fs_tex2_38; // 32^3 RGBA16F grade LUT

layout(push_constant, scalar) uniform ResolutionInfo
{
    uint rescaling_textures[4];
    uint rescaling_images[2];
    float down_factor;
} rescaling_push_constants;

layout(location = 0) in vec4 in_attr0;
layout(location = 0) out vec4 frag_color0;

// Matches SPIR-V NMax/NMin: NaN becomes the non-NaN operand (0).
float NanClamp01(float x)
{
    return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

vec3 SceneTap(vec2 uv)
{
    return textureLod(fs_tex2_20, uv, 0.0).rgb;
}

void main()
{
    // ---- Scene taps -------------------------------------------------------------------------
    precise float inv_w = 1.0 / gl_FragCoord.w;
    precise float attr_x = inv_w * (in_attr0.x * gl_FragCoord.w);
    precise float attr_y = inv_w * (in_attr0.y * gl_FragCoord.w);
    vec2 uv = vec2(fma(attr_x, c5.data[46], c5.data[44]), fma(attr_y, c5.data[47], c5.data[45]));
    vec3 scene = SceneTap(uv);

    // ---- Exposure: c5[6] >= 0 is manual (<= 0 or NaN means 1.0), < 0 reads the auto-exposure texel -------
    float exposure;
    float manual_exposure = c5.data[6];
    if (0.0 <= manual_exposure || isnan(manual_exposure)) {
        exposure = (0.0 < manual_exposure) ? manual_exposure : 1.0;
    } else {
        // Rescaled (2x) texture: pick the texel matching the pixel parity instead of (0,0).
        ivec2 texel = ivec2(0);
        if ((rescaling_push_constants.rescaling_textures[0] & 4u) != 0u) {
            texel = ivec2(int(gl_FragCoord.x - 2.0 * floor(gl_FragCoord.x * 0.5)), int(gl_FragCoord.y - 2.0 * floor(gl_FragCoord.y * 0.5)));
        }
        exposure = texelFetch(fs_tex2_30, texel, 0).x;
    }

    // ---- Chromatic aberration: radial blur of up to 16 taps, weighted by a 3-row colour table (c1) ---------
    vec3 color = scene;
    if (0.0 < c5.data[12]) {
        precise float xc = fma(uv.x, 2.0, -1.0);
        precise float yc = fma(uv.y, 2.0, -1.0);
        precise float strength = fma(xc, xc, yc * yc) * c5.data[12];
        precise float dir_x = xc * strength;
        precise float dir_y = yc * strength;
        precise float len_x = (dir_x * 0.5) * -c5.data[0];
        precise float len_y = (dir_y * 0.5) * -c5.data[1];
        float len = sqrt(fma(len_x, len_x, len_y * len_y));

        // Tap count 3..16 from the blur length in pixels (NaN -> 3).
        int taps = isnan(len) ? 3 : int(clamp(trunc(len), 3.0, 16.0));
        precise float inv_taps = 1.0 / float(taps);
        precise float step_x = dir_x * -inv_taps;
        precise float step_y = dir_y * -inv_taps;

        // Weight table entry: 3 vec4 rows (spectral weight at t = 0, 0.5, 1), entry index c5[13] (NaN -> 0).
        float entry_f = isnan(c5.data[13]) ? 0.0 : c5.data[13];
        uint entry = uint(max(trunc(min(entry_f, 4294967040.0)), 0.0)) | (entry_f >= 4294967296.0 ? 4294967295u : 0u);
        uint row = (entry << 4u) >> 2u;
        vec3 row0 = vec3(c1.data[row + 0u], c1.data[row + 1u], c1.data[row + 2u]);
        vec3 row1 = vec3(c1.data[row + 4u], c1.data[row + 5u], c1.data[row + 6u]);
        vec3 row2 = vec3(c1.data[row + 8u], c1.data[row + 9u], c1.data[row + 10u]);

        precise vec3 accum = scene * row0;
        precise vec3 weight_sum = row0;
        precise float tap_x = uv.x;
        precise float tap_y = uv.y;
        for (int i = 1; i < taps; i++) {
            tap_x = step_x + tap_x;
            tap_y = step_y + tap_y;
            vec3 tap = SceneTap(vec2(tap_x, tap_y));

            precise float t = inv_taps * float(i);
            precise vec3 weight;
            if (!(t < 0.5)) {
                weight = fma(vec3(fma(t, 2.0, -1.0)), row2 - row1, row1);
            } else {
                weight = fma(vec3(t * 2.0), row1 - row0, row0);
            }
            accum = fma(tap, weight, accum);
            weight_sum = weight_sum + weight;
        }
        color = (1.0 / weight_sum) * accum;
    }

    // ---- Exposure, then glare: a second scene tap at c5[8..9] above a luma threshold adds scene * bloom ------
    precise vec3 exposed = color * exposure;
    if (0.0 < c5.data[10]) {
        precise vec3 glare_scene = SceneTap(vec2(c5.data[8], c5.data[9])) * exposure;
        vec3 glare_bloom = textureLod(fs_tex2_28, uv, 0.0).rgb;
        precise float luma = fma(glare_scene.z, 0.0713300034, fma(glare_scene.x, 0.222014993, glare_scene.y * 0.706655025));
        float glare = (luma > c5.data[15]) ? c5.data[14] : 0.0;
        exposed = fma(vec3(glare), glare_scene * glare_bloom, exposed);
    }

    // ---- Vignette: c5[21] start radius, c5[22] slope, c5[20] cos^4-like falloff, c5[23] strength -------------
    if (0.0 < c5.data[23]) {
        precise float vx = (attr_x + -0.5) * c5.data[4];
        precise float vy = attr_y + -0.5;
        precise float radius = sqrt(fma(vx, vx, vy * vy));
        float ramp = (radius > c5.data[21]) ? NanClamp01(fma(-(radius - c5.data[21]), c5.data[22], 1.0)) : 1.0;
        precise float falloff = 1.0;
        if (ramp > 0.0) {
            precise float cos2 = (1.0 / fma(radius, radius, c5.data[20])) * c5.data[20];
            falloff = cos2 * cos2;
        }
        precise float mult = fma(ramp * falloff, c5.data[23], 1.0 + -c5.data[23]);
        exposed = mult * exposed;
    }

    // ---- Optional levels (c5[93]): x * 1.0000665 - 1/255.5 ------------------------------------------------------
    if (0.0 < c5.data[93]) {
        exposed = fma(exposed, vec3(1.00006652), vec3(-0.00391646381));
    }

    // ---- LUT: log-encode the colour into 0..1 (saturate, NaN -> 0), sample the 32^3 grade LUT, scale ---------
    precise vec3 log_in = fma(exposed, vec3(5.55555582), vec3(0.0479959995));
    precise vec3 lut_uvw = fma(log2(log_in), vec3(0.0734997839), vec3(0.386036009));
    lut_uvw = vec3(NanClamp01(lut_uvw.x), NanClamp01(lut_uvw.y), NanClamp01(lut_uvw.z));
    vec3 graded = textureLod(fs_tex2_38, lut_uvw, 0.0).xyz;

    // ---- CUSTOM: PsychoV35 lightness with the vanilla LUT's hue and chroma (HDR, relative to game brightness) ----
    if (RENODX_TONE_MAP_TYPE == RENODX_TONE_MAP_TYPE_PSYCHOV35) {
        vec3 scene_in = vec3(isnan(exposed.x) ? 0.0 : max(exposed.x, 0.0), isnan(exposed.y) ? 0.0 : max(exposed.y, 0.0), isnan(exposed.z) ? 0.0 : max(exposed.z, 0.0));
        // Hue clip reference: the LUT applied per channel along its neutral axis (same coordinate and swizzle as above).
        vec3 axis_x = vec3(lut_uvw.x);
        vec3 axis_y = vec3(lut_uvw.y);
        vec3 axis_z = vec3(lut_uvw.z);
        vec3 hue_reference = vec3(textureLod(fs_tex2_38, axis_x, 0.0).x, textureLod(fs_tex2_38, axis_y, 0.0).y, textureLod(fs_tex2_38, axis_z, 0.0).z) * c5.data[34];
        scene_in = ApplyHueClip(scene_in, hue_reference);
        vec3 hdr = ApplyPsychoV35(scene_in, graded) * c5.data[34];
        if (any(isnan(hdr)) || any(isinf(hdr))) hdr = graded * c5.data[34];
        if (any(isnan(hdr)) || any(isinf(hdr))) hdr = vec3(0.0);
        frag_color0 = vec4(LimitToPeak(max(hdr, vec3(0.0)), max(RENODX_PEAK_NITS, RENODX_GAME_NITS) / RENODX_GAME_NITS), 1.0);
        return;
    }
    frag_color0 = vec4(graded * c5.data[34], 1.0);
}
