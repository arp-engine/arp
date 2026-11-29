[[vk::binding(0, 0)]] StructuredBuffer<float4> gPaletteRows;

float4x4 paletteMatrix(uint row, uint index)
{
    uint first = row + 4u * index;
    // GpuSkinningPalette stores the four columns consecutively.
    return transpose(float4x4(gPaletteRows[first], gPaletteRows[first + 1u],
        gPaletteRows[first + 2u], gPaletteRows[first + 3u]));
}
