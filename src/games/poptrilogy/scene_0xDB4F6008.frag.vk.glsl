#version 450
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_samplerless_texture_functions : require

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

layout(constant_id = 0) const bool srgbTarget = false;

layout(set = 2, binding = 0, std430) readonly buffer Draws
{
    DrawData drawData[];
} v205;

layout(set = 2, binding = 4, std430) readonly buffer LightSets
{
    LightSet lightSets[];
} v386;

layout(set = 3, binding = 0, std140) uniform Shadows
{
    ShadowProjection projections[2];
    vec4 settings;
} shadows;

layout(set = 2, binding = 2, std430) readonly buffer VertexProjection
{
    vec4 projectionInputs[];
} v603;

layout(set = 2, binding = 3, std430) readonly buffer SkinPalette
{
    vec4 skinRows[];
} v607;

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
layout(set = 1, binding = 0) uniform sampler2D reflectionImage;
layout(set = 3, binding = 1) uniform sampler2DShadow shadowMaps[2];
layout(set = 4, binding = 0) uniform sampler2D ambientOcclusion;

layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 color;
layout(location = 4) in vec2 reflectionUv;
layout(location = 6) in vec4 shadowCoordinates[2];
layout(location = 8) in vec2 shadowFade;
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
    bool v109 = (comparison == 1u) && (value <= threshold);
    bool v120;
    if (!v109)
    {
        v120 = (comparison == 2u) && (value >= threshold);
    }
    else
    {
        v120 = v109;
    }
    return v120;
}

void testAlpha(float alpha)
{
    float param = alpha;
    float param_1 = draw.alphaReference;
    uint param_2 = draw.alphaTest;
    if (alphaTestFails(param, param_1, param_2))
    {
        demote;
    }
}

bool combinedReflection()
{
    bool v52 = draw.technique >= 1u;
    bool v59;
    if (v52)
    {
        v59 = draw.technique <= 4u;
    }
    else
    {
        v59 = v52;
    }
    return v59;
}

float materialOpacity()
{
    float v63;
    if (combinedReflection())
    {
        v63 = -1.0;
    }
    else
    {
        v63 = draw.materialParameters[1];
    }
    return v63;
}

float shadowVisibility(sampler2DShadow map, vec4 coordinate, float fade, float opacity)
{
    if (coordinate.w <= 0.0)
    {
        return 1.0;
    }
    vec3 projected = coordinate.xyz / vec3(coordinate.w);
    float lit = texture(map, vec3(projected.xy, projected.z));
    return clamp(lit + clamp(mix(fade, 1.0 - lit, opacity), 0.0, 1.0), 0.0, 1.0);
}

void main()
{
    vec4 texel = texture(image, uv);
    vec4 sampled = texel * color;
    if (draw.technique < 1u)
    {
        float param = sampled.w;
        testAlpha(param);
    }
    vec3 diffuse = color.xyz;
    DrawData v213;
    v213.objectToWorld = v205.drawData[draw.drawIndex].objectToWorld;
    v213.normalToWorld[0] = v205.drawData[draw.drawIndex].normalToWorld[0];
    v213.normalToWorld[1] = v205.drawData[draw.drawIndex].normalToWorld[1];
    v213.normalToWorld[2] = v205.drawData[draw.drawIndex].normalToWorld[2];
    v213.normalToUv[0] = v205.drawData[draw.drawIndex].normalToUv[0];
    v213.normalToUv[1] = v205.drawData[draw.drawIndex].normalToUv[1];
    v213.fogColorDensity = v205.drawData[draw.drawIndex].fogColorDensity;
    v213.fogRange = v205.drawData[draw.drawIndex].fogRange;
    v213.cameraPosition = v205.drawData[draw.drawIndex].cameraPosition;
    v213.lightSet = v205.drawData[draw.drawIndex].lightSet;
    v213.normalizeTangentBasis = v205.drawData[draw.drawIndex].normalizeTangentBasis;
    v213.firstProjectionVertex = v205.drawData[draw.drawIndex].firstProjectionVertex;
    v213.firstProjectionInput = v205.drawData[draw.drawIndex].firstProjectionInput;
    v213.firstSkinBone = v205.drawData[draw.drawIndex].firstSkinBone;
    DrawData object = v213;
    vec3 v220 = (texel.xyz * diffuse) * draw.materialParameters[0];
    sampled.x = v220.x;
    sampled.y = v220.y;
    sampled.z = v220.z;
    bool v229 = draw.technique >= 1u;
    bool v235;
    if (v229)
    {
        v235 = draw.technique <= 4u;
    }
    else
    {
        v235 = v229;
    }
    if (v235)
    {
        vec4 reflected = texture(reflectionImage, reflectionUv);
        bool v247 = draw.technique == 2u;
        bool v254;
        if (!v247)
        {
            v254 = draw.technique == 4u;
        }
        else
        {
            v254 = v247;
        }
        vec3 v255;
        if (v254)
        {
            v255 = diffuse;
        }
        else
        {
            v255 = clamp(vec3(draw.materialParameters[0], draw.materialParameters[1], draw.materialParameters[2]), vec3(-1.0), vec3(1.0));
        }
        vec3 tint = v255;
        sampled = vec4((texel.xyz * 2.0) * diffuse, texel.w);
        vec4 v285 = reflected;
        vec3 v287 = v285.xyz * (tint * 2.0);
        reflected.x = v287.x;
        reflected.y = v287.y;
        reflected.z = v287.z;
        float v298;
        if (draw.technique >= 3u)
        {
            v298 = 1.0 - texel.w;
        }
        else
        {
            v298 = texel.w;
        }
        float weight = v298;
        sampled = mix(sampled, reflected, vec4(weight));
        float param_1 = sampled.w;
        testAlpha(param_1);
    }
    if (draw.technique == 5u)
    {
        sampled = vec4((texel.xyz * 2.0) * diffuse, texel.w * materialOpacity());
        float param_2 = sampled.w;
        testAlpha(param_2);
    }
    if (draw.technique == 6u)
    {
        vec3 v352 = vec3(texel.w * color.w);
        sampled.x = v352.x;
        sampled.y = v352.y;
        sampled.z = v352.z;
    }
    bool v362 = draw.technique == 9u;
    bool v370;
    if (!v362)
    {
        v370 = draw.technique == 10u;
    }
    else
    {
        v370 = v362;
    }
    if (v370)
    {
        vec3 v377;
        if (draw.technique == 9u)
        {
            v377 = v386.lightSets[object.lightSet].ambientCount.xyz;
        }
        else
        {
            v377 = color.xyz;
        }
        vec3 base = v377;
        sampled = vec4((texel.xyz * 2.0) * base, texel.w);
        float param_3 = sampled.w;
        testAlpha(param_3);
    }
    float visibility = 1.0;
    if ((draw.features & 4u) != 0u)
    {
        if (shadows.settings.x >= 1.0)
        {
            vec4 param_4 = shadowCoordinates[0];
            float param_5 = shadowFade.x;
            float param_6 = shadows.projections[0].fade.z;
            visibility *= shadowVisibility(shadowMaps[0], param_4, param_5, param_6);
        }
        if (shadows.settings.x >= 2.0)
        {
            vec4 param_7 = shadowCoordinates[1];
            float param_8 = shadowFade.y;
            float param_9 = shadows.projections[1].fade.z;
            visibility *= shadowVisibility(shadowMaps[1], param_7, param_8, param_9);
        }
    }
    if (draw.technique == 11u)
    {
        sampled = vec4(vec3(visibility), texel.w * color.w);
        float param_10 = sampled.w;
        testAlpha(param_10);
    }
    else
    {
        if ((draw.features & 8u) != 0u)
        {
            sampled.w = visibility;
        }
        else
        {
            vec4 v502 = sampled;
            vec3 v504 = v502.xyz * visibility;
            sampled.x = v504.x;
            sampled.y = v504.y;
            sampled.z = v504.z;
        }
    }
    if ((draw.features & 65536u) != 0u)
    {
        vec4 v528 = sampled;
        vec3 v530 = v528.xyz * texelFetch(ambientOcclusion, ivec2(gl_FragCoord.xy), 0).x;
        sampled.x = v530.x;
        sampled.y = v530.y;
        sampled.z = v530.z;
    }
    vec4 v537 = sampled;
    // Vanilla clamps to [0,1]; unclamped only for scene draws with Scene HDR on. Anything but the exact
    // (1, 0) pair (HUD, setting off, or no/garbage injection) keeps the vanilla clamp.
    vec3 v541 = (draw.injSceneHdr == 1.0 && draw.injHud == 0.0) ? max(v537.xyz, vec3(0.0)) : clamp(v537.xyz, vec3(0.0), vec3(1.0));
    sampled.x = v541.x;
    sampled.y = v541.y;
    sampled.z = v541.z;
    vec4 v548 = sampled;
    vec3 v556 = mix(v548.xyz, object.fogColorDensity.xyz, vec3(fogAmount));
    sampled.x = v556.x;
    sampled.y = v556.y;
    sampled.z = v556.z;
    if (srgbTarget)
    {
        vec4 v566 = sampled;
        vec4 v571 = sampled;
        vec4 v582 = sampled;
        vec3 v588 = mix(v566.xyz / vec3(12.9200000762939453125), pow((v571.xyz + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(v582.xyz, vec3(0.040449999272823333740234375)));
        sampled.x = v588.x;
        sampled.y = v588.y;
        sampled.z = v588.z;
    }
    outputColor = sampled;
    // HUD brightness: encoded (gamma 2.2) scale equals a linear UI/Game brightness ratio. Missing or garbage
    // injection leaves the scale at 1.
    if (draw.injHud == 1.0 && draw.injDiffuse >= 1.0 && draw.injDiffuse <= 10000.0 && draw.injGraphics >= 1.0 && draw.injGraphics <= 10000.0)
    {
        outputColor.rgb *= pow(draw.injGraphics / draw.injDiffuse, 1.0 / 2.2);
    }
}
