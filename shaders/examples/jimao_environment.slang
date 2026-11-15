// Runtime original PMREMGenerator pass contract, fixed original fromScene size=256.
struct JimaoEnvironmentPushConstants
{
    float4 settings;
    float4 axis;
    float4 weights[5];
    float4 options;
};
[[vk::push_constant]] JimaoEnvironmentPushConstants gEnvironment;
[[vk::binding(0,0)]] Texture2D<float4> envMap;
[[vk::binding(1,0)]] SamplerState clampLinear;
[[vk::binding(2,0)]] Texture2D<float4> tNoise;
[[vk::binding(3,0)]] SamplerState repeatLinear;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
float4 skyNoise(float2 uv){return tNoise.SampleLevel(repeatLinear,uv,0);}
#define CUBEUV_MAX_MIP gEnvironment.options.y
#define CUBEUV_TEXEL_WIDTH gEnvironment.options.z
#define CUBEUV_TEXEL_HEIGHT gEnvironment.options.w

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
		return texture2D( envMap, uv ).rgb;
		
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
	float roughnessToMip( float roughness ) {
		float mip = 0.0;
		if ( roughness >= cubeUV_r1 ) {
			mip = ( cubeUV_r0 - roughness ) * ( cubeUV_m1 - cubeUV_m0 ) / ( cubeUV_r0 - cubeUV_r1 ) + cubeUV_m0;
		} else if ( roughness >= cubeUV_r4 ) {
			mip = ( cubeUV_r1 - roughness ) * ( cubeUV_m4 - cubeUV_m1 ) / ( cubeUV_r1 - cubeUV_r4 ) + cubeUV_m1;
		} else if ( roughness >= cubeUV_r5 ) {
			mip = ( cubeUV_r4 - roughness ) * ( cubeUV_m5 - cubeUV_m4 ) / ( cubeUV_r4 - cubeUV_r5 ) + cubeUV_m4;
		} else if ( roughness >= cubeUV_r6 ) {
			mip = ( cubeUV_r5 - roughness ) * ( cubeUV_m6 - cubeUV_m5 ) / ( cubeUV_r5 - cubeUV_r6 ) + cubeUV_m5;
		} else {
			mip = - 2.0 * log2( 1.16 * roughness );		}
		return mip;
	}
	float4 textureCubeUV( Texture2D<float4> envMap, float3 sampleDir, float roughness ) {
		float mip = clamp( roughnessToMip( roughness ), cubeUV_m0, CUBEUV_MAX_MIP );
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
static const float uEnv=1,uTime=0,uFlash=0;
static const float3 uFlashDir=float3(-0.502518907629606,0.502518907629606,-0.7035264706814485);
static const float3 uSunDir=float3(0.9163473614874841,0.22508532350948027,0.33112552036283543);
static const float3 uZen=float3(0.055,0.085,0.13);
static const float3 uHor=float3(0.95,0.55,0.28);
static const float3 uHorAway=float3(0.16,0.22,0.3);
static const float3 uSunCol=float3(1,0.72,0.42);

// SALTLINE_SKY






float n2(float2 p){ float2 i = floor(p), f = frac(p); f = f*f*(3.0-2.0*f); return skyNoise( (i + f + 0.5) / 256.0).r; }
float fbm5(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 5; i++){ s += a * n2(p); p = mul(float2x2(1.6,-1.2,1.2,1.6),p) + 17.3; a *= 0.5; } return s / 0.96875; }
float fbm3(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 3; i++){ s += a * n2(p); p = mul(float2x2(1.6,-1.2,1.2,1.6),p) + 17.3; a *= 0.5; } return s / 0.875; }



float skyToSun(float3 d){ return clamp(dot(normalize(d.xz + float2(1e-5)), normalize(uSunDir.xz)) * 0.5 + 0.5, 0.0, 1.0); }
float3 horizonColor(float3 d){
  float ts = skyToSun(d);
  float3 c = lerp(uHorAway, uHorAway * 1.25 + float3(0.05, 0.03, 0.02), smoothstep(0.2, 0.75, ts));
  c = lerp(c, uHor * float3(1.9, 1.55, 1.2), pow(ts, 6.0));
  c = lerp(c, float3(1.0, 0.60, 0.24) * 3.4, pow(ts, 34.0));
  return c;
}


float3 sourceSky(float3 vDir){
  float3 d = normalize(vDir);
  float h = max(d.y, 0.0);
  float mu = dot(d, uSunDir);
  float s = max(mu, 0.0);
  float ts = skyToSun(d);

  // ---- clear sky behind / below the deck ----
  float3 hc = horizonColor(d);
  float3 midC = lerp(float3(0.15, 0.24, 0.36), float3(0.72, 0.50, 0.34), pow(ts, 3.0));   // pale band above the fire
  float3 clearC = lerp(hc, midC, smoothstep(0.0, 0.17, h));
  clearC = lerp(clearC, float3(0.085, 0.145, 0.24), smoothstep(0.10, 0.5, h));
  // aureole (mie glow round the sun)
  clearC += uSunCol * float3(1.0, 0.86, 0.68) * (pow(s, 8.0) * 0.14 + pow(s, 64.0) * 0.55 + pow(s, 600.0) * 2.2 + pow(s, 6000.0) * 14.0);

  // ---- cloud deck ----
  float2 cuv = d.xz / (h + 0.10) * float2(0.62, 0.95);          // rolls of cloud run roughly east-west
  float2 wind = float2(-0.012, 0.004) * uTime;
  float2 q = cuv + wind;
  float warp = fbm3(q * 0.45 + 7.1);
  float2 qq = q + (warp - 0.5) * 1.3;
  float dens = fbm5(qq);
  // rippled underside (ridged detail), fading with distance so the horizon does not alias
  float ridg = 1.0 - abs(2.0 * fbm3(qq * 3.1 + 5.0) - 1.0);
  dens = dens * 0.86 + (ridg - 0.6) * 0.16 * smoothstep(0.03, 0.25, h);
  float big = n2(q * 0.19 + 3.7);
  float body = dens * 0.74 + big * 0.36;
  float cov = smoothstep(0.31, 0.50, body);
  // the deck ends above the eastern horizon: clear, burning gap toward the sun; almost down to the sea elsewhere
  float edge = lerp(0.030, 0.285, pow(ts, 1.7));
  float rag = (n2(q * 0.9 + 11.0) - 0.5) * 0.16 + (dens - 0.5) * 0.10;
  float deck = smoothstep(edge - 0.035, edge + 0.11, h + rag * (0.35 + ts));
  cov *= deck;
  // the sun always burns through a ragged hole in the gap, never sits behind solid cloud
  float hole = smoothstep(0.972, 0.9985, mu + (dens - 0.5) * 0.012);
  cov *= 1.0 - 0.93 * hole;
  // thin scud drifting in the gap (veils the sun a little, catches fire)
  float scud = smoothstep(0.55, 0.85, fbm3(q * float2(0.55, 1.9) + 31.0)) * (1.0 - deck) * smoothstep(0.02, 0.10, h) * 0.55 * (1.0 - 0.8 * hole);

  // lighting: density gradient toward the sun = self shadowing of the underside relief
  float2 sd = normalize(uSunDir.xz);
  float densS = fbm5(qq + sd * 0.22);
  float relief = clamp((dens - densS) * 4.5 + 0.5, 0.0, 1.0);
  float thick = smoothstep(0.40, 0.72, body);
  float3 cool = lerp(float3(0.155, 0.195, 0.255), float3(0.030, 0.042, 0.064), thick);       // slate, darker where the deck is thick
  cool *= 0.55 + 0.9 * relief * relief;
  cool += float3(0.07, 0.10, 0.15) * pow(1.0 - thick, 3.0);                             // thin spots let cold light through
  // warm light raking the underside from the gap: strongest near the sun and near the deck edge
  float nearSun = pow(ts, 5.0) * exp(-max(h - edge, 0.0) * 4.5) * 0.9 + pow(s, 7.0) * 0.9;
  float3 warm = (uHor * float3(1.30, 0.66, 0.40)) * nearSun * (0.05 + 2.2 * relief * relief * relief) * 1.15;
  // burning rim where cloud thins at the edge of the gap
  float rim = cov * (1.0 - cov) * 4.0;
  warm += uSunCol * rim * pow(ts, 4.0) * (0.5 + 1.6 * pow(s, 6.0)) * (1.0 - 0.85 * hole);
  float3 cloudC = cool + warm;
  // sheet lightning inside the deck
  float fl = uFlash * pow(max(dot(d, uFlashDir), 0.0), 5.0);
  cloudC += float3(0.55, 0.68, 1.0) * fl * (0.4 + 2.2 * dens * dens);
  // aerial perspective: far cloud melts into the horizon colour
  cloudC = lerp(cloudC, hc * 0.55 + cloudC * 0.45, exp(-h * 11.0));

  float3 col = lerp(clearC, cloudC, cov * 0.985);
  float3 scudC = lerp(float3(0.10, 0.11, 0.14), uHor * 1.5, pow(ts, 3.0)) + uSunCol * pow(s, 24.0) * 2.0;
  col = lerp(col, scudC, scud);

  // sun disk (not in the environment capture: the directional light is the sun there)
  float veil = (1.0 - cov * 0.92) * (1.0 - scud * 0.7);
  float disk = smoothstep(0.999905, 0.999955, mu);
  col += float3(1.0, 0.80, 0.52) * disk * 110.0 * veil * (1.0 - uEnv);

  // below the horizon: sea haze / ground bounce (mostly hidden by geometry)
  if (d.y < 0.0) {
    float t = clamp(-d.y * 5.0, 0.0, 1.0);
    float3 low = lerp(uHorAway * 0.42, float3(0.060, 0.064, 0.070), uEnv);
    low += uHor * 0.55 * pow(ts, 6.0) * exp(d.y * 7.0);
    col = lerp(hc + uSunCol * pow(s, 48.0) * 1.5, low, smoothstep(0.0, 1.0, t));
  }
  // keep the PMREM free of fireflies
  col = lerp(col, min(col, float3(6.0)), uEnv);
  return max(col,float3(0));
}float3 getDirection( float2 uv, float face ) {

			uv = 2.0 * uv - 1.0;

			float3 direction = float3( uv, 1.0 );

			if ( face == 0.0 ) {

				direction = direction.zyx; // ( 1, v, u ) pos x

			} else if ( face == 1.0 ) {

				direction = direction.xzy;
				direction.xz *= -1.0; // ( -u, 1, -v ) pos y

			} else if ( face == 2.0 ) {

				direction.x *= -1.0; // ( -u, v, 1 ) pos z

			} else if ( face == 3.0 ) {

				direction = direction.zyx;
				direction.xz *= -1.0; // ( -1, v, -u ) neg x

			} else if ( face == 4.0 ) {

				direction = direction.xzy;
				direction.xy *= -1.0; // ( -u, -1, v ) neg y

			} else if ( face == 5.0 ) {

				direction.z *= -1.0; // ( u, v, -1 ) neg z

			}

			return direction;

		}

		
struct VertexInput{float3 position:TEXCOORD0;float2 uv:TEXCOORD1;float face:TEXCOORD2;};
struct VertexOutput{float4 position:SV_Position;float3 direction:TEXCOORD0;float3 skyDirection:TEXCOORD1;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.position,1);
o.direction=getDirection(i.uv,i.face);float border=gEnvironment.options.x;
o.skyDirection=getDirection((i.uv+border)/(1+2*border),i.face);return o;}
struct EnvironmentAlgorithm {
float3 vOutputDirection;
#define samples int(gEnvironment.settings.x)
#define latitudinal (gEnvironment.settings.y>0)
#define dTheta gEnvironment.settings.z
#define mipInt gEnvironment.axis.w
#define poleAxis gEnvironment.axis.xyz
#define n 20
float3 getSample( float theta, float3 axis ) {

				float cosTheta = cos( theta );
				// Rodrigues' axis-angle rotation
				float3 sampleDirection = vOutputDirection * cosTheta
					+ cross( axis, vOutputDirection ) * sin( theta )
					+ axis * dot( axis, vOutputDirection ) * ( 1.0 - cosTheta );

				return bilinearCubeUV( envMap, sampleDirection, mipInt );

			}

			float4 evaluateBlur() {

				float3 axis = latitudinal ? poleAxis : cross( poleAxis, vOutputDirection );

				if ( all( axis == float3(0) ) ) {

					axis = float3( vOutputDirection.z, 0.0, - vOutputDirection.x );

				}

				axis = normalize( axis );

				float4 result = float4( 0.0, 0.0, 0.0, 1.0 );
				result.rgb += gEnvironment.weights[int(0 )/4][int(0 )%4] * getSample( 0.0, axis );

				for ( int i = 1; i < n; i++ ) {

					if ( i >= samples ) {

						break;

					}

					float theta = dTheta * float( i );
					result.rgb += gEnvironment.weights[int(i )/4][int(i )%4] * getSample( -1.0 * theta, axis );
					result.rgb += gEnvironment.weights[int(i )/4][int(i )%4] * getSample( theta, axis );

				}

			return result;
}
};
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {
if(gEnvironment.settings.w==0)return float4(sourceSky(normalize(i.skyDirection)),1);
EnvironmentAlgorithm a;a.vOutputDirection=i.direction;return a.evaluateBlur();}
