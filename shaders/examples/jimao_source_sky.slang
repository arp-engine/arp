// Original SALTLINE_SKY algorithm. No pre-generated sky image.
struct JimaoSourceSkyPushConstants
{
    float4 right;
    float4 up;
    float4 forward;
};
[[vk::push_constant]] JimaoSourceSkyPushConstants gSky;
[[vk::binding(0,0)]] Texture2D<float4> tNoise;
[[vk::binding(1,0)]] SamplerState repeatLinear;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(repeatLinear,uv,0);}
#define uTime gSky.forward.w
#define uFlash gSky.right.w
static const float uEnv=0;
static const float3 uFlashDir=float3(-0.502518907629606,0.502518907629606,-0.7035264706814485);
static const float3 uSunDir=float3(0.9163473614874841,0.22508532350948027,0.33112552036283543);
static const float3 uZen=float3(0.055,0.085,0.13);
static const float3 uHor=float3(0.95,0.55,0.28);
static const float3 uHorAway=float3(0.16,0.22,0.3);
static const float3 uSunCol=float3(1,0.72,0.42);

// SALTLINE_SKY






float n2(float2 p){ float2 i = floor(p), f = frac(p); f = f*f*(3.0-2.0*f); return texture2D(tNoise, (i + f + 0.5) / 256.0).r; }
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
}
struct VertexInput{float2 corner:TEXCOORD0;};
struct VertexOutput{float4 position:SV_Position;float3 ray:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;float2 ndc=i.corner*2-1;o.position=float4(ndc,1,1);o.ray=gSky.forward.xyz+gSky.right.xyz*ndc.x+gSky.up.xyz*ndc.y;return o;}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {return float4(sourceSky(normalize(i.ray)),1);}
