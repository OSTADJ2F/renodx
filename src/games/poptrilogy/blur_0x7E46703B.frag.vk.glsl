#version 450

layout(constant_id = 1) const uint stage = 0u;
const bool v10 = (stage == 0u);
const bool v38 = (stage == 2u);
layout(constant_id = 0) const bool srgbTarget = false;

layout(set = 0, binding = 0) uniform sampler2D images[2];

layout(location = 0) out vec4 outputColor;
layout(location = 0) in vec2 uv;

void main()
{
    if (v10)
    {
        outputColor = vec4(0.0);
        return;
    }
    vec4 color = texture(images[0], uv);
    if (v38)
    {
        vec3 blurred = max(texture(images[1], uv).xyz * 1.25, vec3(0.0));  // RenoDX: vanilla clamp(0,1) removed for HDR
        vec4 v56 = color;
        float v62 = color.w;
        vec3 v64 = mix(v56.xyz, blurred, vec3(v62));
        color.x = v64.x;
        color.y = v64.y;
        color.z = v64.z;
    }
    vec4 v72 = color;
    vec3 v76 = max(v72.xyz, vec3(0.0));  // RenoDX: vanilla clamp(0,1) removed; it capped the whole scene during attacks
    color.x = v76.x;
    color.y = v76.y;
    color.z = v76.z;
    if (srgbTarget)
    {
        vec4 v86 = color;
        vec4 v91 = color;
        vec4 v102 = color;
        vec3 v108 = mix(v86.xyz / vec3(12.9200000762939453125), pow((v91.xyz + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(v102.xyz, vec3(0.040449999272823333740234375)));
        color.x = v108.x;
        color.y = v108.y;
        color.z = v108.z;
    }
    outputColor = color;
}

