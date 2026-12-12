// Port of CORTAO (Cone/Circle Occluder Tracing Ambient Occlusion) main pass, analytic ray test,
// into OpenJade's XeGTAO main-pass slot (same bindings, push constants and output).
//
// CORTAO Reference Implementation v1.0.3
//
// MIT License
//
// Copyright (c) 2026 Daniel Isheden
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#version 450
#extension GL_EXT_samplerless_texture_functions : require
#define CORTAO_SAMPLE_COUNT 12
#define CORTAO_RAY_COUNT 16
#define CORTAO_MIP_BIAS (-4.0)
#define CORTAO_MAX_SLOPE_COMPENSATION 4.0
#define CORTAO_BACKFACE_THRESHOLD 0.5
#define CORTAO_BACKFACE_BOOST 0.0
#define CORTAO_MAX_SCREEN_RADIUS_HEIGHT_RATIO 0.2
#define CORTAO_NORMAL_BIAS_PIXELS 1.0
#define CORTAO_POWER 1.0

const float CORTAO_PI2 = 6.283185307179586;
const float CORTAO_GOLDEN_ANGLE = 2.3999632297286533;

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

struct Surface
{
    vec3 position;
    vec3 normal;
};

layout(push_constant, std430) uniform Parameters
{
    vec2 viewMul;
    vec2 viewAdd;
    vec2 depthUnpack;
    vec2 pixelSize;
    uvec2 extent;
    ivec2 direction;
    float radius;
    float radiusToScreen;
    float fadeStart;
    float fadeScale;
    float power;
    float bias;
    float sharpness;
    uint depthLevels;
    vec4 normalToView[3];
} parameters;

layout(set = 0, binding = 0) uniform sampler2D viewDepth;
layout(set = 0, binding = 1) uniform sampler2D surfaceNormals;
layout(set = 0, binding = 2, rg16f) uniform writeonly image2D visibilityDepth;

bool InsideExtent(ivec2 pixel)
{
    bool _126 = all(greaterThanEqual(pixel, ivec2(0)));
    bool _137;
    if (_126)
    {
        _137 = all(lessThan(pixel, ivec2(parameters.extent)));
    }
    else
    {
        _137 = _126;
    }
    return _137;
}

float LoadTexel(sampler2D image, ivec2 pixel)
{
    return texelFetch(image, clamp(pixel, ivec2(0), ivec2(parameters.extent) - ivec2(1)), 0).x;
}

vec2 PixelUv(ivec2 pixel)
{
    return (vec2(pixel) + vec2(0.5)) * parameters.pixelSize;
}

vec3 ViewPosition(vec2 uv, float depth)
{
    return vec3(((uv * parameters.viewMul) + parameters.viewAdd) * depth, depth);
}

vec4 DepthEdges(float center, float left, float right, float top, float bottom)
{
    vec4 edges = vec4(left, right, top, bottom) - vec4(center);
    float slopeHorizontal = (edges.y - edges.x) * 0.5;
    float slopeVertical = (edges.w - edges.z) * 0.5;
    vec4 adjusted = edges + vec4(slopeHorizontal, -slopeHorizontal, slopeVertical, -slopeVertical);
    edges = min(abs(edges), abs(adjusted));
    return clamp(vec4(1.25) - (edges / vec4(center * 0.010999999940395355224609375)), vec4(0.0), vec4(1.0));
}

vec3 DepthNormal(vec4 edges, vec3 center, inout vec3 left, inout vec3 right, inout vec3 top, inout vec3 bottom)
{
    vec4 accepted = clamp(vec4(edges.x * edges.z, edges.z * edges.y, edges.y * edges.w, edges.w * edges.x) + vec4(0.00999999977648258209228515625), vec4(0.0), vec4(1.0));
    left = normalize(left - center);
    right = normalize(right - center);
    top = normalize(top - center);
    bottom = normalize(bottom - center);
    vec3 normal = (((cross(left, top) * accepted.x) + (cross(top, right) * accepted.y)) + (cross(right, bottom) * accepted.z)) + (cross(bottom, left) * accepted.w);
    normal = normalize(normal);
    vec3 _302;
    if (dot(normal, center) > 0.0)
    {
        _302 = -normal;
    }
    else
    {
        _302 = normal;
    }
    return _302;
}

vec3 ShadingNormal(sampler2D normals, ivec2 pixel, vec3 position, vec3 depthNormal)
{
    vec4 encoded = texelFetch(normals, pixel, 0);
    vec3 world = (encoded.xyz * 2.0) - vec3(1.0);
    vec3 normal = vec3(dot(world, parameters.normalToView[0].xyz), dot(world, parameters.normalToView[1].xyz), dot(world, parameters.normalToView[2].xyz));
    float lengthSquared = dot(normal, normal);
    if ((encoded.w < 0.5) || (lengthSquared < 9.9999999392252902907785028219223e-09))
    {
        return depthNormal;
    }
    normal *= inversesqrt(lengthSquared);
    if (dot(normal, depthNormal) < 0.0)
    {
        normal = -normal;
    }
    vec3 toCamera = normalize(-position);
    vec3 grazing = normal - (toCamera * min(dot(normal, toCamera), 0.0));
    lengthSquared = dot(grazing, grazing);
    vec3 _390;
    if (lengthSquared > 9.9999999747524270787835121154785e-07)
    {
        _390 = grazing * inversesqrt(lengthSquared);
    }
    else
    {
        _390 = depthNormal;
    }
    return _390;
}

Surface LoadSurface(sampler2D depths, sampler2D normals, ivec2 pixel)
{
    ivec2 param = pixel;
    float center = LoadTexel(depths, param);
    ivec2 param_1 = pixel + ivec2(-1, 0);
    float left = LoadTexel(depths, param_1);
    ivec2 param_2 = pixel + ivec2(1, 0);
    float right = LoadTexel(depths, param_2);
    ivec2 param_3 = pixel + ivec2(0, -1);
    float top = LoadTexel(depths, param_3);
    ivec2 param_4 = pixel + ivec2(0, 1);
    float bottom = LoadTexel(depths, param_4);
    ivec2 param_5 = pixel;
    vec2 uv = PixelUv(param_5);
    vec2 pixelSize = parameters.pixelSize;
    vec2 param_6 = uv;
    float param_7 = center;
    Surface surface;
    surface.position = ViewPosition(param_6, param_7);
    float param_8 = center;
    float param_9 = left;
    float param_10 = right;
    float param_11 = top;
    float param_12 = bottom;
    vec2 param_13 = uv - vec2(pixelSize.x, 0.0);
    float param_14 = left;
    vec2 param_15 = uv + vec2(pixelSize.x, 0.0);
    float param_16 = right;
    vec2 param_17 = uv - vec2(0.0, pixelSize.y);
    float param_18 = top;
    vec2 param_19 = uv + vec2(0.0, pixelSize.y);
    float param_20 = bottom;
    vec4 param_21 = DepthEdges(param_8, param_9, param_10, param_11, param_12);
    vec3 param_22 = surface.position;
    vec3 param_23 = ViewPosition(param_13, param_14);
    vec3 param_24 = ViewPosition(param_15, param_16);
    vec3 param_25 = ViewPosition(param_17, param_18);
    vec3 param_26 = ViewPosition(param_19, param_20);
    vec3 _502 = DepthNormal(param_21, param_22, param_23, param_24, param_25, param_26);
    vec3 depthNormal = _502;
    ivec2 param_27 = pixel;
    vec3 param_28 = surface.position;
    vec3 param_29 = depthNormal;
    surface.normal = ShadingNormal(normals, param_27, param_28, param_29);
    return surface;
}

float EffectStrength(float depth)
{
    return 1.0 - clamp((depth - parameters.fadeStart) * parameters.fadeScale, 0.0, 1.0);
}

uvec2 CortaoHash(uvec2 n)
{
    return n * (n ^ (n >> 15u));
}

vec3 CortaoRayDirection(uint rayIndex)
{
    float angle = float(rayIndex) * CORTAO_GOLDEN_ANGLE;
    float rayRadius = sqrt((float(rayIndex) + 0.5) / float(CORTAO_RAY_COUNT));
    return vec3(cos(angle) * rayRadius, sin(angle) * rayRadius, sqrt(max(1.0 - rayRadius * rayRadius, 0.0)));
}

// Frisvad basis; callers pass a vector with z > -1.
void ConstructBasis(vec3 n, out vec3 tangent, out vec3 bitangent)
{
    float a = 1.0 / max(1.0 + n.z, 1e-4);
    float b = n.x * n.y * a;
    tangent = vec3(n.x * n.x * a - 1.0, b, n.x);
    bitangent = vec3(b, n.y * n.y * a - 1.0, n.y);
}

void main()
{
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (!InsideExtent(pixel))
    {
        return;
    }
    Surface surface = LoadSurface(viewDepth, surfaceNormals, pixel);
    float depth = surface.position.z;
    if (depth <= 0.0 || EffectStrength(depth) <= 0.0)
    {
        imageStore(visibilityDepth, pixel, vec4(1.0, depth, 0.0, 0.0));
        return;
    }
    vec2 uv = PixelUv(pixel);
    vec3 normal = surface.normal;
    vec2 slopePerPixel = abs(parameters.viewMul) * parameters.pixelSize;

    // Per-pixel hash (constant over time).
    uint seed = (uint(pixel.x) * (1719413u * 929u)) ^ (uint(pixel.y) * (140473u * 2467u * 11u));
    uvec2 random = CortaoHash(CortaoHash(uvec2(seed) + uvec2(0u, 0x68E31DA4u)));
    float randomSampleRotation = float(random.x) * (CORTAO_PI2 / 4294967295.0);
    float offsetDither = float(random.y) * (1.0 / 4294967295.0);
    float randomTangentRotation = float(random.x ^ random.y) * (CORTAO_PI2 / 4294967295.0);
    vec2 sampleRotation = vec2(sin(randomSampleRotation), cos(randomSampleRotation));

    // Center (pulled slightly toward the camera, then pushed out along the normal).
    vec3 viewPosition = ViewPosition(uv, depth * 0.9997);
    viewPosition += normal * (CORTAO_NORMAL_BIAS_PIXELS * slopePerPixel.x * depth);
    vec3 toCamera = -viewPosition * inversesqrt(max(dot(viewPosition, viewPosition), 1e-12));

    // Radius, clamped so the circle covers at most a fraction of the viewport height.
    float maxSlope = CORTAO_MAX_SCREEN_RADIUS_HEIGHT_RATIO * abs(parameters.viewMul.y);
    float maxRadius = min(parameters.radius * 1.4570000171661376953125, depth * (maxSlope * inversesqrt(1.0 + maxSlope * maxSlope)));
    float inverseCircleDistance = inversesqrt(max(depth * depth - maxRadius * maxRadius, 1e-6));
    float apparentCircleRadius = maxRadius * inverseCircleDistance;
    float circleRadius = apparentCircleRadius * depth;

    // Mip bias from the apparent circle size in pixels, compensated for stretching toward the screen edge.
    float stretch = inversesqrt(max(-toCamera.z, 1e-3));
    float baseMip = log2(max(apparentCircleRadius * stretch / max(slopePerPixel.x, 1e-8), 1e-4)) + CORTAO_MIP_BIAS;

    // Camera-facing circle basis (built around the +Z-forward view direction), random orientation flip.
    vec3 right;
    vec3 up;
    ConstructBasis(-toCamera, right, up);
    if ((random.x & 1u) == 0u)
    {
        right = -right;
    }

    // Tangent basis for the hemisphere rays (mirror z so the basis is built away from the singularity).
    vec3 t;
    vec3 bt;
    ConstructBasis(vec3(normal.x, normal.y, -normal.z), t, bt);
    t.z = -t.z;
    bt.z = -bt.z;
    float tangentSin = sin(randomTangentRotation);
    float tangentCos = cos(randomTangentRotation);
    vec3 tangent = tangentCos * t + tangentSin * bt;
    vec3 bitangent = tangentCos * bt - tangentSin * t;

    float inverseSampleCount = 1.0 / float(CORTAO_SAMPLE_COUNT);
    uint rayBits = 0u;
    for (uint i = 0u; i < uint(CORTAO_SAMPLE_COUNT); i++)
    {
        float a = float(i) * CORTAO_GOLDEN_ANGLE;
        vec2 spiral = vec2(cos(a), sin(a));
        float innerRadius = pow(float(i) * inverseSampleCount, 1.75);
        float outerRadius = pow((float(i) + 1.0) * inverseSampleCount, 1.75);
        float sampleWeight = sqrt(outerRadius * outerRadius - innerRadius * innerRadius);
        float sampleMip = baseMip + log2(outerRadius);

        vec2 offset = spiral * mix(innerRadius, outerRadius, offsetDither);
        offset = vec2(sampleRotation.x * offset.x - sampleRotation.y * offset.y, sampleRotation.y * offset.x + sampleRotation.x * offset.y);
        vec3 circlePoint = viewPosition + ((right * offset.x) + (up * offset.y)) * circleRadius;
        if (circlePoint.z <= 1e-4)
        {
            continue;
        }
        vec2 sampleUv = ((circlePoint.xy / circlePoint.z) - parameters.viewAdd) / parameters.viewMul;
        if (any(lessThan(sampleUv, vec2(0.0))) || any(greaterThanEqual(sampleUv, vec2(1.0))))
        {
            continue;
        }

        int level = clamp(int(sampleMip + 0.5), 0, int(parameters.depthLevels) - 1);
        ivec2 levelSize = textureSize(viewDepth, level);
        float sampleDepth = texelFetch(viewDepth, min(ivec2(sampleUv * vec2(levelSize)), levelSize - ivec2(1)), level).x;
        if (sampleDepth <= 0.0)
        {
            continue;
        }
        vec3 samplePosition = ViewPosition(sampleUv, sampleDepth);
        vec3 dPos = samplePosition - viewPosition;
        float lengthSquared = dot(dPos, dPos);
        if (lengthSquared >= maxRadius * maxRadius || lengthSquared < 1e-12 || dot(dPos, normal) <= 0.0)
        {
            continue;
        }
        float inverseLength = inversesqrt(lengthSquared);
        vec3 direction = dPos * inverseLength;

        vec3 sampleFallback = -samplePosition * inversesqrt(max(dot(samplePosition, samplePosition), 1e-12));
        ivec2 samplePixel = clamp(ivec2(sampleUv * vec2(parameters.extent)), ivec2(0), ivec2(parameters.extent) - ivec2(1));
        vec3 sampleNormal = ShadingNormal(surfaceNormals, samplePixel, samplePosition, sampleFallback);

        float slopeCompensation = inversesqrt(max(dot(sampleNormal, toCamera), 1.0 / CORTAO_MAX_SLOPE_COMPENSATION));
        float occluderRadius = (maxRadius * sampleWeight) * (slopeCompensation * inverseLength);
        float occluderCosAngle = max(0.0, 1.0 - occluderRadius * occluderRadius * 0.5);

        if (dot(sampleNormal, direction) < CORTAO_BACKFACE_THRESHOLD)
        {
            // Not a backface occluder: push the occluder circle one radius into the occluder to avoid self-occlusion.
            float adjustedOffset = -occluderRadius / max(occluderCosAngle, 1e-6);
            vec3 adjusted = direction + sampleNormal * adjustedOffset;
            float adjustedLengthSquared = dot(adjusted, adjusted);
            if (adjustedLengthSquared > 1e-12)
            {
                direction = adjusted * inversesqrt(adjustedLengthSquared);
            }
        }
        else
        {
            occluderRadius *= mix(1.0, slopeCompensation, CORTAO_BACKFACE_BOOST);
            occluderCosAngle = max(0.0, 1.0 - occluderRadius * occluderRadius * 0.5);
        }

        vec3 hemisphereDirection = vec3(dot(direction, tangent), dot(direction, bitangent), dot(direction, normal));
        for (uint j = 0u; j < uint(CORTAO_RAY_COUNT); j++)
        {
            if (dot(CortaoRayDirection(j), hemisphereDirection) > occluderCosAngle)
            {
                rayBits |= 1u << j;
            }
        }
    }

    float visibility = 1.0 - float(bitCount(rayBits)) / float(CORTAO_RAY_COUNT);
    visibility = max(0.03, pow(max(visibility, 0.0), CORTAO_POWER));
    imageStore(visibilityDepth, pixel, vec4(visibility, depth, 0.0, 0.0));
}
