#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(constant_id = 1) const bool hudLayer = false;
const bool v36 = (!hudLayer);
const bool v140 = (!hudLayer);
layout(constant_id = 0) const bool srgbTarget = false;

layout(set = 0, binding = 1, std140) uniform Calibration
{
    vec4 ramp[64];
} v127;

layout(set = 0, binding = 0) uniform sampler2D composed;

layout(location = 0) out vec4 outputColor;

vec4 sampleImage()
{
    vec4 original = texelFetch(composed, ivec2(gl_FragCoord.xy), 0);
    if (v36)
    {
        return original;
    }
    vec2 texel = vec2(1.0) / vec2(textureSize(composed, 0));
    vec2 uv = gl_FragCoord.xy * texel;
    vec2 offset = texel * 0.5;
    vec4 filtered = (((textureLod(composed, uv + vec2(-offset.x, -offset.y), 0.0) + textureLod(composed, uv + vec2(offset.x, -offset.y), 0.0)) + textureLod(composed, uv + vec2(-offset.x, offset.y), 0.0)) + textureLod(composed, uv + vec2(offset.x, offset.y), 0.0)) * 0.25;
    return mix(original, filtered, vec4(0.5));
}

float calibrate(float value)
{
    // RenoDX: interpolate the 256-entry ramp instead of rounding, so RGBA16F input keeps its precision.
    if (value > 1.0)
    {
        // RenoDX: continue the ramp's end slope so in-game gamma/contrast don't kink highlights.
        float ramp255 = v127.ramp[63][3];
        float slope = (ramp255 - v127.ramp[61][3]) * (255.0 / 8.0);
        return slope > 0.0 ? ramp255 + slope * (value - 1.0) : ramp255 * value;
    }
    float x = clamp(value, 0.0, 1.0) * 255.0;
    uint e0 = uint(floor(x)), e1 = min(e0 + 1u, 255u);
    return mix(v127.ramp[e0 / 4u][e0 % 4u], v127.ramp[e1 / 4u][e1 % 4u], fract(x));
}

void main()
{
    vec4 color = sampleImage();
    if (v140)
    {
        float param = color.x;
        float param_1 = color.y;
        float param_2 = color.z;
        vec3 v157 = vec3(calibrate(param), calibrate(param_1), calibrate(param_2));
        color.x = v157.x;
        color.y = v157.y;
        color.z = v157.z;
    }
    if (srgbTarget)
    {
        vec4 v167 = color;
        vec4 v172 = color;
        vec4 v183 = color;
        vec3 v189 = mix(v167.xyz / vec3(12.9200000762939453125), pow((v172.xyz + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(v183.xyz, vec3(0.040449999272823333740234375)));
        color.x = v189.x;
        color.y = v189.y;
        color.z = v189.z;
    }
    outputColor = color;
}

