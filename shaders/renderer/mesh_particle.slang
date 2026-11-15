struct MeshParticlePushConstants
{
    float4x4 viewProjection;
    uint visualFamily;
    uint pad0;
    uint pad1;
    uint pad2;
};

[[vk::push_constant]]
MeshParticlePushConstants gMeshParticles;

struct VertexInput
{
    float3 worldPosition : POSITION0;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    output.position = mul(gMeshParticles.viewProjection, float4(input.worldPosition, 1.0));
    output.color = input.color;
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float edge = saturate(1.0 - abs(input.uv.x - 0.5) * 1.2 - abs(input.uv.y - 0.5) * 1.2);
    float alpha = input.color.a * (0.75 + edge * 0.25);
    return float4(input.color.rgb * alpha, alpha);
}
