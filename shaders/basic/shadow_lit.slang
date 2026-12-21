struct BasicShadowFrameConstants
{
    float4x4 viewProjection;
    float4x4 lightViewProjection;
    float4 shadowParameters;
};

struct BasicForwardPushConstants
{
    float4 baseColor;
    float4 directionIntensity;
    float4 lightColor;
    float4 ambientColor;
    float4 flags;
};

#define ARP_SAMPLED_DEPTH(name) Texture2D<float> name
[[vk::binding(0, 0)]] ConstantBuffer<BasicShadowFrameConstants> BasicFrame;
[[vk::binding(1, 0)]] Texture2D<float4> BasicColor;
[[vk::binding(2, 0)]] SamplerState BasicSampler;
[[vk::binding(3, 0)]] ARP_SAMPLED_DEPTH(ShadowMap);
[[vk::push_constant]] BasicForwardPushConstants BasicMaterial;

struct VertexInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
};
struct VertexOutput
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float3 shadow : TEXCOORD1;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    float4 world = float4(input.position, 1.0);
    output.position = mul(BasicFrame.viewProjection, world);
    output.normal = input.normal;
    output.uv = input.uv;
    // The directional light uses orthographic projection, w = 1.
    float3 clip = mul(BasicFrame.lightViewProjection, world).xyz;
    output.shadow = float3(clip.xy * 0.5 + 0.5, clip.z - BasicFrame.shadowParameters.x);
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float4 albedo = BasicMaterial.baseColor;
    if (BasicMaterial.flags.x > 0.5)
        albedo *= BasicColor.Sample(BasicSampler, input.uv);
    float cosine = dot(normalize(input.normal), -BasicMaterial.directionIntensity.xyz);
    float lambert = BasicMaterial.flags.y > 0.5 ? abs(cosine) : max(cosine, 0.0);
    float3 s = input.shadow;
    // Outside the declared light volume only the unoccluded contribution applies.
    if (all(s >= 0.0) && all(s.xy < 1.0) && s.z <= 1.0)
    {
        uint width, height;
        ShadowMap.GetDimensions(width, height);
        int2 pixel = int2(s.xy * float2(width, height));
        if (s.z > ShadowMap.Load(int3(pixel, 0)))
            lambert = 0.0;
    }
    float3 irradiance = BasicMaterial.ambientColor.rgb
        + BasicMaterial.lightColor.rgb * BasicMaterial.directionIntensity.w * lambert;
    return float4(albedo.rgb * irradiance, 1.0);
}
