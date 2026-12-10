#version 450

invariant gl_Position;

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

layout(set = 2, binding = 3, std430) readonly buffer SkinPalette
{
    vec4 skinRows[];
} v135;

layout(set = 2, binding = 2, std430) readonly buffer VertexProjection
{
    vec4 projectionInputs[];
} v245;

layout(set = 2, binding = 0, std430) readonly buffer Draws
{
    DrawData drawData[];
} v443;

layout(set = 2, binding = 4, std430) readonly buffer LightSets
{
    LightSet lightSets[];
} v599;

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

layout(location = 0) in vec3 position;
layout(location = 3) in vec3 normal;
layout(location = 6) in uvec4 skinBones;
layout(location = 7) in vec3 skinWeights;
layout(location = 0) out vec2 uv;
layout(location = 1) in vec2 texcoord;
layout(location = 4) in uint prelitColor;
layout(location = 5) in uint biasedPrelitColor;
layout(location = 2) in uint packedColor;
layout(location = 1) out vec4 color;
layout(location = 5) out float fogAmount;
layout(location = 4) out vec2 reflectionUv;
layout(location = 8) out vec2 shadowFade;
layout(location = 6) out vec4 shadowCoordinates[2];

void skinVertex(uint firstBone, uvec4 bones, vec3 weights, inout vec3 position_1, inout vec3 normal_1)
{
    mat4x3 transform = mat4x3(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0));
    bool influenced = false;
    for (int influence = 0; influence < 3; influence++)
    {
        if (bones[influence] == 65535u)
        {
            continue;
        }
        uint row = (firstBone + bones[influence]) * 4u;
        precise mat4x3 v177 = mat4x3(vec3(v135.skinRows[row].xyz), vec3(v135.skinRows[row + 1u].xyz), vec3(v135.skinRows[row + 2u].xyz), vec3(v135.skinRows[row + 3u].xyz)) * weights[influence];
        precise vec3 v181 = transform[0] + v177[0];
        precise vec3 v184 = transform[1] + v177[1];
        precise vec3 v187 = transform[2] + v177[2];
        precise vec3 v190 = transform[3] + v177[3];
        transform = mat4x3(v181, v184, v187, v190);
        influenced = true;
    }
    if (influenced)
    {
        precise vec3 v205 = transform * vec4(position_1, 1.0);
        vec3 skinnedPosition = v205;
        position_1 = skinnedPosition;
        vec3 skinnedNormal = mat3(transform[0], transform[1], transform[2]) * normal_1;
        float lengthSquared = dot(skinnedNormal, skinnedNormal);
        vec3 v223;
        if (lengthSquared > 1.000000016862383526387164645044e-16)
        {
            v223 = skinnedNormal * inversesqrt(lengthSquared);
        }
        else
        {
            v223 = skinnedNormal;
        }
        normal_1 = v223;
    }
}

bool combinedReflection()
{
    bool v73 = draw.technique >= 1u;
    bool v79;
    if (v73)
    {
        v79 = draw.technique <= 4u;
    }
    else
    {
        v79 = v73;
    }
    return v79;
}

vec4 unpackColor(uint _packed)
{
    return vec4(float((_packed >> uint(16)) & 255u), float((_packed >> uint(8)) & 255u), float(_packed & 255u), float(_packed >> uint(24))) / vec4(255.0);
}

vec3 unitVector(vec3 value)
{
    return value * inversesqrt(max(dot(value, value), 9.9999996826552253889678874634872e-21));
}

vec3 vertexDiffuseLighting(LightSet lighting, vec3 worldPosition, vec3 worldNormal)
{
    vec3 result = lighting.ambientCount.xyz;
    vec3 param = worldNormal;
    vec3 normal_1 = unitVector(param);
    vec3 v334;
    float v361;
    float v397;
    for (uint index = 0u; index < uint(lighting.ambientCount.w); index++)
    {
        Light light = lighting.lights[index];
        uint type = uint(light.colorType.w);
        vec3 delta = light.positionRange.xyz - worldPosition;
        float _distance = length(delta);
        if (type == 3u)
        {
            vec3 param_1 = delta;
            v334 = unitVector(param_1);
        }
        else
        {
            vec3 param_2 = light.directionRange.xyz;
            v334 = unitVector(param_2);
        }
        vec3 direction = v334;
        float attenuation = 1.0;
        if (type != 1u)
        {
            float inner = light.positionRange.w;
            float outer = light.directionRange.w;
            if (outer > inner)
            {
                v361 = clamp((outer - _distance) / (outer - inner), 0.0, 1.0);
            }
            else
            {
                v361 = float(_distance <= outer);
            }
            attenuation = v361;
        }
        if (type == 4u)
        {
            vec3 param_3 = delta;
            float angle = dot(unitVector(param_3), direction);
            float inner_1 = light.cone.x;
            float outer_1 = light.cone.y;
            if (inner_1 > outer_1)
            {
                v397 = clamp((angle - outer_1) / (inner_1 - outer_1), 0.0, 1.0);
            }
            else
            {
                v397 = float(angle >= outer_1);
            }
            attenuation *= v397;
        }
        result += ((light.colorType.xyz * max(dot(normal_1, direction), 0.0)) * attenuation);
    }
    // Vanilla clamp(0,1) unless Scene HDR is exactly On (setting off or missing injection keeps vanilla).
    return (draw.injSceneHdr == 1.0) ? max(result, vec3(0.0)) : clamp(result, vec3(0.0), vec3(1.0));
}

float materialOpacity()
{
    float v84;
    if (combinedReflection())
    {
        v84 = -1.0;
    }
    else
    {
        v84 = draw.materialParameters[1];
    }
    return v84;
}

vec4 vertexProjection(DrawData object, uint vertex, vec4 transformedInput)
{
    vec4 v237;
    if (object.firstProjectionInput == 4294967295u)
    {
        v237 = transformedInput;
    }
    else
    {
        v237 = v245.projectionInputs[(object.firstProjectionInput + vertex) - object.firstProjectionVertex];
    }
    return v237;
}

void main()
{
    DrawData v449;
    v449.objectToWorld = v443.drawData[draw.drawIndex].objectToWorld;
    v449.normalToWorld[0] = v443.drawData[draw.drawIndex].normalToWorld[0];
    v449.normalToWorld[1] = v443.drawData[draw.drawIndex].normalToWorld[1];
    v449.normalToWorld[2] = v443.drawData[draw.drawIndex].normalToWorld[2];
    v449.normalToUv[0] = v443.drawData[draw.drawIndex].normalToUv[0];
    v449.normalToUv[1] = v443.drawData[draw.drawIndex].normalToUv[1];
    v449.fogColorDensity = v443.drawData[draw.drawIndex].fogColorDensity;
    v449.fogRange = v443.drawData[draw.drawIndex].fogRange;
    v449.cameraPosition = v443.drawData[draw.drawIndex].cameraPosition;
    v449.lightSet = v443.drawData[draw.drawIndex].lightSet;
    v449.normalizeTangentBasis = v443.drawData[draw.drawIndex].normalizeTangentBasis;
    v449.firstProjectionVertex = v443.drawData[draw.drawIndex].firstProjectionVertex;
    v449.firstProjectionInput = v443.drawData[draw.drawIndex].firstProjectionInput;
    v449.firstSkinBone = v443.drawData[draw.drawIndex].firstSkinBone;
    DrawData object = v449;
    vec3 skinnedPosition = position;
    vec3 skinnedNormal = normal;
    if (object.firstSkinBone != 4294967295u)
    {
        uint param = object.firstSkinBone;
        uvec4 param_1 = skinBones;
        vec3 param_2 = skinWeights;
        vec3 param_3 = skinnedPosition;
        vec3 param_4 = skinnedNormal;
        skinVertex(param, param_1, param_2, param_3, param_4);
        skinnedPosition = param_3;
        skinnedNormal = param_4;
    }
    float v481;
    if (combinedReflection())
    {
        v481 = 0.0;
    }
    else
    {
        v481 = draw.materialParameters[2];
    }
    float normalDisplacement = v481;
    vec4 displacedPosition = vec4(skinnedPosition, 1.0) + (vec4(skinnedNormal, 1.0) * normalDisplacement);
    vec4 v510 = draw.objectToClip * displacedPosition;
    gl_Position = v510;
    uv = (mat2(vec2(draw.uvBasis.xy), vec2(draw.uvBasis.zw)) * texcoord) + draw.uvOffset;
    uint v545;
    if (draw.colorSource == 1u)
    {
        v545 = prelitColor;
    }
    else
    {
        uint v555;
        if (draw.colorSource == 2u)
        {
            v555 = biasedPrelitColor;
        }
        else
        {
            uint v564;
            if (draw.colorSource == 3u)
            {
                v564 = draw.color;
            }
            else
            {
                v564 = packedColor;
            }
            v555 = v564;
        }
        v545 = v555;
    }
    uint selected = v545;
    uint param_5 = selected;
    color = unpackColor(param_5);
    bool v583 = draw.technique != 9u;
    bool v590;
    if (v583)
    {
        v590 = (draw.features & 1u) != 0u;
    }
    else
    {
        v590 = v583;
    }
    bool v606;
    if (v590)
    {
        v606 = v599.lightSets[object.lightSet].lightingEnabled != 0.0;
    }
    else
    {
        v606 = v590;
    }
    if (v606)
    {
        vec4 worldPosition = object.objectToWorld * displacedPosition;
        vec3 lightingPosition = worldPosition.xyz + (object.cameraPosition.xyz * (1.0 - worldPosition.w));
        vec3 worldNormal = mat3(vec3(object.normalToWorld[0].xyz), vec3(object.normalToWorld[1].xyz), vec3(object.normalToWorld[2].xyz)) * skinnedNormal;
        LightSet v657;
        v657.ambientCount = v599.lightSets[object.lightSet].ambientCount;
        v657.lightingEnabled = v599.lightSets[object.lightSet].lightingEnabled;
        v657.lights[0].positionRange = v599.lightSets[object.lightSet].lights[0].positionRange;
        v657.lights[0].directionRange = v599.lightSets[object.lightSet].lights[0].directionRange;
        v657.lights[0].colorType = v599.lightSets[object.lightSet].lights[0].colorType;
        v657.lights[0].cone = v599.lightSets[object.lightSet].lights[0].cone;
        v657.lights[0].specularColor = v599.lightSets[object.lightSet].lights[0].specularColor;
        v657.lights[1].positionRange = v599.lightSets[object.lightSet].lights[1].positionRange;
        v657.lights[1].directionRange = v599.lightSets[object.lightSet].lights[1].directionRange;
        v657.lights[1].colorType = v599.lightSets[object.lightSet].lights[1].colorType;
        v657.lights[1].cone = v599.lightSets[object.lightSet].lights[1].cone;
        v657.lights[1].specularColor = v599.lightSets[object.lightSet].lights[1].specularColor;
        v657.lights[2].positionRange = v599.lightSets[object.lightSet].lights[2].positionRange;
        v657.lights[2].directionRange = v599.lightSets[object.lightSet].lights[2].directionRange;
        v657.lights[2].colorType = v599.lightSets[object.lightSet].lights[2].colorType;
        v657.lights[2].cone = v599.lightSets[object.lightSet].lights[2].cone;
        v657.lights[2].specularColor = v599.lightSets[object.lightSet].lights[2].specularColor;
        v657.lights[3].positionRange = v599.lightSets[object.lightSet].lights[3].positionRange;
        v657.lights[3].directionRange = v599.lightSets[object.lightSet].lights[3].directionRange;
        v657.lights[3].colorType = v599.lightSets[object.lightSet].lights[3].colorType;
        v657.lights[3].cone = v599.lightSets[object.lightSet].lights[3].cone;
        v657.lights[3].specularColor = v599.lightSets[object.lightSet].lights[3].specularColor;
        LightSet param_6 = v657;
        vec3 param_7 = lightingPosition;
        vec3 param_8 = worldNormal;
        color = vec4(vertexDiffuseLighting(param_6, param_7, param_8), 1.0);
    }
    if (materialOpacity() >= 0.0)
    {
        color.w = materialOpacity();
    }
    fogAmount = 0.0;
    bool v678 = (draw.features & 2u) != 0u;
    bool v684;
    if (v678)
    {
        v684 = object.fogColorDensity.w > 0.0;
    }
    else
    {
        v684 = v678;
    }
    if (v684)
    {
        DrawData param_9 = object;
        uint param_10 = uint(gl_VertexIndex);
        vec4 param_11 = vec4(normal, (draw.objectToClip * vec4(position, 1.0)).w);
        float fogDepth = vertexProjection(param_9, param_10, param_11).w;
        float v716;
        if (object.fogRange.z != 0.0)
        {
            v716 = clamp((object.fogRange.y - fogDepth) * object.fogRange.z, 0.0, 1.0);
        }
        else
        {
            v716 = float(fogDepth < object.fogRange.y);
        }
        float visibility = v716;
        fogAmount = clamp((1.0 - visibility) * object.fogColorDensity.w, 0.0, 1.0);
    }
    reflectionUv = vec2(0.0);
    bool normalProjectedUv = (draw.features & 131072u) != 0u;
    bool v753;
    if (!normalProjectedUv)
    {
        v753 = combinedReflection();
    }
    else
    {
        v753 = normalProjectedUv;
    }
    if (v753)
    {
        DrawData param_12 = object;
        uint param_13 = uint(gl_VertexIndex);
        vec4 param_14 = vec4(normal, 0.0);
        vec3 projectionNormal = vertexProjection(param_12, param_13, param_14).xyz;
        reflectionUv = vec2(dot(vec4(projectionNormal, 1.0), object.normalToUv[0]), dot(vec4(projectionNormal, 1.0), object.normalToUv[1]));
        if (normalProjectedUv)
        {
            uv = reflectionUv;
        }
    }
    shadowFade = vec2(0.0);
    shadowCoordinates[1] = vec4(0.0);
    shadowCoordinates[0] = vec4(0.0);
    if ((draw.features & 4u) != 0u)
    {
        vec4 shadowPosition = object.objectToWorld * vec4(skinnedPosition, 1.0);
        for (int i = 0; i < int(shadows.settings.x); i++)
        {
            shadowCoordinates[i] = shadows.projections[i].worldToTexture * shadowPosition;
            shadowCoordinates[i].w = max(shadowCoordinates[i].w, 0.0);
            shadowFade[i] = max(shadowCoordinates[i].w - shadows.projections[i].fade.x, 0.0) * shadows.projections[i].fade.y;
        }
    }
}

