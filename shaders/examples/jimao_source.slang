// SourceSceneBridge/1. Original procedural material, wet-ground and PAC9 algorithms.
struct JimaoSourcePushConstants
{
    float4x4 viewProjection;
    float4x4 lightViewProjection;
    float4 eyeTime;
    float4 baseColor;
    float4 surface;
    float4 uvTransform;
    float4 wetParameters;
    float4 macroParameters;
    float4 mode;
    float4 state;
};
[[vk::push_constant]] JimaoSourcePushConstants gSource;
[[vk::binding(0,0)]] Texture2D<float4> texMap;
[[vk::binding(1,0)]] Texture2D<float4> texORM;
[[vk::binding(2,0)]] Texture2D<float4> texNormal;
[[vk::binding(3,0)]] Texture2D<float4> texExtra;
[[vk::binding(4,0)]] Texture2D<float4> shadowDepthRG16;
[[vk::binding(5,0)]] SamplerState repeatLinear;
struct JimaoSourceLighting {float4 values[16];};
struct JimaoSourceMaterial {float4 emissionEnvironment;float4 sampling[4];};
[[vk::binding(6,0)]] ConstantBuffer<JimaoSourceLighting> gLighting;
[[vk::binding(7,0)]] Texture2D<float4> environmentAtlas;
[[vk::binding(8,0)]] SamplerState clampLinear;
[[vk::binding(9,0)]] ConstantBuffer<JimaoSourceMaterial> gMaterial;
[[vk::binding(10,0)]] Texture2D<float4> interiorAtlas;
struct JimaoSourceReflection {
    float4x4 matrix;
    float4 settings;
    float4 dimensions;
};
[[vk::binding(11,0)]] Texture2D<float4> planarAtlas;
[[vk::binding(12,0)]] ConstantBuffer<JimaoSourceReflection> gReflection;
float4 sourceMip(Texture2D<float4> t,float2 uv,float4 info,int level){
float2 size=max(floor(info.xy/exp2(float(level))),1);float top=0;
for(int j=0;j<level;j++)top+=max(floor(info.y/exp2(float(j))),1)+2;
float2 coordinate=(float2(1,top+1)+uv*size)/float2(info.x+2,info.z);
return t.SampleLevel(clampLinear,coordinate,0);}
float4 sourceSampleLod(Texture2D<float4> t,int slot,float2 uv,float lod){
float4 info=gMaterial.sampling[slot];
if(info.z==0)return info.w>.5?t.SampleLevel(repeatLinear,uv,lod):t.SampleLevel(clampLinear,uv,lod);
lod=clamp(lod,0,floor(log2(max(info.x,info.y))));float2 wrapped=info.w>.5?frac(uv):saturate(uv);
int lo=int(floor(lod)),hi=min(lo+1,int(floor(log2(max(info.x,info.y)))));
return lerp(sourceMip(t,wrapped,info,lo),sourceMip(t,wrapped,info,hi),frac(lod));}
float4 sourceSample(Texture2D<float4> t,int slot,float2 uv){
float4 info=gMaterial.sampling[slot];
if(info.z==0)return info.w>.5?t.Sample(repeatLinear,uv):t.Sample(clampLinear,uv);
float2 dx=ddx(uv)*info.xy,dy=ddy(uv)*info.xy;
float lod=clamp(.5*log2(max(max(dot(dx,dx),dot(dy,dy)),1e-20)),0,floor(log2(max(info.x,info.y))));
float2 wrapped=info.w>.5?frac(uv):saturate(uv);int lo=int(floor(lod)),hi=min(lo+1,int(floor(log2(max(info.x,info.y)))));
return lerp(sourceMip(t,wrapped,info,lo),sourceMip(t,wrapped,info,hi),frac(lod));}
float4 texture2D(Texture2D<float4> t,float2 uv){return t.Sample(repeatLinear,uv);}
float4 environmentTexture(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
float4 textureLod(Texture2D<float4> t,float2 uv,float lod){return t.SampleLevel(repeatLinear,uv,lod);}
float sourceWidth(float v){return abs(ddx(v))+abs(ddy(v));}
float3 planarMipSample(float2 uv,int level){float2 size=max(floor(gReflection.dimensions.xy/exp2(float(level))),1);float top=0;
for(int j=0;j<level;j++)top+=max(floor(gReflection.dimensions.y/exp2(float(j))),1)+2;
float2 coordinate=float2(1+uv.x*size.x,top+1+(1-uv.y)*size.y)/gReflection.dimensions.zw;
return planarAtlas.SampleLevel(clampLinear,coordinate,0).rgb;}
float4 planarSample(float2 uv,float lod){int maxLevel=int(floor(log2(max(gReflection.dimensions.x,gReflection.dimensions.y))));float l=clamp(lod,0,float(maxLevel));int a=int(floor(l)),b=min(a+1,maxLevel);return float4(lerp(planarMipSample(uv,a),planarMipSample(uv,b),frac(l)),1);}
float2 sourceWidth(float2 v){return abs(ddx(v))+abs(ddy(v));}
float3 sourceWidth(float3 v){return abs(ddx(v))+abs(ddy(v));}
#define map texMap
#define roughnessMap texORM
#define normalMap texNormal
#define roughness gSource.surface.x
#define metalness gSource.surface.y
#define normalScale float2(gSource.state.z)
#define uSlWet gSource.state.x
#define uSlWetP gSource.wetParameters
#define uSlMacro gSource.macroParameters
#define uSlUv float3(1,1,gSource.mode.y)
#define uSlX float2(gSource.state.y,0)
#define uMask texMap
#define uMarks texORM
#define uDetail texNormal
#define uDetailN texExtra
#define uMaskRect gSource.uvTransform.xyz
#define uMarkRes gSource.uvTransform.w
#define uMaskRes gSource.state.z
#define uMarkRect gSource.macroParameters
#define uTime gSource.eyeTime.w
#define uWetG gSource.state.x
#define uRain gSource.state.y
#define uKind (gSource.mode.x-4)

#define CUBEUV_MAX_MIP 8.0
#define CUBEUV_TEXEL_WIDTH (1.0/768.0)
#define CUBEUV_TEXEL_HEIGHT (1.0/1024.0)

	#define cubeUV_minMipLevel 4.0
	#define cubeUV_minTileSize 16.0
	float getFace( float3 direction ) {
		float3 absDirection = abs( direction );
		float face = - 1.0;
		if ( absDirection.x > absDirection.z ) {
			if ( absDirection.x > absDirection.y )
				face = direction.x > 0.0 ? 0.0 : 3.0;
			else
				face = direction.y > 0.0 ? 1.0 : 4.0;
		} else {
			if ( absDirection.z > absDirection.y )
				face = direction.z > 0.0 ? 2.0 : 5.0;
			else
				face = direction.y > 0.0 ? 1.0 : 4.0;
		}
		return face;
	}
	float2 getUV( float3 direction, float face ) {
		float2 uv;
		if ( face == 0.0 ) {
			uv = float2( direction.z, direction.y ) / abs( direction.x );
		} else if ( face == 1.0 ) {
			uv = float2( - direction.x, - direction.z ) / abs( direction.y );
		} else if ( face == 2.0 ) {
			uv = float2( - direction.x, direction.y ) / abs( direction.z );
		} else if ( face == 3.0 ) {
			uv = float2( - direction.z, direction.y ) / abs( direction.x );
		} else if ( face == 4.0 ) {
			uv = float2( - direction.x, direction.z ) / abs( direction.y );
		} else {
			uv = float2( direction.x, direction.y ) / abs( direction.z );
		}
		return 0.5 * ( uv + 1.0 );
	}
	float3 bilinearCubeUV( Texture2D<float4> envMap, float3 direction, float mipInt ) {
		float face = getFace( direction );
		float filterInt = max( cubeUV_minMipLevel - mipInt, 0.0 );
		mipInt = max( mipInt, cubeUV_minMipLevel );
		float faceSize = exp2( mipInt );
		float2 uv = getUV( direction, face ) * ( faceSize - 2.0 ) + 1.0;
		if ( face > 2.0 ) {
			uv.y += faceSize;
			face -= 3.0;
		}
		uv.x += face * faceSize;
		uv.x += filterInt * 3.0 * cubeUV_minTileSize;
		uv.y += 4.0 * ( exp2( CUBEUV_MAX_MIP ) - faceSize );
		uv.x *= CUBEUV_TEXEL_WIDTH;
		uv.y *= CUBEUV_TEXEL_HEIGHT;
		return environmentTexture( envMap, uv ).rgb;
		
	}
	#define cubeUV_r0 1.0
	#define cubeUV_m0 - 2.0
	#define cubeUV_r1 0.8
	#define cubeUV_m1 - 1.0
	#define cubeUV_r4 0.4
	#define cubeUV_m4 2.0
	#define cubeUV_r5 0.305
	#define cubeUV_m5 3.0
	#define cubeUV_r6 0.21
	#define cubeUV_m6 4.0
	float roughnessToMip( float cubeRoughness ) {
		float mip = 0.0;
		if ( cubeRoughness >= cubeUV_r1 ) {
			mip = ( cubeUV_r0 - cubeRoughness ) * ( cubeUV_m1 - cubeUV_m0 ) / ( cubeUV_r0 - cubeUV_r1 ) + cubeUV_m0;
		} else if ( cubeRoughness >= cubeUV_r4 ) {
			mip = ( cubeUV_r1 - cubeRoughness ) * ( cubeUV_m4 - cubeUV_m1 ) / ( cubeUV_r1 - cubeUV_r4 ) + cubeUV_m1;
		} else if ( cubeRoughness >= cubeUV_r5 ) {
			mip = ( cubeUV_r4 - cubeRoughness ) * ( cubeUV_m5 - cubeUV_m4 ) / ( cubeUV_r4 - cubeUV_r5 ) + cubeUV_m4;
		} else if ( cubeRoughness >= cubeUV_r6 ) {
			mip = ( cubeUV_r5 - cubeRoughness ) * ( cubeUV_m6 - cubeUV_m5 ) / ( cubeUV_r5 - cubeUV_r6 ) + cubeUV_m5;
		} else {
			mip = - 2.0 * log2( 1.16 * cubeRoughness );		}
		return mip;
	}
	float4 textureCubeUV( Texture2D<float4> envMap, float3 sampleDir, float cubeRoughness ) {
		float mip = clamp( roughnessToMip( cubeRoughness ), cubeUV_m0, CUBEUV_MAX_MIP );
		float mipF = frac( mip );
		float mipInt = floor( mip );
		float3 color0 = bilinearCubeUV( envMap, sampleDir, mipInt );
		if ( mipF == 0.0 ) {
			return float4( color0, 1.0 );
		} else {
			float3 color1 = bilinearCubeUV( envMap, sampleDir, mipInt + 1.0 );
			return float4( lerp( color0, color1, mipF ), 1.0 );
		}
	}

#undef CUBEUV_MAX_MIP
#undef CUBEUV_TEXEL_WIDTH
#undef CUBEUV_TEXEL_HEIGHT
#define CUBEUV_MAX_MIP 7.0
#define CUBEUV_TEXEL_WIDTH (1.0/384.0)
#define CUBEUV_TEXEL_HEIGHT (1.0/512.0)

	#define cubeUV_minMipLevel 4.0
	#define cubeUV_minTileSize 16.0
	float interior_getFace( float3 direction ) {
		float3 absDirection = abs( direction );
		float face = - 1.0;
		if ( absDirection.x > absDirection.z ) {
			if ( absDirection.x > absDirection.y )
				face = direction.x > 0.0 ? 0.0 : 3.0;
			else
				face = direction.y > 0.0 ? 1.0 : 4.0;
		} else {
			if ( absDirection.z > absDirection.y )
				face = direction.z > 0.0 ? 2.0 : 5.0;
			else
				face = direction.y > 0.0 ? 1.0 : 4.0;
		}
		return face;
	}
	float2 interior_getUV( float3 direction, float face ) {
		float2 uv;
		if ( face == 0.0 ) {
			uv = float2( direction.z, direction.y ) / abs( direction.x );
		} else if ( face == 1.0 ) {
			uv = float2( - direction.x, - direction.z ) / abs( direction.y );
		} else if ( face == 2.0 ) {
			uv = float2( - direction.x, direction.y ) / abs( direction.z );
		} else if ( face == 3.0 ) {
			uv = float2( - direction.z, direction.y ) / abs( direction.x );
		} else if ( face == 4.0 ) {
			uv = float2( - direction.x, direction.z ) / abs( direction.y );
		} else {
			uv = float2( direction.x, direction.y ) / abs( direction.z );
		}
		return 0.5 * ( uv + 1.0 );
	}
	float3 interior_bilinearCubeUV( Texture2D<float4> envMap, float3 direction, float mipInt ) {
		float face = interior_getFace( direction );
		float filterInt = max( cubeUV_minMipLevel - mipInt, 0.0 );
		mipInt = max( mipInt, cubeUV_minMipLevel );
		float faceSize = exp2( mipInt );
		float2 uv = interior_getUV( direction, face ) * ( faceSize - 2.0 ) + 1.0;
		if ( face > 2.0 ) {
			uv.y += faceSize;
			face -= 3.0;
		}
		uv.x += face * faceSize;
		uv.x += filterInt * 3.0 * cubeUV_minTileSize;
		uv.y += 4.0 * ( exp2( CUBEUV_MAX_MIP ) - faceSize );
		uv.x *= CUBEUV_TEXEL_WIDTH;
		uv.y *= CUBEUV_TEXEL_HEIGHT;
		return environmentTexture( envMap, uv ).rgb;
		
	}
	#define cubeUV_r0 1.0
	#define cubeUV_m0 - 2.0
	#define cubeUV_r1 0.8
	#define cubeUV_m1 - 1.0
	#define cubeUV_r4 0.4
	#define cubeUV_m4 2.0
	#define cubeUV_r5 0.305
	#define cubeUV_m5 3.0
	#define cubeUV_r6 0.21
	#define cubeUV_m6 4.0
	float interior_roughnessToMip( float cubeRoughness ) {
		float mip = 0.0;
		if ( cubeRoughness >= cubeUV_r1 ) {
			mip = ( cubeUV_r0 - cubeRoughness ) * ( cubeUV_m1 - cubeUV_m0 ) / ( cubeUV_r0 - cubeUV_r1 ) + cubeUV_m0;
		} else if ( cubeRoughness >= cubeUV_r4 ) {
			mip = ( cubeUV_r1 - cubeRoughness ) * ( cubeUV_m4 - cubeUV_m1 ) / ( cubeUV_r1 - cubeUV_r4 ) + cubeUV_m1;
		} else if ( cubeRoughness >= cubeUV_r5 ) {
			mip = ( cubeUV_r4 - cubeRoughness ) * ( cubeUV_m5 - cubeUV_m4 ) / ( cubeUV_r4 - cubeUV_r5 ) + cubeUV_m4;
		} else if ( cubeRoughness >= cubeUV_r6 ) {
			mip = ( cubeUV_r5 - cubeRoughness ) * ( cubeUV_m6 - cubeUV_m5 ) / ( cubeUV_r5 - cubeUV_r6 ) + cubeUV_m5;
		} else {
			mip = - 2.0 * log2( 1.16 * cubeRoughness );		}
		return mip;
	}
	float4 interior_textureCubeUV( Texture2D<float4> envMap, float3 sampleDir, float cubeRoughness ) {
		float mip = clamp( interior_roughnessToMip( cubeRoughness ), cubeUV_m0, CUBEUV_MAX_MIP );
		float mipF = frac( mip );
		float mipInt = floor( mip );
		float3 color0 = interior_bilinearCubeUV( envMap, sampleDir, mipInt );
		if ( mipF == 0.0 ) {
			return float4( color0, 1.0 );
		} else {
			float3 color1 = interior_bilinearCubeUV( envMap, sampleDir, mipInt + 1.0 );
			return float4( lerp( color0, color1, mipF ), 1.0 );
		}
	}
float sourceShadowDepth(float2 uv){uint w,h;shadowDepthRG16.GetDimensions(w,h);int2 p=clamp(int2(float2(uv.x,1-uv.y)*float2(w,h)),int2(0),int2(w-1,h-1));float2 d=shadowDepthRG16.Load(int3(p,0)).rg;return (d.x*65280+d.y*255)/65535;}
float slIGN( float2 p ) { return frac( 52.9829189 * frac( dot( p, float2( 0.06711056, 0.00583715 ) ) ) ); }
	float2 slVogel( int i, int n, float phi ) {
		float r = sqrt( ( float( i ) + 0.5 ) / float( n ) );
		float th = float( i ) * 2.39996323 + phi;
		return r * float2( cos( th ), sin( th ) );
	}
	float getShadow( Texture2D<float4> shadowMap, float2 shadowMapSize, float shadowIntensity, float shadowBias, float shadowRadius, float4 shadowCoord, float2 fragmentCoord ) {
		shadowCoord.xyz /= shadowCoord.w;
		float3 sc = shadowCoord.xyz;
		float3 dx = ddx( sc ), dy = ddy( sc );
		bool inFrustum = sc.x >= 0.0 && sc.x <= 1.0 && sc.y >= 0.0 && sc.y <= 1.0;
		if ( ! ( inFrustum && sc.z <= 1.0 ) ) return 1.0;
		// receiver plane depth bias: depth gradient of the receiver in shadow-map uv space
		float det = dx.x * dy.y - dx.y * dy.x;
		float2 dz = float2( 0.0 );
		if ( abs( det ) > 1e-12 ) dz = float2( dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z ) / det;
		float2 texel = 1.0 / shadowMapSize;
		float maxSlope = 0.0030 / max( texel.x, texel.y );      // never bias more than ~0.6 m per kernel
		dz = clamp( dz, float2( - maxSlope ), float2( maxSlope ) );
		float zr = sc.z + shadowBias - ( abs( dz.x ) * texel.x + abs( dz.y ) * texel.y ) * 0.35;
		float phi = slIGN( fragmentCoord ) * 6.2831853;
		// --- blocker search ---
		float2 searchR = ( 0.55 * shadowRadius ) / gLighting.values[0].xy;     // metres -> uv
		float blk = 0.0, nb = 0.0;
		for ( int i = 0; i < 8; i ++ ) {
			float2 o = slVogel( i, 8, phi ) * searchR;
			float d = sourceShadowDepth(sc.xy+o);
			float z = zr + dot( o, dz );
			if ( d < z ) { blk += d; nb += 1.0; }
		}
		if ( nb < 0.5 ) return 1.0;
		float avg = blk / nb;
		// --- penumbra: grows with blocker distance (sun half-angle scaled up for look) ---
		float distM = max( zr - avg, 0.0 ) * gLighting.values[0].z;
		float penM = clamp( distM * 0.022 * shadowRadius, 0.012 * shadowRadius, 0.60 * shadowRadius );
		float2 filtR = max( float2( penM ) / gLighting.values[0].xy, texel * 1.25 );
		float lit = 0.0;
		for ( int i = 0; i < int(gLighting.values[0].w); i ++ ) {
			float2 o = slVogel( i, int(gLighting.values[0].w), phi + 1.7 ) * filtR;
			float d = sourceShadowDepth(sc.xy+o);
			lit += step( zr + dot( o, dz ), d );
		}
		lit /= gLighting.values[0].w;
		// fade to lit at the very edge of the map so the frustum border never shows
		float2 e = min( sc.xy, 1.0 - sc.xy );
		lit = lerp( 1.0, lit, smoothstep( 0.0, 0.02, min( e.x, e.y ) ) );
		return lerp( 1.0, lit, shadowIntensity );
	}

	
struct VertexInput {
 float3 position:TEXCOORD0;float3 normal:TEXCOORD1;float2 uv:TEXCOORD2;float4 color:TEXCOORD3;
 float3 localPosition:TEXCOORD4;float3 localNormal:TEXCOORD5;float3 axisX:TEXCOORD6;float3 axisY:TEXCOORD7;
};
struct VertexOutput {
 float4 position:SV_Position;float3 world:TEXCOORD0;float3 normal:TEXCOORD1;float2 uv:TEXCOORD2;float4 color:COLOR0;
 float3 localPosition:TEXCOORD3;float3 localNormal:TEXCOORD4;float3 axisX:TEXCOORD5;float3 axisY:TEXCOORD6;
 float4 lightPosition:TEXCOORD7;
 float seaAmplitude:TEXCOORD8;
};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){
 VertexOutput o;float3 sdisp=0;float3 swp=i.position;
 float seaAmplitude=1-smoothstep(50.0,220.0,distance(swp.xz,float2(30,0)));
 if(abs(gSource.mode.x-3)<.1){  { float ph = 0.66139 * dot(float2(-0.92069, 0.39029), swp.xz) - 2.54720 * uTime; sdisp.y += 0.06000 * sin(ph); sdisp.xz += float2(-0.92069, 0.39029) * (0.03600 * cos(ph)); }
  { float ph = 1.10231 * dot(float2(-0.75071, -0.66063), swp.xz) - 3.28842 * uTime; sdisp.y += 0.04000 * sin(ph); sdisp.xz += float2(-0.75071, -0.66063) * (0.02400 * cos(ph)); }
  { float ph = 1.90400 * dot(float2(-0.99273, 0.12033), swp.xz) - 4.32183 * uTime; sdisp.y += 0.02600 * sin(ph); sdisp.xz += float2(-0.99273, 0.12033) * (0.01560 * cos(ph)); }
  { float ph = 3.14159 * dot(float2(-0.49828, 0.86701), swp.xz) - 5.55149 * uTime; sdisp.y += 0.01600 * sin(ph); sdisp.xz += float2(-0.49828, 0.86701) * (0.00960 * cos(ph)); }}
 float3 world=i.position+sdisp*seaAmplitude;o.seaAmplitude=seaAmplitude;
 o.position=mul(gSource.viewProjection,float4(world,1));o.world=swp;o.normal=i.normal;o.uv=i.uv;o.color=i.color;
 o.localPosition=i.localPosition;o.localNormal=i.localNormal;o.axisX=i.axisX;o.axisY=i.axisY;
 o.lightPosition=mul(gSource.lightViewProjection,float4(world+i.normal*.02,1));return o;
}
struct SourceAlgorithm {
float3 vSlPos,vSlONrm,vSlAx,vSlAy,vNormal,vViewPosition,vGWorld,cameraPosition,vObjP,vWNrm,vONrm;
float2 vMapUv;float4 gl_FragCoord;bool gl_FrontFacing;float faceDirection;
float3 diffuse,normal;float4 diffuseColor;float3x3 tbn;float roughnessFactor,metalnessFactor;
float gRough;float2 gNxz;float gPuddle,gWet,gFilm,gSoak,gOcc,gSDist,gSpark,vSAmp;

  
float3 slTw; float2 slUx; float2 slUy; float2 slUz;
float4 slTri(Texture2D<float4> t,int slot){ return sourceSample(t,slot, slUx) * slTw.x + sourceSample(t,slot, slUy) * slTw.y + sourceSample(t,slot, slUz) * slTw.z; }

float4 slORM; float2 slUv; float slWetK = 0.0; float slUp = 0.0; float slMac = 0.5; float slMac2 = 0.5; float slBead = 0.0;
float slH(float3 p){ p = frac(p * 0.3183099 + float3(0.71, 0.113, 0.419)); p *= 17.0; return frac(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float slN3(float3 x){
  float3 i = floor(x), f = frac(x); f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(lerp(slH(i), slH(i + float3(1.0, 0.0, 0.0)), f.x), lerp(slH(i + float3(0.0, 1.0, 0.0)), slH(i + float3(1.0, 1.0, 0.0)), f.x), f.y),
             lerp(lerp(slH(i + float3(0.0, 0.0, 1.0)), slH(i + float3(1.0, 0.0, 1.0)), f.x), lerp(slH(i + float3(0.0, 1.0, 1.0)), slH(i + float3(1.0, 1.0, 1.0)), f.x), f.y), f.z);
}




   


float3 gHash3(float2 p){ float3 q = frac(float3(p.xyx) * float3(.1031, .1030, .0973)); q += dot(q, q.yzx + 33.33); return frac((q.xxy + q.yzz) * q.zyx); }
float gH1(float2 p){ float3 q = frac(float3(p.xyx) * .1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }
float gVN(float2 p){ float2 i = floor(p), f = frac(p); f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(gH1(i), gH1(i + float2(1.0, 0.0)), f.x), lerp(gH1(i + float2(0.0, 1.0)), gH1(i + float2(1.0, 1.0)), f.x), f.y); }
// 4-tap B-spline bicubic of the base level: no texel edge of a data map can ever show, however close the camera is
float4 gBicubic(Texture2D<float4> t,int slot, float2 uv, float res){
  float2 p = uv * res - 0.5; float2 i = floor(p); float2 f = p - i; float2 f2 = f * f, f3 = f2 * f;
  float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0, w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
  float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0, w3 = f3 / 6.0;
  float2 g0 = w0 + w1, g1 = w2 + w3;
  float2 h0 = (i + w1 / g0 - 0.5) / res, h1 = (i + w3 / g1 + 1.5) / res;
  return (sourceSampleLod(t,slot, float2(h0.x, h0.y), 0.0) * g0.x + sourceSampleLod(t,slot, float2(h1.x, h0.y), 0.0) * g1.x) * g0.y
       + (sourceSampleLod(t,slot, float2(h0.x, h1.y), 0.0) * g0.x + sourceSampleLod(t,slot, float2(h1.x, h1.y), 0.0) * g1.x) * g1.y;
}
// one sparse layer of rain rings: every cell gets a new drop (position, size, strength) each cycle, thin soft crest
// that fades as it expands. Returns a slope (xz) contribution.
float2 gRipple(float2 p, float t, float cell, float seed){
  float2 q = p / cell + seed * 17.3; float2 id = floor(q); float2 f = frac(q);
  float3 h0 = gHash3(id + seed);
  float tt = t * (0.5 + 0.55 * h0.x) + h0.y * 9.0;
  float cyc = floor(tt), life = frac(tt);
  float3 h = gHash3(id + seed + cyc * 7.31);
  float3 hc = gHash3(id.yx + cyc * 3.71 + seed * 5.0);
  float on = step(h.z, 0.16 + 0.5 * uRain);
  float rmax = lerp(0.1, 0.36, h.x * h.x);
  float2 c = lerp(float2(rmax + 0.05), float2(0.95 - rmax), hc.xy);
  float2 dv = (f - c) * cell; float d = length(dv);
  float r = life * rmax * cell;
  float w = 0.005 + 0.02 * life;
  float x = (d - r) / w;
  float ring = x * exp(-x * x) * 2.3;
  float amp = 1.0 - life; amp = amp * amp * on * lerp(0.3, 1.0, h.y) * smoothstep(0.0, 0.06, life);
  return (dv / max(d, 1e-4)) * ring * amp;
}


    
float dh3(float3 p){ return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453); }
float dn3(float3 p){ float3 i = floor(p), f = frac(p); f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(lerp(dh3(i), dh3(i + float3(1,0,0)), f.x), lerp(dh3(i + float3(0,1,0)), dh3(i + float3(1,1,0)), f.x), f.y),
             lerp(lerp(dh3(i + float3(0,0,1)), dh3(i + float3(1,0,1)), f.x), lerp(dh3(i + float3(0,1,1)), dh3(i + float3(1,1,1)), f.x), f.y), f.z); }
float2 dh2(float2 p){ return frac(sin(float2(dot(p, float2(127.1, 311.7)), dot(p, float2(269.5, 183.3)))) * 43758.5453); }
float2 dDrops(float2 uv, float cell, float seed){ float2 g = uv / cell, i = floor(g), f = frac(g); float best = 0.0;
  for (int a = -1; a <= 1; a++) for (int b = -1; b <= 1; b++) { float2 o = float2(float(a), float(b)); float2 r = dh2(i + o + seed);
    float keep = step(0.70, frac(r.x * 7.31 + r.y * 3.17)); float2 c = o + 0.2 + 0.6 * r; float rad = (0.16 + 0.22 * frac(r.x * 13.7)) * keep;
    float d = length(f - c); best = max(best, sqrt(max(rad * rad - d * d, 0.0))); }
  return float2(best * cell, step(1e-6, best)); }
float3 dBump(float3 N, float h){ float3 dpdx = ddx(vGWorld), dpdy = ddy(vGWorld); float dhx = ddx(h), dhy = ddy(h);
  float3 r1 = cross(dpdy, N), r2 = cross(N, dpdx); float det = dot(dpdx, r1); float3 g = sign(det) * (dhx * r1 + dhy * r2);
  return normalize(abs(det) * N - g); }

[mutating] void materialSurface(){float4 sampledDiffuseColor;float3 slVN;

if(gSource.mode.y > 0) {
  { float3 slOn = normalize(vSlONrm); float3 slW3 = pow(abs(slOn), float3(6.0)); slTw = slW3 / (slW3.x + slW3.y + slW3.z);
    float3 slQ = vSlPos * uSlUv.z; slUx = slQ.zy; slUy = slQ.xz; slUz = slQ.xy; }
  sampledDiffuseColor = slTri(map,0);
  slORM = slTri(roughnessMap,1);
} else {
  slUv = vMapUv * uSlUv.xy;
  sampledDiffuseColor = sourceSample(map,0, slUv);
  slORM = sourceSample(roughnessMap,1, slUv);
}
if(gSource.mode.w > .5) {
  {
if(false) {
      slVN = normalize(cross(ddx(vViewPosition), ddy(vViewPosition)));
} else {
      slVN = normalize(vNormal);
if(true) {
        slVN *= gl_FrontFacing ? 1.0 : -1.0;
}
}
    float3 slWN = slVN;
    float3 slMp = vSlPos * uSlMacro.z;
    slMac = slN3(slMp); slMac2 = slN3(slMp * 3.7 + 11.3);
    float slM = slMac * 0.65 + slMac2 * 0.35 - 0.5;
    sampledDiffuseColor.rgb *= 1.0 + uSlMacro.x * slM * 2.0;
    float slGr = smoothstep(0.5, 0.85, slMac * 0.6 + slMac2 * 0.4 + (1.0 - slORM.r) * 0.3) * uSlMacro.w;
    sampledDiffuseColor.rgb *= 1.0 - slGr * 0.35;
if(int(gSource.mode.z)==1) {
      sampledDiffuseColor.a *= 1.0 - slGr * 0.2;
}
    // rain wetness: strongest on up-facing faces, streaky on verticals, none underneath
    slUp = smoothstep(0.15, 0.85, slWN.y);
    float slExpo = smoothstep(-0.4, -0.05, slWN.y);
    float slStreak = 0.0;
if(!(gSource.mode.y > 0)) {
      float slSc = vSlPos.x + vSlPos.z;
      slStreak = slN3(float3(slSc * 9.0, vSlPos.y * 0.55, slSc * 0.7 + 3.0)) * slN3(float3(slSc * 29.0, vSlPos.y * 1.1, 7.0));
      slStreak = smoothstep(0.12, 0.42, slStreak) * smoothstep(0.3, 0.7, slN3(float3(slSc * 1.1, vSlPos.y * 0.25, 1.7)));
}
    float slW = uSlWet * uSlX.x * slExpo;
    slWetK = slW * lerp(uSlWetP.z * (0.55 + 0.9 * slStreak), 0.75 + 0.5 * slMac, slUp);
if(!(gSource.mode.y > 0)) {
      { float slLow = smoothstep(0.5, 0.0, vSlPos.y) * (1.0 - slUp) * slExpo;        // damp, splashed band where things meet the ground
        slWetK += slW * slLow * 0.6;
        float slLg = 1.0 - slLow * min(uSlMacro.w, 0.5) * 0.45;
        sampledDiffuseColor.rgb *= slLg;
if(int(gSource.mode.z)==1) {
          sampledDiffuseColor.a *= slLg;
}
      }
}
    slWetK = clamp(slWetK, 0.0, 1.0);
    float slBf = clamp(1.0 - length(sourceWidth(vSlPos)) * 120.0, 0.0, 1.0);
    if (uSlWetP.w > 0.0 && slBf > 0.0) {
      float slB = slN3(vSlPos * 170.0) * 0.6 + slN3(vSlPos * 410.0 + 5.0) * 0.4;
      slBead = smoothstep(0.6, 0.68, slB) * uSlWetP.w * slW * slBf * (0.4 + 0.6 * slUp + 0.5 * slStreak);
    }
  }
}
if(int(gSource.mode.z)==1) {
  diffuseColor.rgb = sampledDiffuseColor.rgb + diffuse * sampledDiffuseColor.a;
} else if(int(gSource.mode.z)==2) {
  { float slL = clamp(dot(sampledDiffuseColor.rgb, float3(0.3333)) / 0.19, 0.55, 1.35);
    diffuseColor.rgb = lerp(sampledDiffuseColor.rgb, diffuse * slL, sampledDiffuseColor.a * 0.96); }
} else if(int(gSource.mode.z)==3) {
  diffuseColor *= sampledDiffuseColor;
} else {
  diffuseColor.rgb *= sampledDiffuseColor.rgb;
}
if(gSource.mode.w > .5) {
  { float slLum = dot(diffuseColor.rgb, float3(0.299, 0.587, 0.114));
    diffuseColor.rgb = lerp(float3(slLum), diffuseColor.rgb, 1.0 + 0.25 * slWetK * uSlWetP.x * 2.0);
    diffuseColor.rgb *= 1.0 - uSlWetP.x * slWetK; }
}
if(gSource.surface.z > 0) {
  // alpha-tested wire mesh that survives distance: wires stay ~1 px wide through the mips (lowered threshold),
  // then dissolve into a stable ~1/3-coverage dither veil once the diamonds themselves are sub-pixel.
  { float2 slFw = sourceWidth(slUv) * 512.0; float slLod = log2(max(max(slFw.x, slFw.y), 1e-4));
    float slThC = 0.5 * exp2(-clamp(slLod - 1.0, 0.0, 4.0));
    float slIgn = frac(52.9829189 * frac(dot(gl_FragCoord.xy, float2(0.06711056, 0.00583715))));
    float slTh = lerp(slThC, 0.05 + slIgn * 0.80, smoothstep(3.5, 5.5, slLod));
    diffuseColor.a = sampledDiffuseColor.a > slTh ? 1.0 : 0.0;
    // sub-pixel wires: the surviving fragments stand in for a much thinner wire, so dim them (no white sheets in the sun)
    diffuseColor.rgb *= lerp(1.0, 0.45, smoothstep(1.5, 4.5, slLod)); }
}

roughnessFactor = roughness * slORM.g;
if(gSource.mode.w > .5) {
  roughnessFactor += uSlMacro.y * ((slMac2 - 0.5) * 1.4 + (slMac - 0.5) * 0.8);
  roughnessFactor = lerp(roughnessFactor, roughnessFactor * uSlWetP.y, slWetK);
  roughnessFactor = lerp(roughnessFactor, 0.05, slBead);
}
if(gSource.mode.y<=0) {
  { float slNl = length(sourceSample(normalMap,2, slUv).xyz * 2.0 - 1.0);
    roughnessFactor = sqrt(roughnessFactor * roughnessFactor + clamp(1.0 - slNl, 0.0, 1.0) * 0.6); }
}
roughnessFactor = clamp(roughnessFactor, 0.045, 1.0);

metalnessFactor = metalness * slORM.b;


if(gSource.mode.y > 0) {
  { float3 slOn = normalize(vSlONrm);
    float3 slTx = sourceSample(normalMap,2, slUx).xyz * 2.0 - 1.0, slTy = sourceSample(normalMap,2, slUy).xyz * 2.0 - 1.0, slTz = sourceSample(normalMap,2, slUz).xyz * 2.0 - 1.0;
    slTx.xy *= normalScale; slTy.xy *= normalScale; slTz.xy *= normalScale;
    slTx = float3(slTx.xy + slOn.zy, abs(slTx.z) * slOn.x); slTy = float3(slTy.xy + slOn.xz, abs(slTy.z) * slOn.y); slTz = float3(slTz.xy + slOn.xy, abs(slTz.z) * slOn.z);
    float3 slNo = normalize(slTx.zyx * slTw.x + slTy.xzy * slTw.y + slTz.xyz * slTw.z);
    float3 slA = normalize(vSlAx), slB = normalize(vSlAy); float3 slC = cross(slA, slB);
    normal = normalize(slA * slNo.x + slB * slNo.y + slC * slNo.z);
if(true) {
      normal *= faceDirection;
}
  }
} else {
  { float3 mapN = sourceSample(normalMap,2, slUv).xyz * 2.0 - 1.0;
    mapN.xy *= normalScale * (1.0 - 0.45 * slWetK * slUp);
    normal = normalize(mul(tbn, mapN)); }
}}
[mutating] void apronSurface(){

{
  float2 gxz = vGWorld.xz;
  float gDist = length(cameraPosition - vGWorld);
  // ---- unique large-scale masks (puddle height, dampness, oil, wear) ----
  float2 muv = (gxz - uMaskRect.xy) * uMaskRect.z;
  float mIn = smoothstep(0.0, 0.05, min(min(muv.x, 1.0 - muv.x), min(muv.y, 1.0 - muv.y)));
  float4 mk = lerp(float4(0.66, 0.5, 0.0, 0.5), gBicubic(uMask,0, muv, uMaskRes), mIn);
  // ---- tiling detail ----
  float4 d1 = sourceSample(uDetail,2, gxz * 0.21);
  float4 d2 = sourceSample(uDetail,2, gxz * 1.37 + 0.37);
  float4 n1 = sourceSample(uDetailN,3, gxz * 1.37 + 0.37);
  float4 n0 = sourceSample(uDetailN,3, gxz * 0.21);
  float grain = d2.r;
  // ---- slabs: 6 m expansion joints with tar sealing ----
  float2 sj = gxz / 6.0;
  float2 sf = (0.5 - abs(frac(sj) - 0.5)) * 6.0;
  float jd = min(sf.x, sf.y) + (d1.a - 0.5) * 0.035;
  float jaa = sourceWidth(jd) + 1e-5;
  float tarW = 0.022 + 0.03 * d1.g;
  float tar = (1.0 - smoothstep(tarW - jaa, tarW + jaa, jd)) * clamp(tarW / jaa, 0.0, 1.0);
  float groove = (1.0 - smoothstep(0.004, 0.012 + jaa, jd)) * clamp(0.02 / jaa, 0.0, 1.0);
  float2 sid = floor(sj);
  float sh = frac(sin(dot(sid, float2(127.1, 311.7))) * 43758.5453);
  float sh2 = frac(sh * 7.31 + 0.13);
  // ---- cracks, some sealed with tar ----
  float crArea = smoothstep(0.6, 0.76, mk.a * 0.7 + sh * 0.45);
  float cfw = sourceWidth(d1.b) * 1.5 + 0.004;
  float crack = smoothstep(0.955 - cfw, 0.975, d1.b) * crArea;
  float seal = smoothstep(0.915 - cfw, 0.94, d1.b) * crArea * step(0.72, sh2);
  // ---- base albedo: worn asphalt in the yard, concrete slabs on the quay ----
  float conc = smoothstep(15.6, 16.6, gxz.x + (d1.g - 0.5) * 0.6);
  float3 alb = lerp(float3(0.125, 0.125, 0.13), float3(0.22, 0.215, 0.2), conc);
  alb *= (0.8 + 0.4 * sh2) * (0.8 + 0.4 * d1.g) * (0.62 + 0.76 * grain);
  alb += float3(0.11, 0.105, 0.095) * smoothstep(0.58, 0.78, d2.a) * (1.0 - conc * 0.6);    // pale aggregate
  float polish = smoothstep(0.38, 0.72, mk.a);                                            // traffic-polished lanes
  alb *= lerp(1.0, 0.78, polish);
  alb = lerp(alb, float3(0.018, 0.018, 0.02), max(max(tar, seal * 0.4) * 0.94, crack * 0.9));
  alb *= 1.0 - 0.62 * mk.b;                                                               // oil
  // ---- painted markings (worn, chipped) + tyre rubber ----
  float2 kuv = (gxz - uMarkRect.xy) * uMarkRect.zw;
  float kIn = step(0.0, kuv.x) * step(kuv.x, 1.0) * step(0.0, kuv.y) * step(kuv.y, 1.0);
  float3 mp = sourceSample(uMarks,1, kuv).rgb;
  float kpx = max(sourceWidth(kuv.x), sourceWidth(kuv.y)) * uMarkRes;
  if (kpx < 1.0) mp = lerp(gBicubic(uMarks,1, kuv, uMarkRes).rgb, mp, smoothstep(0.5, 1.0, kpx));   // magnified: no texel blocks
  mp *= kIn;
  float kw = clamp(kpx * 0.5, 0.16, 0.5);
  // chips: world-space procedural noise down to sub-centimetre (never the texels of a map)
  float chipN = 0.5;
  if (max(mp.r, mp.g) > 0.02) {
    float cf2 = 1.0 - smoothstep(6.0, 18.0, gDist), cf3 = 1.0 - smoothstep(2.5, 7.0, gDist);
    chipN = gVN(gxz * 17.0) * 0.45 + lerp(0.5, gVN(gxz * 57.0 + 11.0), cf2) * 0.33 + lerp(0.5, gVN(gxz * 181.0 + 5.0), cf3) * 0.22;
  }
  float chip = chipN * 0.62 + d1.a * 0.38;
  float wear = clamp(mk.a * 1.25 - 0.22 + mp.b * 0.6, 0.0, 1.0);
  float wt = lerp(0.24, 0.55, wear);
  float keep = smoothstep(wt - 0.045, wt + 0.045, chip) * (1.0 - max(tar, crack));
  float eN = (chipN - 0.5) * 0.55 * (1.0 - kw * 2.0);
  float pY = smoothstep(0.5 - kw, 0.5 + kw, mp.r + eN) * keep;
  float pW = smoothstep(0.5 - kw, 0.5 + kw, mp.g + eN) * keep;
  alb *= 1.0 - 0.6 * mp.b * (1.0 - 0.5 * conc);
  float fade = 0.72 + 0.28 * d1.g;
  alb = lerp(alb, float3(0.52, 0.34, 0.035) * fade, pY * 0.94);
  alb = lerp(alb, float3(0.47, 0.47, 0.44) * fade, pW * 0.94);
  float paint = max(pY, pW);
  // ---- water: one continuous gradient  standing water -> soaked band -> damp -> drier patches ----
  // organic shoreline: world-space noise (40 / 15 / 5 cm) on the water-level comparison, independent of the mask res
  float sf2 = 1.0 - smoothstep(25.0, 60.0, gDist), sf3 = 1.0 - smoothstep(8.0, 22.0, gDist);
  float sn1 = gVN(gxz * 2.5 + 3.0), sn2 = lerp(0.5, gVN(gxz * 6.7 + 17.0), sf2), sn3 = lerp(0.5, gVN(gxz * 20.0 + 9.0), sf3);
  float sn = sn1 * 0.5 + sn2 * 0.3 + sn3 * 0.2;
  float depth = 0.5 - mk.r + (sn - 0.5) * 0.11 + (d1.g - 0.5) * 0.03 + (grain - 0.5) * 0.012 + groove * 0.04 + crack * 0.02 - paint * 0.01;
  float puddle = smoothstep(0.0, 0.035, depth) * uWetG;                 // mirror weight (~5 cm ramp)
  float deep = smoothstep(0.0, 0.22, depth);                           // 0 at the rim (bed shows) .. 1 a hand deep
  float bandW = 0.05 + 0.15 * sn1 * sn1 + 0.05 * d1.g;                  // soaked band, roughly 10-30 cm, varies along the shore
  float soak = smoothstep(-bandW, 0.0, depth) * uWetG;
  float fringe = smoothstep(-0.65, -0.02, depth);                      // damp halo, about a metre
  float dryP = 1.0 - smoothstep(0.2, 0.42, mk.g + fringe * 0.55 + (d1.g - 0.5) * 0.25 + (sn - 0.5) * 0.12);
  float damp = (1.0 - dryP) * uWetG;
  float wet = clamp(damp * 0.7 + soak * 0.3, 0.0, 1.0);
  float film = clamp(soak * (1.0 - smoothstep(0.35, 0.95, grain + (1.0 - soak) * 0.6)) + groove * 0.5, 0.0, 1.0) * (1.0 - paint * 0.4);
  alb *= lerp(0.95, lerp(0.7, 0.54, 1.0 - paint), damp);
  alb *= lerp(1.0, 0.5, soak);
  // standing water: shallow rim shows the wet bed, deeper water goes murky and dark (never a black cut-out)
  alb = lerp(alb, alb * lerp(0.85, 0.4, deep) + float3(0.004, 0.006, 0.0065) * deep, puddle);
  diffuseColor.rgb *= alb;
  // ---- roughness: dry ~0.72 -> damp 0.36..0.56 -> soaked 0.1..0.2 -> water 0.055, all smooth ramps ----
  float rough = lerp(0.74, 0.42, damp) + (grain - 0.5) * 0.24 + (d1.g - 0.5) * 0.16 + conc * 0.03 - paint * 0.05;
  rough -= polish * 0.07 + mk.b * 0.16 + max(tar, seal) * 0.1;
  rough = lerp(rough, 0.2 + (grain - 0.5) * 0.14, soak * 0.9);
  rough = lerp(rough, 0.13, film * 0.8);
  rough += smoothstep(10.0, 80.0, gDist) * 0.04;
  rough = lerp(clamp(rough, 0.1, 1.0), 0.055, puddle);
  // ---- normal (world xz slope): aggregate grain + lumps break up the mirror outside puddles ----
  float2 nxz = (n1.rg - 0.5) * lerp(2.1, 0.7, max(film, soak * 0.6)) + (n0.ba - 0.5) * 0.3;
  nxz *= 1.0 - puddle;
  float wsum = puddle + film * 0.2;
  float2 wv = sourceSample(uDetailN,3, gxz * 0.13 + uTime * float2(0.031, 0.017)).ba - 0.5;
  float2 wv2 = sourceSample(uDetailN,3, gxz.yx * 0.31 - uTime * float2(0.043, 0.027)).ba - 0.5;
  if (wsum > 0.004) {
    float rf = 1.0 - smoothstep(10.0, 34.0, gDist);
    float2 rip = float2(0.0);
    if (rf > 0.0) {
      float2 gp2 = float2(0.8 * gxz.x - 0.6 * gxz.y, 0.6 * gxz.x + 0.8 * gxz.y);
      float2 r2 = gRipple(gp2, uTime * 0.87, 1.31, 2.0);
      rip = gRipple(gxz, uTime, 0.83, 1.0) + float2(0.8 * r2.x + 0.6 * r2.y, -0.6 * r2.x + 0.8 * r2.y) * 0.9 + gRipple(gxz.yx, uTime * 1.13, 0.57, 3.0).yx * 0.6;
      rip *= rf * (0.3 + 0.7 * uRain) * 0.3 * smoothstep(0.0, 0.08, depth);
    }
    nxz += (rip + (wv * 0.03 + wv2 * 0.018) * (0.4 + 0.6 * deep)) * wsum;
    rough += (1.0 - rf) * 0.03 * puddle * uRain;
  }
  gSoak = soak;
  gRough = rough; gNxz = nxz; gPuddle = puddle; gWet = wet; gFilm = film;
}

roughnessFactor=gRough;metalnessFactor=0;normal=normalize(float3(-gNxz.x,1,-gNxz.y));}
[mutating] void seaSurface(){

{
  float2 sxz = vGWorld.xz;
  float sd = length(cameraPosition - vGWorld); gSDist = sd;
  float2 slopeA = float2(0.0), slopeB = float2(0.0);
  slopeA += float2(-0.92069, 0.39029) * (0.03968 * cos(0.66139 * dot(float2(-0.92069, 0.39029), sxz) - 2.54720 * uTime));
  slopeA += float2(-0.75071, -0.66063) * (0.04409 * cos(1.10231 * dot(float2(-0.75071, -0.66063), sxz) - 3.28842 * uTime));
  slopeA += float2(-0.99273, 0.12033) * (0.04950 * cos(1.90400 * dot(float2(-0.99273, 0.12033), sxz) - 4.32183 * uTime));
  slopeA += float2(-0.49828, 0.86701) * (0.05027 * cos(3.14159 * dot(float2(-0.49828, 0.86701), sxz) - 5.55149 * uTime));
  slopeB += float2(-0.80000, 0.60000) * (0.09593 * cos(4.79632 * dot(float2(-0.80000, 0.60000), sxz) - 6.85944 * uTime));
  slopeB += float2(-0.95067, -0.31022) * (0.10598 * cos(7.57010 * dot(float2(-0.95067, -0.31022), sxz) - 8.61758 * uTime));
  slopeB += float2(-0.34894, -0.93715) * (0.11023 * cos(11.02313 * dot(float2(-0.34894, -0.93715), sxz) - 10.39889 * uTime));
  slopeB += float2(-0.60000, 0.80000) * (0.11278 * cos(16.11073 * dot(float2(-0.60000, 0.80000), sxz) - 12.57165 * uTime));
  slopeB += float2(-0.99875, 0.04994) * (0.11636 * cos(23.27106 * dot(float2(-0.99875, 0.04994), sxz) - 15.10924 * uTime));
  slopeB += float2(0.30113, 0.95358) * (0.08021 * cos(13.36848 * dot(float2(0.30113, 0.95358), sxz) - 11.45185 * uTime));
  slopeB += float2(-0.86013, -0.51008) * (0.10472 * cos(29.91993 * dot(float2(-0.86013, -0.51008), sxz) - 17.13227 * uTime));
  float nearB = 1.0 - smoothstep(25.0, 110.0, sd);
  float2 t1 = sourceSample(uDetailN,3, sxz * 0.113 + uTime * float2(-0.021, 0.009)).ba - 0.5;
  float2 t2 = sourceSample(uDetailN,3, sxz * 0.031 + uTime * float2(-0.007, -0.004)).ba - 0.5;
  float2 t3 = sourceSample(uDetailN,3, sxz.yx * 0.39 + uTime * float2(0.031, -0.027)).ba - 0.5;
  gNxz = slopeA * vSAmp + slopeB * nearB + t1 * 0.2 + t2 * 0.24 + t3 * 0.1 * nearB;
  // foam / scum along the quay wall (x = 30) and around the moored hull x[33,49] z[-60,-9]
  float dq = sxz.x - 30.0;
  float2 hq = abs(sxz - float2(41.0, -34.5)) - float2(4.0, 21.5);
  float dh = length(max(hq, 0.0)) + min(max(hq.x, hq.y), 0.0) - 4.0;
  float de = min(dq, dh);
  float4 fn = sourceSample(uDetail,2, sxz * 0.41 + uTime * float2(-0.012, 0.007));
  float4 fn2 = sourceSample(uDetail,2, sxz * 0.093 + uTime * float2(0.004, 0.003));
  float band = 1.0 - smoothstep(0.0, 0.2 + fn2.g * fn2.g * 2.2, de);
  float foam = clamp(band * smoothstep(0.5, 0.68, fn.a * 0.55 + fn.r * 0.25 + fn2.g * 0.3 + band * 0.2), 0.0, 1.0) * step(-0.3, de);
  float scum = (1.0 - smoothstep(0.0, 5.0, de)) * smoothstep(0.4, 0.7, fn2.g);
  float3 alb = float3(0.0045, 0.013, 0.017);
  alb = lerp(alb, float3(0.03, 0.04, 0.034), scum * 0.6);
  alb = lerp(alb, float3(0.3, 0.32, 0.3), foam * 0.7);
  diffuseColor.rgb *= alb;
  // wind structure: broad cat's-paw patches (ruffled, darker, duller) between calmer slicks, plus long swell shading
  float4 fn3 = sourceSample(uDetail,2, sxz * 0.0123 + uTime * float2(0.0016, 0.0011));
  float gust = smoothstep(0.38, 0.62, fn2.g * 0.45 + fn3.g * 0.75 - 0.1);
  float swell = sin(dot(sxz, float2(-0.118, 0.05)) - uTime * 0.55 + fn3.a * 5.0) * 0.5 + 0.5;
  gNxz = gNxz * lerp(0.4, 1.35, gust) + float2(-0.92, 0.39) * (swell - 0.5) * 0.07;
  gSpark = lerp(0.55, 1.0, swell) * lerp(1.0, 0.6, gust);
  diffuseColor.rgb *= lerp(1.0, 0.6, gust);
  gRough = lerp(lerp(0.1, 0.32, smoothstep(12.0, 380.0, sd)) * lerp(0.62, 1.5, gust), 0.65, max(foam, scum * 0.3));
  gNxz *= 1.0 - foam * 0.6;
  gOcc = lerp(0.3, 1.0, smoothstep(0.0, 8.0, de)) * lerp(0.8, 1.05, swell);
}

roughnessFactor=gRough;metalnessFactor=0;normal=normalize(float3(-gNxz.x,1,-gNxz.y));}
[mutating] void weaponSurface(){

float3 dP = vObjP; float3 dAn = abs(vONrm);
float2 dUV = (dAn.y > dAn.x && dAn.y > dAn.z) ? dP.xz : (dAn.x > dAn.z ? dP.zy : dP.xy);
float dSm = dn3(dP * 36.0), dSm2 = dn3(dP * 150.0 + 7.0), dFine = dn3(dP * 2400.0);
float dHt = 0.0, dR = 0.0;
if (uKind < 0.5) {
  float scuff = smoothstep(0.70, 0.9, dn3(dP * float3(420.0, 420.0, 26.0) + 3.0));
  float smudge = smoothstep(0.55, 0.8, dn3(dP * 55.0 + 11.0));
  dR = (dSm - 0.5) * 0.20 + (dSm2 - 0.5) * 0.10 + (dFine - 0.5) * 0.08 + scuff * 0.18 - smudge * 0.12;
  dHt = dFine * 0.000010 - scuff * 0.000015;
} else if (uKind < 1.5) {
  float ring = sin(dP.z * 5200.0) * 0.5 + 0.5, streak = dn3(float3(dP.z * 950.0, 1.0, 2.0));
  dR = (streak - 0.5) * 0.26 + (dSm - 0.5) * 0.14 + (dFine - 0.5) * 0.10;
  dHt = ring * 0.000014 + dFine * 0.000010;
} else {
  float st = dn3(dP * 1500.0) * 0.6 + dn3(dP * 3100.0 + 5.0) * 0.4;
  dR = (dSm - 0.5) * 0.18 + (st - 0.5) * 0.14 - smoothstep(0.6, 0.85, dSm2) * 0.10;
  dHt = st * 0.000075;
}
float dUp = smoothstep(0.30, 0.75, vWNrm.y) * uRain;
float2 dD1 = dDrops(dUV, 0.0046, 3.0), dD2 = dDrops(dUV + 0.31, 0.0023, 9.0);
float dDrop = max(dD1.y, dD2.y) * dUp, dDropH = max(dD1.x, dD2.x) * dUp;
float dWet = dUp * (0.5 + 0.5 * smoothstep(0.3, 0.7, dSm));
roughnessFactor = clamp(roughnessFactor + dR, 0.10, 1.0);
roughnessFactor = lerp(roughnessFactor, roughnessFactor * 0.5, dWet);
roughnessFactor = lerp(roughnessFactor, 0.10, dDrop);
diffuseColor.rgb *= 1.0 - 0.18 * dWet;


normal = dBump(normal, dHt + dDropH * 0.32);
}
[mutating] void planarReflection(inout float3 radiance){

{
  float3 gV = normalize(cameraPosition - vGWorld);
  float4 rc = mul(gReflection.matrix,float4(vGWorld.x,0,vGWorld.z,1));
  float2 ruv = rc.xy / max(rc.w, 1e-4);
  float2 gf = normalize(-gV.xz + float2(1e-5)); float2 gs = float2(-gf.y, gf.x);
  float sinE = clamp(gV.y, 0.03, 1.0);
  float dk = (gPuddle + gFilm * 0.15 + 0.03) / (1.0 + length(cameraPosition - vGWorld) * 0.07);
  float2 tilt = float2(dot(gNxz, gs) * sinE, dot(gNxz, gf)) * dk;
  tilt = clamp(tilt, float2(-0.12), float2(0.12));
  ruv += tilt * gReflection.settings.xy;
  float r = roughnessFactor;
  // puddles: sharp mirror. Damp asphalt: only a heavily blurred, vertically stretched reflection that tightens a
  // little at grazing angles (so it reads as a sheen, not as a second mirror)
  float graz = pow(1.0 - clamp(gV.y, 0.0, 1.0), 5.0);
  float lodP = clamp(r * 9.5 - 0.45, 0.0, 6.5) + 0.9;      // puddles: a touch soft, never razor sharp
  float lodD = clamp(3.0 + r * 6.5 - 3.4 * graz, 2.0, 7.5);
  float lod = lerp(lerp(lodD, min(lodD, 2.6 + r * 5.0), gSoak), lodP, gPuddle) + gReflection.settings.z;
  float2 st = float2(0.0, r * 0.11 + (1.0 - gPuddle) * 0.05);
  float2 lo = float2(0.002), hi = float2(0.998);
  float3 pr = planarSample( clamp(ruv, lo, hi), lod).rgb * 0.5
          + planarSample( clamp(ruv + st, lo, hi), lod + 0.6).rgb * 0.25
          + planarSample( clamp(ruv - st * 0.6, lo, hi), lod + 0.6).rgb * 0.25;
  pr = min(pr, float3(48.0));
  float pw = lerp(1.0 - smoothstep(0.55, 0.9, r), 1.0, max(gPuddle, gSoak)) * gReflection.settings.w;
  radiance = lerp(radiance, pr, pw);
}

}
};
float3 displayColor(float3 color){color=max(color,0);color=saturate((color*(2.51*color+.03))/(color*(2.43*color+.59)+.14));return pow(color,float3(1/2.2));}
float shadowVisibility(float4 light,float2 pixel){float3 p=light.xyz/light.w;uint w,h;shadowDepthRG16.GetDimensions(w,h);
return getShadow(shadowDepthRG16,float2(w,h),1,-.00012,1,float4(p.xy*.5+.5,p.z,1),pixel);}
float3 directBRDF(float3 n,float3 v,float3 l,float3 base,float metal,float r){
float nl=saturate(dot(n,l)),nv=saturate(dot(n,v));float3 h=normalize(l+v);float nh=saturate(dot(n,h)),vh=saturate(dot(v,h));float aa=r*r*r*r;
float denom=nh*nh*(aa-1)+1;float D=aa/(3.141592653589793*denom*denom);
float V=.5/max(nl*sqrt(aa+(1-aa)*nv*nv)+nv*sqrt(aa+(1-aa)*nl*nl),1e-6);
float3 f0=lerp(float3(.04),base,metal),F=f0+(1-f0)*exp2((-5.55473*vh-6.98316)*vh);
return ((1-metal)*base/3.141592653589793+F*D*V)*nl;}
[shader("fragment")] float4 fragmentMain(VertexOutput i,bool front:SV_IsFrontFace):SV_Target {
SourceAlgorithm a=(SourceAlgorithm)0;a.cameraPosition=gSource.eyeTime.xyz;a.vGWorld=i.world;a.vViewPosition=i.world-gSource.eyeTime.xyz;
a.vSlPos=gSource.mode.y>0?i.localPosition:i.world;a.vSlONrm=i.localNormal;a.vSlAx=i.axisX;a.vSlAy=i.axisY;
a.vObjP=i.localPosition;a.vONrm=i.localNormal;a.vWNrm=normalize(i.normal);
a.vNormal=normalize(i.normal);a.normal=a.vNormal*(front?1:-1);a.gl_FrontFacing=front;a.faceDirection=front?1:-1;a.gl_FragCoord=i.position;
a.vSAmp=i.seaAmplitude;
a.diffuse=gSource.baseColor.rgb;a.diffuseColor=gSource.baseColor*i.color;a.vMapUv=i.uv*gSource.uvTransform.xy+gSource.uvTransform.zw;
a.roughnessFactor=gSource.surface.x;a.metalnessFactor=gSource.surface.y;
float3 dp1=ddx(i.world),dp2=ddy(i.world);float2 duv1=ddx(a.vMapUv),duv2=ddy(a.vMapUv);
float3 q1=cross(dp2,a.normal),q2=cross(a.normal,dp1);float3 tangent=q1*duv1.x+q2*duv2.x,bitangent=q1*duv1.y+q2*duv2.y;
float invScale=rsqrt(max(max(dot(tangent,tangent),dot(bitangent,bitangent)),1e-20));
a.tbn=transpose(float3x3(tangent*invScale,bitangent*invScale,a.normal));
// GLSL tbn * mapN is explicitly mul here, preserving mathematical matrix-vector order.
if(gSource.mode.x<.5)a.materialSurface();else if(gSource.mode.x<1.5)a.diffuseColor*=sourceSample(texMap,0,a.vMapUv);
else if(gSource.mode.x<2.5)a.apronSurface();else if(gSource.mode.x<3.5)a.seaSurface();else a.weaponSurface();
if(a.diffuseColor.a<gSource.surface.z)discard;
float alpha=a.diffuseColor.a;
float3 color=a.diffuseColor.rgb;
if(abs(gSource.mode.x-1)>.1){
float3 n=normalize(a.normal),v=normalize(gSource.eyeTime.xyz-i.world),l=normalize(gLighting.values[13].xyz);
float3 dxy=max(abs(ddx(a.vNormal)),abs(ddy(a.vNormal)));float geometryRoughness=max(dxy.x,max(dxy.y,dxy.z));
float r=min(max(a.roughnessFactor,.0525)+geometryRoughness,1),m=saturate(a.metalnessFactor),nv=saturate(dot(n,v));
float3 f0=lerp(float3(.04),color,m);float ao=gSource.mode.x<.5?a.slORM.r:1;float shadow=gSource.state.w<0||gSource.state.w>2.5?1:shadowVisibility(i.lightPosition,i.position.xy);
float3 base=color;color=directBRDF(n,v,l,base,m,r)*gLighting.values[14].rgb*shadow;
for(int j=0;j<6;j++){float4 p=gLighting.values[1+j*2],c=gLighting.values[2+j*2];if(any(c.rgb>0)){float3 delta=p.xyz-i.world;float distance=length(delta);
float attenuation=1/max(pow(distance,c.w),.01);if(p.w>0)attenuation*=pow(saturate(1-pow(distance/p.w,4)),2);
color+=directBRDF(n,v,delta/max(distance,1e-6),base,m,r)*c.rgb*attenuation;}}
bool probe=gSource.state.w>1.5&&gSource.state.w<2.5;
bool interior=!probe&&(gMaterial.emissionEnvironment.w<0||(gSource.state.w<0&&gLighting.values[15].x>0));
float intensity=abs(gMaterial.emissionEnvironment.w)*(interior?1:2)*(gSource.state.w<0?1.35:1);
float3 irradiance=(interior?interior_textureCubeUV(interiorAtlas,n,1):textureCubeUV(environmentAtlas,n,1)).rgb*intensity;
float3 reflection=normalize(lerp(reflect(-v,n),n,r*r));float3 radiance=(interior?interior_textureCubeUV(interiorAtlas,reflection,r):textureCubeUV(environmentAtlas,reflection,r)).rgb*intensity;
if(abs(gSource.mode.x-3)<.1){irradiance*=a.gOcc;radiance*=a.gOcc;}
if(abs(gSource.mode.x-2)<.1&&!probe&&gReflection.settings.w>0)a.planarReflection(radiance);
float4 br=r*float4(-1,-.0275,-.572,.022)+float4(1,.0425,1.04,-.04);
float a004=min(br.x*br.x,exp2(-9.28*nv))*br.x+br.y;float2 fab=float2(-1.04,1.04)*a004+br.zw;
float3 FssEss=f0*fab.x+fab.y;float Ems=1-fab.x-fab.y;float3 Favg=f0+(1-f0)*.047619;
float3 multi=FssEss*Favg/(1-Ems*Favg)*Ems;float3 total=FssEss+multi;float3 diffuse=base*(1-m)*(1-max(total.r,max(total.g,total.b)));
float specularOcclusion=saturate(pow(nv+ao,exp2(-16*r-1))-1+ao);
color+=(radiance*FssEss+multi*irradiance)*specularOcclusion+diffuse*irradiance*ao;
}
color+=gMaterial.emissionEnvironment.rgb;
return float4(color,alpha);
}
