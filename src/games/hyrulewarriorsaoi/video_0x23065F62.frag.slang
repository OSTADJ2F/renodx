#version 450
#extension GL_EXT_scalar_block_layout : require

#include "./shared.h"

// Switch 2 guest video YUV->RGB fragment shader 0x23065F62 (Hyrule Warriors: Age of Imprisonment).
// Baseline 1:1 plus CUSTOM: the target is now RGBA16F, so the sRGB decode the RGBA8 chain applied on the
// first read of this gamma-encoded frame is applied here instead. With HDR Videos on, the gamma frame is inverse
// tonemapped (renodx::draw::UpscaleVideoPass) so its paper white is ui_nits and its peak is Peak Brightness; the UI
// shader that composites it onto the window scales by ui_nits / 80.

layout(set = 0, binding = 1) uniform sampler2D fs_tex2_20;
layout(set = 0, binding = 2) uniform sampler2D fs_tex2_28;

layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1;
layout(location = 0) out vec4 frag_color0;

void main()
{
    float w = gl_FragCoord.w;
    precise float inv_w = 1.0 / w;
    precise float u = inv_w * (in_attr1.x * w);
    precise float v = inv_w * (in_attr1.y * w);
    float y = texture(fs_tex2_20, vec2(u, v)).x;
    vec2 cc = texture(fs_tex2_28, vec2(u, v)).xy;
    precise vec4 tint = vec4(inv_w * (in_attr0.x * w), inv_w * (in_attr0.y * w), inv_w * (in_attr0.z * w), inv_w * (in_attr0.w * w));
    float luma = fma(y, 1.1643, -0.0727687478);
    float cb = cc.x - 0.5;
    float cr = cc.y - 0.5;
    float g = fma(cr, -0.8129, fma(cb, -0.39173, luma));
    float r = fma(cr, 1.5958, luma);
    float b = fma(cb, 2.017, luma);
    vec3 rgb = vec3(r, g, b) * tint.xyz;

    // ---- CUSTOM: HDR Videos / sRGB decode (RGBA8 clamps to [0,1] before the hardware decode) ---------------------
    vec3 rgb_gamma = clamp(rgb, 0.0, 1.0);
    if (RENODX_HDR_VIDEOS != 0.0) {
        renodx::draw::Config config = renodx::draw::BuildConfig();
        config.peak_white_nits = RENODX_PEAK_NITS;
        config.diffuse_white_nits = RENODX_UI_NITS;
        config.gamma_correction = renodx::draw::ENCODING_NONE;
        rgb = renodx::color::srgb::DecodeSafe(renodx::draw::UpscaleVideoPass(rgb_gamma, config));
    } else {
        rgb = mix(rgb_gamma / 12.92, pow((rgb_gamma + 0.055) / 1.055, vec3(2.4)), greaterThan(rgb_gamma, vec3(0.04045)));
    }
    frag_color0 = vec4(rgb, tint.w);
}
