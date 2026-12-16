// XfMaterialStandard pixel shaders (system\xfshaderDx11\XfMaterialStandard.fx, XfStandardPS) with alpha-to-coverage.
// Source port for the 0xHASH.ps_5_0.hlsl wrappers produced by deadrising/tools/gen_alpha_coverage.py.
//
// A wrapper defines the permutation (FUNC_LIGHTING, FUNC_NORMALMAP, FUNC_SPECULAR, FUNC_LIGHTMAP, FUNC_MULTITEXTURE) and
// one XF_REG_<resource> macro (t#/s#) per resource the original binds, then includes this file.
// The only change is the runtime alpha test (gXfEnableAlphaTest == 1). With CUSTOM_ALPHA_COVERAGE != 0 on a
// multisampled target it writes an SV_Coverage mask of round(s * samples) low bits (s = anti-aliased alpha test
// coverage) and discards at 0; everywhere else it behaves as the game (coverage mask = all samples).
// Defining A2C_GAME_ONLY (verification builds) removes SV_Coverage and the new branch.

#ifndef SRC_DEADRISING_ALPHA_COVERAGE_HLSLI_
#define SRC_DEADRISING_ALPHA_COVERAGE_HLSLI_

#include "./shared.h"
#include "./mv/mv_output.hlsli"

#define LIGHTING_NONE        0
#define LIGHTING_SH          1
#define LIGHTING_4SPOT       2
#define LIGHTING_SH4SPOT     3
#define LIGHTING_EMITSH4SPOT 4

#define NORMALMAP_NONE     0
#define NORMALMAP_STANDARD 1
#define NORMALMAP_DETAIL   2
#define NORMALMAP_PARALLAX 3

#define SPECULAR_NONE     0
#define SPECULAR_STANDARD 1
#define SPECULAR_MIRROR   2
#define SPECULAR_POWMAP   3

#define LIGHTMAP_NONE        0
#define LIGHTMAP_STANDARD    1
#define LIGHTMAP_SHADOW      2
#define LIGHTMAP_BLEND       3
#define LIGHTMAP_BLENDSHADOW 4
#define LIGHTMAP_COLOR       5

#define MULTITEXTURE_NONE  0
#define MULTITEXTURE_ALPHA 1
#define MULTITEXTURE_BASE  2
#define MULTITEXTURE_GLASS 3

// $Globals (b0); offsets match the game's constant buffer.
cbuffer _Globals : register(b0) {
	float3 gXfEyePos : packoffset(c31);
	float gXfLightNum : packoffset(c50);
	float4 gXfLightParam[16] : packoffset(c243);
	float4 gXfSHcAr : packoffset(c259);
	float4 gXfSHcAg : packoffset(c260);
	float4 gXfSHcAb : packoffset(c261);
	float4 gXfSHcBr : packoffset(c262);
	float4 gXfSHcBg : packoffset(c263);
	float4 gXfSHcBb : packoffset(c264);
	float4 gXfSHcC : packoffset(c265);
	float4 gXfDetailFactor : packoffset(c272);
	float4 gXfFresnelFactor : packoffset(c273);
	float gXfEnvMapFactor : packoffset(c274);
	float4 gXfParallaxFactor : packoffset(c275);
	float4 gXfBaseMapScale : packoffset(c276);
	float3 gXfLightMapScale : packoffset(c277);
	float3 gXfLightMapScale2 : packoffset(c278);
	float gXfLightMapLerps : packoffset(c278.w);
	float gXfBlendFactor : packoffset(c279.y);
	bool gXfFogEnable : packoffset(c279.z);
	float4 gXfFogFactor : packoffset(c280);
	float4 gXfFogColor : packoffset(c281);
}

cbuffer AlphaTest : register(b1) {
	int gXfEnableAlphaTest;
	float gXfAlphaThreshold;
	float4 gXfClipPlane;
}

#ifdef XF_REG_XfAlbedoMap
Texture2D<float4> XfAlbedoMap : register(XF_REG_XfAlbedoMap);
#endif
#ifdef XF_REG_XfNormalMap
Texture2D<float4> XfNormalMap : register(XF_REG_XfNormalMap);
#endif
#ifdef XF_REG_XfMaskMap
Texture2D<float4> XfMaskMap : register(XF_REG_XfMaskMap);
#endif
#ifdef XF_REG_XfLightMap
Texture2D<float4> XfLightMap : register(XF_REG_XfLightMap);
#endif
#ifdef XF_REG_XfLightMap2
Texture2D<float4> XfLightMap2 : register(XF_REG_XfLightMap2);
#endif
#ifdef XF_REG_XfShadowMap
Texture2D<float4> XfShadowMap : register(XF_REG_XfShadowMap);
#endif
#ifdef XF_REG_XfShadowMap2
Texture2D<float4> XfShadowMap2 : register(XF_REG_XfShadowMap2);
#endif
#ifdef XF_REG_XfAdditionalMap
Texture2D<float4> XfAdditionalMap : register(XF_REG_XfAdditionalMap);
#endif
#ifdef XF_REG_XfScreenMap
Texture2D<float4> XfScreenMap : register(XF_REG_XfScreenMap);
#endif
#ifdef XF_REG_XfEnvironmentMap
TextureCube<float4> XfEnvironmentMap : register(XF_REG_XfEnvironmentMap);
#endif
#ifdef XF_REG_XfSamplerAlbedoMap
SamplerState XfSamplerAlbedoMap : register(XF_REG_XfSamplerAlbedoMap);
#endif
#ifdef XF_REG_XfSamplerNormalMap
SamplerState XfSamplerNormalMap : register(XF_REG_XfSamplerNormalMap);
#endif
#ifdef XF_REG_XfSamplerMaskMap
SamplerState XfSamplerMaskMap : register(XF_REG_XfSamplerMaskMap);
#endif
#ifdef XF_REG_XfSamplerLightMap
SamplerState XfSamplerLightMap : register(XF_REG_XfSamplerLightMap);
#endif
#ifdef XF_REG_XfSamplerLightMap2
SamplerState XfSamplerLightMap2 : register(XF_REG_XfSamplerLightMap2);
#endif
#ifdef XF_REG_XfSamplerShadowMap
SamplerState XfSamplerShadowMap : register(XF_REG_XfSamplerShadowMap);
#endif
#ifdef XF_REG_XfSamplerShadowMap2
SamplerState XfSamplerShadowMap2 : register(XF_REG_XfSamplerShadowMap2);
#endif
#ifdef XF_REG_XfSamplerAdditionalMap
SamplerState XfSamplerAdditionalMap : register(XF_REG_XfSamplerAdditionalMap);
#endif
#ifdef XF_REG_XfSamplerDetailMap
SamplerState XfSamplerDetailMap : register(XF_REG_XfSamplerDetailMap);
#endif
#ifdef XF_REG_XfSamplerEnvironmentMap
SamplerState XfSamplerEnvironmentMap : register(XF_REG_XfSamplerEnvironmentMap);
#endif
#ifdef XF_REG_XfSamplerScreenMap
SamplerState XfSamplerScreenMap : register(XF_REG_XfSamplerScreenMap);
#endif

float3 decode7e3(float3 src)
{
	float3 vColor = src * 1024.0f;
	float3 e      = floor(vColor * (1.0f/128.0f));
	float3 m      = (vColor - e * 128.0f) * (1.0f/128.0f);
	float3 mask   = step(1,e);

	e -= 2.0f + mask;
	m += mask;

	return m * pow(2,e);
}

float3 decodeRGBY(float4 rgby )
{
	return rgby.xyz * rgby.w;
}

float3 decodeRGBI(float4 rgbi )
{
	return rgbi.xyz * (1.0f / max(rgbi.w,1.0/255.0));
}

float3 color2vector(float3 c)
{
	return c * 2.0 - 1.0;
}

float3 getSHdiffuse(float4 vNormal)
{
	float3 x1 = {dot(gXfSHcAr, vNormal), dot(gXfSHcAg, vNormal), dot(gXfSHcAb, vNormal)};
	float4 vB = vNormal.xyzz * vNormal.yzzx;
	float3 x2 = {dot(gXfSHcBr, vB), dot(gXfSHcBg, vB), dot(gXfSHcBb, vB)};
	float  fC = vNormal.x * vNormal.x - vNormal.y * vNormal.y;
	float3 x3 = gXfSHcC.rgb * fC;

	return x1 + x2 + x3;
}

void getPointLightDirInfo(
	in	float3	wVertexPosition,
	in	float3	wLightPosition,
	out	float3	dir,
	out	float	distSquad,
	out	float	distReciprocal)
{
	dir				= wLightPosition - wVertexPosition;

	distSquad		= dot(dir, dir);

	distReciprocal	= rsqrt(distSquad);

	dir				*= distReciprocal;
}

float getDirectionalLight_Specular(
	in float3 wNormal,
	in float3 wDirEye,
	in float3 wDirLight,
	in float  SpecularPow
	)
{
	float specular;

	float3 h = normalize(wDirLight - wDirEye);
	specular = pow(max(dot(wNormal, h), 0.000001f), SpecularPow);

	return specular;
}

float3 getDirectionalLight_Diffuse(
	in float3 wNormal,
	in float3 wDirLight,
	in float3 ColorLight)
{
	return ColorLight * max(0, dot(wNormal, -wDirLight));
}

float getAttenuationDist(
	in float dist,
	in float2 attenuation)
{
	return 1.0 - min(max((dist - attenuation.x) * attenuation.y, 0), 1);
}

float getAttenuationCone(
	in float3	wLightDir,
	in float3	wSpotDir,
	in float4	spotParams
)
{

	float CosAlpha = dot(-wSpotDir, wLightDir);
	float AngularAtten = max(spotParams.w, (CosAlpha - spotParams.x) * spotParams.y);

	AngularAtten = min(1, AngularAtten);
	return AngularAtten;
}

void doLighting(
	in float3 wPosition,
	in float3 wNormal,
	in float3 wDirEye,

	in float3 LightCol,
	in float3 wLightPos,
	in float3 wLightDir,
	in float2 LightAtten,
	in float4 LightSpot,

	in float  SpecularPow,

	out float3 diffuse,
	out float3 specular
	)
{
	float3 dirLight;
	float atten;

	float distSquad;
	float distReciprocal;
	getPointLightDirInfo(wPosition, wLightPos, dirLight, distSquad, distReciprocal);
	float dist = distSquad * distReciprocal;

	atten = max(dot(wNormal, dirLight), 0);

	atten *= getAttenuationDist(dist, LightAtten);

	atten *= getAttenuationCone(dirLight, wLightDir, LightSpot);

	diffuse	= LightCol * atten;
	float s = getDirectionalLight_Specular(wNormal, wDirEye, dirLight, SpecularPow);
	specular= LightCol * s * atten;

}

// Motion vectors (SV_Target1) from the VS TEXCOORD14/15 clip positions; glass is not wrapped (no MV, transparent).
#if !defined(A2C_GAME_ONLY) && (FUNC_MULTITEXTURE != MULTITEXTURE_GLASS)
#define MV_PS_OUTPUT
#endif

struct PS_OUTPUT
{
	float4 color0 : SV_Target;
#ifdef MV_PS_OUTPUT
	float4 mv : SV_Target1;
#endif
#ifndef A2C_GAME_ONLY
	uint coverage : SV_Coverage;
#endif
};

struct PS_INPUT
{
	float4		position:			SV_POSITION;
	float3		texCoordBase:		TEXCOORD0;
	float3		wPosition:			TEXCOORD1;

#if (FUNC_LIGHTMAP == LIGHTMAP_COLOR)
	float4		color:				COLOR0;
#endif

#if (FUNC_NORMALMAP != NORMALMAP_NONE) || (FUNC_SPECULAR != SPECULAR_NONE) || (FUNC_LIGHTING == LIGHTING_EMITSH4SPOT)
	float3		texCoordDetail:		TEXCOORD2;

	#if (FUNC_LIGHTMAP != LIGHTMAP_NONE && FUNC_LIGHTMAP != LIGHTMAP_COLOR)
		float2		texCoordUnique:		TEXCOORD3;

		#if (FUNC_MULTITEXTURE != MULTITEXTURE_NONE || FUNC_SPECULAR == SPECULAR_MIRROR)
			float4      texCoordAdditional: TEXCOORD4;

			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD5;
				float3		mTangentSpaceB:		TEXCOORD6;
				float3		mTangentSpaceN:		TEXCOORD7;
			#else
				float3      wNormal:			TEXCOORD5;
			#endif
		#else
			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD4;
				float3		mTangentSpaceB:		TEXCOORD5;
				float3		mTangentSpaceN:		TEXCOORD6;
			#else
				float3      wNormal:			TEXCOORD4;
			#endif
		#endif
	#else
		#if (FUNC_MULTITEXTURE != MULTITEXTURE_NONE || FUNC_SPECULAR == SPECULAR_MIRROR)
			float4      texCoordAdditional: TEXCOORD3;

			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD4;
				float3		mTangentSpaceB:		TEXCOORD5;
				float3		mTangentSpaceN:		TEXCOORD6;
			#else
				float3      wNormal:			TEXCOORD4;
			#endif
		#else
			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD3;
				float3		mTangentSpaceB:		TEXCOORD4;
				float3		mTangentSpaceN:		TEXCOORD5;
			#else
				float3      wNormal:			TEXCOORD3;
			#endif
		#endif
	#endif

#else
	#if (FUNC_LIGHTMAP != LIGHTMAP_NONE && FUNC_LIGHTMAP != LIGHTMAP_COLOR)
		float2		texCoordUnique:		TEXCOORD2;

		#if (FUNC_MULTITEXTURE != MULTITEXTURE_NONE || FUNC_SPECULAR == SPECULAR_MIRROR)
			float4      texCoordAdditional: TEXCOORD3;

			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD4;
				float3		mTangentSpaceB:		TEXCOORD5;
				float3		mTangentSpaceN:		TEXCOORD6;
			#else
				float3      wNormal:			TEXCOORD4;
			#endif
		#else
			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD3;
				float3		mTangentSpaceB:		TEXCOORD4;
				float3		mTangentSpaceN:		TEXCOORD5;
			#else
				float3      wNormal:			TEXCOORD3;
			#endif
		#endif
	#else
		#if (FUNC_MULTITEXTURE != MULTITEXTURE_NONE || FUNC_SPECULAR == SPECULAR_MIRROR)
			float4      texCoordAdditional: TEXCOORD2;

			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD3;
				float3		mTangentSpaceB:		TEXCOORD4;
				float3		mTangentSpaceN:		TEXCOORD5;
			#else
				float3      wNormal:			TEXCOORD3;
			#endif
		#else
			#if (FUNC_NORMALMAP != NORMALMAP_NONE)
				float3		mTangentSpaceT:		TEXCOORD2;
				float3		mTangentSpaceB:		TEXCOORD3;
				float3		mTangentSpaceN:		TEXCOORD4;
			#else
				float3      wNormal:			TEXCOORD2;
			#endif
		#endif
	#endif
#endif
#ifdef MV_PS_OUTPUT
	// The VS writes SV_ClipDistance before TEXCOORD14/15, so it takes the register between the original inputs and the
	// motion clip positions; the PS reads it (never used for anything) so TEXCOORD14/15 land on the VS registers.
	float		mvClipPad:			SV_ClipDistance0;
	float4		mvCurClip:			TEXCOORD14;
	float4		mvPrevClip:			TEXCOORD15;
#endif
};

PS_OUTPUT main(PS_INPUT I)
{
	float3 wEye     = I.wPosition.xyz - gXfEyePos.xyz;
	float  wDistEye = length(wEye);
	float3 wDirEye  = normalize(wEye);
	float alpha     = I.texCoordBase.z;

#if (FUNC_NORMALMAP != NORMALMAP_NONE)
	float3x3 mTangentSpace = {I.mTangentSpaceT, I.mTangentSpaceB, I.mTangentSpaceN};
#endif

#if (FUNC_NORMALMAP == NORMALMAP_PARALLAX)
	float4 tP = XfAdditionalMap.Sample(XfSamplerAdditionalMap, I.texCoordDetail.xy);
	float3 tDirEye;
	tDirEye.x = dot(wDirEye, I.mTangentSpaceT);
	tDirEye.y = dot(wDirEye, I.mTangentSpaceB);
	tDirEye.z = dot(wDirEye, I.mTangentSpaceN);

	float2 tParallax = tDirEye.xy * (tP.r * gXfParallaxFactor.xy);
	I.texCoordBase.xy += tParallax;
	I.texCoordDetail.xy += tParallax;
#endif

	float4 albedo = XfAlbedoMap.Sample(XfSamplerAlbedoMap, I.texCoordBase);

	albedo.xyz *= gXfBaseMapScale.xyz * max(albedo.w,gXfBaseMapScale.w);
	albedo.w    = max(albedo.w,1.0f-gXfBaseMapScale.w);

#if (FUNC_MULTITEXTURE == MULTITEXTURE_ALPHA)
	albedo.w = XfAdditionalMap.Sample(XfSamplerAdditionalMap, I.texCoordAdditional).x;
#endif

	float3 wN;
	float3 tN = 0;

#if (FUNC_NORMALMAP != NORMALMAP_NONE)

	tN = XfNormalMap.Sample(XfSamplerNormalMap, I.texCoordDetail.xy);

	#if (FUNC_NORMALMAP == NORMALMAP_DETAIL)
		tN += XfAdditionalMap.Sample(XfSamplerDetailMap, I.texCoordDetail.xy * gXfDetailFactor.y) * gXfDetailFactor.x;
	#endif

	#ifdef _XBOX
		tN   = color2vector(tN);
	#endif

	tN.z = gXfDetailFactor.z;
	tN  = normalize(tN);

	wN = tN.x * I.mTangentSpaceT + tN.y * I.mTangentSpaceB + tN.z * I.mTangentSpaceN;
	wN = normalize(wN);
#else
	wN = normalize(I.wNormal);
#endif

	float3 wReflection = reflect(wDirEye, wN);

	float3 diffuse  = 0;
	float3 specular = 0;
	float  specularPow = gXfFresnelFactor.z;

	float fogfactor = 0.0f;
	if (gXfFogEnable)
		fogfactor = max(min((wDistEye - gXfFogFactor.x) * gXfFogFactor.z,gXfFogColor.a),0) * gXfBlendFactor;

#if (FUNC_LIGHTING == LIGHTING_SH4SPOT) || (FUNC_LIGHTING == LIGHTING_SH) || (FUNC_LIGHTING == LIGHTING_EMITSH4SPOT)
	diffuse += getSHdiffuse(float4(wN, 1.0f));
#endif

	float4 mask;
#if (FUNC_SPECULAR != SPECULAR_NONE)
	mask = XfMaskMap.Sample(XfSamplerMaskMap, I.texCoordDetail.xy);
	#if (FUNC_SPECULAR == SPECULAR_POWMAP)

		specularPow *= (1 - mask.x);
		mask = float4(1,1,1,1);
	#endif
#else
	mask = float4(1,1,1,1);
#endif

#if (FUNC_LIGHTING == LIGHTING_EMITSH4SPOT)
	float3 emit = XfAdditionalMap.Sample(XfSamplerAdditionalMap, I.texCoordDetail.xy).xyz;
	diffuse += emit * gXfLightMapScale;
#endif

#if (FUNC_LIGHTING == LIGHTING_SH4SPOT) || (FUNC_LIGHTING == LIGHTING_4SPOT) || (FUNC_LIGHTING == LIGHTING_EMITSH4SPOT)
	int iLight=0;
	for (int i=0;i<gXfLightNum;i++){
		float3 d, s;
		float4 LightColor	= gXfLightParam[iLight*4+0];
		float4 LightPos		= gXfLightParam[iLight*4+1];
		float4 LightDir		= gXfLightParam[iLight*4+2];
		float4 LightSpot	= gXfLightParam[iLight*4+3];
		float2 LightAtten = float2(LightColor.w, LightPos.w);
		doLighting(I.wPosition, wN, wDirEye,
					LightColor, LightPos, LightDir, LightAtten, LightSpot, specularPow, d, s);
		/*
		doLighting(I.wPosition, wN, wDirEye,
					gXfLightColor[iLight], gXfLightPos[iLight], gXfLightDir[iLight], LightAtten, gXfLightSpot[iLight], specularPow,
						d, s);
		*/
		diffuse  += d;
		specular += s;

		iLight++;
	}
#endif

#if (FUNC_SPECULAR == SPECULAR_NONE)
	specular = float3(0,0,0);
#endif

	float shadow;
#if (FUNC_LIGHTMAP != LIGHTMAP_NONE && FUNC_LIGHTMAP != LIGHTMAP_COLOR)

	float4 lightMap;

	#if (FUNC_LIGHTMAP == LIGHTMAP_BLEND) || (FUNC_LIGHTMAP == LIGHTMAP_BLENDSHADOW)

		float3 lightmap1 = decodeRGBY(XfLightMap.Sample(XfSamplerLightMap,  I.texCoordUnique)) * gXfLightMapScale;
		float3 lightmap2 = decodeRGBY(XfLightMap2.Sample(XfSamplerLightMap2, I.texCoordUnique)) * gXfLightMapScale2;

		lightMap.xyz = lerp(lightmap1, lightmap2, gXfLightMapLerps);
	#else
		lightMap.xyz = decodeRGBY(XfLightMap.Sample(XfSamplerLightMap, I.texCoordUnique)) * gXfLightMapScale;
	#endif

	#if (FUNC_LIGHTMAP == LIGHTMAP_SHADOW) || (FUNC_LIGHTMAP == LIGHTMAP_BLENDSHADOW)

		#if (FUNC_LIGHTMAP == LIGHTMAP_BLENDSHADOW)
			shadow = lerp(XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordUnique).r, XfShadowMap2.Sample(XfSamplerShadowMap2, I.texCoordUnique).r, gXfLightMapLerps);
		#else
			shadow = XfShadowMap.Sample(XfSamplerShadowMap, I.texCoordUnique).r;
		#endif
	#else
		shadow = 1;
	#endif

	diffuse += lightMap.xyz;
#else
	#if (FUNC_LIGHTMAP == LIGHTMAP_COLOR)
		diffuse += I.color * gXfLightMapScale;
		shadow  = I.color.r;
	#else
		shadow = 1;
	#endif
#endif

#if (FUNC_SPECULAR == SPECULAR_STANDARD)
	wReflection = reflect(wDirEye, wN);
	float4 envTexCoord = float4(wReflection,gXfEnvMapFactor);
	float3 environment0 = decodeRGBI(XfEnvironmentMap.SampleLevel(XfSamplerEnvironmentMap,wReflection,gXfEnvMapFactor));
	specular += environment0 * gXfFresnelFactor.w;
#endif

#if (FUNC_SPECULAR == SPECULAR_MIRROR) || (FUNC_MULTITEXTURE == MULTITEXTURE_GLASS)
	float2 vpos0 = I.texCoordAdditional.xy / I.texCoordAdditional.w;
	vpos0 = float2(0.5f, -0.5f) * vpos0 + float2(0.5f, 0.5f);
	#if (FUNC_NORMALMAP != NORMALMAP_NONE)

		vpos0 -= tN.xy * gXfDetailFactor.xy;
	#endif
#endif

#if (FUNC_SPECULAR == SPECULAR_MIRROR)
	float4 vRefrA = XfScreenMap.Sample(XfSamplerScreenMap, vpos0.xy);
	specular += decodeRGBI(vRefrA);
#endif

	specular *= shadow;

	float fresnel;
#if (FUNC_SPECULAR != SPECULAR_NONE) || (FUNC_NORMALMAP != NORMALMAP_NONE)
	fresnel = I.texCoordDetail.z;
#else
	fresnel = 1.0f;
#endif

	PS_OUTPUT O;
#ifndef A2C_GAME_ONLY
	O.coverage = 0xFFFFFFFFu;
#endif
#if (FUNC_MULTITEXTURE == MULTITEXTURE_GLASS)
	float4 glassAlbedo = XfAdditionalMap.Sample(XfSamplerAdditionalMap, I.texCoordBase);

	float4 bgglass = XfScreenMap.Sample(XfSamplerScreenMap, vpos0.xy);
	float3 bgpicture;
	#ifdef _XBOX
		bgglass.rgb = decode7e3(bgglass.rgb);
	#else
		bgglass.rgb = decodeRGBI(bgglass);
	#endif

	float3 albedoFactor   = (diffuse) * glassAlbedo.rgb;
	float3 specularFactor = (fresnel * mask * specular);

	clip(albedo.a * alpha - 1.0/255.0);

	O.color0 = float4(lerp(lerp(bgglass.rgb, albedoFactor + specularFactor, albedo.a * glassAlbedo.a * fresnel),gXfFogColor,fogfactor), alpha);
#else

	float3 albedoFactor   = (diffuse) * albedo.xyz;
	float3 specularFactor = (fresnel * mask * specular);

	if (gXfEnableAlphaTest == 1)
	{
#ifndef A2C_GAME_ONLY
		uint samples = GetRenderTargetSampleCount();
		if (CUSTOM_ALPHA_COVERAGE != 0.f && samples > 1)
		{
			// Anti-aliased alpha test (Golus): coverage ramps over one pixel of alpha change.
			float a = albedo.a * alpha;
			float s = saturate((a - gXfAlphaThreshold) / max(fwidth(a), 1e-4) + 0.5);
			uint covered = (uint)round(s * samples);
			if (covered == 0u)
			{
				discard;
			}
			O.coverage = covered >= 32u ? 0xFFFFFFFFu : ((1u << covered) - 1u);
		}
		else
		{
			clip(albedo.a * alpha - gXfAlphaThreshold);
		}
#else
		clip(albedo.a * alpha - gXfAlphaThreshold);
#endif
	}

	O.color0 = float4(lerp(albedoFactor + specularFactor,gXfFogColor,fogfactor),albedo.a * alpha);
#ifdef MV_PS_OUTPUT
	O.mv = float4(MvFromClip(I.mvCurClip, I.mvPrevClip), 0, 0);
#endif
#endif

	return O;
}

#endif
