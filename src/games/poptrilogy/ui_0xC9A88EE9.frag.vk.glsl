#version 450

layout(constant_id = 0) const bool srgbTarget = false;

// RenoDX injection (ShaderInjectData). This shader has no push block of its own; the offset assumes the
// UI pipeline layout has no vertex push range (verify with the one-shot layout log).
layout(push_constant, std430) uniform Injection
{
    float injPeak;
    float injDiffuse;
    float injGraphics;
    float injGamma;
    float injSceneHdr;
    float injHud;
} injection;

layout(set = 0, binding = 0) uniform sampler2D image;

layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 outputColor;

void main()
{
    vec4 sampled = texture(image, uv) * color;
    // Encoded (gamma 2.2) scale equals a linear UI/Game brightness ratio; missing or garbage injection keeps 1.
    if (injection.injDiffuse >= 1.0 && injection.injDiffuse <= 10000.0 && injection.injGraphics >= 1.0 && injection.injGraphics <= 10000.0)
    {
        sampled.rgb *= pow(injection.injGraphics / injection.injDiffuse, 1.0 / 2.2);
    }
    if (srgbTarget)
    {
        vec4 v29 = sampled;
        vec4 v34 = sampled;
        vec4 v45 = sampled;
        vec3 v51 = mix(v29.xyz / vec3(12.9200000762939453125), pow((v34.xyz + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(v45.xyz, vec3(0.040449999272823333740234375)));
        sampled.x = v51.x;
        sampled.y = v51.y;
        sampled.z = v51.z;
    }
    outputColor = sampled;
}

