//=============================================================================
//!	@file		XfMaterial.fx
//! @brief		マテリアルパラメータ/ファンクション
//! @author     T.Ishida
//=============================================================================
#include "XfGlobal.fx"

#ifndef XF_MATERIAL_FX
#define XF_MATERIAL_FX

//=============================================================================
//! シェーダーパイプライン
//=============================================================================

//■FUNC_SKIN[スキニング]
#define SKIN_NONE	0			//!<スキニングなし
#define SKIN_4WT	1			//!<4ウェイトスキニング
#define SKIN_8WT	2			//!<8ウェイトスキニング
#define SKIN_1WT_64	3			//!<1ウェイトスキニング(64間接以下)
#define SKIN_4WT_64	4			//!<4ウェイトスキニング(64間接以下)

//=============================================================================
//! シェーダーパラメータ
//=============================================================================
#define MAX_LIGHT	4		//!< 最大動的光源数
#define MAX_JOINTMATRIX 64	//!<ワールド間接行列の最大数

const float		gXfLightNum = 1;			//!<ライト数

row_major const float3x4 gXfJointWorld[MAX_JOINTMATRIX];	//!<ワールド間接行列

//! 動的光源情報
/*
shared const float4		gXfLightColor[MAX_LIGHT];	//!<ライトの色(r,g,b,LightStart)
shared const float4		gXfLightPos  [MAX_LIGHT];	//!<ライトの座標(x,y,z,1/(LightEnd - LightStart))
shared const float4		gXfLightDir  [MAX_LIGHT];	//!<ライトの方向
shared const float4		gXfLightSpot [MAX_LIGHT];	//!<ライトの角度減衰{cos(外部コーン角/2), 1/(cos(内部コーン角/2)-cos(外部コーン角/2), フォールオフ=1.0, no_spot=1}//フォールオフ=0.0 ならスポット減衰無効→点光源になるはず?
/*/
const float4 gXfLightParam[MAX_LIGHT*4];
//*/

//! 球面調和ライティング
const float4		gXfSHcAr;
const float4		gXfSHcAg;
const float4		gXfSHcAb;
const float4		gXfSHcBr;
const float4		gXfSHcBg;
const float4		gXfSHcBb;
const float4		gXfSHcC;
const float4x4		gXfSHcSpec;
const float4		gXfSHcTransmit			= {2,2,2,0};//for translucency

//!<マトリクスマップのファクター
const float4   gXfMatrixMapFactor;

//! ディティールファクター
const float4  gXfDetailFactor = float4(0.7f,50.0f,1.0f,0);	//(x=ディティールマップ強度,y=ディティールマップ繰り返し数,z=法線マップ強度)

//! フレネルファクター
const float4	gXfFresnelFactor = {0.0f, 0.0f,16,1};	//(x=フレネル項,y=フレネルバイアス,z=スペキュラー指数,w=環境マップ強度)

//! 動的環境マップ
const float  gXfEnvMapFactor;		//(ミップマップバイアス)

//! パララックス
const float4 gXfParallaxFactor			= {0.015f, 0.015f, 1.0f, 0.0f};

//! ベースマップデコードスケール
const float4 gXfBaseMapScale = float4(1,1,1,1);

//! ライトマップ
const float3 gXfLightMapScale			= float3(1.0f,1.0f,1.0f);	//ライトマップスケール
const float3 gXfLightMapScale2			= float3(1.0f,1.0f,1.0f);	//ライトマップスケール2
const float  gXfLightMapLerps			= 0.0f;						//ライトマップブレンド値

//! シャドウマップ
const float  gXfShadowBias				= 0.0f;

//! ブレンドファクター
const float  gXfBlendFactor				= 1.0f;

//! フォグ
const bool	gXfFogEnable				= false;											//!< 線形フォグ有効/無効
const float4	gXfFogFactor				= float4(1000,10,1 / (30000-1000),1 / (100-10));	//!< フォグファクター
const float4	gXfFogColor					= float4(0.7,0.7,0.7, 1);							//!< フォグカラー

//! 量子化座標デコード値
const float3 gXfQuantPosScale;
const float3 gXfQuantPosOffset;

//! UVスクロール
const float2 gXfUVScroll = {0.0f, 0.0f};

//! トランスペアレンシーアンチエイリアスレベル
float gXfTransparencyAALevel = 1.0f;

//! 凍りつき用セクショニング
const float3 gXfSphericalSectioningCenter;				//!< セクショニング 球の中心（凍りつき用）
const float4 gXfSphericalSectioningRadius;				//!< セクショニング 球の半径、幅（凍りつき用）

//=============================================================================
//! テクスチャ
//=============================================================================
shared Texture2D		XfAlbedoMap;		// ベースマップ
shared Texture2D		XfAlbedoMap2;
shared Texture2D		XfNormalMap;		// 法線マップ
shared Texture2D		XfMaskMap;			// スペキュラーマスクマップ
shared Texture2D		XfLightMap;			// ライトマップ
shared Texture2D		XfLightMap2;		// ライトマップ(ブレンド用)
shared Texture2D		XfShadowMap;		// シャドウマスクマップ
shared Texture2D		XfShadowMap2;		// シャドウマスクマップ(ブレンド用)
shared Texture2D		XfAdditionalMap;	// 追加テクスチャ(マルチテクスチャ用)
shared TextureCube		XfEnvironmentMap;	// 環境マップ
shared Texture2D		XfScreenMap;		// スクリーンサイズのマップ(ガラス背景用)
shared Texture2D	    XfMatrixMap;		// マトリクスマップ
shared Texture2D	    XfPrevMatrixMap;	// 一フレーム前のマトリクスマップ

//=============================================================================
//! テクスチャサンプラー
//=============================================================================

//-----------------------------------------------------------------------------
//サンプラ
//-----------------------------------------------------------------------------
SamplerState XfSamplerAlbedoMap
{
	//Texture				= (XfAlbedoMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	MaxLOD				= 0;
	Filter				= ANISOTROPIC;
	MipLODBias			= 0.0f;
	MaxAnisotropy       = 3;
};

SamplerState XfSamplerAlbedoMap2
{
	//Texture				= (XfAlbedoMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	MaxLOD				= 0;
	Filter				= ANISOTROPIC;
	MipLODBias			= 0.0f;
	MaxAnisotropy       = 3;
};

SamplerState XfSamplerNormalMap
{
	//Texture				= (XfNormalMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	MaxLOD				= 0;
	Filter				= ANISOTROPIC;
	MipLODBias			= 0.0f;
	MaxAnisotropy       = 3;		
};

SamplerState XfSamplerMaskMap
{
	//Texture				= (XfMaskMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerLightMap
{
	//Texture				= (XfLightMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerLightMap2
{
	//Texture				= (XfLightMap2);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerShadowMap
{
	//Texture				= (XfShadowMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerShadowMap2
{
	//Texture				= (XfShadowMap2);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerAdditionalMap
{
	//Texture				= (XfAdditionalMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerDetailMap
{
	//Texture				= (XfAdditionalMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerEnvironmentMap
{
	//Texture				= (XfEnvironmentMap);
	AddressU			= Clamp;
	AddressV			= Clamp;
	AddressW			= Clamp;
	BorderColor			= float4(0,0,0,0);
	Filter 				= MIN_MAG_MIP_LINEAR;
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerScreenMap
{
	//Texture				= (XfScreenMap);
	AddressU			= Clamp;
	AddressV			= Clamp;
	AddressW			= Clamp;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT;  
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerMatrixMap
{
	//Texture				= (XfMatrixMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT; 
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

SamplerState XfSamplerPrevMatrixMap
{
	//Texture				= (XfPrevMatrixMap);
	AddressU			= Wrap;
	AddressV			= Wrap;
	AddressW			= Wrap;
	BorderColor			= float4(0,0,0,0);
	Filter				= MIN_MAG_MIP_POINT; 
	MaxAnisotropy		= 1;
	MaxLOD				= 0;
	MipLODBias			= 0.0f;
};

//=============================================================================
//! シェーダーファンクション
//=============================================================================

//-----------------------------------------------------------------------------
//!セクションのチェック（球）
//-----------------------------------------------------------------------------
float checkSphericalSectionFreezing(float3 pos)
{
	float dist   = distance(gXfSphericalSectioningCenter.xyz, pos);
	float radius = gXfSphericalSectioningRadius.x;
	float bandw  = gXfSphericalSectioningRadius.y;
	return saturate((dist - radius) / bandw);
}

//-----------------------------------------------------------------------------
//! 量子化座標のデコード
//-----------------------------------------------------------------------------
float3 decodePosition(in float3 pos)
{
	return pos * gXfQuantPosScale + gXfQuantPosOffset;
}

//-----------------------------------------------------------------------------
//!フレネル
//-----------------------------------------------------------------------------
float getFresnel(float3 normal, float3 eye)
{
	float fresnel = pow(1.0f - dot(normal, eye), 5.0f);
	return fresnel * gXfFresnelFactor.x + gXfFresnelFactor.y;
}

//-----------------------------------------------------------------------------
//!SH放射照度環境マップ
//-----------------------------------------------------------------------------
float3 getSHdiffuse(float4 vNormal)
{
	float3 x1 = {dot(gXfSHcAr, vNormal), dot(gXfSHcAg, vNormal), dot(gXfSHcAb, vNormal)};
	float4 vB = vNormal.xyzz * vNormal.yzzx;
	float3 x2 = {dot(gXfSHcBr, vB), dot(gXfSHcBg, vB), dot(gXfSHcBb, vB)};
	float  fC = vNormal.x * vNormal.x - vNormal.y * vNormal.y;
	float3 x3 = gXfSHcC.rgb * fC;

	return x1 + x2 + x3;
}


//-----------------------------------------------------------------------------
//!点光源の方向情報を取得
//-----------------------------------------------------------------------------
void getPointLightDirInfo(
	in	float3	wVertexPosition,//頂点位置
	in	float3	wLightPosition, //光源位置
	out	float3	dir,			//光源方向単位ベクトル
	out	float	distSquad,		//距離の二乗
	out	float	distReciprocal)	//距離の逆数
{
	dir				= wLightPosition - wVertexPosition;
	//距離の二乗
	distSquad		= dot(dir, dir);
	//距離の逆数
	distReciprocal	= rsqrt(distSquad);
	//方向
	dir				*= distReciprocal;
}

//-----------------------------------------------------------------------------
//!方向光源 スペキュラ取得
//-----------------------------------------------------------------------------
float getDirectionalLight_Specular(
	in float3 wNormal,
	in float3 wDirEye,
	in float3 wDirLight,
	in float  SpecularPow
	)
{
	float specular;//スペキュラ輝度

	float3 h = normalize(wDirLight - wDirEye);
	specular = pow(max(dot(wNormal, h), 0.000001f), SpecularPow);
	
	return specular;
}

//-----------------------------------------------------------------------------
//!方向光源 ディフューズ取得
//-----------------------------------------------------------------------------
float3 getDirectionalLight_Diffuse(
	in float3 wNormal, 
	in float3 wDirLight,
	in float3 ColorLight)
{
	return ColorLight * max(0, dot(wNormal, -wDirLight));
}

//-----------------------------------------------------------------------------
//!距離減衰取得
//-----------------------------------------------------------------------------
float getAttenuationDist(
	in float dist,			//光源までの距離
	in float2 attenuation)	//減衰開始距離、終了距離, no_infinit
{
	return 1.0 - min(max((dist - attenuation.x) * attenuation.y, 0), 1);
}

//-----------------------------------------------------------------------------
//!スポット光源 減衰取得
//-----------------------------------------------------------------------------
float getAttenuationCone(
	in float3	wLightDir,		//光源への方向
	in float3	wSpotDir,		//スポット光源の方向
	in float4	spotParams		//スポットパラメータ(cos(外部コーン角/2), 1/(cos(内部コーン角/2)-cos(外部コーン角/2), フォールオフ=1.0, no_spot=1)
)
{
	//コーン減衰
	float CosAlpha = dot(-wSpotDir, wLightDir);//cos(２ベクトル間の角度)
	float AngularAtten = max(spotParams.w, (CosAlpha - spotParams.x) * spotParams.y);
	//AngularAtten = min(1, pow(AngularAtten, spotParams.z));//フォールオフを使用する時
	AngularAtten = min(1, AngularAtten);
	return AngularAtten;
}

//-----------------------------------------------------------------------------
//!光源適用
//-----------------------------------------------------------------------------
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
	float3 dirLight;//点に対する光源への単位方向ベクトル
	float atten;	//減衰率

	float distSquad;	//光源への距離の２乗
	float distReciprocal;//光源への距離の逆数
	getPointLightDirInfo(wPosition, wLightPos, dirLight, distSquad, distReciprocal);
	float dist = distSquad * distReciprocal;//光源への距離

	//裏面ライティング抑制
	atten = max(dot(wNormal, dirLight), 0);

	//減衰
	atten *= getAttenuationDist(dist, LightAtten);

	//スポット減衰
	atten *= getAttenuationCone(dirLight, wLightDir, LightSpot);

	diffuse	= LightCol * atten;
	float s = getDirectionalLight_Specular(wNormal, wDirEye, dirLight, SpecularPow);
	specular= LightCol * s * atten;
	//specular=float3(0,0,0);
}

//-----------------------------------------------------------------------------
//エンベロープのテクスチャフェッチ
//-----------------------------------------------------------------------------
#ifdef _XBOX
float4 TextureFetchOffset(sampler2D ss, float2 uv,float2 offset)
{
	float4 result;
	float off_x = offset.x;
	float off_y = offset.y;
	asm{
		tfetch2D result,uv,ss,UseComputedLOD=false,UseRegisterLOD=false,OffsetX=off_x,OffsetY=off_y
	};

	return result;
}

float3x4 getMatrixFromTexture(sampler2D ss,float index,float _line)
{
	float3x4 mat;
	float2 uv = float2(index,_line);
	mat[0] = TextureFetchOffset(ss,uv,float2(0,0));
	mat[1] = TextureFetchOffset(ss,uv,float2(1,0));
	mat[2] = TextureFetchOffset(ss,uv,float2(2,0));
	
	return mat;
}
#else
float3x4 getMatrixFromTexture(Texture2D tex, SamplerState ss,float index,float _line)
{
	float3x4 mat;
	float4 uv0 = float4(index,_line,0,0);
	float4 uv1 = float4(index+gXfMatrixMapFactor.w,_line,0,0);
	float4 uv2 = float4(index+gXfMatrixMapFactor.w+gXfMatrixMapFactor.w,_line,0,0);
	
	mat[0] = tex.SampleLevel(ss, uv0, 0);
	mat[1] = tex.SampleLevel(ss, uv1, 0);
	mat[2] = tex.SampleLevel(ss, uv2, 0);
	
	return mat;
}
#endif

//-----------------------------------------------------------------------------
//! テクスチャからワールドマトリクスを取得(強制1ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix1wtFromTex(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	float4   ofs  = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;

	wmat = getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs.x,_line);
	
	return wmat;	
}

//-----------------------------------------------------------------------------
//! テクスチャからワールドマトリクスを取得(4ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix4wtFromTex(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	float4   ofs  = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;

	wmat  = mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs.x,_line),boneWeights0.x)
	      + mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs.y,_line),boneWeights0.y);

	if (boneWeights0.z > 0){

	wmat += mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs.z,_line),boneWeights0.z)
	     +  mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs.w,_line),boneWeights0.w);
		    
	}
	
	return wmat;	
}

//-----------------------------------------------------------------------------
//! テクスチャからワールドマトリクス取得(8ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix8wtFromTex(
	float4		boneWeights0:	BLENDWEIGHT0,
	float4		boneWeights1:	BLENDWEIGHT1,
	int4		boneIndices0:	BLENDINDICES0,
	int4		boneIndices1:	BLENDINDICES1)
{
	float3x4 wmat;
	float4   ofs0 = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float4   ofs1 = ((float4)boneIndices1 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;	
	float    _line = gXfMatrixMapFactor.y;
	
	wmat  = mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs0.x,_line),boneWeights0.x)
	      + mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs0.y,_line),boneWeights0.y)
	      + mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs0.z,_line),boneWeights0.z)
	      + mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs0.w,_line),boneWeights0.w);
	      
	if (boneWeights1.x > 0){
	
	wmat += mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs1.x,_line),boneWeights1.x)
		 +  mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs1.y,_line),boneWeights1.y)
		 +  mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs1.z,_line),boneWeights1.z)
		 +  mul(getMatrixFromTexture(XfMatrixMap, XfSamplerMatrixMap,ofs1.w,_line),boneWeights1.w);
			
	}
	
	return wmat;
}

//-----------------------------------------------------------------------------
//!コンスタントからワールドマトリクス取得(強制1ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix1wtFromConstant(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat = gXfJointWorld[boneIndices0.x];	
	return wmat;
}

//-----------------------------------------------------------------------------
//!コンスタントからワールドマトリクス取得(4ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix4wtFromConstant(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	wmat = mul(boneWeights0.x, gXfJointWorld[boneIndices0.x])
		 + mul(boneWeights0.y, gXfJointWorld[boneIndices0.y]);
		 
	if (boneWeights0.z > 0){
		 wmat += mul(boneWeights0.z, gXfJointWorld[boneIndices0.z])
		      +  mul(boneWeights0.w, gXfJointWorld[boneIndices0.w]);
	}
	
	return wmat;
}

//-----------------------------------------------------------------------------
//!コンスタントからワールドマトリクス取得(8ウェイト)
//-----------------------------------------------------------------------------
float3x4 getWorldMatrix8wtFromConstant(
	float4		boneWeights0:	BLENDWEIGHT0,
	float4		boneWeights1:	BLENDWEIGHT1,
	int4		boneIndices0:	BLENDINDICES0,
	int4		boneIndices1:	BLENDINDICES1)
{
	float3x4 wmat;
	wmat = mul(boneWeights0.x, gXfJointWorld[boneIndices0.x])
		+ mul(boneWeights0.y, gXfJointWorld[boneIndices0.y])
		+ mul(boneWeights0.z, gXfJointWorld[boneIndices0.z])
		+ mul(boneWeights0.w, gXfJointWorld[boneIndices0.w]);

	if (boneWeights1.x > 0){

	wmat+= mul(boneWeights1.x, gXfJointWorld[boneIndices1.x])
		+  mul(boneWeights1.y, gXfJointWorld[boneIndices1.y])
		+  mul(boneWeights1.z, gXfJointWorld[boneIndices1.z])
		+  mul(boneWeights1.w, gXfJointWorld[boneIndices1.w]);
	  }		
	
	return wmat;
}


//-----------------------------------------------------------------------------
//! テクスチャから一フレーム前のワールドマトリクスを取得(強制1ウェイト)
//-----------------------------------------------------------------------------
float3x4 getPrevWorldMatrix1wt(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	float4   ofs  = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;
	
	wmat = getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs.x,_line);
	
	return wmat;	
}

//-----------------------------------------------------------------------------
//! テクスチャから一フレーム前のワールドマトリクスを取得
//-----------------------------------------------------------------------------
float3x4 getPrevWorldMatrix4wt(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	float4   ofs  = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;
	
	wmat  = mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs.x,_line),boneWeights0.x)
	      + mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs.y,_line),boneWeights0.y);

#ifdef _XBOX		    
	if (boneWeights0.z > 0){
#endif	

	wmat  += mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs.z,_line),boneWeights0.z)
		  +  mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs.w,_line),boneWeights0.w);

#ifdef _XBOX		    		     
	}
#endif
	
	return wmat;	
}

//-----------------------------------------------------------------------------
//! テクスチャから一フレーム前のワールドマトリクス取得
//-----------------------------------------------------------------------------
float3x4 getPrevWorldMatrix8wt(
	float4		boneWeights0:	BLENDWEIGHT0,
	float4		boneWeights1:	BLENDWEIGHT1,
	int4		boneIndices0:	BLENDINDICES0,
	int4		boneIndices1:	BLENDINDICES1)
{

	float3x4 wmat;
	float4   ofs0 = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float4   ofs1 = ((float4)boneIndices1 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;	
	float    _line = gXfMatrixMapFactor.y;
	
	wmat  = mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs0.x,_line),boneWeights0.x)
	      + mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs0.y,_line),boneWeights0.y)
	      + mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs0.z,_line),boneWeights0.z)
	      + mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs0.w,_line),boneWeights0.w);
	      
	if (boneWeights1.x > 0){
	
	wmat += mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs1.x,_line),boneWeights1.x)
		 +  mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs1.y,_line),boneWeights1.y)
		 +  mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs1.z,_line),boneWeights1.z)
		 +  mul(getMatrixFromTexture(XfPrevMatrixMap, XfSamplerPrevMatrixMap,ofs1.w,_line),boneWeights1.w);
			
	}
	
	return wmat;
}

#ifdef MV_OUTPUT
//=============================================================================
// RenoDX motion vector additions. Everything here exists only when MV_OUTPUT is defined; without it this file compiles
// to the game's original bytecode.
//=============================================================================
// Previous-frame matrix map, bound by the addon at t2 (the game's own XfPrevMatrixMap is not used by material VS).
Texture2D<float4> XfPrevMatrixMapMv : register(t2);

// Same addressing as XfSamplerMatrixMap (point, Wrap), read with Load.
float4 loadPrevMatrixTexelMv(float u, float v)
{
	uint width, height;
	XfPrevMatrixMapMv.GetDimensions(width, height);
	int2 texel = int2(frac(float2(u, v)) * float2(width, height));
	return XfPrevMatrixMapMv.Load(int3(min(texel, int2(width - 1, height - 1)), 0));
}

// Same as getMatrixFromTexture, on the previous-frame map.
float3x4 getPrevMatrixFromTextureMv(float index, float _line)
{
	float3x4 mat;
	mat[0] = loadPrevMatrixTexelMv(index, _line);
	mat[1] = loadPrevMatrixTexelMv(index + gXfMatrixMapFactor.w, _line);
	mat[2] = loadPrevMatrixTexelMv(index + gXfMatrixMapFactor.w + gXfMatrixMapFactor.w, _line);
	return mat;
}

// Same weights and addressing as getWorldMatrix4wtFromTex.
float3x4 getPrevWorldMatrix4wtFromTexMv(
	float4		boneWeights0:	BLENDWEIGHT0,
	int4		boneIndices0:	BLENDINDICES0)
{
	float3x4 wmat;
	float4   ofs  = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;

	wmat  = mul(getPrevMatrixFromTextureMv(ofs.x,_line),boneWeights0.x)
	      + mul(getPrevMatrixFromTextureMv(ofs.y,_line),boneWeights0.y);

	if (boneWeights0.z > 0){

	wmat += mul(getPrevMatrixFromTextureMv(ofs.z,_line),boneWeights0.z)
	     +  mul(getPrevMatrixFromTextureMv(ofs.w,_line),boneWeights0.w);

	}

	return wmat;
}

// Same weights and addressing as getWorldMatrix8wtFromTex.
float3x4 getPrevWorldMatrix8wtFromTexMv(
	float4		boneWeights0:	BLENDWEIGHT0,
	float4		boneWeights1:	BLENDWEIGHT1,
	int4		boneIndices0:	BLENDINDICES0,
	int4		boneIndices1:	BLENDINDICES1)
{
	float3x4 wmat;
	float4   ofs0 = ((float4)boneIndices0 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float4   ofs1 = ((float4)boneIndices1 + gXfMatrixMapFactor.x) * gXfMatrixMapFactor.z;
	float    _line = gXfMatrixMapFactor.y;

	wmat  = mul(getPrevMatrixFromTextureMv(ofs0.x,_line),boneWeights0.x)
	      + mul(getPrevMatrixFromTextureMv(ofs0.y,_line),boneWeights0.y)
	      + mul(getPrevMatrixFromTextureMv(ofs0.z,_line),boneWeights0.z)
	      + mul(getPrevMatrixFromTextureMv(ofs0.w,_line),boneWeights0.w);

	if (boneWeights1.x > 0){

	wmat += mul(getPrevMatrixFromTextureMv(ofs1.x,_line),boneWeights1.x)
	     +  mul(getPrevMatrixFromTextureMv(ofs1.y,_line),boneWeights1.y)
	     +  mul(getPrevMatrixFromTextureMv(ofs1.z,_line),boneWeights1.z)
	     +  mul(getPrevMatrixFromTextureMv(ofs1.w,_line),boneWeights1.w);

	}

	return wmat;
}

// Clip position of a previous-frame world position: gXfPrevViewProj when gXfTestParam.z > 0.5, else gXfViewProj.
float4 mvPrevClip(float3 prevWorldPos)
{
	return mul(float4(prevWorldPos, 1), (gXfTestParam.z > 0.5f) ? gXfPrevViewProj : gXfViewProj);
}
#endif

#endif
