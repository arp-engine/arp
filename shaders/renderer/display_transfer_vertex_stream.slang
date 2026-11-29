// SdrDisplayTransfer/1 input for graphics profiles with explicit vertex streams.
struct TransferInput
{
    float2 clipPosition : POSITION0;
};

struct TransferOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

struct DisplayTransferVertexPushConstants
{
    float4 uvScaleBiasAndEncoding;
};

[[vk::push_constant]] DisplayTransferVertexPushConstants gDisplay;
[[vk::binding(0, 0)]] Texture2D<float4> LinearSceneColor;
[[vk::binding(1, 0)]] SamplerState LinearSceneSampler;

[shader("vertex")]
TransferOutput vertexMain(TransferInput input)
{
    TransferOutput output;
    output.position = float4(input.clipPosition, 0.0, 1.0);
    output.uv = input.clipPosition * 0.5 + 0.5;
    return output;
}

#include "display_transfer_srgb.slang"

[shader("fragment")]
float4 fragmentMain(TransferOutput input) : SV_Target
{
    float2 uv = input.uv;
    uv.y = uv.y * gDisplay.uvScaleBiasAndEncoding.x + gDisplay.uvScaleBiasAndEncoding.y;
    float4 color = LinearSceneColor.Sample(LinearSceneSampler, uv);
    float3 rgb = lerp(saturate(color.rgb), encodeSrgb(color.rgb), gDisplay.uvScaleBiasAndEncoding.z);
    return float4(rgb, color.a);
}
