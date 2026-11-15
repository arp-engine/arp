// Trail / Beam particle shader (Slang).
// Non-billboard geometry: trail strip segments and beam quads.
// Share push constant layout with particles.slang for compatibility.
//
// ParticleVisualFamily values:
//   Trail = 6  — ordered trail strip with width curve and age-based fade
//   Beam  = 7  — single quad between two endpoints with glow

// Fields: visualFamily (ParticleVisualFamily enum: 6=Trail, 7=Beam),
// isTextured (0/1), trailWidth (world units), beamLength (world units).
struct TrailBeamPushConstants
{
    float4x4 viewProjection;
    uint visualFamily;
    uint isTextured;
    float trailWidth;
    float beamLength;
};

[[vk::push_constant]]
TrailBeamPushConstants gTrailBeam;

static const uint ParticleVisualFamilyTrail = 6;
static const uint ParticleVisualFamilyBeam  = 7;

[[vk::binding(0, 1)]] Texture2D MainTexture;
[[vk::binding(1, 1)]] SamplerState MainSampler;

struct VertexInput
{
    float3 worldPosition  : POSITION0;
    float2 corner         : TEXCOORD0;   // -1..1 strip corner offset
    float  size           : TEXCOORD2;   // (x = size, y = normalizedAge surrogate — reused for trail)
    float  trailIndex     : TEXCOORD3;   // ordering index within trail emitter
    float  normalizedAge  : TEXCOORD4;   // 0..1 age normalized
    float4 color          : COLOR0;
};

struct VertexOutput
{
    float4 position       : SV_Position;
    float2 uv             : TEXCOORD0;
    float  normalizedAge  : TEXCOORD1;
    float4 color          : COLOR0;
};

// --- Trail vertex shader ---
// Each particle is a point in a trail strip. The strip is formed by
// connecting adjacent particles in order (trailIndex).
// The vertex shader offsets each point perpendicular to the view
// direction, producing a ribbon of the configured trailWidth.
[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    float4 clip = mul(gTrailBeam.viewProjection, float4(input.worldPosition, 1.0));

    // Perpendicular offset for strip width (in screen space)
    float widthScale = gTrailBeam.trailWidth * (gTrailBeam.visualFamily == ParticleVisualFamilyBeam ? 0.015 : 0.012);
    float2 screenOffset = float2(
        input.corner.x * widthScale,
        0.0) * max(clip.w, 0.001);
    clip.xy += screenOffset;

    VertexOutput output;
    output.position = clip;
    output.uv = float2(input.corner.x * 0.5 + 0.5, input.trailIndex);
    output.normalizedAge = input.normalizedAge;
    output.color = input.color;
    return output;
}

float4 sampleMainTexture(float2 uv)
{
    if (gTrailBeam.isTextured != 0)
    {
        return MainTexture.Sample(MainSampler, uv);
    }
    return float4(1.0, 1.0, 1.0, 1.0);
}

// --- Trail fragment: fade along the strip ---
float4 computeTrail(float4 baseColor, float2 uv, float normalizedAge)
{
    // Edge fade: soft glow at strip edges
    float edgeFade = saturate(1.0 - abs(uv.x - 0.5) * 3.5);
    edgeFade = pow(edgeFade, 1.8);

    // Age-based fade: newer segments brighter at head
    float ageFade = saturate(1.0 - normalizedAge);
    ageFade = pow(ageFade, 1.4);

    float alpha = baseColor.a * edgeFade * ageFade;
    float3 color = baseColor.rgb * alpha * 1.15;
    return float4(color, alpha);
}

// --- Beam fragment: glow from center ---
float4 computeBeam(float4 baseColor, float2 uv, float normalizedAge)
{
    // Center-weighted glow
    float centerDist = abs(uv.x - 0.5) * 2.0;
    float core = saturate(1.0 - centerDist * 5.5);
    float glow = saturate(1.0 - centerDist * 2.2);
    float outerGlow = saturate(1.0 - centerDist * 0.85);

    float filament = pow(core, 4.0) * 0.85
        + pow(glow, 2.5) * 0.28
        + outerGlow * 0.04;

    // Pulsing intensity
    float pulse = 0.85 + 0.15 * sin(normalizedAge * 6.28 + uv.y * 3.0);

    float alpha = baseColor.a * saturate(filament * pulse);
    float3 color = baseColor.rgb * alpha * 1.3;
    return float4(color, alpha);
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float4 texColor = sampleMainTexture(input.uv);
    float4 baseColor = input.color * texColor;

    if (gTrailBeam.visualFamily == ParticleVisualFamilyBeam)
    {
        return computeBeam(baseColor, input.uv, input.normalizedAge);
    }

    // Trail (default)
    return computeTrail(baseColor, input.uv, input.normalizedAge);
}
