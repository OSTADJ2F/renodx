//=============================================================================
//シェーダコンパイル用パラメータ
//=============================================================================
const float4 XfShadowColor;
const float4 XfShadowColorCaster;
const float4 XfShadowColorNoCaster;
const float XfShadowMaskPow;
const float4x4 XfShadowProjectionMatrix0;
const float4x4 XfShadowProjectionMatrix1;
const float4x4 XfShadowProjectionMatrix2;
const float XfShadowDepthBias;
const float XfShadowObjDepthBias;
const float XfShadowSlopeDepthBias;
const float3 XfShadowLightDir;
const float3 XfShadowLightPos;
const float XfShadowPCFRadius;
const float3 XfShadowMapRange;
const float XfShadowTransparency = 1.0f;
const float XfShadowAlphaThreshold = 0.125f;
const int XfShadowType;
const float4 XfShadowSpotLightParam;
const float XfShadowBorderGradation;
const bool XfShadowMask;
Texture2D XfShadowMapTexNear;
Texture2D XfShadowMapTexMiddle;
Texture2D XfShadowMapTexFar;

SamplerState XfSamplerShadowMapNear
{
	//Texture				= (XfShadowMapTexNear);
	AddressU			= Clamp;
	AddressV			= Clamp;
	AddressW			= Clamp;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
	//SRGBTexture			= false;
};

SamplerState XfSamplerShadowMapMiddle
{
	//Texture				= (XfShadowMapTexMiddle);
	AddressU			= Clamp;
	AddressV			= Clamp;
	AddressW			= Clamp;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
	//SRGBTexture			= false;
};

SamplerState XfSamplerShadowMapFar
{
	//Texture				= (XfShadowMapTexFar);
	AddressU			= Clamp;
	AddressV			= Clamp;
	AddressW			= Clamp;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
	//SRGBTexture			= false;
};

//-----------------------------------------------------------------------------
//	サブルーチン
//-----------------------------------------------------------------------------
float PCF(Texture2D tex, SamplerState s,float3 center)
{
	float3 dmap_depth0;
	float3 dmap_depth1;
	float3 dmap_depth2;

	dmap_depth0.x = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;
	dmap_depth0.y = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;
	dmap_depth0.z = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;

	dmap_depth1.x = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;
	dmap_depth1.y = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;
	dmap_depth1.z = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;

	dmap_depth2.x = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;
	dmap_depth2.y = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;
	dmap_depth2.z = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;

	
	float4 percent = {0.25,0.25,0.25,0.25};
#ifdef _XBOX
	float4 occ0 = (1.0 - float4(dmap_depth0.x,dmap_depth0.y,dmap_depth1.x,dmap_depth1.y) < center.z) ? 1 : 0;
	float4 occ1 = (1.0 - float4(dmap_depth0.y,dmap_depth0.z,dmap_depth1.y,dmap_depth1.z) < center.z) ? 1 : 0;
	float4 occ2 = (1.0 - float4(dmap_depth1.x,dmap_depth1.y,dmap_depth2.x,dmap_depth2.y) < center.z) ? 1 : 0;
	float4 occ3 = (1.0 - float4(dmap_depth1.y,dmap_depth1.z,dmap_depth2.y,dmap_depth2.z) < center.z) ? 1 : 0;
#else
	float4 occ0 = (float4(dmap_depth0.x,dmap_depth0.y,dmap_depth1.x,dmap_depth1.y) < center.z) ? 1 : 0;
	float4 occ1 = (float4(dmap_depth0.y,dmap_depth0.z,dmap_depth1.y,dmap_depth1.z) < center.z) ? 1 : 0;
	float4 occ2 = (float4(dmap_depth1.x,dmap_depth1.y,dmap_depth2.x,dmap_depth2.y) < center.z) ? 1 : 0;
	float4 occ3 = (float4(dmap_depth1.y,dmap_depth1.z,dmap_depth2.y,dmap_depth2.z) < center.z) ? 1 : 0;
#endif
	float alpha0 = dot(occ0,percent);
	float alpha1 = dot(occ1,percent);
	float alpha2 = dot(occ2,percent);
	float alpha3 = dot(occ3,percent);

	float2 tex_frac = frac(center.xy / XfShadowPCFRadius);

	return lerp(lerp(alpha0,alpha1,tex_frac.x),lerp(alpha2,alpha3,tex_frac.x),tex_frac.y);
}

float PCFSoft(Texture2D tex, SamplerState s,float3 center)
{
	float4 dmap_depth0;
	float4 dmap_depth1;
	float4 dmap_depth2;
	float4 dmap_depth3;

	dmap_depth0.x = tex.Sample(s,float2(center.x - 2.0 * XfShadowPCFRadius,center.y - 2.0 * XfShadowPCFRadius)).r;
	dmap_depth0.y = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y - 2.0 * XfShadowPCFRadius)).r;
	dmap_depth0.z = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y - 2.0 * XfShadowPCFRadius)).r;
	dmap_depth0.w = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y - 2.0 * XfShadowPCFRadius)).r;

	dmap_depth1.x = tex.Sample(s,float2(center.x - 2.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;
	dmap_depth1.y = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;
	dmap_depth1.z = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;
	dmap_depth1.w = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y - 1.0 * XfShadowPCFRadius)).r;

	dmap_depth2.x = tex.Sample(s,float2(center.x - 2.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;
	dmap_depth2.y = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;
	dmap_depth2.z = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;
	dmap_depth2.w = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y + 0.0 * XfShadowPCFRadius)).r;

	dmap_depth3.x = tex.Sample(s,float2(center.x - 2.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;
	dmap_depth3.y = tex.Sample(s,float2(center.x - 1.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;
	dmap_depth3.z = tex.Sample(s,float2(center.x + 0.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;
	dmap_depth3.w = tex.Sample(s,float2(center.x + 1.0 * XfShadowPCFRadius,center.y + 1.0 * XfShadowPCFRadius)).r;

	
	float4 percent = {1.0 / 9.0,1.0 / 9.0,1.0 / 9.0,1.0 / 9.0};
#ifdef _XBOX
	float4 occ0 = (1.0 - dmap_depth0 < center.z) ? 1 : 0;
	float4 occ1 = (1.0 - dmap_depth1 < center.z) ? 1 : 0;
	float4 occ2 = (1.0 - dmap_depth2 < center.z) ? 1 : 0;
	float4 occ3 = (1.0 - dmap_depth3 < center.z) ? 1 : 0;
#else
	float4 occ0 = (dmap_depth0 < center.z) ? 1 : 0;
	float4 occ1 = (dmap_depth1 < center.z) ? 1 : 0;
	float4 occ2 = (dmap_depth2 < center.z) ? 1 : 0;
	float4 occ3 = (dmap_depth3 < center.z) ? 1 : 0;
#endif
	float alpha0 = dot(occ0.xyz,percent) + dot(occ1.xyz,percent) + dot(occ2.xyz,percent);
	float alpha1 = dot(occ0.yzw,percent) + dot(occ1.yzw,percent) + dot(occ2.yzw,percent);
	float alpha2 = dot(occ1.xyz,percent) + dot(occ2.xyz,percent) + dot(occ3.xyz,percent);
	float alpha3 = dot(occ1.yzw,percent) + dot(occ2.yzw,percent) + dot(occ3.yzw,percent);

	float2 tex_frac = frac(center.xy / XfShadowPCFRadius);

	return lerp(lerp(alpha0,alpha1,tex_frac.x),lerp(alpha2,alpha3,tex_frac.x),tex_frac.y);

}

