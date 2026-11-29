#version 450
#extension GL_EXT_scalar_block_layout : require

#include "./scene_tonemap.slangi"

// Switch 2 guest scene upscale fragment shader 0x8F2BA17C (Hyrule Warriors: Age of Imprisonment): samples the 1080p
// image and multiplies by the vertex colour, into the display window image. Baseline 1:1 plus CUSTOM: rgb scaled by
// game_nits / 80 (the window is scRGB, 1.0 = 80 nits), then, for PsychoV35, limited to peak_nits / 80 hue-preservingly
// as a safety net against FSR overshoot. Gated to the window image in addon.cpp.

layout(set = 0, binding = 1) uniform sampler2D fs_tex2_20;

layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1;
layout(location = 0) out vec4 frag_color0;

void main()
{
    float w = gl_FragCoord.w;
    precise float inv_w = 1.0 / w;
    precise float u = inv_w * (in_attr1.x * w);
    precise float v = inv_w * (in_attr1.y * w);
    vec4 tex = texture(fs_tex2_20, vec2(u, v));
    precise vec4 tint = vec4(inv_w * (in_attr0.x * w), inv_w * (in_attr0.y * w), inv_w * (in_attr0.z * w), inv_w * (in_attr0.w * w));
    precise vec4 color = tex * tint;

    // ---- CUSTOM: game brightness (80 nits per 1.0 on the scRGB window), peak limit ---------------------------------
    vec3 rgb = color.rgb * (RENODX_GAME_NITS / 80.0);
    if (RENODX_TONE_MAP_TYPE == RENODX_TONE_MAP_TYPE_PSYCHOV35) {
        rgb = LimitToPeak(max(rgb, vec3(0.0)), RENODX_PEAK_NITS / 80.0);
    }
    frag_color0 = vec4(rgb, color.a);
}
