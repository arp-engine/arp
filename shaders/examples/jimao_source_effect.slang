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
[[vk::binding(4,0)]] Texture2D<float4> opaqueDepthBits;
[[vk::binding(5,0)]] SamplerState repeatLinear;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.Sample(repeatLinear,uv);}
float4 textureLod(Texture2D<float4> t,float2 uv,float lod){return t.SampleLevel(repeatLinear,uv,lod);}
float sourceWidth(float v){return abs(ddx(v))+abs(ddy(v));}
float2 sourceWidth(float2 v){return abs(ddx(v))+abs(ddy(v));}
float3 sourceWidth(float3 v){return abs(ddx(v))+abs(ddy(v));}
struct SourceEffectUniforms
{
    float4x4 view;
    float4 values[40];
};
[[vk::binding(6,0)]] ConstantBuffer<SourceEffectUniforms> gEffect;
#define viewMatrix gEffect.view
#define cameraPosition gSource.eyeTime.xyz
#define uTime gSource.eyeTime.w
#define uSunDir gEffect.values[6].xyz
#define uSunCol gEffect.values[1].xyz
#define uAmb gEffect.values[2].xyz
#define uSun gEffect.values[0].xyz
#define uBright gEffect.values[3].x
#define uZen gEffect.values[4].xyz
#define uHor gEffect.values[5].xyz
#define uSeed gEffect.values[3].x
#define uInt gEffect.values[3].y
#define uHeat gEffect.values[3].z
#define uJet gEffect.values[3].w
#define uRain gEffect.values[3].x
#define uPix gEffect.values[3].y
#define uDrip gEffect.values[3].z
#define uVel gEffect.values[4].xyz
#define uBox gEffect.values[5].xyz
#define uBoxMin gEffect.values
#define uAtlas gEffect.values[3].xy
#define uPx gEffect.values[3].z
#define uMaskRect gEffect.values[4].xyz
#define uMask texMap
#define uTex texMap
#define uSoft gEffect.values[3].w
#define uAmbLo gEffect.values[1].xyz
#define uAmbHi gEffect.values[2].xyz
#define uColor gEffect.values[0].xyz
#define uGain gEffect.values[3].x
float glslMod(float x,float y){return x-y*floor(x/y);}
float3 glslMod(float3 x,float3 y){return x-y*floor(x/y);}
struct VertexInput{float4 p:TEXCOORD0;float4 a:TEXCOORD1;float4 b:TEXCOORD2;float4 c:TEXCOORD3;float4 d:TEXCOORD4;float4 e:TEXCOORD5;};
struct VertexOutput{float4 position:SV_Position;float2 uv:TEXCOORD0;float4 color:COLOR0;float3 off:TEXCOORD1;float3 toCam:TEXCOORD2;float3 info:TEXCOORD3;float4 tangent:TEXCOORD4;float3 bitangent:TEXCOORD5;float3 world:TEXCOORD6;float3 normal:TEXCOORD7;float3 right:TEXCOORD8;float3 up:TEXCOORD9;};
struct EffectAlgorithm {
float3 position;float2 uv;float4 aSeed,aPos,aAxis,aCol,aMisc;
float4 gl_Position,gl_FragColor,gl_FragCoord;
float2 vUv;float4 vCol;float vA,vLife,vSoftD,vType,vTeye;
float3 vView,vFwd,vRight,vUp,vWPos,vWN,vOff,vToCam,vInfo,vT,vB,vN,vV;
float softFade(){
  if(uSoft<=.5)return 1;
  uint4 bytes=uint4(floor(opaqueDepthBits.Load(int3(int2(gl_FragCoord.xy),0))*255+.5));
  float d=asfloat(bytes.x|(bytes.y<<8)|(bytes.z<<16)|(bytes.w<<24));
  float zs=(.08*900)/((900-.08)*d-900);
  return clamp((vInfo.x-zs)/vSoftD,0.0,1.0);
}
bool wInside(float3 p){for(int j=0;j<4;j++)if(all(p>gEffect.values[8+j].xyz)&&all(p<gEffect.values[12+j].xyz))return true;return false;}
bool wSky(float3 p){for(int j=0;j<8;j++)if(abs(p.x-gEffect.values[16+j].x)<gEffect.values[16+j].z&&abs(p.z-gEffect.values[16+j].y)<gEffect.values[16+j].w)return true;return false;}
float wPhase(float c){float g=.72;return (1-g*g)/(12.566*pow(1+g*g-2*g*c,1.5));}
[mutating] void rainVertex(){
  vUv = position.xy;
  float sp = 0.82 + 0.36 * aSeed.w;
  float3 vel = uVel * sp;
  float3 p; float len; float kill = 0.0;
  if (aSeed.w < 0.0) {                       // eave drip line (shed south eave), free-fall from 7 m
    float T = 1.19; float t = frac(uTime / T * (0.9 + 0.2 * aSeed.y) + aSeed.z) * T;
    p = float3(lerp(-16.0, 12.0, aSeed.x), 7.0 - 4.9 * t * t, -10.72 + 0.05 * sin(aSeed.x * 911.0));
    vel = float3(0.0, -9.81 * t - 0.3, 0.0); len = 0.022 * length(vel) + 0.03;
    kill = 1.0 - uDrip;
    if (frac(aSeed.x * 37.7) > 0.55 + 0.45 * uRain) kill = 1.0;
  } else {
    p = aSeed.xyz * uBox + vel * uTime;
    p = glslMod(p - cameraPosition + 0.5 * uBox, uBox) - 0.5 * uBox + cameraPosition;
    len = 0.03 * length(vel);
    if (frac(aSeed.w * 7.13 + aSeed.x) > uRain) kill = 1.0;
    if (wInside(p) && !wSky(p)) kill = 1.0;
  }
  if (p.y < (p.x > 30.0 ? -1.6 : 0.0)) kill = 1.0;
  float3 dir = normalize(vel);
  float3 toP = p - cameraPosition; float dist = length(toP);
  float3 side = normalize(cross(dir, toP));
  float w0 = 0.005 + 0.004 * frac(aSeed.w * 3.7);
  float w = max(w0, dist * uPix * 0.75);
  float3 wp = p + dir * (len * (position.y - 0.5)) + side * (w * position.x);
  float a = (w0 / w) * smoothstep(0.7, 2.6, dist) * (1.0 - smoothstep(0.38, 0.5, dist / uBox.x));
  float c = dot(toP / max(dist, 1e-3), uSunDir);
  vCol.rgb = uAmb + uSunCol * wPhase(c);
  vA = a * (0.55 + 0.45 * frac(aSeed.w * 13.3));
  gl_Position = kill > 0.5 ? float4(2.0, 2.0, 2.0, 1.0) : mul(gSource.viewProjection, float4(wp, 1.0));
}

  
[mutating] void rainFragment(){
  float x = 1.0 - abs(vUv.x) * 2.0;
  float e = smoothstep(0.0, 0.12, vUv.y) * smoothstep(1.0, 0.55, vUv.y);
  gl_FragColor = float4(vCol.rgb, vA * x * e);
}
float2 sHash(float2 p){ float3 q = frac(float3(p.xyx) * float3(.1031, .1030, .0973)); q += dot(q, q.yzx + 33.33); return frac((q.xx + q.yz) * q.zy); }
[mutating] void splashVertex(){
  vUv = position.xy;
  float period = 0.26 + 0.14 * aSeed.z;
  float tt = uTime / period + aSeed.w * 10.0; float cyc = floor(tt); float life = frac(tt);
  float2 r = sHash(aSeed.xy * 91.7 + cyc * 0.371);
  float2 rr = r - 0.5; rr *= 0.35 + 1.3 * abs(rr);                    // denser near the player
  float2 snap = floor(cameraPosition.xz / 4.0) * 4.0;
  float3 p = float3(snap.x + rr.x * 30.0, 0.0, snap.y + rr.y * 30.0);
  float kill = 0.0;
  float2 muv = (p.xz - uMaskRect.xy) * uMaskRect.z;
  float inM = step(0.0, muv.x) * step(muv.x, 1.0) * step(0.0, muv.y) * step(muv.y, 1.0);
  float pud = step(textureLod(uMask, muv, 0.0).r, 0.49) * inM;
  float k = frac(aSeed.w * 5.3 + cyc * 0.17);
  if (pud < 0.5 && k > 0.3) kill = 1.0;
  if (k > 0.2 + 0.8 * uRain) kill = 1.0;
  if (p.x > 29.7 || wInside(p + float3(0.0, 0.2, 0.0))) kill = 1.0;
  float sz = lerp(0.04, 0.08, aSeed.z) * lerp(0.65, 1.0, pud);
  float wd = sz * (0.7 + 1.5 * life), ht = sz * (0.4 + 1.3 * sin(life * 3.14159));
  float3 toP = p - cameraPosition; float dist = length(toP);
  float3 side = normalize(float3(toP.z, 0.0, -toP.x));
  float3 wp = p + side * (wd * position.x * 2.0) + float3(0.0, ht * position.y + 0.004, 0.0);
  float c = dot(toP / max(dist, 1e-3), uSunDir);
  vCol.rgb = uAmb * 1.4 + uSunCol * wPhase(c) * 0.8;
  vA = (1.0 - life) * (1.0 - smoothstep(11.0, 15.0, dist)) * lerp(0.5, 1.0, pud);
  vLife = life;
  gl_Position = kill > 0.5 ? float4(2.0, 2.0, 2.0, 1.0) : mul(gSource.viewProjection, float4(wp, 1.0));
}

   
[mutating] void splashFragment(){
  float x = vUv.x * 2.0, y = vUv.y;
  // little crown: a rim arc that opens outward, plus a few thrown droplets
  float dome = smoothstep(1.0, 0.25, length(float2(x * 1.15, y * 1.5)));
  float crown = dome * (0.35 + 0.65 * smoothstep(0.25, 0.75, length(float2(x, y * 1.4))));
  float core = smoothstep(0.5, 0.0, length(float2(x * 1.6, (y - 0.25) * 1.6))) * (1.0 - vLife);
  float dots = smoothstep(0.16, 0.05, length(float2(abs(x) - 0.75, y - 0.82))) + smoothstep(0.14, 0.04, length(float2(x - 0.2, y - 0.93)));
  float a = clamp(crown * 0.5 + core * 0.8 + dots * 0.0, 0.0, 1.0) * vA * 0.6;
  if (a < 0.003) discard;
  gl_FragColor = float4(vCol.rgb, a);
}

    // xyz centre, w size (m)
   // mode 1: stretch axis (length = streak length); mode 2: plane normal; w = roll (rad)
    // rgb (HDR), a
   // x atlas frame, y mode (0 billboard, 1 velocity-stretched, 2 surface-aligned), z age 0..1, w sun visibility

      // world size of one pixel at distance 1




     // view z, age, shade



[mutating] void particleVertex() {
  float2 c = position.xy;
  float3 center = aPos.xyz; float size = aPos.w; float mode = aMisc.y;
  float3 camR = viewMatrix[0].xyz;
  float3 camU = viewMatrix[1].xyz;
  float3 toCam = cameraPosition - center; float dist = length(toCam); toCam /= max(dist, 1e-4);
  float sn = sin(aAxis.w), cs = cos(aAxis.w);
  float2 rc = float2(c.x * cs - c.y * sn, c.x * sn + c.y * cs);
  float3 off; float comp = 1.0;
  if (mode < 0.5) {
    off = (camR * rc.x + camU * rc.y) * size;
    vT = camR * cs + camU * sn; vB = camU * cs - camR * sn;
  } else if (mode < 1.5) {
    float len = length(aAxis.xyz); float3 d = aAxis.xyz / max(len, 1e-5);
    float3 side = cross(d, toCam); float sl = length(side); side = sl > 1e-3 ? side / sl : camR;
    float w = max(size, dist * uPx * 1.4); comp = size / w;
    if (aMisc.w > 1.5) w = min(w, dist * uPx * aMisc.w);       // additive only: cap on-screen width (tracers near the lens)
    off = d * (c.x * max(len, w)) + side * (c.y * w);
    vT = d; vB = side;
  } else {
    float3 n = normalize(aAxis.xyz);
    float3 t = normalize(abs(n.y) > 0.9 ? cross(n, float3(1.0, 0.0, 0.0)) : cross(float3(0.0, 1.0, 0.0), n));
    float3 b = cross(n, t);
    off = (t * rc.x + b * rc.y) * size;
    vT = t * cs + b * sn; vB = b * cs - t * sn;
  }
  float4 mv = mul(viewMatrix,float4(center + off, 1.0));
  gl_Position = mul(gSource.viewProjection,float4(center+off,1));
  float f = floor(aMisc.x + 0.5);
  float col = glslMod(f, uAtlas.x), row = floor(f / uAtlas.x);
  vUv = (float2(col, row) + c + 0.5) / uAtlas;
  vCol = float4(aCol.rgb * comp, aCol.a);
  vOff = off / max(size, 1e-4);
  vToCam = toCam;
  vInfo = float3(mv.z, aMisc.z, aMisc.w);
  vSoftD = clamp(size * 0.4, 0.04, 0.7);
}

       
       
      [mutating] void lensFragment(){
        float3 d = normalize(vView), fw = normalize(vFwd);
        float k = max(dot(d, fw), 1e-3);
        float2 a = float2(dot(d, normalize(vRight)), dot(d, normalize(vUp))) / k;      // tangent of the angle off the bore axis
        float r = length(a), px = max(sourceWidth(r), 1e-5);
        float dotR = max(0.0011, px * 0.9), ringW = max(0.00045, px * 0.6);
        float dotI = 1.0 - smoothstep(dotR - px, dotR + px, r);
        float ring = 1.0 - smoothstep(ringW - px * 0.5, ringW + px, abs(r - 0.0128));
        float ang = atan2(a.y, a.x);
        float tick = (1.0 - smoothstep(0.0, px * 1.2 + 0.0004, min(abs(a.x), abs(a.y)))) * step(0.0128, r) * (1.0 - smoothstep(0.0165, 0.0175, r));
        float ret = clamp(dotI + ring * 0.8 + tick * 0.8, 0.0, 1.0);
        // faint halo so the bloom has something to hold on to
        ret += 0.05 * exp(-r * r / 0.00002);
        float3 retCol = float3(1.0, 0.11, 0.045) * ret * uBright;
        // coated glass: sky/sun reflection through a ruby-teal dichroic coating, stronger at grazing angles
        float3 wv = normalize(vWPos - cameraPosition); float3 n = normalize(vWN); if (dot(n, wv) > 0.0) n = -n;
        float3 rf = reflect(wv, n);
        float fres = pow(1.0 - abs(dot(wv, n)), 3.0);
        float3 sky = lerp(uHor, uZen, clamp(rf.y * 1.4 + 0.2, 0.0, 1.0));
        float sd = max(dot(rf, uSun), 0.0);
        sky += uSunCol * (pow(sd, 6.0) * 0.6 + pow(sd, 90.0) * 6.0);
        // blue -> amber dichroic coating across the glass, a soft diagonal sheen band, and a thin dark edge
        float band = smoothstep(0.25, 0.5, vUv.x * 0.6 + vUv.y) * (1.0 - smoothstep(0.62, 0.95, vUv.x * 0.6 + vUv.y));
        float3 coat = lerp(float3(0.30, 0.50, 0.95), float3(1.0, 0.62, 0.28), clamp(fres * 2.2 + vUv.y * 0.75 - 0.15, 0.0, 1.0));
        float2 e = abs(vUv - 0.5) * 2.0; float edge = smoothstep(0.90, 1.0, max(e.x, e.y));
        float refl = 0.12 + 0.60 * fres + 0.07 * band;
        // faint emitter glow that stays visible off-axis (what you see of a powered sight from the hip)
        float2 eg = (vUv - float2(0.5, 0.16)) * float2(1.0, 1.6); retCol += float3(1.0, 0.10, 0.04) * 0.20 * exp(-dot(eg, eg) * 60.0) * (1.0 - smoothstep(0.985, 0.9995, k));
        float3 col = (sky * 1.5 + float3(0.03, 0.035, 0.045)) * coat * refl * (1.0 - edge) + retCol;
        float alpha = clamp(0.20 + 0.32 * fres + 0.05 * band + 0.6 * edge, 0.0, 0.94);
        gl_FragColor = float4(col, alpha);


      }
  
      float h1(float n){ return frac(sin(n * 127.1 + uSeed * 311.7) * 43758.5453); }
      [mutating] void muzzleFragment(){
        float2 p = vUv * 2.0 - 1.0; float r = length(p), a = atan2(p.y, p.x); float I = 0.0; float3 tintc = float3(1.0, 0.50, 0.16);
        if (vType < 0.5) {
          float n1 = 3.0 + floor(h1(1.0) * 3.0), n2 = 5.0 + floor(h1(2.0) * 4.0);
          float pet = pow(abs(cos(a * n1 * 0.5 + h1(3.0) * 6.283)), 5.0) * (0.55 + 0.45 * h1(4.0));
          pet += pow(abs(cos(a * n2 * 0.5 + h1(5.0) * 6.283)), 14.0) * 0.55;
          float reach = 0.35 + 0.65 * pet;
          I = (0.25 + pet) * smoothstep(reach, reach * 0.15, r) * (0.75 + 0.25 * sin(r * 26.0 + h1(6.0) * 20.0));
        } else if (vType < 1.5) {
          float y = vUv.y, x = p.x * (1.0 + 0.5 * sin(y * 17.0 + h1(7.0) * 30.0) * y);
          float wdt = lerp(0.20, 0.75, smoothstep(0.0, 0.35, y)) * (1.0 - y * 0.75);
          I = exp(-x * x / (wdt * wdt * 0.35)) * pow(1.0 - y, 1.4) * (0.7 + 0.3 * sin(y * 31.0 + h1(8.0) * 9.0)) * 0.9;
        } else if (vType < 2.5) {
          float u = abs(p.x), len = 0.55 + 0.45 * h1(9.0 + step(0.0, p.x));
          float wv = p.y * (1.0 + u * 3.0) + 0.12 * sin(u * 14.0 + h1(10.0) * 20.0) * u;
          I = exp(-wv * wv * 22.0) * smoothstep(len, 0.06, u) * smoothstep(0.02, 0.10, u) * 0.85 * uJet;
        } else if (vType < 3.5) {
          I = exp(-r * r * 5.0) * 2.4 * smoothstep(1.0, 0.6, r); tintc = float3(1.0, 0.82, 0.58);
        } else {
          gl_FragColor = float4(float3(1.0, 0.28, 0.06) * exp(-r * r * 4.0) * smoothstep(1.0, 0.5, r) * uHeat, 1.0);


          return;
        }
        float3 col = lerp(tintc, float3(1.0, 0.90, 0.70), clamp(I * I * 0.7, 0.0, 1.0)) * I * uInt;
        gl_FragColor = float4(col, 1.0);


      }
















[mutating] void litFragment() {
  float4 t = texture2D(uTex, vUv);
  float er = vInfo.y * 0.45;                                  // wisps erode as the puff ages
  float a = smoothstep(er, er + (vInfo.z > 1.5 ? 0.38 : 0.6), t.a) * vCol.a;   // fire lobes: denser body, crisper edge
  a *= softFade() * smoothstep(0.2, 0.9, -vInfo.x);
  if (a < 0.004) discard;
  float3 V = normalize(vToCam);
  float3 q = vOff * 2.0; float r2 = min(dot(q, q), 1.0);
  float3 Ns = q + V * (sqrt(1.0 - r2) * 0.9 + 0.05);            // overall sphere normal
  float2 tn = t.rg * 2.0 - 1.0;                                 // billow normal from the flipbook
  float3 Nb = vT * tn.x + vB * tn.y + V * sqrt(max(1.0 - dot(tn, tn), 0.0));
  float3 N = normalize(Ns * 0.55 + Nb);
  float wrap = clamp((dot(N, uSunDir) + 0.45) / 1.45, 0.0, 1.0);
  float back = pow(clamp(dot(-V, uSunDir), 0.0, 1.0), 5.0);   // looking into the sun: forward scatter through thin edges
  float thin = 1.0 - t.b * smoothstep(0.0, 0.5, a);
  float hot = step(1.5, vInfo.z), shade = vInfo.z - 2.0 * hot;      // aMisc.w >= 2: emissive fire lobe (colour = emission)
  float3 sun = uSun * (wrap * wrap * 0.85 + back * (0.15 + 1.3 * thin)) * shade;
  float3 amb = lerp(uAmbLo, uAmbHi, N.y * 0.5 + 0.5) * (1.0 - 0.35 * t.b);
  float3 col = vCol.rgb * (amb + sun);
  if (hot > 0.5) {
    // alpha-blended fire: hot dense cores, dim orange skin, soot underneath. Because it is NOT additive, overlapping lobes
    // keep their shape and smoke in front can occlude them.
    float lump = clamp(dot(tn, float2(0.6, 0.8)) * 0.6 + 0.5, 0.0, 1.0);
    float core = t.b * t.b * smoothstep(0.15, 0.9, t.a);
    float3 fire = vCol.rgb * (0.10 + 1.7 * core) * (0.45 + 1.1 * lump);
    col = float3(0.045, 0.042, 0.04) * (amb + sun) + fire;
  }
  gl_FragColor = float4(col, a);


  gl_FragColor.rgb *= gl_FragColor.a;                         // premultiply after the (possibly no-op) output transform
}















[mutating] void addFragment() {
  float t = texture2D(uTex, vUv).r;
  float k = t * vCol.a * softFade();
  if (k < 0.002) discard;
  gl_FragColor = float4(vCol.rgb * k, 1.0);


}

         
          
        [mutating] void eyeFragment() {
          float f = abs(dot(normalize(vN), normalize(vV)));
          f = f * f * (3.0 - 2.0 * f);
          float t = clamp(vTeye, 0.0, 1.0);
          float k = pow(1.0 - t, 1.7) * (0.35 + 0.65 * smoothstep(0.0, 0.06, t));
          gl_FragColor = float4(uColor * (uGain * f * k), 1.0);
        }
};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){
EffectAlgorithm a=(EffectAlgorithm)0;a.position=i.p.xyz;a.uv=float2(i.p.w,i.e.w);a.aSeed=i.a;a.aPos=i.a;a.aAxis=i.b;a.aCol=i.c;a.aMisc=i.d;
int kind=int(gSource.mode.x)-7;
if(kind==2)a.rainVertex();else if(kind==3)a.splashVertex();else if(kind==4||kind==5)a.particleVertex();
else {a.gl_Position=mul(gSource.viewProjection,float4(i.p.xyz,1));a.vUv=a.uv;a.vType=i.d.x;
a.vView=i.p.xyz-cameraPosition;a.vWPos=i.p.xyz;a.vWN=i.e.xyz;a.vRight=i.a.xyz;a.vUp=i.b.xyz;a.vFwd=-normalize(cross(i.a.xyz,i.b.xyz));
a.vN=i.e.xyz;a.vV=cameraPosition-i.p.xyz;a.vTeye=1-a.uv.y;}
VertexOutput o;o.position=a.gl_Position;o.uv=a.vUv;o.color=(kind==2||kind==3)?float4(a.vCol.rgb,a.vA):a.vCol;
o.off=a.vOff;o.toCam=a.vToCam;o.info=(kind==2||kind==3)?float3(a.vLife,0,0):a.vInfo;o.tangent=float4(a.vT,a.vSoftD);o.bitangent=a.vB;
if(kind==1)o.info.x=a.vType;o.world=a.vWPos;o.normal=a.vWN;o.right=a.vRight;o.up=a.vUp;return o;
}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target {
EffectAlgorithm a=(EffectAlgorithm)0;a.gl_FragCoord=i.position;a.vUv=i.uv;a.vCol=i.color;a.vA=i.color.a;a.vLife=i.info.x;
a.vOff=i.off;a.vToCam=i.toCam;a.vInfo=i.info;a.vT=i.tangent.xyz;a.vSoftD=i.tangent.w;a.vB=i.bitangent;
a.vWPos=i.world;a.vWN=i.normal;a.vView=i.world-cameraPosition;a.vRight=i.right;a.vUp=i.up;a.vFwd=-normalize(cross(i.right,i.up));a.vType=i.info.x;
a.vN=i.normal;a.vV=cameraPosition-i.world;a.vTeye=1-i.uv.y;
int kind=int(gSource.mode.x)-7;
if(kind==0)a.lensFragment();else if(kind==1)a.muzzleFragment();else if(kind==2)a.rainFragment();else if(kind==3)a.splashFragment();else if(kind==4)a.litFragment();else if(kind==5)a.addFragment();else a.eyeFragment();
return a.gl_FragColor;
}
