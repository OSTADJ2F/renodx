#version 450
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_samplerless_texture_functions : require

layout(constant_id = 0) const bool srgbTarget = false;

struct DrawData
{
    mat4 objectToWorld;
    vec4 normalToWorld[3];
    vec4 normalToUv[2];
    vec4 fogColorDensity;
    vec4 fogRange;
    vec4 cameraPosition;
    uint lightSet;
    float normalizeTangentBasis;
    uint firstProjectionVertex;
    uint firstProjectionInput;
    uint firstSkinBone;
};

struct Light
{
    vec4 positionRange;
    vec4 directionRange;
    vec4 colorType;
    vec4 cone;
    vec4 specularColor;
};

struct LightSet
{
    vec4 ambientCount;
    float lightingEnabled;
    Light lights[4];
};

struct ShadowProjection
{
    mat4 worldToTexture;
    vec4 fade;
};

layout(set = 2, binding = 1, std430) readonly buffer SpecularResponses
{
    uint responses[];
} v180;

layout(set = 2, binding = 0, std430) readonly buffer Draws
{
    DrawData drawData[];
} v293;

layout(set = 2, binding = 4, std430) readonly buffer LightSets
{
    LightSet lightSets[];
} v300;

layout(set = 2, binding = 2, std430) readonly buffer VertexProjection
{
    vec4 projectionInputs[];
} v304;

layout(set = 2, binding = 3, std430) readonly buffer SkinPalette
{
    vec4 skinRows[];
} v308;

layout(set = 3, binding = 0, std140) uniform Shadows
{
    ShadowProjection projections[2];
    vec4 settings;
} shadows;

layout(push_constant, std430) uniform Draw
{
    mat4 objectToClip;
    float alphaReference;
    uint alphaTest;
    uint drawIndex;
    uint colorSource;
    vec4 uvBasis;
    vec2 uvOffset;
    uint color;
    uint features;
    uint technique;
    float materialParameters[3];
    // RenoDX injection (ShaderInjectData), pushed after the 128-byte draw range.
    float injPeak;
    float injDiffuse;
    float injGraphics;
    float injGamma;
    float injSceneHdr;
    float injHud;
} draw;

layout(set = 0, binding = 0) uniform sampler2D image;
layout(set = 1, binding = 0) uniform sampler2D normalImage;
layout(set = 4, binding = 0) uniform sampler2D ambientOcclusion;

layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 tangentDirection[2];
layout(location = 3) in vec3 lightColor[2];
layout(location = 5) in float fogAmount;
layout(location = 0) out vec4 outputColor;

bool alphaTestFails(float alpha, float reference, uint comparison)
{
    if (comparison == 0u)
    {
        return false;
    }
    float fixedAlpha = floor(clamp(alpha, 0.0, 1.0) * 4096.0);
    float value = ceil((fixedAlpha * 0.062255859375) - 0.5);
    float threshold = roundEven(clamp(reference, 0.0, 1.0) * 255.0);
    bool v51 = (comparison == 1u) && (value <= threshold);
    bool v62;
    if (!v51)
    {
        v62 = (comparison == 2u) && (value >= threshold);
    }
    else
    {
        v62 = v51;
    }
    return v62;
}

void main()
{
    vec4 texel = texture(image, uv);
    float param = texel.w;
    float param_1 = draw.alphaReference;
    uint param_2 = draw.alphaTest;
    if (alphaTestFails(param, param_1, param_2))
    {
        demote;
    }
    vec3 normal = (texture(normalImage, uv).xyz * 2.0) - vec3(1.0);
    uint count = (draw.features >> uint(6)) & 3u;
    uint exponent = (draw.features >> uint(8)) & 7u;
    vec3 illumination = vec3(0.0);
    vec3 v142;
    for (uint i = 0u; i < count; i++)
    {
        if (draw.technique == 7u)
        {
            v142 = clamp(tangentDirection[i], vec3(0.0), vec3(1.0));
        }
        else
        {
            v142 = tangentDirection[i];
        }
        vec3 direction = v142;
        float response = dot(normal, direction);
        if (draw.technique == 8u)
        {
            uint coordinate = uint(clamp(floor(response * 256.0), 0.0, 255.0));
            response = float(v180.responses[(exponent * 256u) + coordinate]) / 255.0;
        }
        illumination += (lightColor[i] * response);
    }
    vec3 v206;
    if (draw.technique == 8u)
    {
        v206 = vec3(1.0);
    }
    else
    {
        v206 = texel.xyz;
    }
    vec3 base = v206;
    // RenoDX: unclamped in HDR (vanilla clamp otherwise).
    vec3 rgb = (draw.injSceneHdr == 1.0 && draw.injHud == 0.0) ? max((base * 2.0) * illumination, vec3(0.0)) : clamp((base * 2.0) * illumination, vec3(0.0), vec3(1.0));
    if ((draw.features & 65536u) != 0u)
    {
        rgb *= texelFetch(ambientOcclusion, ivec2(gl_FragCoord.xy), 0).x;
    }
    rgb *= (1.0 - fogAmount);
    if (srgbTarget)
    {
        rgb = mix(rgb / vec3(12.9200000762939453125), pow((rgb + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(rgb, vec3(0.040449999272823333740234375)));
    }
    outputColor = vec4(rgb, texel.w);
}

