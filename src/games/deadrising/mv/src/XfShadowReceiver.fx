//=============================================================================
//!	@file		XfShadowReceiver.fx
//! @brief		シャドウレシーバー
//=============================================================================
#include "XfGlobal.fx"
#include "XfMaterial.fx"
#include "XfMaterialShadow.fx"

//=============================================================================
//! シェーダーパイプライン
//=============================================================================
//■FUNC_SHADOW_ALBEDO_ALPHA
#define ALBEDO_ALPHA_DISABLE		0
#define ALBEDO_ALPHA_ENABLE			1

//■FUNC_SHADOW_CASTER
#define NOT_CASTER					0
#define CASTER						1

//■FUNC_SHADOW_MASK
#define MASK_DISABLE				0
#define MASK_TEXCOORD1				1
#define MASK_TEXCOORD2				2

//=============================================================================
//! テスト
//=============================================================================
/*
#define FUNC_SHADOW_ALBEDO_ALPHA	ALBEDO_ALPHA_ENABLE
#define FUNC_SHADOW_CASTER			CASTER
#define FUNC_SHADOW_MASK			MASK_ENABLE
#define FUNC_SKIN					SKIN_4WT_64
*/
//=============================================================================
struct VS_INPUT_MAP
{
	float3		position:				POSITION;
	float3		normal:					NORMAL;
#if (FUNC_SKIN!=SKIN_NONE)
	float4		boneWeights0:			BLENDWEIGHT0;
	int4		boneIndices0:			BLENDINDICES0;
#if (FUNC_SKIN==SKIN_8WT)
	float4		boneWeights1:			BLENDWEIGHT1;
	int4		boneIndices1:			BLENDINDICES1;
#endif
#endif
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float2		texCoord:				TEXCOORD0;
#if (FUNC_SHADOW_MASK==MASK_TEXCOORD1)
	float2		texCoordMask:			TEXCOORD1;
#elif (FUNC_SHADOW_MASK==MASK_TEXCOORD2)
	float2		dummy1:					TEXCOORD1;
	float2		texCoordMask:			TEXCOORD2;
#endif
#else
#if (FUNC_SHADOW_MASK==MASK_TEXCOORD1)
	float2		dummy0:					TEXCOORD0;
	float2		texCoordMask:			TEXCOORD1;
#elif (FUNC_SHADOW_MASK==MASK_TEXCOORD2)
	float2		dummy0:					TEXCOORD0;
	float2		dummy1:					TEXCOORD1;
	float2		texCoordMask:			TEXCOORD2;
#endif
#endif
};

struct VS_OUTPUT_MAP
{
	float4		position:				SV_POSITION;
	float4		wPosition:				TEXCOORD0;
	float3		wNormal:				TEXCOORD1;
	float4		vPosition:				TEXCOORD2;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float2		texCoord:				TEXCOORD3;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	float2		texCoordMask:			TEXCOORD4;
#endif
#else
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	float2		texCoordMask:			TEXCOORD3;
#endif
#endif
#ifdef MV_OUTPUT
	float4		mv_cur_clip:			TEXCOORD14;
	float4		mv_prev_clip:			TEXCOORD15;
#endif
};

struct PS_INPUT_MAP
{
	float4		wPosition:				TEXCOORD0;
	float3		wNormal:				TEXCOORD1;
	float4		vPosition:				TEXCOORD2;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float2		texCoord:				TEXCOORD3;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	float2		texCoordMask:			TEXCOORD4;
#endif
#else
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	float2		texCoordMask:			TEXCOORD3;
#endif
#endif
};

//-----------------------------------------------------------------------------
//!バーテックスシェーダ
//-----------------------------------------------------------------------------
VS_OUTPUT_MAP VS_ShadowMap(VS_INPUT_MAP I)
{
	VS_OUTPUT_MAP O;
	
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	O.texCoord = I.texCoord;
#endif

#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	O.texCoordMask = I.texCoordMask;
#endif

	float3x4 wmat;
#if	((FUNC_SKIN == SKIN_4WT) || (FUNC_SKIN == SKIN_4WT_64))
#if (FUNC_SKIN == SKIN_4WT)
	wmat = getWorldMatrix4wtFromTex(I.boneWeights0, I.boneIndices0);
#else
	wmat = getWorldMatrix4wtFromConstant(I.boneWeights0, I.boneIndices0);
#endif	
#elif (FUNC_SKIN == SKIN_8WT)
	wmat = getWorldMatrix8wtFromTex(I.boneWeights0, I.boneWeights1, I.boneIndices0, I.boneIndices1);
#elif (FUNC_SKIN == SKIN_1WT_64)
	wmat = getWorldMatrix1wtFromConstant(I.boneWeights0, I.boneIndices0);	
#else
	wmat = gXfWorld;
#endif


#if (FUNC_SKIN==SKIN_NONE)
	float3 wp = mul(wmat,float4(I.position.xyz,1));
#else
	float3 wp = mul(wmat,float4(decodePosition(I.position.xyz),1));
#endif
	float3 wn = mul(wmat,float4(I.normal,0));
	
	//アウトプット
	
	float4 vp = mul(float4(wp,1),gXfViewProj);
	O.position = vp;
	O.wPosition = float4(wp,-mul(float4(wp,1),gXfView).z);
	O.wNormal = normalize(wn);
	O.vPosition = vp;
#ifdef MV_OUTPUT
	O.mv_cur_clip = O.position;
#if (FUNC_SKIN == SKIN_4WT)
	O.mv_prev_clip = mvPrevClip(mul(getPrevWorldMatrix4wtFromTexMv(I.boneWeights0, I.boneIndices0), float4(decodePosition(I.position.xyz),1)));
#elif (FUNC_SKIN == SKIN_8WT)
	O.mv_prev_clip = mvPrevClip(mul(getPrevWorldMatrix8wtFromTexMv(I.boneWeights0, I.boneWeights1, I.boneIndices0, I.boneIndices1), float4(decodePosition(I.position.xyz),1)));
#else
	O.mv_prev_clip = mvPrevClip(mul(gXfPrevWorld, float4(wp,1)));
#endif
#endif
	
	return O;
}

//-----------------------------------------------------------------------------
//!ピクセルシェーダ
//-----------------------------------------------------------------------------
float4 PS_ShadowMapLSM(VS_OUTPUT_MAP I) : SV_Target
{
	float4 col;
	float dist = I.wPosition.w;
	if(dist < XfShadowMapRange.z){

		float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER==CASTER)
		float shade;
		shade = saturate(dot(wn,-XfShadowLightDir) * XfShadowBorderGradation);
#else
		if(dot(wn,XfShadowLightDir) < 0){
#endif
		col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
		float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap,I.texCoord).a;
#endif
		float alpha = 1;

		float3 slope_biased_pos  = I.wPosition.xyz - XfShadowLightDir * XfShadowSlopeDepthBias * dist / XfShadowMapRange.z;
		
		if(dist < XfShadowMapRange.x){
			float4 pos0 = mul(float4(slope_biased_pos,1),XfShadowProjectionMatrix0);
			pos0 /= pos0.w;
			alpha = PCF(XfShadowMapTexNear, XfSamplerShadowMapNear,pos0.xyz);
		}
		if((dist > XfShadowMapRange.x * 0.8f) && (dist < XfShadowMapRange.y)){
			float4 pos1 = mul(float4(slope_biased_pos,1),XfShadowProjectionMatrix1);
			pos1 /= pos1.w;
			float per = saturate((dist - XfShadowMapRange.x * 0.8f) * 5.0f / XfShadowMapRange.x);
			float a = PCF(XfShadowMapTexMiddle, XfSamplerShadowMapMiddle,pos1.xyz);
			alpha = lerp(alpha,a,per);
		}
		if(dist > XfShadowMapRange.y * 0.8f){
			float4 pos2 = mul(float4(slope_biased_pos,1),XfShadowProjectionMatrix2);
			pos2 /= pos2.w;
			float per = saturate((dist - XfShadowMapRange.y * 0.8f) * 5.0f / XfShadowMapRange.y);
			float a = PCF(XfShadowMapTexFar,XfSamplerShadowMapFar,pos2.xyz);
			alpha = lerp(alpha,a,per);
		}
		if(dist > XfShadowMapRange.z * 0.8f){
			float per = saturate((dist - XfShadowMapRange.z * 0.8f) * 5.0f / XfShadowMapRange.z);
			alpha = lerp(alpha,0,per);
		}
#if (FUNC_SHADOW_CASTER==CASTER)
		alpha = max(alpha,(1.0f - shade));
#endif
		alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
		alpha *= albedo_alpha;
#endif
		col.a *= alpha;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
		col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap,I.texCoordMask).r,XfShadowMaskPow);
#endif
#if (FUNC_SHADOW_CASTER==NOT_CASTER)
		}
		else{
			col = float4(0,0,0,0);
		}
#endif
	}
	else{
		col = float4(0,0,0,0);
	}
	
	return col;
}

//-----------------------------------------------------------------------------
float4 PS_ShadowMapSoft(VS_OUTPUT_MAP I) : SV_Target
{
	float4 col;

	float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER==CASTER)
	float shade;
	shade = saturate(dot(wn,-XfShadowLightDir) * XfShadowBorderGradation);
#else
	if(dot(wn,XfShadowLightDir) < 0){
#endif

	col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap,I.texCoord).a;
#endif
	float alpha = 1;

	float4 pos = mul(float4(I.wPosition.xyz,1),XfShadowProjectionMatrix0);
	pos /= pos.w;
	if(all(pos.xyz > 0) && all(pos.xyz < 1)){
		alpha = PCFSoft(XfShadowMapTexNear, XfSamplerShadowMapNear,pos.xyz);
#if (FUNC_SHADOW_CASTER==CASTER)
		alpha = max(alpha,(1.0f - shade));
#endif
	}
	else{
		alpha = 0;
	}

	alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	alpha *= albedo_alpha;
#endif
	col.a *= alpha;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap,I.texCoordMask).r,XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER==NOT_CASTER)
	}
	else{
		col = float4(0,0,0,0);
	}
#endif
	
	return col;
}

//-----------------------------------------------------------------------------
float4 PS_ShadowMapSpot(VS_OUTPUT_MAP I) : SV_Target
{
	float4 col;

	float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER==CASTER)
	float shade;
	shade = saturate(dot(wn,-XfShadowLightDir) * XfShadowBorderGradation);
#else
	if(dot(wn,XfShadowLightDir) < 0){
#endif

	col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap,I.texCoord).a;
#endif
	float alpha = 1;

	float4 pos = mul(float4(I.wPosition.xyz,1),XfShadowProjectionMatrix0);
	pos /= pos.w;
	if(all(pos.xyz > 0) && all(pos.xyz < 1)){
		alpha = PCF(XfShadowMapTexNear, XfSamplerShadowMapNear,pos.xyz);
		float3 light_dir = normalize(I.wPosition.xyz - XfShadowLightPos);
#if (FUNC_SHADOW_CASTER==CASTER)
		alpha = max(alpha,(1.0f - shade));
#endif
		
		// cone-sread
		float cos_dir = dot(light_dir,XfShadowLightDir);
		alpha *= saturate((cos_dir - XfShadowSpotLightParam.y) / (XfShadowSpotLightParam.x - XfShadowSpotLightParam.y));
		
		// distance decay
		float light_dist = distance(I.wPosition.xyz,XfShadowLightPos);
		alpha *= max(1.0f - max(light_dist - XfShadowSpotLightParam.z,0) / (XfShadowSpotLightParam.w - XfShadowSpotLightParam.z),0);
	}
	else{
		alpha = 0;
	}

	alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	alpha *= albedo_alpha;
#endif
	col.a *= alpha;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap,I.texCoordMask).r,XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER==NOT_CASTER)
	}
	else{
		col = float4(0,0,0,0);
	}
#endif
	
	return col;
}

//-----------------------------------------------------------------------------
float4 PS_ShadowMapSpotSoft(VS_OUTPUT_MAP I) : SV_Target
{
	float4 col;
	float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER==CASTER)
	float shade;
	shade = saturate(dot(wn,-XfShadowLightDir) * XfShadowBorderGradation);
#else
	if(dot(wn,XfShadowLightDir) < 0){
#endif

	col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap,I.texCoord).a;
#endif
	float alpha = 1;

	float4 pos = mul(float4(I.wPosition.xyz,1),XfShadowProjectionMatrix0);
	pos /= pos.w;
	if(all(pos.xyz > 0) && all(pos.xyz < 1)){
		alpha = PCFSoft(XfShadowMapTexNear, XfSamplerShadowMapNear,pos.xyz);
		float3 light_dir = normalize(I.wPosition.xyz - XfShadowLightPos);
#if (FUNC_SHADOW_CASTER==CASTER)
		alpha = max(alpha,(1.0f - shade));
#endif
		
		// cone-sread
		float cos_dir = dot(light_dir,XfShadowLightDir);
		alpha *= saturate((cos_dir - XfShadowSpotLightParam.y) / (XfShadowSpotLightParam.x - XfShadowSpotLightParam.y));
		
		// distance decay
		float light_dist = distance(I.wPosition.xyz,XfShadowLightPos);
		alpha *= max(1.0f - max(light_dist - XfShadowSpotLightParam.z,0) / (XfShadowSpotLightParam.w - XfShadowSpotLightParam.z),0);
	}
	else{
		alpha = 0;
	}

	alpha *= XfShadowTransparency;

#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
	alpha *= albedo_alpha;
#endif
	col.a *= alpha;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
	col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap,I.texCoordMask).r,XfShadowMaskPow);
#endif

#if (FUNC_SHADOW_CASTER==NOT_CASTER)
	}
	else{
		col = float4(0,0,0,0);
	}
#endif

	return col;
}

//-----------------------------------------------------------------------------
float4 PS_ShadowMapLSMLight(VS_OUTPUT_MAP I) : SV_Target
{
	float4 col;
	float dist = I.wPosition.w;
	if(dist < XfShadowMapRange.z){
		float3 wn = normalize(I.wNormal);
#if (FUNC_SHADOW_CASTER==CASTER)
		float shade;
		shade = saturate(dot(wn,-XfShadowLightDir) * XfShadowBorderGradation);
#else
		if(dot(wn,XfShadowLightDir) < 0){
#endif
		float alpha = 1;
		col = XfShadowColor;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
		float albedo_alpha = XfAlbedoMap.Sample(XfSamplerAlbedoMap,I.texCoord).a;
#endif

		float3 slope_biased_pos  = I.wPosition.xyz - XfShadowLightDir * XfShadowSlopeDepthBias * dist / XfShadowMapRange.z;
		
		if(dist < XfShadowMapRange.x){
			float4 pos0 = mul(float4(slope_biased_pos,1),XfShadowProjectionMatrix0);
			pos0 /= pos0.w;
			alpha = PCF(XfShadowMapTexNear, XfSamplerShadowMapNear,pos0.xyz);
		}
		if(dist > XfShadowMapRange.x * 0.8f){
			float per = 1.0f - saturate((dist - XfShadowMapRange.z * 0.8f) * 5.0f / XfShadowMapRange.z);
			alpha *= per;
		}
#if (FUNC_SHADOW_CASTER==CASTER)
		alpha = max(alpha,(1.0f - shade));
#endif
		alpha *= XfShadowTransparency;
#if (FUNC_SHADOW_ALBEDO_ALPHA==ALBEDO_ALPHA_ENABLE)
		alpha *= albedo_alpha;
#endif
		col.a *= alpha;
#if (FUNC_SHADOW_MASK!=MASK_DISABLE)
		col.a *= pow(XfShadowMap.Sample(XfSamplerShadowMap,I.texCoordMask).r,XfShadowMaskPow);
#endif
#if (FUNC_SHADOW_CASTER==NOT_CASTER)
		}
		else{
			col = float4(0,0,0,0);
		}
#endif
	}
	else{
		col = float4(0,0,0,0);
	}
	
	return col;
}

//=============================================================================
//!テクニック
//=============================================================================
technique11 tXfMaterialShadowReceiver
{
	pass P0
	{
		// CullMode		= CW;
		// ZEnable			= True;
		// ZFunc			= LessEqual;
		// AlphaTestEnable = False;
		// AlphaBlendEnable = True;
		// ZWriteEnable	= False;
		// SrcBlend		= SrcAlpha;
		// DestBlend		= InvSrcAlpha;
		// ColorWriteEnable  = RED | GREEN | BLUE;	
		VertexShader 	= compile vs_5_0 VS_ShadowMap();
		PixelShader 	= compile ps_5_0 PS_ShadowMapLSM();
	}

	pass P1
	{
		// CullMode		= CW;
		// ZEnable			= True;
		// ZFunc			= LessEqual;
		// AlphaTestEnable = False;
		// AlphaBlendEnable = True;
		// ZWriteEnable	= False;
		// SrcBlend		= SrcAlpha;
		// DestBlend		= InvSrcAlpha;
		// ColorWriteEnable  = RED | GREEN | BLUE;		
		VertexShader 	= compile vs_5_0 VS_ShadowMap();
		PixelShader 	= compile ps_5_0 PS_ShadowMapSoft();
	}

	pass P2
	{
		// CullMode		= CW;
		// ZEnable			= True;
		// ZFunc			= LessEqual;
		// AlphaTestEnable = False;
		// AlphaBlendEnable = True;
		// ZWriteEnable	= False;
		// SrcBlend		= SrcAlpha;
		// DestBlend		= InvSrcAlpha;
		// ColorWriteEnable  = RED | GREEN | BLUE;		
		VertexShader 	= compile vs_5_0 VS_ShadowMap();
		PixelShader 	= compile ps_5_0 PS_ShadowMapSpot();
	}

	pass P3
	{
		// CullMode		= CW;
		// ZEnable			= True;
		// ZFunc			= LessEqual;
		// AlphaTestEnable = False;
		// AlphaBlendEnable = True;
		// ZWriteEnable	= False;
		// SrcBlend		= SrcAlpha;
		// DestBlend		= InvSrcAlpha;
		// ColorWriteEnable  = RED | GREEN | BLUE;		
		VertexShader 	= compile vs_5_0 VS_ShadowMap();
		PixelShader 	= compile ps_5_0 PS_ShadowMapSpotSoft();
	}

	pass P4
	{
		// CullMode		= CW;
		// ZEnable			= True;
		// ZFunc			= LessEqual;
		// AlphaTestEnable = False;
		// AlphaBlendEnable = True;
		// ZWriteEnable	= False;
		// SrcBlend		= SrcAlpha;
		// DestBlend		= InvSrcAlpha;
		// ColorWriteEnable  = RED | GREEN | BLUE;	
		VertexShader 	= compile vs_5_0 VS_ShadowMap();
		PixelShader 	= compile ps_5_0 PS_ShadowMapLSMLight();
	}
}
