[[vk::binding(0, 0)]] StructuredBuffer<float4> gPaletteRows;

float4x4 paletteMatrix(uint row, uint index)
{
    uint first = row + 4u * index;
    // The shared palette stores the same row-major matrix as the uniform palette.
    return float4x4(gPaletteRows[first], gPaletteRows[first + 1u],
        gPaletteRows[first + 2u], gPaletteRows[first + 3u]);
}
