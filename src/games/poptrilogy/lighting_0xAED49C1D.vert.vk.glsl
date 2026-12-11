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
} v92;

layout(set = 2, binding = 2, std430) readonly buffer VertexProjection
{
    vec4 projectionInputs[];
} v299;

layout(set = 2, binding = 0, std430) readonly buffer Draws
{
    DrawData drawData[];
} v353;

layout(set = 2, binding = 4, std430) readonly buffer LightSets
{
    LightSet lightSets[];
} v377;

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
layout(location = 2) in vec3 normal;
layout(location = 3) in vec3 bitangent;
layout(location = 4) in uvec4 skinBones;
layout(location = 5) in vec3 skinWeights;
layout(location = 0) out vec2 uv;
layout(location = 1) in vec2 texcoord;
layout(location = 1) out vec3 tangentDirection[2];
layout(location = 3) out vec3 lightColor[2];
layout(location = 5) out float fogAmount;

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
        precise mat4x3 v136 = mat4x3(vec3(v92.skinRows[row].xyz), vec3(v92.skinRows[row + 1u].xyz), vec3(v92.skinRows[row + 2u].xyz), vec3(v92.skinRows[row + 3u].xyz)) * weights[influence];
        precise vec3 v140 = transform[0] + v136[0];
        precise vec3 v143 = transform[1] + v136[1];
        precise vec3 v146 = transform[2] + v136[2];
        precise vec3 v149 = transform[3] + v136[3];
        transform = mat4x3(v140, v143, v146, v149);
        influenced = true;
    }
    if (influenced)
    {
        precise vec3 v165 = transform * vec4(position_1, 1.0);
        vec3 skinnedPosition = v165;
        position_1 = skinnedPosition;
        vec3 skinnedNormal = mat3(transform[0], transform[1], transform[2]) * normal_1;
        float lengthSquared = dot(skinnedNormal, skinnedNormal);
        vec3 v183;
        if (lengthSquared > 1.000000016862383526387164645044e-16)
        {
            v183 = skinnedNormal * inversesqrt(lengthSquared);
        }
        else
        {
            v183 = skinnedNormal;
        }
        normal_1 = v183;
    }
}

void skinDirection(uint firstBone, uvec4 bones, vec3 weights, inout vec3 direction)
{
    mat3 basis = mat3(vec3(0.0), vec3(0.0), vec3(0.0));
    bool influenced = false;
    for (int influence = 0; influence < 3; influence++)
    {
        if (bones[influence] == 65535u)
        {
            continue;
        }
        uint row = (firstBone + bones[influence]) * 4u;
        precise mat3 v249 = mat3(vec3(v92.skinRows[row].xyz), vec3(v92.skinRows[row + 1u].xyz), vec3(v92.skinRows[row + 2u].xyz)) * weights[influence];
        precise vec3 v253 = basis[0] + v249[0];
        precise vec3 v256 = basis[1] + v249[1];
        precise vec3 v259 = basis[2] + v249[2];
        basis = mat3(v253, v256, v259);
        influenced = true;
    }
    if (influenced)
    {
        vec3 skinned = basis * direction;
        float lengthSquared = dot(skinned, skinned);
        vec3 v276;
        if (lengthSquared > 1.000000016862383526387164645044e-16)
        {
            v276 = skinned * inversesqrt(lengthSquared);
        }
        else
        {
            v276 = skinned;
        }
        direction = v276;
    }
}

vec3 unitVector(vec3 value)
{
    return value * inversesqrt(max(dot(value, value), 9.9999996826552253889678874634872e-21));
}

vec4 unpackColor(uint _packed)
{
    return vec4(float((_packed >> uint(16)) & 255u), float((_packed >> uint(8)) & 255u), float(_packed & 255u), float(_packed >> uint(24))) / vec4(255.0);
}

vec4 vertexProjection(DrawData object, uint vertex, vec4 transformedInput)
{
    vec4 v291;
    if (object.firstProjectionInput == 4294967295u)
    {
        v291 = transformedInput;
    }
    else
    {
        v291 = v299.projectionInputs[(object.firstProjectionInput + vertex) - object.firstProjectionVertex];
    }
    return v291;
}

void main()
{
    DrawData v365;
    v365.objectToWorld = v353.drawData[draw.drawIndex].objectToWorld;
    v365.normalToWorld[0] = v353.drawData[draw.drawIndex].normalToWorld[0];
    v365.normalToWorld[1] = v353.drawData[draw.drawIndex].normalToWorld[1];
    v365.normalToWorld[2] = v353.drawData[draw.drawIndex].normalToWorld[2];
    v365.normalToUv[0] = v353.drawData[draw.drawIndex].normalToUv[0];
    v365.normalToUv[1] = v353.drawData[draw.drawIndex].normalToUv[1];
    v365.fogColorDensity = v353.drawData[draw.drawIndex].fogColorDensity;
    v365.fogRange = v353.drawData[draw.drawIndex].fogRange;
    v365.cameraPosition = v353.drawData[draw.drawIndex].cameraPosition;
    v365.lightSet = v353.drawData[draw.drawIndex].lightSet;
    v365.normalizeTangentBasis = v353.drawData[draw.drawIndex].normalizeTangentBasis;
    v365.firstProjectionVertex = v353.drawData[draw.drawIndex].firstProjectionVertex;
    v365.firstProjectionInput = v353.drawData[draw.drawIndex].firstProjectionInput;
    v365.firstSkinBone = v353.drawData[draw.drawIndex].firstSkinBone;
    DrawData object = v365;
    LightSet v384;
    v384.ambientCount = v377.lightSets[object.lightSet].ambientCount;
    v384.lightingEnabled = v377.lightSets[object.lightSet].lightingEnabled;
    v384.lights[0].positionRange = v377.lightSets[object.lightSet].lights[0].positionRange;
    v384.lights[0].directionRange = v377.lightSets[object.lightSet].lights[0].directionRange;
    v384.lights[0].colorType = v377.lightSets[object.lightSet].lights[0].colorType;
    v384.lights[0].cone = v377.lightSets[object.lightSet].lights[0].cone;
    v384.lights[0].specularColor = v377.lightSets[object.lightSet].lights[0].specularColor;
    v384.lights[1].positionRange = v377.lightSets[object.lightSet].lights[1].positionRange;
    v384.lights[1].directionRange = v377.lightSets[object.lightSet].lights[1].directionRange;
    v384.lights[1].colorType = v377.lightSets[object.lightSet].lights[1].colorType;
    v384.lights[1].cone = v377.lightSets[object.lightSet].lights[1].cone;
    v384.lights[1].specularColor = v377.lightSets[object.lightSet].lights[1].specularColor;
    v384.lights[2].positionRange = v377.lightSets[object.lightSet].lights[2].positionRange;
    v384.lights[2].directionRange = v377.lightSets[object.lightSet].lights[2].directionRange;
    v384.lights[2].colorType = v377.lightSets[object.lightSet].lights[2].colorType;
    v384.lights[2].cone = v377.lightSets[object.lightSet].lights[2].cone;
    v384.lights[2].specularColor = v377.lightSets[object.lightSet].lights[2].specularColor;
    v384.lights[3].positionRange = v377.lightSets[object.lightSet].lights[3].positionRange;
    v384.lights[3].directionRange = v377.lightSets[object.lightSet].lights[3].directionRange;
    v384.lights[3].colorType = v377.lightSets[object.lightSet].lights[3].colorType;
    v384.lights[3].cone = v377.lightSets[object.lightSet].lights[3].cone;
    v384.lights[3].specularColor = v377.lightSets[object.lightSet].lights[3].specularColor;
    LightSet lighting = v384;
    vec3 skinnedPosition = position;
    vec3 skinnedNormal = normal;
    vec3 skinnedBitangent = bitangent;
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
        uint param_5 = object.firstSkinBone;
        uvec4 param_6 = skinBones;
        vec3 param_7 = skinWeights;
        vec3 param_8 = skinnedBitangent;
        skinDirection(param_5, param_6, param_7, param_8);
        skinnedBitangent = param_8;
    }
    vec4 v440 = vec4(skinnedPosition, 1.0);
    vec4 v441 = draw.objectToClip * v440;
    gl_Position = v441;
    uv = (mat2(vec2(draw.uvBasis.xy), vec2(draw.uvBasis.zw)) * texcoord) + draw.uvOffset;
    vec3 worldPosition = (object.objectToWorld * vec4(skinnedPosition, 1.0)).xyz;
    mat3 normalMatrix = mat3(vec3(object.normalToWorld[0].xyz), vec3(object.normalToWorld[1].xyz), vec3(object.normalToWorld[2].xyz));
    vec3 firstAxis = normalMatrix * skinnedBitangent;
    vec3 normalAxis = normalMatrix * skinnedNormal;
    if (object.normalizeTangentBasis != 0.0)
    {
        vec3 param_9 = firstAxis;
        firstAxis = unitVector(param_9);
        vec3 param_10 = normalAxis;
        normalAxis = unitVector(param_10);
    }
    vec3 secondAxis = cross(firstAxis, normalAxis);
    uint first = (draw.features >> uint(4)) & 3u;
    uint count = (draw.features >> uint(6)) & 3u;
    bool specular = draw.technique == 8u;
    uint param_11 = floatBitsToUint(draw.materialParameters[2]);
    vec3 specularTint = lighting.lights[first].specularColor.xyz * unpackColor(param_11).xyz;
    vec3 param_12 = object.cameraPosition.xyz - worldPosition;
    vec3 eye = unitVector(param_12);
    float v669;
    vec3 v699;
    for (uint i = 0u; i < 2u; i++)
    {
        lightColor[i] = vec3(0.0);
        tangentDirection[i] = vec3(0.0);
        if (i >= count)
        {
            continue;
        }
        Light light = lighting.lights[first + i];
        uint type = uint(light.colorType.w);
        vec3 delta = light.positionRange.xyz - worldPosition;
        float _distance = length(delta);
        vec3 param_13 = delta;
        vec3 pointDirection = unitVector(param_13);
        vec3 param_14 = light.directionRange.xyz;
        vec3 axis = unitVector(param_14);
        bool v622 = type == 3u;
        bool v631;
        if (!v622)
        {
            v631 = (type == 4u) && (!specular);
        }
        else
        {
            v631 = v622;
        }
        vec3 direction = v631 ? pointDirection : axis;
        if (specular)
        {
            direction += eye;
        }
        vec3 param_15 = vec3(dot(firstAxis, direction), dot(secondAxis, direction), dot(normalAxis, direction));
        tangentDirection[i] = unitVector(param_15);
        float attenuation = 1.0;
        if (type != 1u)
        {
            float inner = light.positionRange.w;
            float outer = light.directionRange.w;
            if (outer != inner)
            {
                v669 = (outer - _distance) / (outer - inner);
            }
            else
            {
                v669 = float(_distance <= outer);
            }
            attenuation = v669;
        }
        if ((type == 4u) && (!specular))
        {
            attenuation = clamp(attenuation, 0.0, 1.0);
            attenuation *= attenuation;
        }
        if (specular)
        {
            v699 = specularTint;
        }
        else
        {
            v699 = light.colorType.xyz;
        }
        // RenoDX: unclamped in HDR (vanilla clamp otherwise).
        lightColor[i] = (draw.injSceneHdr == 1.0) ? max(v699 * attenuation, vec3(0.0)) : clamp(v699 * attenuation, vec3(0.0), vec3(1.0));
    }
    fogAmount = 0.0;
    bool v721 = (draw.features & 2u) != 0u;
    bool v727;
    if (v721)
    {
        v727 = object.fogColorDensity.w > 0.0;
    }
    else
    {
        v727 = v721;
    }
    if (v727)
    {
        DrawData param_16 = object;
        uint param_17 = uint(gl_VertexIndex);
        vec4 param_18 = vec4(normal, (draw.objectToClip * vec4(position, 1.0)).w);
        float fogDepth = vertexProjection(param_16, param_17, param_18).w;
        float v759;
        if (object.fogRange.z != 0.0)
        {
            v759 = clamp((object.fogRange.y - fogDepth) * object.fogRange.z, 0.0, 1.0);
        }
        else
        {
            v759 = float(fogDepth < object.fogRange.y);
        }
        float visibility = v759;
        fogAmount = clamp((1.0 - visibility) * object.fogColorDensity.w, 0.0, 1.0);
    }
}

