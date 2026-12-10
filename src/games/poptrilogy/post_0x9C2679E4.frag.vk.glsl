#version 450

layout(constant_id = 1) const uint stage = 0u;
const bool v115 = (stage == 1u);
const bool v138 = (stage == 2u);
const bool v168 = (stage == 3u);
const bool v193 = (stage == 4u);
const bool v208 = (stage == 5u);
const bool v267 = (stage == 6u);
const bool v314 = (stage == 7u);
const bool v336 = (stage == 8u);
const bool v359 = (stage == 9u);
const bool v400 = (stage == 10u);
const bool v417 = (stage == 11u);
const bool v447 = (stage == 12u);
const bool v476 = (stage == 13u);
const bool v498 = (stage == 14u);
const bool v536 = (stage == 15u);
const bool v547 = (stage == 16u);
const bool v578 = (stage == 17u);
const bool v594 = (stage == 18u);
layout(constant_id = 0) const bool srgbTarget = false;

layout(set = 0, binding = 1, std430) readonly buffer LookupTable
{
    uint colors[];
} lookup;

layout(push_constant, std430) uniform Parameters
{
    vec4 value;
    vec4 secondary;
    vec4 region;
    vec4 target;
    // RenoDX injection (ShaderInjectData), pushed after the 64-byte parameters range.
    float injPeak;
    float injDiffuse;
    float injGraphics;
    float injGamma;
    float injSceneHdr;
    float injHud;
    float injBloomLinear;
    float injFmvUpscaling;
    float injFmvAutohdr;
    float injFmvDeband;
    float injFilmGrain;
    float injRandom;
    float injDiffusion;
} parameters;

layout(set = 0, binding = 0) uniform sampler2D images[5];
layout(set = 1, binding = 0) uniform sampler2D pulseImage;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outputColor;

bool premultiplied = false;

// Vanilla single bilinear tap. When one output pixel covers more than 1.5 source texels per axis, averages a grid of
// bilinear taps (each covers ~2 texels) over the pixel footprint instead, at most 8x8 taps. The footprint comes from
// screen-space derivatives, so nothing depends on the monitor or render resolution.
vec4 primary(vec2 coordinates, vec2 offset)
{
    vec2 sourceSize = vec2(textureSize(images[0], 0));
    vec2 centre = (coordinates * parameters.region.xy) + offset;
    vec2 clampMin = parameters.region.zw;
    vec2 clampMax = parameters.region.xy - parameters.region.zw;
    vec2 texels = coordinates * parameters.region.xy * sourceSize;
    vec2 footprint = vec2(abs(dFdx(texels.x)), abs(dFdy(texels.y)));
    vec4 vanilla = texture(images[0], clamp(centre, clampMin, clampMax));
    if (max(footprint.x, footprint.y) <= 1.5)
    {
        return vanilla;
    }
    ivec2 count = ivec2(clamp(ceil((footprint * 0.5) - vec2(0.05)), vec2(1.0), vec2(8.0)));
    bool premultiply = v168 && (parameters.value.x != 0.0);
    vec4 sum = vec4(0.0);
    for (int y = 0; y < count.y; y++)
    {
        for (int x = 0; x < count.x; x++)
        {
            vec2 shift = (((vec2(x, y) + 0.5) / vec2(count)) - 0.5) * footprint / sourceSize;
            vec4 tap = textureLod(images[0], clamp(centre + shift, clampMin, clampMax), 0.0);
            if (premultiply)
            {
                tap.xyz *= tap.w;
            }
            sum += tap;
        }
    }
    premultiplied = premultiply;
    return sum / float(count.x * count.y);
}

// Sign-safe 2.2 gamma decode/encode (scene colours may exceed 1 or dip below 0).
vec3 decodeGamma(vec3 color)
{
    return sign(color) * pow(abs(color), vec3(2.2));
}

vec3 encodeGamma(vec3 color)
{
    return sign(color) * pow(abs(color), vec3(1.0 / 2.2));
}

// 4-tap bilinear-optimized cubic B-spline upsample; every tap position is clamped to [clampMin, clampMax].
vec3 sampleBicubic(sampler2D source, vec2 coordinates, vec2 clampMin, vec2 clampMax)
{
    vec2 size = vec2(textureSize(source, 0));
    vec2 position = (coordinates * size) - 0.5;
    vec2 base = floor(position);
    vec2 f = position - base;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0;
    vec2 w1 = ((3.0 * f3) - (6.0 * f2) + 4.0) / 6.0;
    vec2 w2 = ((-3.0 * f3) + (3.0 * f2) + (3.0 * f) + 1.0) / 6.0;
    vec2 w3 = f3 / 6.0;
    vec2 g0 = w0 + w1;
    vec2 g1 = w2 + w3;
    vec2 p0 = (base + 0.5 - 1.0 + (w1 / g0)) / size;
    vec2 p1 = (base + 0.5 + 1.0 + (w3 / g1)) / size;
    p0 = clamp(p0, clampMin, clampMax);
    p1 = clamp(p1, clampMin, clampMax);
    vec3 row0 = (g0.x * texture(source, vec2(p0.x, p0.y)).xyz) + (g1.x * texture(source, vec2(p1.x, p0.y)).xyz);
    vec3 row1 = (g0.x * texture(source, vec2(p0.x, p1.y)).xyz) + (g1.x * texture(source, vec2(p1.x, p1.y)).xyz);
    return (g0.y * row0) + (g1.y * row1);
}

vec3 lookupColor(int index)
{
    uint color = lookup.colors[clamp(index, 0, 255)];
    return vec3(float((color >> uint(16)) & 255u), float((color >> uint(8)) & 255u), float(color & 255u)) / vec3(255.0);
}

void main()
{
    vec2 param = uv;
    vec2 param_1 = vec2(0.0);
    vec4 base = primary(param, param_1);
    vec4 result = base;
    vec4 value = parameters.value;
    vec4 second = parameters.secondary;
    if (v115)
    {
        vec3 v127 = (base.xyz + (value.xyz * 2.0)) - vec3(1.0);
        result.x = v127.x;
        result.y = v127.y;
        result.z = v127.z;
    }
    else
    {
        if (v138)
        {
            vec2 param_2 = (uv * (1.0 - (2.0 * value.x))) + vec2(value.x);
            vec2 param_3 = vec2(0.0);
            vec3 v159 = (base.xyz + primary(param_2, param_3).xyz) * 0.5;
            result.x = v159.x;
            result.y = v159.y;
            result.z = v159.z;
        }
        else
        {
            if (v168)
            {
                float v176;
                if (value.x != 0.0)
                {
                    v176 = base.w;
                }
                else
                {
                    v176 = 1.00392162799835205078125;
                }
                vec3 v184 = premultiplied ? base.xyz : (base.xyz * v176);
                result.x = v184.x;
                result.y = v184.y;
                result.z = v184.z;
            }
            else
            {
                if (v193)
                {
                    vec3 v200 = base.xyz * value.x;
                    result.x = v200.x;
                    result.y = v200.y;
                    result.z = v200.z;
                }
                else
                {
                    if (v208)
                    {
                        vec2 param_4 = uv;
                        vec2 param_5 = value.xy;
                        vec3 v220 = primary(param_4, param_5).xyz * value.z;
                        result.x = v220.x;
                        result.y = v220.y;
                        result.z = v220.z;
                        vec2 param_6 = uv;
                        vec2 param_7 = second.xy;
                        vec4 v237 = result;
                        vec3 v239 = v237.xyz + (primary(param_6, param_7).xyz * value.z);
                        result.x = v239.x;
                        result.y = v239.y;
                        result.z = v239.z;
                        vec2 param_8 = uv;
                        vec2 param_9 = second.zw;
                        vec4 v256 = result;
                        vec3 v258 = v256.xyz + (primary(param_8, param_9).xyz * value.z);
                        result.x = v258.x;
                        result.y = v258.y;
                        result.z = v258.z;
                    }
                    else
                    {
                        if (v267)
                        {
                            vec2 whole = vec2(1.0);
                            vec3 b1 = sampleBicubic(images[1], uv, vec2(0.0), whole);
                            vec3 b2 = sampleBicubic(images[2], uv, vec2(0.0), whole);
                            vec3 b3 = sampleBicubic(images[3], uv, vec2(0.0), whole);
                            vec3 b4 = sampleBicubic(images[4], uv, vec2(0.0), whole);
                            vec3 v305;
                            if (parameters.injBloomLinear == 1.0)
                            {
                                vec3 bloom = decodeGamma(b1) + decodeGamma(b2) + decodeGamma(b3) + decodeGamma(b4);
                                v305 = encodeGamma(decodeGamma(base.xyz) + (bloom * (2.0 * value.x)));
                            }
                            else
                            {
                                v305 = base.xyz + ((b1 + b2 + b3 + b4) * (2.0 * value.x));
                            }
                            result.x = v305.x;
                            result.y = v305.y;
                            result.z = v305.z;
                        }
                        else
                        {
                            if (v314)
                            {
                                vec3 v327 = (base.xyz * value.xyz) + (base.xyz - value.xyz);
                                result.x = v327.x;
                                result.y = v327.y;
                                result.z = v327.z;
                            }
                            else
                            {
                                if (v336)
                                {
                                    vec3 v350 = base.xyz + (((base.xyz * value.xyz) + second.xyz) * 2.0);
                                    result.x = v350.x;
                                    result.y = v350.y;
                                    result.z = v350.z;
                                }
                                else
                                {
                                    if (v359)
                                    {
                                        float position = clamp((base.y * 256.0) - 0.5, 0.0, 255.0);
                                        int low = int(floor(position));
                                        int param_10 = low;
                                        int param_11 = low + 1;
                                        vec3 mapped = mix(lookupColor(param_10), lookupColor(param_11), vec3(fract(position)));
                                        // RenoDX: the LUT position clamps at 255, so continue real >1 brightness past it while keeping the end tint.
                                        if (parameters.injSceneHdr == 1.0) mapped *= max(base.y, 1.0);
                                        vec3 v391 = mix(base.xyz, mapped, vec3(value.x));
                                        result.x = v391.x;
                                        result.y = v391.y;
                                        result.z = v391.z;
                                    }
                                    else
                                    {
                                        if (v400)
                                        {
                                            vec3 v408 = (base.xyz * 2.0) * value.xyz;
                                            result.x = v408.x;
                                            result.y = v408.y;
                                            result.z = v408.z;
                                        }
                                        else
                                        {
                                            if (v417)
                                            {
                                                vec4 pulse = clamp((texture(pulseImage, uv) * 2.0) * value, vec4(0.0), vec4(1.0));
                                                vec3 v438 = base.xyz + (pulse.xyz * pulse.w);
                                                result.x = v438.x;
                                                result.y = v438.y;
                                                result.z = v438.z;
                                            }
                                            else
                                            {
                                                if (v447)
                                                {
                                                    vec2 param_12 = uv;
                                                    vec2 param_13 = value.xy;
                                                    vec2 param_14 = uv;
                                                    vec2 param_15 = -value.xy;
                                                    vec3 v467 = (primary(param_12, param_13).xyz + primary(param_14, param_15).xyz) * 0.501960813999176025390625;
                                                    result.x = v467.x;
                                                    result.y = v467.y;
                                                    result.z = v467.z;
                                                }
                                                else
                                                {
                                                    if (v476)
                                                    {
                                                        vec3 v489 = mix(base.xyz, texture(images[1], uv).xyz, vec3(value.x));
                                                        result.x = v489.x;
                                                        result.y = v489.y;
                                                        result.z = v489.z;
                                                    }
                                                    else
                                                    {
                                                        if (v498)
                                                        {
                                                            vec2 halfTexel = vec2(0.5) / vec2(textureSize(images[1], 0));
                                                            vec3 diffuse = sampleBicubic(images[1], uv * 0.5, halfTexel, vec2(0.5) - halfTexel);
                                                            vec3 v527;
                                                            if (parameters.injBloomLinear == 1.0)
                                                            {
                                                                v527 = encodeGamma(mix(decodeGamma(base.xyz), decodeGamma(diffuse), vec3(0.4078431427478790283203125 * parameters.injDiffusion)));
                                                            }
                                                            else
                                                            {
                                                                v527 = mix(base.xyz, diffuse, vec3(0.4078431427478790283203125 * parameters.injDiffusion));
                                                            }
                                                            result.x = v527.x;
                                                            result.y = v527.y;
                                                            result.z = v527.z;
                                                        }
                                                        else
                                                        {
                                                            if (v536)
                                                            {
                                                                result.w = texture(images[1], uv).w;
                                                            }
                                                            else
                                                            {
                                                                if (v547)
                                                                {
                                                                    vec4 original = texture(images[1], gl_FragCoord.xy / parameters.target.xy);
                                                                    result = vec4(mix(original.xyz, base.xyz, vec3(value.x)), original.w);
                                                                }
                                                                else
                                                                {
                                                                    if (v578)
                                                                    {
                                                                        result = vec4(0.0, 0.0, 0.0, texture(images[1], gl_FragCoord.xy / parameters.target.xy).w);
                                                                    }
                                                                    else
                                                                    {
                                                                        if (v594)
                                                                        {
                                                                            // RenoDX film grain on the scene (port of renodx::effects::ApplyFilmGrain, reference white 1), before the letterbox.
                                                                            if (parameters.injFilmGrain > 0.0)
                                                                            {
                                                                                vec3 lin = pow(max(result.rgb, vec3(0.0)), vec3(2.2));
                                                                                float density = max(dot(lin, vec3(0.2126, 0.7152, 0.0722)), 0.0) * 3.0;
                                                                                float graininess = (density <= 0.0) ? 0.0 : pow(10.0, 0.88 - (0.736 * density) - (0.003 * pow(density, 7.6)));
                                                                                float randomNumber = fract(sin(dot(uv + parameters.injRandom, vec2(12.9898, 78.233))) * 43758.5453);
                                                                                float yChange = ((randomNumber * 2.0) - 1.0) * graininess * (parameters.injFilmGrain * 0.03) * 1.667;
                                                                                lin *= 1.0 + yChange;
                                                                                result.rgb = pow(max(lin, vec3(0.0)), vec3(1.0 / 2.2));
                                                                            }
                                                                            bool v603 = gl_FragCoord.y < parameters.target.z;
                                                                            bool v615;
                                                                            if (!v603)
                                                                            {
                                                                                v615 = gl_FragCoord.y >= (parameters.target.y - parameters.target.z);
                                                                            }
                                                                            else
                                                                            {
                                                                                v615 = v603;
                                                                            }
                                                                            if (v615)
                                                                            {
                                                                                result.x = 0.0;
                                                                                result.y = 0.0;
                                                                                result.z = 0.0;
                                                                            }
                                                                        }
                                                                    }
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    // Vanilla clamp(0,1) unless Scene HDR is exactly On (setting off or missing injection keeps vanilla).
    result = (parameters.injSceneHdr == 1.0) ? max(result, vec4(0.0)) : clamp(result, vec4(0.0), vec4(1.0));
    if (srgbTarget)
    {
        vec4 v632 = result;
        vec4 v637 = result;
        vec4 v648 = result;
        vec3 v654 = mix(v632.xyz / vec3(12.9200000762939453125), pow((v637.xyz + vec3(0.054999999701976776123046875)) / vec3(1.05499994754791259765625), vec3(2.400000095367431640625)), greaterThan(v648.xyz, vec3(0.040449999272823333740234375)));
        result.x = v654.x;
        result.y = v654.y;
        result.z = v654.z;
    }
    outputColor = result;
}

