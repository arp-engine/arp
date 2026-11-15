// Original SALTLINE_POST algorithms. PostPassABI/1, UVs retain the source bottom-left convention.
struct JimaoSourcePostPushConstants
{
    float4 settings;
    float4 dimensions;
    float4 direction;
    float4 options;
};
struct JimaoPostFrame
{
    float4x4 shadow;
    float4x4 cameraWorld;
    float4 parameters[16];
    float4x4 inverseViewProjection;
    float4x4 previousViewProjection;
};
[[vk::push_constant]] JimaoSourcePostPushConstants gPost;
[[vk::binding(0,0)]] Texture2D<float4> t0;
[[vk::binding(1,0)]] Texture2D<float4> t1;
[[vk::binding(2,0)]] DepthTexture2D t2;
[[vk::binding(3,0)]] Texture2D<float4> t3;
[[vk::binding(4,0)]] Texture2D<float4> t4;
[[vk::binding(5,0)]] Texture2D<float4> t5;
[[vk::binding(6,0)]] Texture2D<float4> t6;
[[vk::binding(7,0)]] Texture2D<float4> t7;
[[vk::binding(8,0)]] SamplerState clampLinear;
[[vk::binding(9,0)]] ConstantBuffer<JimaoPostFrame> gFrame;
float4 texture2D(Texture2D<float4> t,float2 uv){return t.SampleLevel(clampLinear,float2(uv.x,1-uv.y),0);}
float4 texture2D(DepthTexture2D t,float2 uv){uint w,h;t.GetDimensions(w,h);int2 p=clamp(int2(uv*float2(w,h)),int2(0),int2(w-1,h-1));return float4(t.Load(int3(p.x,int(h)-1-p.y,0)));}
int2 textureSize(DepthTexture2D t,int lod){uint w,h;t.GetDimensions(w,h);return int2(w,h);}
float4 texelFetch(DepthTexture2D t,int2 p,int lod){uint w,h;t.GetDimensions(w,h);return float4(t.Load(int3(p.x,int(h)-1-p.y,0)));}
#define tSrc t0
#define tColor t0
#define tScene t0
#define tLow t0
#define tHigh t1
#define tPrev t0
#define tLum t1
#define tDepth t2
#define tDepthHalf t3
#define tAO t4
#define tVol t5
#define tBloom t1
#define tBlur t3
#define tStreak t4
#define tDirt t5
#define tAdapt t6
#define tNoise t7
#define tShadow t7
#define uTexel gPost.dimensions.xy
#define uHalfRes gPost.dimensions.zw
#define uDir gPost.direction.xy
#define uHasShadow gPost.direction.z
#define uShutter gFrame.parameters[14].x
#define uRes gFrame.parameters[14].yz
#define uInvViewProj gFrame.inverseViewProjection
#define uPrevViewProj gFrame.previousViewProjection
#define uFirst gPost.settings.y
#define BLUR_TOL gPost.settings.z
#define uMix gPost.settings.w
#define uRadius gPost.options.x
#define uIntensity gPost.options.y
#define uAoStrength gPost.options.z
#define uThreshold gPost.options.w
#define uNear gFrame.parameters[1].z
#define uFar gFrame.parameters[1].w
#define uTanHalf gFrame.parameters[1].xy
#define uExposure gFrame.parameters[2].x
#define uKey gFrame.parameters[2].y
#define uMinE gFrame.parameters[2].z
#define uMaxE gFrame.parameters[2].w
#define uAuto gFrame.parameters[3].x
#define uRate gFrame.parameters[3].y
#define uVisRate gFrame.parameters[3].z
#define uAspect gFrame.parameters[3].w
#define uSunUv gFrame.parameters[4].xy
#define uSunOn gFrame.parameters[4].z
#define uFlash gFrame.parameters[4].w
#define uSunRad gFrame.parameters[5].xyz
#define uThunder gFrame.parameters[5].w
#define uAmb gFrame.parameters[6].xyz
#define uFade gFrame.parameters[6].w
#define uBoxMin gFrame.parameters[7].xyz
#define uBoxDust gFrame.parameters[7].w
#define uBoxMax gFrame.parameters[8].xyz
#define uDamage gFrame.parameters[9].x
#define uLowHealth gFrame.parameters[9].y
#define uAds gFrame.parameters[9].z
#define uSaturation gFrame.parameters[9].w
#define uBloom gFrame.parameters[10].x
#define uDirt gFrame.parameters[10].y
#define uStreak gFrame.parameters[10].z
#define uFlare gFrame.parameters[10].w
#define uCA gFrame.parameters[11].x
#define uVignette gFrame.parameters[11].y
#define uGrain gFrame.parameters[11].z
#define uSharpen gFrame.parameters[11].w
#define uAgxMix gFrame.parameters[12].x
#define uAoOn gFrame.parameters[12].y
#define uVolOn gFrame.parameters[12].z
#define uFxaa gFrame.parameters[12].w
#define uTime gFrame.parameters[0].w
#define uCamPos gFrame.parameters[0].xyz
#define uCamWorld gFrame.cameraWorld
#define uShadowMatrix gFrame.shadow
#define AO_TAPS int(gFrame.parameters[13].y)
#define VOL_STEPS int(gFrame.parameters[13].x)
#define LOOK_POWER 1.18
#define LOOK_SAT 1.22
static const float uMaxDist=170,uSigma=.0034,uFarZ=900,uFarHaze=.42,uFlicker=0;
static const float3 uSunDir=float3(0.9163473614874841,0.22508532350948027,0.33112552036283543);
static const float3 uSunCol=float3(1,0.72,0.42);
static const float3 uZen=float3(0.055,0.085,0.13);
static const float3 uHor=float3(0.95,0.55,0.28);
static const float3 uHorAway=float3(0.16,0.22,0.3);
struct PostAlgorithm{float2 vUv;float4 gl_FragCoord,gl_FragColor;


float ign(float2 p){ return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }
float hash12(float2 p){ float3 p3 = frac(float3(p.xyx) * 0.1031); p3 += dot(p3, p3.yzx + 33.33); return frac((p3.x + p3.y) * p3.z); }
float luma(float3 c){ return dot(c, float3(0.2126, 0.7152, 0.0722)); }


 
float slExposure(){ float a = texture2D(tAdapt, float2(0.5)).r; return uExposure * lerp(1.0, clamp(pow(uKey / max(a, 1e-4), 0.85), uMinE, uMaxE), uAuto); }


 
[mutating] void run_depth(){
  // exact texel fetch: sampling at a texel corner would pick rows unpredictably and band the AO on grazing floors
  int2 p = min(int2(gl_FragCoord.xy) * 2, textureSize(tDepth, 0) - 1);
  float d = texelFetch(tDepth, p, 0).r;
  float z = d < 0.05 ? 0.01 : (uNear * uFar) / (uFar - d * (uFar - uNear));
  gl_FragColor = float4(z, 0.0, 0.0, 1.0);
}

  
float3 vpos(float2 uv, float z){ return float3((uv * 2.0 - 1.0) * uTanHalf * z, -z); }
[mutating] void run_ao(){
  float z0 = texture2D(tDepthHalf, vUv).r;
  if (z0 < 0.05 || z0 > 140.0) { gl_FragColor = float4(1.0); return; }
  float3 P = vpos(vUv, z0);
  float2 ox = float2(uTexel.x, 0.0), oy = float2(0.0, uTexel.y);
  float zl = texture2D(tDepthHalf, vUv - ox).r, zr = texture2D(tDepthHalf, vUv + ox).r;
  float zd = texture2D(tDepthHalf, vUv - oy).r, zu = texture2D(tDepthHalf, vUv + oy).r;
  float3 dx = abs(zl - z0) < abs(zr - z0) ? P - vpos(vUv - ox, zl) : vpos(vUv + ox, zr) - P;
  float3 dy = abs(zd - z0) < abs(zu - z0) ? P - vpos(vUv - oy, zd) : vpos(vUv + oy, zu) - P;
  float3 n = normalize(cross(dx, dy));
  float R = uRadius * (0.6 + 0.4 * clamp(z0 / 12.0, 0.0, 1.0));
  float rUv = clamp(R / (2.0 * z0 * uTanHalf.y), 3.0 * uTexel.y, 0.14);
  float R2 = R * R;
  float rot = ign(gl_FragCoord.xy) * 6.2831853;
  float sum = 0.0;
  for (int i = 0; i < AO_TAPS; i++) {
    float a = (float(i) + 0.5) / float(AO_TAPS);
    float th = a * 6.2831853 * 3.0 + rot;
    float2 o = float2(cos(th), sin(th)) * a * rUv; o.x /= uAspect;
    float2 uv2 = vUv + o;
    float z2 = texture2D(tDepthHalf, uv2).r;
    float3 v = vpos(uv2, z2) - P;
    float vv = dot(v, v), vn = dot(v, n);
    float f = max(R2 - vv, 0.0);
    sum += f * f * f * max((vn - (0.015 + 0.004 * z0)) / (vv + 0.004), 0.0);
  }
  float ao = max(0.0, 1.0 - uIntensity * sum * 5.0 / (R2 * R2 * R2 * float(AO_TAPS)));
  ao = lerp(ao, 1.0, smoothstep(70.0, 140.0, z0));
  gl_FragColor = float4(ao, ao, ao, 1.0);
}









float skyToSun(float3 d){ return clamp(dot(normalize(d.xz + float2(1e-5)), normalize(uSunDir.xz)) * 0.5 + 0.5, 0.0, 1.0); }
float3 horizonColor(float3 d){
  float ts = skyToSun(d);
  float3 c = lerp(uHorAway, uHorAway * 1.25 + float3(0.05, 0.03, 0.02), smoothstep(0.2, 0.75, ts));
  c = lerp(c, uHor * float3(1.9, 1.55, 1.2), pow(ts, 6.0));
  c = lerp(c, float3(1.0, 0.60, 0.24) * 3.4, pow(ts, 34.0));
  return c;
}

float shape(float h){ return 0.30 + 0.70 * exp(-max(h, 0.0) / 5.5); }
float hg(float mu, float g){ float g2 = g * g; return (1.0 - g2) / (12.566371 * pow(max(1.0 + g2 - 2.0 * g * mu, 1e-4), 1.5)); }
float sunVis(float3 p){
  float4 sc = mul(uShadowMatrix,float4(p,1));
  if (sc.x < 0.0 || sc.x > 1.0 || sc.y < 0.0 || sc.y > 1.0 || sc.z > 1.0 || sc.z < 0.0) return 1.0;
  float2 packed = texture2D(tShadow, sc.xy).rg; float d=(packed.x*65280.0+packed.y*255.0)/65535.0;
  return step(sc.z - 0.0006, d);
}
[mutating] void run_volume(){
  float z = texture2D(tDepthHalf, vUv).r;
  if (z < 0.05) { gl_FragColor = float4(0.0, 0.0, 0.0, 1.0); return; }
  float3 vd = float3((vUv * 2.0 - 1.0) * uTanHalf, -1.0);
  float rl = length(vd);
  float3 rd = normalize(mul((float3x3)uCamWorld,vd));
  float dist = z * rl;
  bool isSky = z > uFarZ * 0.97;
  float maxD = min(dist, isSky ? uMaxDist * 0.55 : uMaxDist);
  float mu = dot(rd, uSunDir);
  // two-lobe phase: tight forward lobe for the gold glow toward the sun + a broad lobe so side-lit shafts stay visible
  float ph = min(hg(mu, 0.78) * 0.55 + hg(mu, 0.25) * 0.45, 1.15);
  float j = ign(gl_FragCoord.xy);
  float3 acc = float3(0.0); float T = 1.0; float tPrev = 0.0;
  for (int i = 0; i < VOL_STEPS; i++) {
    float f = (float(i) + 1.0) / float(VOL_STEPS);
    float t1 = maxD * f * (0.35 + 0.65 * f);              // denser sampling near the eye
    float ds = t1 - tPrev;
    float3 p = uCamPos + rd * (tPrev + ds * j);
    float sh = uHasShadow > 0.5 ? sunVis(p) : 1.0;
    // dusty interior (the shed): thicker air so sun shafts through doors, louvres and roof holes read; less sky ambient
    float3 bq = step(uBoxMin, p) * step(p, uBoxMax); float inb = bq.x * bq.y * bq.z;
    float ext = uSigma * shape(p.y) * (1.0 + uBoxDust * inb);
    float Ti = exp(-ext * ds);
    // art direction: beams near the eye read strongly (shafts between stacks), the far field stays a restrained veil
    float nearW = lerp(2.3, 0.55, smoothstep(4.0, 85.0, tPrev + ds * j));
    float3 src = uSunRad * (ph * sh * lerp(nearW, 1.6, inb)) + uAmb * (0.40 + 0.60 * sh) * lerp(1.0, 0.22, inb);
    acc += T * src * (1.0 - Ti);
    T *= Ti; tPrev = t1;
  }
  // analytic continuation for far geometry (ship, cranes, skyline): fades into the horizon colour of that direction
  if (!isSky && dist > uMaxDist) {
    float h1 = uCamPos.y + rd.y * uMaxDist, h2 = uCamPos.y + rd.y * dist;
    float tau = uSigma * uFarHaze * (dist - uMaxDist) * 0.5 * (shape(h1) + shape(h2));
    float Tf = exp(-tau);
    float3 hc = horizonColor(rd) * 0.50 + uAmb * 0.6;
    acc += T * hc * (1.0 - Tf);
    T *= Tf;
  }
  gl_FragColor = float4(acc, T);
}

 
[mutating] void run_blur(){
  float z0 = texture2D(tDepthHalf, vUv).r;
  float zc = min(z0, 300.0);
  float4 acc = float4(0.0); float ws = 0.0;
  for (int i = -3; i <= 3; i++) {
    float2 uv = vUv + uDir * float(i);
    float z = min(texture2D(tDepthHalf, uv).r, 300.0);
    float w = (1.0 - abs(float(i)) * 0.22) * max(0.0, 1.0 - abs(z - zc) / (BLUR_TOL * zc + 0.02));
    acc += texture2D(tSrc, uv) * w; ws += w;
  }
  gl_FragColor = ws > 1e-4 ? acc / ws : texture2D(tSrc, vUv);
}


 

[mutating] void run_composite(){
  float3 col = max(texture2D(tColor, vUv).rgb, float3(0.0));
  float d = texture2D(tDepth, vUv).r;
  if (d >= 0.05) {
    float z = (uNear * uFar) / (uFar - d * (uFar - uNear));
    // joint bilateral upsample of the half-res buffers
    float2 hp = vUv * uHalfRes - 0.5; float2 f = frac(hp); float2 base = (floor(hp) + 0.5) / uHalfRes; float2 tx = 1.0 / uHalfRes;
    float ao = 0.0; float4 vol = float4(0.0); float ws = 0.0;
    float zc = min(z, 300.0);
    for (int k = 0; k < 4; k++) {
      float2 o = float2(float(k & 1), float(k >> 1));
      float2 uv = base + o * tx;
      float zh = min(texture2D(tDepthHalf, uv).r, 300.0);
      float w = (o.x > 0.5 ? f.x : 1.0 - f.x) * (o.y > 0.5 ? f.y : 1.0 - f.y);
      w *= 1.0 / (0.015 + abs(zh - zc) / zc) ;
      w = max(w, 1e-5);
      ao += texture2D(tAO, uv).r * w; vol += texture2D(tVol, uv) * w; ws += w;
    }
    ao /= ws; vol /= ws;
    if (uAoOn > 0.5 && d < 0.99999) {
      // occlusion belongs to ambient light: fade it out on brightly lit pixels so sunlit surfaces never get dirty halos
      float lit = smoothstep(0.16, 0.85, luma(col) * slExposure());
      float a = lerp(1.0, ao, uAoStrength * (1.0 - 0.8 * lit));
      col *= lerp(float3(a), float3(1.0), float3(0.0, 0.03, 0.07));      // faintly cool occlusion
    }
    if (uVolOn > 0.5) col = col * vol.a + vol.rgb;
  }
  gl_FragColor = float4(col, 1.0);
}

  
float3 s(float2 o){ return min(max(texture2D(tSrc, vUv + o * uTexel).rgb, float3(0.0)), float3(400.0)); }
float kw(float3 c){ return 1.0 / (1.0 + luma(c) * 0.08); }
[mutating] void run_down(){
  float3 a = s(float2(-2.0, 2.0)), b = s(float2(0.0, 2.0)), c = s(float2(2.0, 2.0));
  float3 d = s(float2(-2.0, 0.0)), e = s(float2(0.0, 0.0)), f = s(float2(2.0, 0.0));
  float3 g = s(float2(-2.0, -2.0)), h = s(float2(0.0, -2.0)), i = s(float2(2.0, -2.0));
  float3 j = s(float2(-1.0, 1.0)), k = s(float2(1.0, 1.0)), l = s(float2(-1.0, -1.0)), m = s(float2(1.0, -1.0));
  float3 col;
  if (uFirst > 0.5) {
    // partial Karis average on the first downsample: tames fireflies without killing the sun
    float3 g0 = (a + b + d + e) * 0.25, g1 = (b + c + e + f) * 0.25, g2 = (d + e + g + h) * 0.25, g3 = (e + f + h + i) * 0.25, g4 = (j + k + l + m) * 0.25;
    float w0 = kw(g0) * 0.125, w1 = kw(g1) * 0.125, w2 = kw(g2) * 0.125, w3 = kw(g3) * 0.125, w4 = kw(g4) * 0.5;
    col = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / (w0 + w1 + w2 + w3 + w4);
  } else {
    col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  }
  gl_FragColor = float4(col, 1.0);
}

  
[mutating] void run_up(){
  float2 o = uTexel;
  float3 t = texture2D(tLow, vUv).rgb * 4.0;
  t += (texture2D(tLow, vUv + float2(o.x, 0.0)).rgb + texture2D(tLow, vUv - float2(o.x, 0.0)).rgb + texture2D(tLow, vUv + float2(0.0, o.y)).rgb + texture2D(tLow, vUv - float2(0.0, o.y)).rgb) * 2.0;
  t += texture2D(tLow, vUv + o).rgb + texture2D(tLow, vUv - o).rgb + texture2D(tLow, vUv + float2(o.x, -o.y)).rgb + texture2D(tLow, vUv + float2(-o.x, o.y)).rgb;
  t *= 1.0 / 16.0;
  gl_FragColor = float4(lerp(texture2D(tHigh, vUv).rgb, t, uMix), 1.0);
}

  

[mutating] void run_streak(){
  float thr = uThreshold / max(slExposure(), 0.2);
  float3 acc = float3(0.0); float ws = 0.0;
  for (int i = -7; i <= 7; i++) {
    float x = float(i); float w = exp(-x * x / 18.0);
    float3 c = texture2D(tSrc, vUv + uDir * x).rgb;
    c = max(c - float3(thr), float3(0.0));
    acc += c * w; ws += w;
  }
  gl_FragColor = float4(acc / ws, 1.0);
}

  
[mutating] void run_adapt(){
  float ls = 0.0, ws = 0.0;
  for (int y = 0; y < 5; y++) for (int x = 0; x < 7; x++) {
    float2 uv = (float2(float(x), float(y)) + 0.5) / float2(7.0, 5.0);
    float2 c = uv - 0.5;
    float w = 1.0 - 0.75 * smoothstep(0.1, 0.55, length(c));       // centre-weighted metering
    float l = luma(texture2D(tLum, uv).rgb);
    ls += log(max(l, 1e-4)) * w; ws += w;
  }
  float avg = clamp(exp(ls / ws), 0.002, 40.0);
  float vis = 0.0;
  for (int i = 0; i < 12; i++) {
    float r = sqrt((float(i) + 0.5) / 12.0) * 0.011; float th = float(i) * 2.39996323;
    float2 uv = uSunUv + float2(cos(th) / uAspect, sin(th)) * r;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) vis += 1.0;
    else vis += step(0.99999, texture2D(tDepth, uv).r);
  }
  vis = vis / 12.0 * uSunOn;
  float4 prev = texture2D(tPrev, float2(0.5));
  float a = lerp(prev.r, avg, uRate);
  if (!(a > 0.0) || a > 1e4) a = avg;                                 // NaN / first-frame guard
  float v = lerp(prev.g, vis, uVisRate);
  if (!(v >= 0.0)) v = vis;
  gl_FragColor = float4(a, v, 0.0, 1.0);
}



float n2(float2 p){ float2 i = floor(p), f = frac(p); f = f*f*(3.0-2.0*f); return texture2D(tNoise, (i + f + 0.5) / 256.0).r; }
float fbm5(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 5; i++){ s += a * n2(p); p = mul(float2x2(1.6,-1.2,1.2,1.6),p) + 17.3; a *= 0.5; } return s / 0.96875; }
float fbm3(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 3; i++){ s += a * n2(p); p = mul(float2x2(1.6,-1.2,1.2,1.6),p) + 17.3; a *= 0.5; } return s / 0.875; }


[mutating] void run_dirt(){
  float2 p = vUv * float2(uAspect, 1.0);
  float acc = 0.0;
  for (int i = 0; i < 70; i++) {
    float fi = float(i);
    float2 c = float2(hash12(float2(fi, 1.7)), hash12(float2(fi, 9.2))) * float2(uAspect, 1.0);
    float sz = lerp(0.012, 0.085, pow(hash12(float2(fi, 4.4)), 3.0));
    float r = length(p - c) / sz;
    float disc = smoothstep(1.0, 0.86, r) * (0.35 + 0.65 * smoothstep(0.35, 0.98, r));
    acc += disc * lerp(0.15, 0.7, hash12(float2(fi, 6.1)));
  }
  float smudge = fbm5(vUv * float2(5.0, 9.0) + 3.0) * fbm3(vUv * 2.3 + 9.0);
  float streaks = pow(n2(float2(vUv.x * 90.0, vUv.y * 2.0)), 4.0) * 0.25;
  float v = acc * 0.55 + smudge * 0.9 + streaks;
  v *= 0.45 + 0.9 * smoothstep(0.15, 0.75, length(vUv - 0.5));
  gl_FragColor = float4(float3(v) * float3(1.0, 0.96, 0.9), 1.0);
}








// ---- AgX (Filament/Blender fit, as in three.js) ----
const float3x3 SL_REC2020_TO_SRGB = transpose(float3x3(float3(1.6605, -0.1246, -0.0182), float3(-0.5876, 1.1329, -0.1006), float3(-0.0728, -0.0083, 1.1187)));
const float3x3 SL_SRGB_TO_REC2020 = transpose(float3x3(float3(0.6274, 0.0691, 0.0164), float3(0.3293, 0.9195, 0.0880), float3(0.0433, 0.0113, 0.8956)));
float3 slAgxContrast(float3 x){ float3 x2 = x * x; float3 x4 = x2 * x2; return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232; }
float3 slAgx(float3 color){
  const float3x3 inset = transpose(float3x3(float3(0.856627153315983, 0.137318972929847, 0.11189821299995), float3(0.0951212405381588, 0.761241990602591, 0.0767994186031903), float3(0.0482516061458583, 0.101439036467562, 0.811302368396859)));
  const float3x3 outset = transpose(float3x3(float3(1.1271005818144368, -0.1413297634984383, -0.14132976349843826), float3(-0.11060664309660323, 1.157823702216272, -0.11060664309660294), float3(-0.016493938717834573, -0.016493938717834257, 1.2519364065950405)));
  const float minEv = -12.47393, maxEv = 4.026069;
  color = mul(inset,mul(SL_SRGB_TO_REC2020,color));
  color = clamp((log2(max(color, 1e-10)) - minEv) / (maxEv - minEv), 0.0, 1.0);
  color = slAgxContrast(color);
  // "punchy"-style look: a little more contrast and chroma than the base AgX rendering
  float l = dot(color, float3(0.2126, 0.7152, 0.0722));
  color = pow(max(color, float3(0.0)), float3(LOOK_POWER));
  color = l + (color - l) * LOOK_SAT;
  color = mul(outset,color);
  color = pow(max(color, float3(0.0)), float3(2.2));
  return clamp(mul(SL_REC2020_TO_SRGB,color), 0.0, 1.0);
}
float3 slRRTODT(float3 v){ float3 a = v * (v + 0.0245786) - 0.000090537; float3 b = v * (0.983729 * v + 0.4329510) + 0.238081; return a / b; }
float3 slAces(float3 c){
  const float3x3 inM = transpose(float3x3(float3(0.59719, 0.07600, 0.02840), float3(0.35458, 0.90834, 0.13383), float3(0.04823, 0.01566, 0.83777)));
  const float3x3 outM = transpose(float3x3(float3(1.60475, -0.10208, -0.00327), float3(-0.53108, 1.10813, -0.07276), float3(-0.07367, -0.00605, 1.07602)));
  return clamp(mul(outM,slRRTODT(mul(inM,c*1.3))), 0.0, 1.0);
}
float3 toSRGB(float3 c){ return lerp(c * 12.92, 1.055 * pow(max(c, float3(0.0)), float3(1.0 / 2.4)) - 0.055, step(float3(0.0031308), c)); }

float3 flare(float2 uv, float2 sun, float vis){
  float2 asp = float2(uAspect, 1.0);
  float2 p = (uv - 0.5) * asp, s = (sun - 0.5) * asp;
  float2 dv = p - s; float r = length(dv);
  float3 c = float3(0.0);
  // veiling glare + a few soft diffraction spikes
  float ang = atan2(dv.y, dv.x);
  float spikes = pow(abs(cos(ang * 3.0 + 0.4)), 24.0) + 0.6 * pow(abs(cos(ang * 4.0 - 1.1)), 40.0);
  c += uSunCol * (0.020 / (r * r * 9.0 + 0.010) + 0.10 * exp(-r * 3.2));
  c += uSunCol * spikes * 0.30 * exp(-r * 5.5);
  // ghosts along the sun -> centre axis
  float3 g = float3(0.0);
  float k0 = length(p + s * 0.38);  g += float3(0.30, 0.75, 0.55) * smoothstep(0.085, 0.06, k0) * 0.050;
  float k1 = length(p + s * 0.82);  g += float3(0.85, 0.45, 0.25) * smoothstep(0.045, 0.030, k1) * 0.075;
  float k2 = length(p + s * 1.35);  g += float3(0.35, 0.50, 0.95) * smoothstep(0.17, 0.12, k2) * (0.4 + 0.6 * smoothstep(0.05, 0.16, k2)) * 0.040;
  float k3 = length(p - s * 0.45);  g += float3(0.80, 0.70, 0.35) * smoothstep(0.030, 0.018, k3) * 0.060;
  // halo ring opposite the sun
  float hr = length(p + s * 0.15);
  g += float3(0.45, 0.55, 0.85) * exp(-pow((hr - 0.52) * 16.0, 2.0)) * 0.035 * smoothstep(0.1, 0.5, length(s));
  c += g * uSunCol * 2.4;
  return c * vis;
}

[mutating] void run_grade(){
  float2 c = vUv - 0.5;
  float r2 = dot(c * float2(uAspect, 1.0), c * float2(uAspect, 1.0)) / (0.25 * (uAspect * uAspect + 1.0));   // 0 centre .. 1 corner
  float4 ad = texture2D(tAdapt, float2(0.5));
  // radial chromatic aberration (tiny; grows a little when hurt)
  float2 off = c * r2 * (uCA + uDamage * 0.006);
  float3 col = float3(texture2D(tScene, vUv + off).r, texture2D(tScene, vUv).g, texture2D(tScene, vUv - off).b);
  // ADS: soften the periphery
  float3 soft = texture2D(tBlur, vUv).rgb;
  col = lerp(col, soft, uAds * 0.75 * smoothstep(0.22, 0.85, r2));
  // bloom (energy conserving lerp), lens dirt, anamorphic streak
  float3 bloom = texture2D(tBloom, vUv).rgb;
  float3 dirt = texture2D(tDirt, vUv).rgb;
  col = lerp(col, bloom, uBloom);
  col += bloom * dirt * uDirt;
  col += texture2D(tStreak, vUv).rgb * float3(0.45, 0.62, 1.0) * uStreak;
  // sun glare + flare (occlusion-tested)
  float vis = ad.g * uSunOn;
  if (vis > 0.002) { float3 fl = flare(vUv, uSunUv, vis) * uFlare; col += fl * (1.0 + dirt * 1.5); }
  // exposure: manual * eye adaptation
  col *= slExposure();
  col += float3(1.0, 0.97, 0.9) * uFlash * 2.5;
  // filmic curve: ACES (Hill fit) for punch and burning oranges, pulled toward AgX so highlights roll off to white
  col = lerp(slAces(col), slAgx(col), uAgxMix);

  // ---- grade (display-linear) ----
  float l = luma(col);
  // split tone: teal shadows, warm highlights
  float3 sh = float3(0.80, 1.01, 1.13), hi = float3(1.07, 1.0, 0.90);
  col *= lerp(sh, hi, smoothstep(0.03, 0.55, l));
  // gentle S-curve
  col = lerp(col, col * col * (3.0 - 2.0 * col), 0.22);
  // lifted, slightly teal blacks
  col = col * 0.988 + float3(0.006, 0.0085, 0.011);
  // saturation (gameplay driven)
  float sat = uSaturation * (1.0 - 0.65 * uLowHealth) * (1.0 - 0.5 * uDamage);
  l = luma(col);
  col = lerp(float3(l), col, sat);
  // vignette: base + low health + ADS tightening
  float vig = uVignette + uLowHealth * 0.55 + uAds * 0.22;
  float vr = smoothstep(0.15 - uAds * 0.08, 1.05, r2);
  col *= 1.0 - vig * vr * vr * (3.0 - 2.0 * vr) ;
  // damage: red-edged pulse
  float edge = smoothstep(0.18, 1.0, r2);
  col = lerp(col, float3(0.55, 0.02, 0.01) * (0.35 + l), clamp(uDamage * edge * 0.85 + uLowHealth * edge * edge * 0.25 * (0.75 + 0.25 * sin(uTime * 5.0)), 0.0, 1.0));
  col *= 1.0 - uFade;
  col = toSRGB(clamp(col, 0.0, 1.0));
  gl_FragColor = float4(col, dot(col, float3(0.299, 0.587, 0.114)));
}

  
[mutating] void run_final(){
  float4 M = texture2D(tSrc, vUv);
  float3 col = M.rgb;
  float4 NW = texture2D(tSrc, vUv + float2(-1.0, -1.0) * uTexel), NE = texture2D(tSrc, vUv + float2(1.0, -1.0) * uTexel);
  float4 SW = texture2D(tSrc, vUv + float2(-1.0, 1.0) * uTexel), SE = texture2D(tSrc, vUv + float2(1.0, 1.0) * uTexel);
  float lMin = min(M.a, min(min(NW.a, NE.a), min(SW.a, SE.a)));
  float lMax = max(M.a, max(max(NW.a, NE.a), max(SW.a, SE.a)));
  float contrast = lMax - lMin;
  if (uFxaa > 0.5 && contrast > max(0.0312, lMax * 0.10)) {
    float2 dir = float2(-((NW.a + NE.a) - (SW.a + SE.a)), (NW.a + SW.a) - (NE.a + SE.a));
    float dirReduce = max((NW.a + NE.a + SW.a + SE.a) * 0.03125, 0.0078125);
    float rcp = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcp, float2(-8.0), float2(8.0)) * uTexel;
    float4 A = 0.5 * (texture2D(tSrc, vUv + dir * (1.0 / 3.0 - 0.5)) + texture2D(tSrc, vUv + dir * (2.0 / 3.0 - 0.5)));
    float4 B = A * 0.5 + 0.25 * (texture2D(tSrc, vUv - dir * 0.5) + texture2D(tSrc, vUv + dir * 0.5));
    col = (B.a < lMin || B.a > lMax) ? A.rgb : B.rgb;
  }
  // light unsharp mask, backed off on strong edges (those belong to FXAA)
  float3 blur = (NW.rgb + NE.rgb + SW.rgb + SE.rgb) * 0.25;
  col += (M.rgb - blur) * uSharpen * (1.0 - smoothstep(0.04, 0.22, contrast));
  // animated, luminance-weighted film grain
  float2 seed = gl_FragCoord.xy + frac(uTime * float2(7.31, 3.17)) * float2(311.7, 173.3);
  float g = hash12(seed) + hash12(seed + 57.3) - 1.0;
  float l = dot(col, float3(0.299, 0.587, 0.114));
  col += g * uGrain * lerp(1.0, 0.30, smoothstep(0.25, 0.9, l)) * (0.35 + 0.65 * smoothstep(0.0, 0.08, l));
  // dither against banding in the sky gradients
  col += (hash12(gl_FragCoord.xy * 1.37 + 11.0) + hash12(gl_FragCoord.xy * 0.71 + 3.0) - 1.0) / 255.0;
  gl_FragColor = float4(col, 1.0);
}

   
[mutating] void run_motion(){
  float4 c0 = texture2D(tColor, vUv);
  float d = texture2D(tDepth, vUv).r;
  if (d < 0.05) { gl_FragColor = c0; return; }
  float4 wp = mul(uInvViewProj,float4(vUv*2-1,d*2-1,1)); wp /= wp.w;
  float4 pc = mul(uPrevViewProj,wp);
  float2 puv = pc.xy / max(pc.w, 1e-4) * 0.5 + 0.5;
  float2 vel = (vUv - puv) * uShutter;
  float len = length(vel);
  if (pc.w <= 0.0 || len * uRes.y < 0.75) { gl_FragColor = c0; return; }
  vel *= min(1.0, 0.018 / len);
  float j = ign(gl_FragCoord.xy) - 0.5;
  float3 acc = c0.rgb; float ws = 1.0;
  for (int i = 0; i < 9; i++) {
    float2 uv = vUv + vel * ((float(i) + 0.5 + j) / 9.0 - 0.5);
    float w = texture2D(tDepth, uv).r < 0.05 ? 0.0 : 1.0;
    acc += texture2D(tColor, uv).rgb * w; ws += w;
  }
  gl_FragColor = float4(acc / ws, 1.0);
}
};
struct VertexInput{float2 corner:TEXCOORD0;};
struct VertexOutput{float4 position:SV_Position;float2 uv:TEXCOORD0;};
[shader("vertex")] VertexOutput vertexMain(VertexInput i){VertexOutput o;o.position=float4(i.corner*2-1,0,1);o.uv=i.corner;return o;}
[shader("fragment")] float4 fragmentMain(VertexOutput i):SV_Target{PostAlgorithm a=(PostAlgorithm)0;a.vUv=i.uv;a.gl_FragCoord=float4(i.position.x,1.0/gPost.dimensions.y-i.position.y,i.position.zw);int kind=int(gPost.settings.x);
if(kind==0)a.run_depth();
else if(kind==1)a.run_ao();
else if(kind==2)a.run_volume();
else if(kind==3)a.run_blur();
else if(kind==4)a.run_composite();
else if(kind==5)a.run_down();
else if(kind==6)a.run_up();
else if(kind==7)a.run_streak();
else if(kind==8)a.run_adapt();
else if(kind==9)a.run_dirt();
else if(kind==10)a.run_grade();
else if(kind==11)a.run_final();
else if(kind==12)a.run_motion();
return a.gl_FragColor;}
