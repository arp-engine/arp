#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/gpu_common.h"
#include "rhi/gpu_resource_types.h"

namespace arp::rhi {

// ColorBlendFactors/1: component color factors use RGB in the color equation
// and the corresponding alpha component in the alpha equation. Preserve IDs.
enum class BlendFactor {
    Zero = 0,
    One = 1,
    SrcAlpha = 2,
    OneMinusSrcAlpha = 3,
    DstAlpha = 4,
    OneMinusDstAlpha = 5,
    SrcColor = 6,
    OneMinusSrcColor = 7,
    DstColor = 8,
    OneMinusDstColor = 9
};

enum class BlendOp { Add, Subtract, ReverseSubtract, Min, Max };

enum class ColorWriteMask : std::uint32_t {
    None = 0,
    Red = 1u << 0,
    Green = 1u << 1,
    Blue = 1u << 2,
    Alpha = 1u << 3,
    All = 0x0fu
};

inline ColorWriteMask operator|(ColorWriteMask lhs, ColorWriteMask rhs)
{
    return static_cast<ColorWriteMask>(
        static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

inline ColorWriteMask operator&(ColorWriteMask lhs, ColorWriteMask rhs)
{
    return static_cast<ColorWriteMask>(
        static_cast<std::uint32_t>(lhs) & static_cast<std::uint32_t>(rhs));
}

// CompareOp is shared with SamplerDesc through the pure gpu_common contract.

enum class StencilOp { Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert };

enum class PrimitiveTopology { TriangleList, TriangleStrip, LineList, PointList, PatchList };

enum class CullMode { None, Front, Back };

enum class FrontFace { CounterClockwise, Clockwise };

struct BlendComponent {
    BlendFactor sourceFactor = BlendFactor::One;
    BlendFactor destinationFactor = BlendFactor::Zero;
    BlendOp operation = BlendOp::Add;
};

struct ColorTargetState {
    TextureFormat format = TextureFormat::Unknown;
    bool blendEnabled = false;
    BlendComponent colorBlend;
    BlendComponent alphaBlend;
    ColorWriteMask writeMask = ColorWriteMask::All;
    bool resolveTargetRequired = false;
};

struct StencilFaceState {
    StencilOp failOp = StencilOp::Keep;
    StencilOp depthFailOp = StencilOp::Keep;
    StencilOp passOp = StencilOp::Keep;
    CompareOp compare = CompareOp::Always;
};

struct DepthStencilState {
    TextureFormat format = TextureFormat::Unknown;
    bool depthTestEnabled = false;
    bool depthWriteEnabled = false;
    CompareOp depthCompare = CompareOp::LessEqual;
    bool stencilEnabled = false;
    StencilFaceState front;
    StencilFaceState back;
    std::uint32_t stencilReadMask = 0xffu;
    std::uint32_t stencilWriteMask = 0xffu;
    bool depthBiasEnabled = false;
    float depthBiasConstantFactor = 0.0f;
    float depthBiasClamp = 0.0f;
    float depthBiasSlopeFactor = 0.0f;
};

struct MultisampleState {
    std::uint32_t sampleCount = 1;
    std::uint64_t sampleMask = 0xffffffffffffffffull;
    bool alphaToCoverageEnabled = false;
};

enum class VertexFormat {
    /// One 32-bit float, without padding or normalization. Null retains the
    /// scalar attribute; Vulkan lowers to R32_SFLOAT, Metal to Float, and
    /// WebGPU to Float32. Buffer stride and attribute offset remain explicit.
    Float32x1,
    Float32x2,
    Float32x3,
    Float32x4
};

/// Per-vertex vs per-instance vertex buffer advance rate. Mirrors
/// Vulkan's VkVertexInputRate, Metal's MTLVertexStepFunction, and
/// WebGPU's WGPUVertexStepMode. An Instance-rate buffer advances once
/// per instance (driven by firstInstance/instanceCount on the draw call),
/// enabling true hardware instancing without baking transforms into vertices.
enum class VertexInputRate { Vertex, Instance };

struct VertexAttributeDesc {
    std::uint32_t shaderLocation = 0;
    std::uint32_t offsetBytes = 0;
    VertexFormat format = VertexFormat::Float32x3;
};

struct VertexBufferLayoutDesc {
    // VertexStreamBinding/1: a logical vertex-stream slot is independent of
    // descriptor bindings and push constants. Backend lowering must preserve
    // all three concurrently, even where the native API shares buffer indices.
    std::uint32_t slot = 0;
    std::uint32_t strideBytes = 0;
    /// How often the buffer advances to the next element. Vertex (default)
    /// advances per vertex; Instance advances once per draw instance.
    VertexInputRate inputRate = VertexInputRate::Vertex;
    core::pmr::Vector<VertexAttributeDesc> attributes{&core::defaultCpuMemoryResource()};
};

} // namespace arp::rhi
