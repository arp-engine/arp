float3 encodeSrgb(float3 linearColor)
{
    float3 c = saturate(linearColor);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055);
}
