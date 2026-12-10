#version 450

layout(constant_id = 0) const bool srgbTarget = false;

layout(set = 0, binding = 1) uniform sampler2D sceneColor;
layout(set = 0, binding = 2) uniform sampler2D waterMask;

layout(location = 0) in vec4 screenPosition;
layout(location = 1) in vec2 distortion;
layout(location = 3) in vec3 waterColor;
layout(location = 2) in float specular;
layout(location = 0) out vec4 outputColor;

vec4 sampleScene(vec2 uv)
{
    vec3 color = texture(sceneColor, uv).xyz;
    if (srgbTarget)
    {
        color = mix(color * 12.9200000762939453125, (pow(color, vec3(0.4166666567325592041015625)) * 1.05499994754791259765625) - vec3(0.054999999701976776123046875), greaterThan(color, vec3(0.003130800090730190277099609375)));
    }
    return vec4(color, texture(waterMask, uv).x);
}

void main()
{
    vec2 uv = ((screenPosition.xy / vec2(screenPosition.w)) * 0.5) + vec2(0.5);
    vec2 offset = distortion / vec2(screenPosition.w);
    vec2 param = uv + offset;
    vec4 fullSample = sampleScene(param);
    vec2 param_1 = uv + (offset * 0.5);
    vec4 halfSample = sampleScene(param_1);
    // RenoDX: keep HDR in the refracted colour; only the mask (alpha) stays in [0,1] since it is a blend weight.
    vec4 refracted = mix(halfSample, fullSample, vec4(fullSample.w));
    refracted = vec4(max(refracted.xyz, vec3(0.0)), clamp(refracted.w, 0.0, 1.0));
    vec2 param_2 = uv;
    vec3 color = mix(sampleScene(param_2).xyz, refracted.xyz, vec3(refracted.w));
    color = mix(mix(color, waterColor, vec3(0.085000000894069671630859375)), vec3(specular), vec3(0.100000001490116119384765625));
    color = max(color, vec3(0.0));  // RenoDX: vanilla clamp(0,1) removed for HDR
    if (srgbTarget)
    {
        color = mix(color / vec3(12.9200000762939453125), pow((color + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(color, vec3(0.040449999272823333740234375)));
    }
    outputColor = vec4(color, 1.0);
}

