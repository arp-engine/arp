#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "core/ownership/lifetime_epoch.h"
#include "core/text/number_format.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/descriptor_buffer_binding_range.h"
#include "rhi/frontend/model/memory_cache_budget.h"
#include "rhi/frontend/model/pipeline_state.h"
#include "rhi/frontend/model/shader_reflection.h"
#include "rhi/frontend/model/viewport_state.h"
#include "rhi/frontend/resource/resource_registration.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_result.h"
#include "rhi/gpu_subpass.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/shader_buffer_member_memory.h"
#include "rhi/semantics/subpass_input_lowering.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace arp::shader {
class GeneratedShaderArtifactSet;
struct ShaderReflection;
enum class ShaderStage;
enum class TargetBackend;
enum class BindingType;
} // namespace arp::shader

namespace arp::rhi {

struct OriginalSynchronousComputeCreationBudget;
struct OriginalSynchronousGraphicsCreationBudget;
struct OriginalAcceptedPipelineFactoryBudget;
struct OriginalRenderPassPreparationRequest;
class GpuDevice;
class PipelinePublicationIssuer;
class BindlessAuthorization;
struct BindlessPackageModule;
class OriginalComputePipelineCreation;
class OriginalGraphicsPipelineCreation;
class OriginalSingleEntryPipelineInput;
class OriginalGraphicsPipelineInput;
class RenderPipeline;
class ComputePipeline;

enum class ShaderSourceLanguage { Slang };

struct ShaderEntrypoint {
    core::pmr::String modulePath{&core::defaultCpuMemoryResource()};
    core::pmr::String entryPoint{&core::defaultCpuMemoryResource()};
    ShaderStage stage = ShaderStage::None;
    ShaderSourceLanguage sourceLanguage = ShaderSourceLanguage::Slang;
    // Metal dispatch lowering consumes the compiled threadgroup dimensions
    // for the selected entry point. Zero means the reflection contract did
    // not provide executable dimensions.
    std::uint32_t computeWorkgroupSizeX = 0;
    std::uint32_t computeWorkgroupSizeY = 0;
    std::uint32_t computeWorkgroupSizeZ = 0;
    /// True only when the selected fragment entry point writes the explicit
    /// layered-rendering array-index ABI. The bit is reflected from shader
    /// source and is part of pipeline identity; Metal must not infer it from
    /// a texture view's layer count.
    bool writesRenderTargetArrayIndex = false;

    bool matchesDefinition(const ShaderEntrypoint& other) const noexcept
    {
        return modulePath == other.modulePath && entryPoint == other.entryPoint
            && stage == other.stage && sourceLanguage == other.sourceLanguage
            && computeWorkgroupSizeX == other.computeWorkgroupSizeX
            && computeWorkgroupSizeY == other.computeWorkgroupSizeY
            && computeWorkgroupSizeZ == other.computeWorkgroupSizeZ
            && writesRenderTargetArrayIndex == other.writesRenderTargetArrayIndex;
    }
};

struct ShaderGeneratedArtifacts {
    core::pmr::String spirvPath{&core::defaultCpuMemoryResource()};
    core::pmr::String mslPath{&core::defaultCpuMemoryResource()};
    core::pmr::String wgslPath{&core::defaultCpuMemoryResource()};
    core::pmr::String reflectionPath{&core::defaultCpuMemoryResource()};
    core::pmr::String publicationPath{&core::defaultCpuMemoryResource()};
};

/// Convert an authored descriptor layout entry into the reflection ABI used by
/// pipeline validation. Keep semantic flags such as depthTexture in this
/// conversion; aggregate initializers that copy only type/stages are lossy.
ARP_API ShaderReflectionBinding makeShaderReflectionBinding(
    const std::uint32_t set, const DescriptorBindingDesc& descriptor);

inline constexpr std::string_view kMetalGpuCountedIndirectContractVersion =
    "MetalGpuCountedIndirect/1";
inline constexpr std::string_view kMetalTessellationContractVersion = "MetalTessellation/1";

ARP_API bool hasMetalGpuCountedIndirectMaskAbi(const ShaderReflectionDesc& reflection);

ARP_API bool hasMetalTessellationAbi(
    const ShaderReflectionDesc& reflection, std::uint32_t patchControlPointCount);

/// Validates one render-graph input-attachment route against logical shader
/// reflection.  This is intentionally backend-neutral: Vulkan consumes the
/// logical InputAttachment and WebGPU consumes a generated physical artifact,
/// but both must agree on the same set/binding and FrameGraph attachment.
ARP_API ValidationResult validateSubpassInputBindingAgainstReflection(
    const ShaderReflectionDesc& reflection,
    const semantics::SubpassInputBindingReference& reference);

struct ShaderPackageDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    core::pmr::String slangModulePath{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ShaderEntrypoint> entrypoints{&core::defaultCpuMemoryResource()};
    ShaderGeneratedArtifacts artifacts;
    ShaderReflectionDesc reflection;
    bool backendFallbacksHiddenFromUpperLayer = true;
    bool nativeHandleExposedToUpperLayer = false;
    /// True only after the package's generated reflection artifact has been
    /// loaded and its source/target identity has been validated. Runtime
    /// package consumers must not continue with hand-authored reflection when
    /// this is false.
    bool generatedReflectionHydrated = false;
    core::SharedPtr<const shader::GeneratedShaderArtifactSet> generatedArtifactSet;
};

// Pure custody/binding gates, not optional-feature execution authority. Null
// may validate path-only declarations; native ordinary consumers require input.
ARP_API ValidationResult validateGeneratedShaderPackageInput(
    const ShaderPackageDesc&, bool required = true);
ARP_API ValidationResult validateGeneratedShaderPackageSource(const ShaderPackageDesc&,
    const core::SharedPtr<const shader::GeneratedShaderArtifactSet>&,
    std::string_view publicationPath);
ARP_API bool generatedShaderPackageArtifactsEqual(
    const ShaderPackageDesc&, const ShaderPackageDesc&) noexcept;
ARP_API std::uint64_t hashGeneratedShaderPackageArtifacts(const ShaderPackageDesc&) noexcept;

struct GeneratedShaderTargetInput {
    const core::pmr::Vector<std::uint8_t>* bytes = nullptr;
    const core::pmr::Vector<std::uint32_t>* spirvWords = nullptr;
    std::string_view text;
};

ARP_API ValidationResult selectGeneratedShaderPackageTarget(
    const ShaderPackageDesc&, shader::TargetBackend, GeneratedShaderTargetInput&);

ARP_API bool hasShaderPathSuffix(const std::pmr::string& path, const std::pmr::string& suffix);

ARP_API std::uint64_t hashShaderString(std::uint64_t hash, const std::pmr::string& value);

ARP_API std::uint64_t hashShaderValue(std::uint64_t hash, std::uint64_t value);

ARP_API std::uint64_t stableShaderPackageHash(const ShaderPackageDesc& desc);

ARP_API std::optional<ShaderStage> parseShaderReflectionPushConstantStages(
    const std::pmr::string& encoded);

ARP_API ValidationResult validateShaderPackageAuthorization(
    const ShaderPackageDesc& desc, bool authorizedBindless);

ARP_API ValidationResult validateShaderPackageSourcePaths(const ShaderPackageDesc& desc);

ARP_API ValidationResult validateShaderPackageAuxiliaryPaths(const ShaderPackageDesc& desc);

// Logical interface facts only; never target availability or native authority.
ARP_API ValidationResult validateShaderPackageInterface(const ShaderPackageDesc& desc);

ARP_API ValidationResult validateShaderPackageImpl(
    const ShaderPackageDesc& desc, bool authorizedBindless);

ARP_API ValidationResult validateShaderPackage(const ShaderPackageDesc& desc);

// Used only by backend factories after consuming a device-issued ticket tied to
// an immutable, hash-verified bindless package. Ordinary pipeline paths remain
// closed to bindless reflection.
ARP_API ValidationResult validateAuthorizedBindlessShaderPackage(const ShaderPackageDesc& desc);

ARP_API const DescriptorLayoutDesc* findPipelineDescriptorLayout(
    const PipelineLayoutDesc& layout, const std::pmr::string& layoutName);

ARP_API const DescriptorBindingDesc* findDescriptorBinding(
    const DescriptorLayoutDesc& layout, const ShaderReflectionBinding& binding);

ARP_API ValidationResult validateDescriptorSetBindingAgainstReflection(
    const PipelineLayoutDesc& layout, const ShaderReflectionBinding& binding);

ARP_API ValidationResult validateDescriptorTableBindingAgainstReflection(
    const PipelineLayoutDesc& layout, const ShaderReflectionBinding& binding);

ARP_API std::optional<ShaderStage> parseShaderReflectionPushConstantStages(
    const std::pmr::string& encoded);

ARP_API ValidationResult validatePipelineLayoutAgainstShaderReflection(
    const PipelineLayoutDesc& layout, const ShaderReflectionDesc& reflection);

ARP_API PipelineLayoutDesc buildPipelineLayoutDescFromShaderReflection(
    const ShaderReflectionDesc& reflection);

class ARP_API PipelineLayout : public core::SharedObjectIdentity, public OriginalRegisteredObject {
public:
    PipelineLayout() : OriginalRegisteredObject(OriginalRegisteredResourceKind::PipelineLayout) {}

    virtual ~PipelineLayout() = default;

    // Immutable correspondence caches observe lifetime without retaining the
    // public wrapper. Cold creation owns this core-allocated epoch.
    core::LifetimeEpoch::Ticket lifetimeTicket() const noexcept { return lifetime_.ticket(); }

    virtual const PipelineLayoutDesc& desc() const = 0;
    virtual std::uint32_t descriptorSetCount() const = 0;
    virtual std::uint32_t descriptorTableCount() const = 0;
    virtual std::uint32_t pushConstantByteCount() const = 0;
    virtual bool backendFallbacksHiddenFromUpperLayer() const = 0;
    virtual bool nativeHandleExposedToUpperLayer() const = 0;

private:
    core::LifetimeEpoch lifetime_;
};

struct RenderPipelineDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    const PipelineLayout* layout = nullptr;
    const ShaderPackageDesc* shaderPackage = nullptr;
    ShaderEntrypoint vertexShader;
    ShaderEntrypoint fragmentShader;
    TextureFormat colorFormat = TextureFormat::Unknown;
    TextureFormat depthFormat = TextureFormat::Unknown;
    core::pmr::Vector<ColorTargetState> colorTargets{&core::defaultCpuMemoryResource()};
    DepthStencilState depthStencil;
    CullMode cullMode = CullMode::None;
    FrontFace frontFace = FrontFace::CounterClockwise;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    MultisampleState multisample;
    bool hasViewport = false;
    ViewportState viewport;
    bool hasScissor = false;
    ScissorState scissor;
    /// Opt-in: pipeline will receive viewport/scissor via the dynamic
    /// setViewport/setScissor commands at record time instead of using the
    /// static viewport/scissor fields above. Vulkan emits
    /// VkPipelineDynamicStateCreateInfo with VK_DYNAMIC_STATE_VIEWPORT +
    /// VK_DYNAMIC_STATE_SCISSOR (pViewports/pScissors left null, counts=1).
    /// Metal/WebGPU/Null ignore this flag for pipeline creation (their native
    /// model is encoder-side dynamic state) but still honor the L2 gate
    /// ("pipeline must be bound before setViewport"). Mutually exclusive with
    /// hasViewport/hasScissor - mixing static + dynamic viewport/scissor on
    /// one pipeline is rejected by validateRenderPipelineState with [VS-E017]
    /// (AGENTS.md RHI Rule 4: no native defaults, no implicit state).
    bool dynamicViewportScissor = false;
    core::pmr::Vector<VertexBufferLayoutDesc> vertexBuffers{&core::defaultCpuMemoryResource()};
    /// Subpass index this pipeline targets within a multi-subpass render pass
    /// (0 = first/only subpass, the default). Backends that create a
    /// render-pass-compatible VkPipeline use this as VkGraphicsPipelineCreateInfo::subpass.
    /// Prototype: only subpass 0 (single-subpass) is exercised by current
    /// renderers; non-zero values are wired through for native multi-subpass
    /// pipeline creation but not yet renderer-validated.
    std::uint32_t subpassIndex = 0;
    /// Full render-pass compatibility contract for APIs whose graphics
    /// pipeline is created against a concrete render pass (Vulkan). Empty
    /// means the legacy single-subpass contract derived from this pipeline's
    /// colorTargets/depthStencil fields.
    RenderPassCompatibilityDesc renderPassCompatibility;
    /// Tessellation entry points are required by the PatchList lowering. They
    /// remain empty for all non-patch topologies. Metal consumes the explicit
    /// control-point count and the generated tessellation ABI; it must not
    /// reinterpret PatchList as triangles.
    ShaderEntrypoint tessellationControlShader;
    ShaderEntrypoint tessellationEvaluationShader;
    std::uint32_t patchControlPointCount = 0;
};

struct ComputePipelineDesc {
    core::pmr::String label{&core::defaultCpuMemoryResource()};
    const PipelineLayout* layout = nullptr;
    const ShaderPackageDesc* shaderPackage = nullptr;
    ShaderEntrypoint computeShader;
};

struct PipelineValidationReport {
    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    Backend backend = Backend::Null;
    std::uint32_t entrypointCount = 0;
    std::uint32_t descriptorBindingCount = 0;
    std::uint32_t descriptorLayoutCount = 0;
    std::uint32_t descriptorSetCount = 0;
    std::uint32_t descriptorTableCount = 0;
    std::uint32_t pushConstantBytes = 0;
    bool shaderPackageValidated = false;
    bool reflectionMatched = false;
    bool backendFallbacksHiddenFromUpperLayer = true;
    bool nativeHandleExposedToUpperLayer = false;
    std::uint32_t colorTargetCount = 0;
    std::pmr::vector<TextureFormat> colorFormats{&core::defaultCpuMemoryResource()};
    TextureFormat depthStencilFormat = TextureFormat::Unknown;
    std::uint32_t sampleCount = 1;
    bool blendStateValidated = false;
    bool colorWriteMaskValidated = false;
    bool stencilStateValidated = false;
    bool depthBiasStateValidated = false;
    bool rasterStateValidated = false;
    bool topologyValidated = false;
    bool msaaStateValidated = false;
    bool resolveStateValidated = false;
    bool viewportScissorStateValidated = false;
    bool depthOnlyStateValidated = false;
    bool unsupportedStateDiagnosed = false;
    bool pipelineCacheKeyStable = false;
    std::uint64_t pipelineCacheKey = 0;
    /// Backend lowering may source selected-entrypoint metadata from the
    /// generated reflection artifact rather than a hand-built package view.
    /// These fields are transport-only and remain backend-neutral.
    bool selectedFragmentWritesRenderTargetArrayIndex = false;
    std::uint32_t selectedComputeWorkgroupSizeX = 0;
    std::uint32_t selectedComputeWorkgroupSizeY = 0;
    std::uint32_t selectedComputeWorkgroupSizeZ = 0;
};

// Private factory custody of exact original layout and copied package metadata.
// Paths/hydration are metadata only, never immutable native artifact evidence.
class OriginalRegisteredPipeline : public OriginalRegisteredObject {
    friend class PipelinePublicationIssuer;
    friend class GpuDevice;

public:
    static ARP_API Result<std::shared_ptr<ComputePipeline>> createCompute(GpuDevice&,
        const std::shared_ptr<const OriginalSingleEntryPipelineInput>&,
        const std::shared_ptr<PipelineLayout>&,
        const ComputePipelineDesc&,
        const OriginalSynchronousComputeCreationBudget&,
        const OriginalAcceptedPipelineFactoryBudget&,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);
    static ARP_API Result<std::shared_ptr<RenderPipeline>> createGraphics(GpuDevice&,
        const OriginalRenderPassPreparationRequest&,
        const std::shared_ptr<const OriginalGraphicsPipelineInput>&,
        const std::shared_ptr<PipelineLayout>&,
        const RenderPipelineDesc&,
        const OriginalSynchronousGraphicsCreationBudget&,
        const OriginalAcceptedPipelineFactoryBudget&,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);

    // The accepted factory records allocation provenance. Shared publication
    // uses that same quota; generic shareUnique cannot claim this receipt.
    template <class T>
    static Result<std::shared_ptr<T>> shareAcceptedOriginal(Result<core::UniquePtr<T>> candidate)
    {
        static_assert(std::is_same_v<T, RenderPipeline> || std::is_same_v<T, ComputePipeline>);
        using SharedResult = Result<std::shared_ptr<T>>;
        if (!candidate)
            return SharedResult::failure(candidate.status());
        auto object = std::move(candidate).takeValue();
        if (!object || !object->originalWrapperQuota_ || !object->originalWrapperCpuBytes_)
            return SharedResult::failure("RHI-ORIGINAL-PIPELINE-SHARED-QUOTA-RECEIPT");
        try {
            core::CpuMemoryQuotaScope scope(object->originalWrapperQuota_);
            auto shared = core::shareUnique(std::move(object));
            shared->originalAcceptedShared_ = true;
            return SharedResult::success(std::move(shared));
        } catch (const std::bad_alloc&) {
            return SharedResult::failure("RHI-ORIGINAL-PIPELINE-SHARED-ALLOCATION");
        }
    }

    bool originalAcceptedSharedQuotaBound() const noexcept
    {
        return originalAcceptedShared_ && originalWrapperQuota_
            && originalWrapperQuota_->limitBytes() == originalWrapperCpuBytes_;
    }

    const auto& originalLayoutOwner() const noexcept { return originalLayoutOwner_; }

    const auto& originalPackageOwner() const noexcept { return originalPackageOwner_; }

    const auto& originalRenderDefinitionOwner() const noexcept { return originalRenderDefinition_; }

    const auto& originalComputeDefinitionOwner() const noexcept
    {
        return originalComputeDefinition_;
    }

    ARP_API const char* independentAcceptedCpuQuotaDiagnostic(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;

    const ShaderPackageDesc* originalShaderPackageMetadata() const noexcept
    {
        return originalPackageOwner_.get();
    }

    const RenderPipelineDesc* originalRenderPipelineDefinition() const noexcept
    {
        return originalRenderDefinition_.get();
    }

    const ComputePipelineDesc* originalComputePipelineDefinition() const noexcept
    {
        return originalComputeDefinition_.get();
    }

    const auto& originalComputeCreation() const noexcept { return originalComputeCreation_; }

    ARP_API const char* originalArtifactComputeDiagnostic() const noexcept;

    const auto& originalGraphicsCreation() const noexcept { return originalGraphicsCreation_; }

    ARP_API const char* originalArtifactGraphicsDiagnostic() const noexcept;

    ARP_API const char* originalDescriptorBufferBindingDiagnostic(
        const OriginalDescriptorBufferBindingRequest& request,
        DescriptorType type,
        std::uint64_t bufferBytes,
        std::uint32_t dynamicOffset) const noexcept;

    ARP_API const char* originalFullDefinitionDiagnostic() const noexcept;

protected:
    explicit OriginalRegisteredPipeline(OriginalRegisteredResourceKind kind) noexcept
        : OriginalRegisteredObject(kind)
    {}

    ~OriginalRegisteredPipeline() = default;

private:
    ARP_API const char* acceptedWrapperSealDiagnostic(
        const std::shared_ptr<const OriginalComputePipelineCreation>& creation) const noexcept;

    ARP_API const char* acceptedWrapperSealDiagnostic(
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation) const noexcept;

    DescriptorBufferBindingLimits originalDescriptorBufferLimits_;
    std::weak_ptr<const OriginalComputePipelineCreation> acceptedComputeWrapperCreation_;
    std::weak_ptr<const OriginalGraphicsPipelineCreation> acceptedGraphicsWrapperCreation_;
    std::shared_ptr<core::CpuMemoryQuota> originalWrapperQuota_;
    std::uint64_t originalWrapperCpuBytes_ = 0u;
    bool originalAcceptedShared_ = false;
    std::shared_ptr<PipelineLayout> originalLayoutOwner_;
    std::shared_ptr<const ShaderPackageDesc> originalPackageOwner_;
    std::shared_ptr<const RenderPipelineDesc> originalRenderDefinition_;
    std::shared_ptr<const ComputePipelineDesc> originalComputeDefinition_;
    std::shared_ptr<const OriginalComputePipelineCreation> originalComputeCreation_;
    std::shared_ptr<const OriginalGraphicsPipelineCreation> originalGraphicsCreation_;
};

// Range requirements only, never a proof of member interpretation, shader
// arithmetic, resource content or execution. Zero alignment is explicitly
// unknown here; descriptor/device alignment validation remains independent.
struct ShaderBufferMemoryRequirement {
    enum class Evidence { None, BinaryDeclaration, ValidatedTargetDeclaration, DriverQuery };
    std::uint64_t sourceOccupiedBytes = 0u, minimumBytes = 0u, alignmentBytes = 0u;
    // /2 admits one complete runtime element and derives capacity from the
    // original bound range. Zero target stride means target layout is unknown;
    // DriverQuery alone never proves member/array-layout equivalence.
    std::uint64_t sourceMinimumBytes = 0u;
    bool hasRuntimeArray = false;
    std::uint64_t sourceRuntimeArrayOffsetBytes = 0u, sourceRuntimeArrayStrideBytes = 0u;
    std::uint64_t targetRuntimeArrayOffsetBytes = 0u, targetRuntimeArrayStrideBytes = 0u;
    std::uint64_t sourceElementCapacity = 0u;
    Evidence evidence = Evidence::None;
};

class ARP_API RenderPipeline : public core::SharedObjectIdentity,
                               public OriginalRegisteredPipeline {
public:
    RenderPipeline(const PipelineLayout* = nullptr, const ShaderReflectionDesc* = nullptr) noexcept;

    const semantics::PushConstantBindingFacts& pushConstantBinding() const noexcept
    {
        return pushConstants_;
    }

    virtual ~RenderPipeline() = default;
    virtual const PipelineLayout* layout() const = 0;
    virtual const PipelineValidationReport& validationReport() const = 0;
    virtual const ShaderReflectionDesc& shaderReflection() const = 0;
    virtual ShaderSourceLanguage shaderSourceLanguage() const = 0;
    virtual bool backendFallbacksHiddenFromUpperLayer() const = 0;
    virtual bool nativeHandleExposedToUpperLayer() const = 0;

    /// Opaque issuer ticket for explicitly authorized BindlessCross pipelines.
    /// Ordinary pipeline implementations return an empty pointer.
    virtual std::shared_ptr<const BindlessAuthorization> bindlessAuthorization() const noexcept
    {
        return {};
    }

    // PreparedGraphicsBinding/1 uses selected retained entries, never inferred
    // descriptor visibility. None keeps unimplemented preparation closed.
    virtual ShaderStage bindlessShaderStages() const noexcept { return ShaderStage::None; }

    // SelectedGraphicsEntry/1 borrows the exact module retained by this
    // authorized factory-created pipeline. Equal reflection is not identity.
    // The authorization keeps the package alive; ordinary/unknown profiles
    // return null. This metadata grants no recording or completion authority.
    virtual const BindlessPackageModule* bindlessShaderModule(
        ShaderStage, std::uint32_t) const noexcept
    {
        return nullptr;
    }

    // OrdinaryGraphicsBufferRange/1 queries factory-frozen declaration or real
    // native reflection facts. Default/unknown profiles fail with empty output.
    virtual const char* bindlessOrdinaryBufferRequirement(ShaderStage,
        std::uint32_t,
        std::uint32_t,
        ShaderBufferMemoryRequirement& output,
        std::uint32_t) const noexcept
    {
        output = {};
        return "RHI-BINDLESS-ORDINARY-RANGE-UNAVAILABLE";
    }

    // OriginalGraphicsMemberMemory/1: factory-frozen static member proof only.
    // Query2 adds runtime-tail member facts, never a bound element capacity.
    // Range-only requirements, caller metadata and ordinary pipelines refuse.
    virtual const char* bindlessOrdinaryBufferMemberMemory(ShaderStage,
        std::uint32_t,
        std::uint32_t,
        ShaderBufferMemberMemory& output,
        std::uint32_t) const noexcept
    {
        output = {};
        return "RHI-BINDLESS-MEMBER-MEMORY-UNAVAILABLE";
    }

    // BindlessGeometryDefinition/1: borrowed immutable, factory-frozen L2
    // layout. It grants no initialized fetch or recording/execution authority.
    // An unsupported backend/version fails closed; callers cannot supply it.
    virtual const core::pmr::Vector<VertexBufferLayoutDesc>* bindlessVertexBuffers(
        std::uint32_t) const noexcept
    {
        return nullptr;
    }

    /// Native render-bundle encoders must validate that the recording
    /// topology matches the consuming pipeline. The default keeps existing
    /// pipeline implementations source-compatible; concrete backends should
    /// return the descriptor's topology when they expose executable bundles.
    virtual PrimitiveTopology primitiveTopology() const { return PrimitiveTopology::TriangleList; }

    /// Pipeline fact consumed by the shared tessellation-factor-buffer
    /// lifecycle. The default keeps existing non-tessellation backends
    /// source-compatible; PatchList backends override it explicitly.
    virtual bool usesPatchListTessellation() const { return false; }

private:
    const semantics::PushConstantBindingFacts pushConstants_;
};

class ARP_API ComputePipeline : public core::SharedObjectIdentity,
                                public OriginalRegisteredPipeline {
public:
    ComputePipeline(
        const PipelineLayout* = nullptr, const ShaderReflectionDesc* = nullptr) noexcept;

    const semantics::PushConstantBindingFacts& pushConstantBinding() const noexcept
    {
        return pushConstants_;
    }

    virtual ~ComputePipeline() = default;
    virtual const PipelineLayout* layout() const = 0;
    virtual const PipelineValidationReport& validationReport() const = 0;
    virtual const ShaderReflectionDesc& shaderReflection() const = 0;
    virtual ShaderSourceLanguage shaderSourceLanguage() const = 0;
    virtual bool backendFallbacksHiddenFromUpperLayer() const = 0;
    virtual bool nativeHandleExposedToUpperLayer() const = 0;

    /// Opaque issuer ticket for explicitly authorized BindlessCross pipelines.
    /// Ordinary pipeline implementations return an empty pointer.
    virtual std::shared_ptr<const BindlessAuthorization> bindlessAuthorization() const noexcept
    {
        return {};
    }

private:
    const semantics::PushConstantBindingFacts pushConstants_;
};

template <class T> struct OriginalRegisteredPipelineTraits {
    using Base = std::conditional_t<std::is_base_of_v<PipelineLayout, T>,
        PipelineLayout,
        std::conditional_t<std::is_base_of_v<RenderPipeline, T>, RenderPipeline, ComputePipeline>>;
    static_assert(std::is_base_of_v<Base, T>);
};

struct PipelineStateValidationResult {
    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    bool unsupportedStateDiagnosed = false;
    std::uint32_t colorTargetCount = 0;
    std::pmr::vector<TextureFormat> colorFormats{&core::defaultCpuMemoryResource()};
    TextureFormat depthStencilFormat = TextureFormat::Unknown;
    std::uint32_t sampleCount = 1;
    bool blendStateValidated = false;
    bool colorWriteMaskValidated = false;
    bool stencilStateValidated = false;
    bool depthBiasStateValidated = false;
    bool rasterStateValidated = false;
    bool topologyValidated = false;
    bool msaaStateValidated = false;
    bool resolveStateValidated = false;
    bool viewportScissorStateValidated = false;
    bool depthOnlyStateValidated = false;
    bool vertexInputStateValidated = false;
    std::uint64_t pipelineCacheKey = 0;
};

ARP_API bool hasColorWriteMask(ColorWriteMask mask);

ARP_API bool isColorRenderTargetFormat(TextureFormat format);

ARP_API bool isDepthStencilFormat(TextureFormat format);

ARP_API bool hasStencilAspect(TextureFormat format);

ARP_API bool isSupportedMultisampleCount(std::uint32_t sampleCount);

ARP_API bool isSupportedPrimitiveTopology(PrimitiveTopology topology);

ARP_API bool isSupportedCullMode(CullMode cullMode);

ARP_API bool isSupportedFrontFace(FrontFace frontFace);

ARP_API std::uint32_t pipelineFloatBits(float value);

ARP_API ColorTargetState fallbackColorTargetState(TextureFormat format);

ARP_API std::uint32_t effectiveColorTargetCount(const RenderPipelineDesc& desc);

ARP_API ColorTargetState effectiveColorTargetAt(
    const RenderPipelineDesc& desc, std::uint32_t index);

ARP_API TextureFormat effectiveDepthStencilFormat(const RenderPipelineDesc& desc);

ARP_API bool renderPipelineHasDepthStencilState(const RenderPipelineDesc& desc);

ARP_API bool isDepthOnlyRenderPipeline(const RenderPipelineDesc& desc);

// Forward declaration: stablePipelineLayoutKey is defined below (after the
// render/compute state-key functions) but is used by those keys to fold the
// FULL pipeline layout (every descriptor set, binding, table and push-constant
// range) into the cache key. See the definition for the hashed fields.
ARP_API std::uint64_t stablePipelineLayoutKey(const PipelineLayoutDesc& desc);

ARP_API std::uint64_t stableRenderPipelineStateKey(const RenderPipelineDesc& desc);

ARP_API bool renderPipelineRequiresResolve(const RenderPipelineDesc& desc);

ARP_API PipelineStateValidationResult validateRenderPipelineState(const RenderPipelineDesc& desc);

/// Stable hash for a compute pipeline state. Combines the shader package
/// hash with the compute entrypoint path/name and a layout-derived key.
/// Used as the cache key for PipelineCache compute pipeline lookup.
ARP_API std::uint64_t stableComputePipelineStateKey(const ComputePipelineDesc& desc);

/// L2 compute pipeline state validation result. Mirrors the shape of
/// `PipelineStateValidationResult` (render) but only carries the compute-
/// relevant validation flags. Like the render variant, this is the shared L2
/// state validator (no device-level reflection checks); device-level
/// `validateComputePipeline` still owns the full reflection/layout match.
struct ComputePipelineStateValidationResult {
    bool success = false;
    core::pmr::String diagnostics{&core::defaultCpuMemoryResource()};
    bool unsupportedStateDiagnosed = false;
    bool shaderStateValidated = false;
    bool layoutStateValidated = false;
    bool pushConstantStateValidated = false;
    bool descriptorBindingStateValidated = false;
    std::uint64_t pipelineCacheKey = 0;
    bool pipelineCacheKeyStable = false;
};

/// Shared L2 compute pipeline state validator. Runs the compute-specific
/// state checks (layout present, shader package present, compute entrypoint
/// is a Slang compute-stage shader) that every backend must satisfy before
/// native pipeline creation. Device-level reflection/layout match checks
/// remain in each backend's `validateComputePipeline` (mirroring the render
/// split between `validateRenderPipelineState` and `validateRenderPipeline`).
/// `lowerComputePipelineState` runs this first so a descriptor that fails
/// L2 state validation produces a deterministic diagnostic failure rather
/// than reaching the native compute pipeline builder.
ARP_API ComputePipelineStateValidationResult validateComputePipelineState(
    const ComputePipelineDesc& desc);

/// Stable hash for a pipeline layout descriptor. Used as the cache key for
/// PipelineCache layout lookup.
ARP_API std::uint64_t stablePipelineLayoutKey(const PipelineLayoutDesc& desc);

class GpuDevice;

/// Backend-owned pipeline cache. Stores RenderPipeline, ComputePipeline, and
/// PipelineLayout objects keyed by their stable state hash. On a cache hit,
/// the existing object is returned without creating a new GPU resource; on a
/// miss, the pipeline/layout is created via the device and stored for future
/// reuse.
///
/// The cache is allocator-compliant (core::pmr containers) and does not
/// expose native handles to the upper layer. Lifetime is backend-owned:
/// callers receive non-owning pointers and must not destroy them.
///
/// Fence-gated eviction: entries not hit for maxUnusedFrames frames are
/// evicted when evictStale is called with the current frame serial.
class ARP_API RenderPipelineLease {
public:
    RenderPipelineLease() = default;

    RenderPipelineLease(std::nullptr_t) {}

    RenderPipeline* get() const noexcept;

    RenderPipeline* operator->() const noexcept { return get(); }

    RenderPipeline& operator*() const noexcept { return *get(); }

    explicit operator bool() const noexcept { return get() != nullptr; }

    void reset() noexcept { state_.reset(); }

private:
    friend class PipelineCache;
    struct State;
    core::SharedPtr<State> state_;
};

class ARP_API PipelineCache {
public:
    /// Construct with an explicit CPU memory resource. When omitted, the
    /// process-wide default resource is used. Threaded through to all pmr
    /// members so a backend can bind a per-instance intent/budget (e.g. a
    /// device-scoped arena) instead of silently falling back to the global
    /// default.
    explicit PipelineCache(GpuDevice& device,
        std::pmr::memory_resource* memoryResource = &core::defaultCpuMemoryResource());
    ~PipelineCache();

    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    /// Acquire a render pipeline. Returns a cached pipeline on hit, or
    /// creates and caches a new one on miss. Failure owns the operation's
    /// diagnostic; no mutable cache error slot is consulted.
    Result<RenderPipeline*> acquireRenderPipeline(const RenderPipelineDesc& desc);

    /// Acquire a compute pipeline. Same semantics as acquireRenderPipeline.
    Result<ComputePipeline*> acquireComputePipeline(const ComputePipelineDesc& desc);

    /// Acquire a pipeline layout. Same semantics.
    Result<PipelineLayout*> acquirePipelineLayout(const PipelineLayoutDesc& desc);

    // Cold, externally serialized preparation. Leases own frozen definitions
    // and layouts across stale eviction/cache teardown. Hashes only select
    // candidates; complete descriptor identity is checked before every hit.
    Result<RenderPipelineLease> acquireRenderPipelineLease(const RenderPipelineDesc& desc);
    Result<core::SharedPtr<PipelineLayout>> acquireSharedPipelineLayout(
        const PipelineLayoutDesc& desc);

    /// Mark the current frame as complete. All entries hit during this frame
    /// have their lastUsedFrameSerial updated.
    void onFrameComplete();

    /// Evict entries that have not been hit for at least maxUnusedFrames
    /// frames. Called after onFrameComplete with the current frame serial.
    void evictStale(std::uint64_t currentFrameSerial, std::uint32_t maxUnusedFrames);
    /// Release CPU cache ownership at an explicit teardown boundary. This
    /// invalidates borrowed cache pointers; it does not prove GPU completion.
    void clearForShutdown();

    std::uint32_t renderPipelineHitCount() const noexcept { return renderHitCount_; }

    std::uint32_t renderPipelineMissCount() const noexcept { return renderMissCount_; }

    std::uint32_t computePipelineHitCount() const noexcept { return computeHitCount_; }

    std::uint32_t computePipelineMissCount() const noexcept { return computeMissCount_; }

    std::uint32_t layoutHitCount() const noexcept { return layoutHitCount_; }

    std::uint32_t layoutMissCount() const noexcept { return layoutMissCount_; }

    std::uint32_t entryCount() const noexcept;

    /// Must be called before the first cache entry is created. An invalid or
    /// late policy is rejected without changing cache state.
    Status configureBudget(const semantics::CacheBudget& budget) noexcept;
    semantics::CacheBudgetStats budgetStats() const noexcept;

    /// Reset all telemetry counters (for testing).
    void resetTelemetry();

private:
    struct RenderEntry {
        arp::core::UniquePtr<RenderPipeline> pipeline;
        std::uint64_t lastUsedFrameSerial = 0;
    };

    struct ComputeEntry {
        arp::core::UniquePtr<ComputePipeline> pipeline;
        std::uint64_t lastUsedFrameSerial = 0;
    };

    struct LayoutEntry {
        arp::core::UniquePtr<PipelineLayout> layout;
        std::uint64_t lastUsedFrameSerial = 0;
    };

    GpuDevice& device_;
    std::pmr::memory_resource* memoryResource_;
    core::pmr::UnorderedMap<std::uint64_t, RenderEntry> renderCache_;
    core::pmr::UnorderedMap<std::uint64_t, ComputeEntry> computeCache_;
    core::pmr::UnorderedMap<std::uint64_t, LayoutEntry> layoutCache_;

    struct SharedRenderEntry {
        std::uint64_t key = 0;
        core::SharedPtr<RenderPipelineLease::State> state;
        std::uint64_t lastUsedFrameSerial = 0;
    };

    struct SharedLayoutEntry {
        std::uint64_t key = 0;
        core::SharedPtr<PipelineLayout> layout;
        std::uint64_t lastUsedFrameSerial = 0;
    };

    core::pmr::Vector<SharedRenderEntry> sharedRenderCache_;
    core::pmr::Vector<SharedLayoutEntry> sharedLayoutCache_;
    std::uint64_t currentFrameSerial_ = 0;
    std::uint32_t renderHitCount_ = 0;
    std::uint32_t renderMissCount_ = 0;
    std::uint32_t computeHitCount_ = 0;
    std::uint32_t computeMissCount_ = 0;
    std::uint32_t layoutHitCount_ = 0;
    std::uint32_t layoutMissCount_ = 0;
    semantics::CacheBudget budget_;
    std::uint64_t peakEntryCount_ = 0u;
    std::uint64_t budgetRejectionCount_ = 0u;
    Status failure(Status status) const noexcept;
};

} // namespace arp::rhi

namespace arp::shader {
class SingleEntryShaderArtifact;
class GraphicsShaderModuleArtifact;
} // namespace arp::shader

namespace arp::rhi {

class VertexInputConsumptionContract;
ARP_API ValidationResult validateReflectedVertexInput(
    const VertexInputConsumptionContract&, const shader::ShaderReflection&);
ARP_API ValidationResult validateSingleEntryVertexInput(
    const VertexInputConsumptionContract&, const shader::SingleEntryShaderArtifact&);

ARP_API std::optional<DescriptorType> descriptorTypeFromShaderBinding(shader::BindingType) noexcept;

ARP_API std::optional<ShaderStage> shaderStageFromCompilerStage(shader::ShaderStage stage) noexcept;

// Sealed startup facts only; the caller supplies quota scope and owns the result.
ARP_API ValidationResult populateSingleEntryShaderInterface(
    const shader::SingleEntryShaderArtifact&, ShaderPackageDesc&);

// Versioned deterministic metadata merge. It grants no artifact/native proof.
class ARP_API GraphicsShaderInterfaceMerger final {
public:
    static ValidationResult merge(std::uint32_t contractVersion,
        const ShaderPackageDesc& vertex,
        const ShaderPackageDesc& fragment,
        ShaderPackageDesc& output);
};

// Vertex-only is an explicit selected profile used by depth-only providers.
ARP_API ValidationResult populateSelectedGraphicsShaderInterface(
    const shader::SingleEntryShaderArtifact& vertex,
    const shader::SingleEntryShaderArtifact* fragment,
    ShaderPackageDesc&);
ARP_API ValidationResult populateGraphicsModuleShaderInterface(
    const shader::GraphicsShaderModuleArtifact&, ShaderPackageDesc&);

// OriginalAvailableTargetRuntimeLengthInput/1 cold memory conversion only.
// Generic package validation still rejects the resulting missing-MSL package.
ARP_API ValidationResult populateRuntimeLengthShaderInterface(
    const std::shared_ptr<const shader::SingleEntryShaderArtifact>&, ShaderPackageDesc&);
ARP_API ValidationResult populateRuntimeLengthShaderInterface(
    const std::shared_ptr<const shader::GraphicsShaderModuleArtifact>&, ShaderPackageDesc&);

// Copy artifact-owned ABI facts from validated reflection. Logical descriptor
// bindings are authored/merged separately and remain untouched.
ARP_API void copyArtifactOwnedShaderReflection(
    ShaderReflectionDesc&, const shader::ShaderReflection&);

} // namespace arp::rhi

namespace arp::rhi::semantics {

/// Validate the bound layout and its push-constant range before recording.
/// If reflection is provided, its push-constant contract must match the layout.
ARP_API ValidationResult validatePushConstantBinding(const PipelineLayout* pipelineLayout,
    ShaderStage passType,
    ShaderStage stages,
    std::uint32_t offsetBytes,
    std::uint32_t sizeBytes,
    const ShaderReflectionDesc* reflection = nullptr);

// Runtime consumes the factory-frozen numerical ABI; Full audits the source.
ARP_API ValidationResult validatePushConstantBinding(const PushConstantBindingFacts&,
    const PipelineLayout*,
    ShaderStage passType,
    ShaderStage stages,
    std::uint32_t offsetBytes,
    std::uint32_t sizeBytes,
    const ShaderReflectionDesc*,
    CommandValidationMode);

} // namespace arp::rhi::semantics
