// PretransformedLayerSurface/1. The renderer supplies world-space positions,
// world-space normals, and the final material UVs. Each draw binds one 2D page.
struct SurfaceFrameConstants
{
    float4x4 viewProjection;
};

struct SurfaceMaterialPushConstants
{
    float4 tintAndAlpha;
    float4 ambientAndCutoff;
    float4 directionToLightAndUnshaded;
    float4 diffuse;
};

[[vk::binding(0, 0)]] ConstantBuffer<SurfaceFrameConstants> SceneFrame;
[[vk::binding(1, 0)]] Texture2D<float4> LayerPage;
[[vk::binding(2, 0)]] SamplerState LayerSampler;
[[vk::push_constant]] SurfaceMaterialPushConstants Material;

struct VertexInput
{
    float3 position : POSITION0;
    float3 normal : NORMAL0;
    float2 uv : TEXCOORD0;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float3 normal : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    output.position = mul(SceneFrame.viewProjection, float4(input.position, 1.0));
    output.normal = input.normal;
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float4 color = LayerPage.Sample(LayerSampler, input.uv) * Material.tintAndAlpha;
    if (color.a < Material.ambientAndCutoff.w)
        discard;
    float lengthSquared = dot(input.normal, input.normal);
    float3 normal = input.normal * rsqrt(max(lengthSquared, 0.000001));
    float lambert = max(dot(normal, Material.directionToLightAndUnshaded.xyz), 0.0);
    float3 lighting = saturate(Material.ambientAndCutoff.xyz + Material.diffuse.xyz * lambert);
    color.rgb *= lerp(lighting, float3(1.0), Material.directionToLightAndUnshaded.w);
    return color;
}
