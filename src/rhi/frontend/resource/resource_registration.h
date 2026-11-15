#pragma once
#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "core/ownership/lifetime_epoch.h"
#include "rhi/frontend/resource/resource_device_native_loss.h"
#include "rhi/gpu_lifetime.h"
#include "rhi/semantics/resource_lowering.h"

namespace arp::rhi {

class GpuDevice;

enum class OriginalRegisteredResourceKind {
    Buffer,
    Texture,
    TextureView,
    Unsupported,
    PipelineLayout,
    GraphicsPipeline,
    ComputePipeline,
    DescriptorArena,
    Descriptor,
    DescriptorTable,
    Sampler,
    MemoryHeap,
    QueryPool
};

// Independent opt-in; ordinary sampler creation does not acquire original custody.
struct OriginalSamplerRegistrationRequest {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint32_t maxSamplers = 0u;

    constexpr bool requested() const noexcept
    {
        return contractVersion || prototypeOptIn || maxSamplers;
    }

    constexpr const char* diagnostic() const noexcept
    {
        if (!requested())
            return nullptr;
        if (contractVersion != 1u)
            return "RHI-ORIGINAL-SAMPLER-REGISTRATION-VERSION";
        if (!prototypeOptIn)
            return "RHI-ORIGINAL-SAMPLER-REGISTRATION-OPT-IN";
        return maxSamplers ? nullptr : "RHI-ORIGINAL-SAMPLER-REGISTRATION-CAPACITY";
    }
};

// Independent factory-provenance request; no placement or completion authority.
struct OriginalHeapRegistrationRequest {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint32_t maxHeaps = 0u;

    constexpr bool requested() const noexcept
    {
        return contractVersion || prototypeOptIn || maxHeaps;
    }

    constexpr const char* diagnostic() const noexcept
    {
        if (!requested())
            return nullptr;
        if (contractVersion != 1u)
            return "RHI-ORIGINAL-HEAP-REGISTRATION-VERSION";
        if (!prototypeOptIn)
            return "RHI-ORIGINAL-HEAP-REGISTRATION-OPT-IN";
        return maxHeaps ? nullptr : "RHI-ORIGINAL-HEAP-REGISTRATION-CAPACITY";
    }
};

struct OriginalQueryRegistrationRequest {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint32_t maxQueryPools = 0u;

    constexpr bool requested() const noexcept
    {
        return contractVersion || prototypeOptIn || maxQueryPools;
    }

    constexpr const char* diagnostic() const noexcept
    {
        if (!requested())
            return nullptr;
        if (contractVersion != 1u)
            return "RHI-ORIGINAL-QUERY-REGISTRATION-VERSION";
        if (!prototypeOptIn)
            return "RHI-ORIGINAL-QUERY-REGISTRATION-OPT-IN";
        return maxQueryPools ? nullptr : "RHI-ORIGINAL-QUERY-REGISTRATION-CAPACITY";
    }
};

struct OriginalResourceRegistrationBudget {
    std::uint32_t contractVersion = 0u;
    bool prototypeOptIn = false;
    std::uint32_t maxBuffers = 0u, maxTextures = 0u, maxTextureViews = 0u, maxRetainedOwners = 0u;
    std::uint64_t maxCpuMetadataBytes = 0u;
    std::uint32_t maxPipelineLayouts = 0u, maxGraphicsPipelines = 0u, maxComputePipelines = 0u;
    std::uint32_t maxDescriptorArenas = 0u, maxDescriptorSets = 0u, maxDescriptorTables = 0u;
    OriginalSamplerRegistrationRequest samplers;
    OriginalHeapRegistrationRequest heaps;
    OriginalQueryRegistrationRequest queries;

    // Independent QueryNativeLossJoin/1. A registry version and a query budget
    // alone never opt a query into the original native-result subscription.
    struct QueryNativeLossJoin {
        std::uint32_t contractVersion = 0u;
        bool prototypeOptIn = false;

        constexpr bool requested() const noexcept { return contractVersion || prototypeOptIn; }

        constexpr const char* diagnostic() const noexcept
        {
            if (!requested())
                return nullptr;
            if (contractVersion != 1u)
                return "RHI-ORIGINAL-QUERY-LOSS-VERSION";
            return prototypeOptIn ? nullptr : "RHI-ORIGINAL-QUERY-LOSS-OPT-IN";
        }
    } queryNativeLoss;

    // Independent synchronous sampler subscription; no group/execution grant.
    struct SamplerNativeLossJoin {
        std::uint32_t contractVersion = 0u;
        bool prototypeOptIn = false;

        constexpr bool requested() const noexcept { return contractVersion || prototypeOptIn; }

        constexpr const char* diagnostic() const noexcept
        {
            if (!requested())
                return nullptr;
            if (contractVersion != 1u)
                return "RHI-ORIGINAL-SYNC-SAMPLER-LOSS-VERSION";
            return prototypeOptIn ? nullptr : "RHI-ORIGINAL-SYNC-SAMPLER-LOSS-OPT-IN";
        }
    } samplerNativeLoss;
};

class OriginalResourceRegistrationContract final {
public:
    static constexpr bool observesNativeLoss(std::uint32_t version) noexcept
    {
        return version == 7u || version == 8u || version == 9u || version == 10u;
    }

    static constexpr bool joinsQueryNativeLoss(const OriginalResourceRegistrationBudget& b) noexcept
    {
        return b.contractVersion == 10u && b.queries.requested()
            && b.queryNativeLoss.contractVersion == 1u && b.queryNativeLoss.prototypeOptIn;
    }

    static constexpr bool joinsSamplerNativeLoss(
        const OriginalResourceRegistrationBudget& b) noexcept
    {
        return b.contractVersion == 10u && b.samplers.requested()
            && b.samplerNativeLoss.contractVersion == 1u && b.samplerNativeLoss.prototypeOptIn;
    }

    static constexpr std::uint32_t fixedOwnerCount = 3u, perResourceOwnerCount = 2u;
    static constexpr std::uint32_t perPipelineOwnerCount = 4u;
    static constexpr std::uint32_t perFullDefinitionPipelineOwnerCount = 5u;
    static constexpr std::uint32_t perDescriptorOwnerCount = 3u;

    static constexpr bool isPipeline(OriginalRegisteredResourceKind kind) noexcept
    {
        return kind == OriginalRegisteredResourceKind::GraphicsPipeline
            || kind == OriginalRegisteredResourceKind::ComputePipeline;
    }

    static constexpr bool isDescriptor(OriginalRegisteredResourceKind kind) noexcept
    {
        return kind == OriginalRegisteredResourceKind::Descriptor
            || kind == OriginalRegisteredResourceKind::DescriptorTable;
    }

    static constexpr bool isTypedObject(OriginalRegisteredResourceKind kind) noexcept
    {
        return kind == OriginalRegisteredResourceKind::PipelineLayout || isPipeline(kind)
            || kind == OriginalRegisteredResourceKind::DescriptorArena || isDescriptor(kind)
            || kind == OriginalRegisteredResourceKind::QueryPool;
    }

    static constexpr bool hasResourceId(OriginalRegisteredResourceKind kind) noexcept
    {
        return kind == OriginalRegisteredResourceKind::Buffer
            || kind == OriginalRegisteredResourceKind::Texture
            || kind == OriginalRegisteredResourceKind::TextureView
            || kind == OriginalRegisteredResourceKind::Sampler
            || kind == OriginalRegisteredResourceKind::MemoryHeap;
    }

    static constexpr std::uint32_t ownerCount(
        OriginalRegisteredResourceKind kind, std::uint32_t version = 1u) noexcept
    {
        return isPipeline(kind)
            ? (((version >= 5u && kind == OriginalRegisteredResourceKind::ComputePipeline)
                   || (version >= 6u && kind == OriginalRegisteredResourceKind::GraphicsPipeline))
                      ? perFullDefinitionPipelineOwnerCount + 1u
                      : version >= 4u ? perFullDefinitionPipelineOwnerCount
                                      : perPipelineOwnerCount)
            : isDescriptor(kind) ? perDescriptorOwnerCount
                                 : perResourceOwnerCount;
    }

    static constexpr const char* validateIntent(
        const OriginalResourceRegistrationBudget& b) noexcept
    {
        if (b.contractVersion < 1u || b.contractVersion > 10u)
            return "RHI-ORIGINAL-REGISTRATION-VERSION";
        if (!b.prototypeOptIn)
            return "RHI-ORIGINAL-REGISTRATION-OPT-IN";
        if (const auto* id = b.samplers.diagnostic())
            return id;
        if (const auto* id = b.heaps.diagnostic())
            return id;
        if (const auto* id = b.queries.diagnostic())
            return id;
        if (const auto* id = b.queryNativeLoss.diagnostic())
            return id;
        if (const auto* id = b.samplerNativeLoss.diagnostic())
            return id;
        if (b.samplerNativeLoss.requested() && !joinsSamplerNativeLoss(b))
            return "RHI-ORIGINAL-SYNC-SAMPLER-LOSS-REGISTRATION-PROFILE";
        if (b.queryNativeLoss.requested() && !joinsQueryNativeLoss(b))
            return "RHI-ORIGINAL-QUERY-LOSS-REGISTRATION-PROFILE";
        if (b.queries.requested() && observesNativeLoss(b.contractVersion)
            && !joinsQueryNativeLoss(b))
            return "RHI-ORIGINAL-QUERY-NATIVE-LOSS-JOIN-UNAVAILABLE";
        if (b.heaps.requested() && observesNativeLoss(b.contractVersion))
            return "RHI-ORIGINAL-HEAP-NATIVE-LOSS-JOIN-UNAVAILABLE";
        const auto typed = b.maxPipelineLayouts || b.maxGraphicsPipelines || b.maxComputePipelines;
        if (b.contractVersion == 1u && typed)
            return "RHI-ORIGINAL-REGISTRATION-TYPED-VERSION";
        const auto descriptors =
            b.maxDescriptorArenas || b.maxDescriptorSets || b.maxDescriptorTables;
        if (b.contractVersion < 3u && descriptors)
            return "RHI-ORIGINAL-REGISTRATION-DESCRIPTOR-VERSION";
        if (!b.maxBuffers && !b.maxTextures && !b.maxTextureViews && !typed && !descriptors
            && !b.samplers.maxSamplers && !b.heaps.maxHeaps && !b.queries.maxQueryPools)
            return "RHI-ORIGINAL-REGISTRATION-KIND-BUDGET";
        if (b.maxTextureViews && !b.maxTextures)
            return "RHI-ORIGINAL-REGISTRATION-PARENT-BUDGET";
        if ((b.maxGraphicsPipelines || b.maxComputePipelines) && !b.maxPipelineLayouts)
            return "RHI-ORIGINAL-REGISTRATION-PARENT-BUDGET";
        if ((b.maxDescriptorSets || b.maxDescriptorTables) && !b.maxDescriptorArenas)
            return "RHI-ORIGINAL-REGISTRATION-PARENT-BUDGET";
        if (b.maxRetainedOwners < fixedOwnerCount + perResourceOwnerCount)
            return "RHI-ORIGINAL-REGISTRATION-OWNER-BUDGET";
        if (!b.maxCpuMetadataBytes)
            return "RHI-ORIGINAL-REGISTRATION-CPU-BUDGET";
        return nullptr;
    }

    struct Decision {
        std::uint32_t contractVersion = 1u;
        CapabilityMode mode = CapabilityMode::DiagnosticFailure;
        bool typedLifetimeIssuerAvailable = false, originalStateIssuerAvailable = false;
        bool nativeLossObserved = false, executionAvailable = false;
        const char* diagnostic = "RHI-ORIGINAL-REGISTRATION-BACKEND-UNKNOWN";
        bool pipelineLifetimeIssuerAvailable = false;
        bool descriptorLifetimeIssuerAvailable = false;
        bool fullPipelineDefinitionCustodyAvailable = false;
    };

    static constexpr Decision lowering(Backend backend, std::uint32_t version = 1u) noexcept
    {
        if (observesNativeLoss(version))
            return {version,
                CapabilityMode::DiagnosticFailure,
                false,
                false,
                false,
                false,
                "RHI-ORIGINAL-TYPED-LOSS-EXPLICIT-REQUEST-REQUIRED",
                false,
                false,
                false};
        if (version < 1u || version > 8u)
            return {version,
                CapabilityMode::DiagnosticFailure,
                false,
                false,
                false,
                false,
                "RHI-ORIGINAL-REGISTRATION-VERSION",
                false,
                false,
                false};
        return semantics::ResourceLowering::OriginalResourceRegistration_lowering<Decision>(
            backend, version);
    }

    static constexpr Decision heapLowering(
        Backend backend, const OriginalHeapRegistrationRequest& request) noexcept
    {
        if (!request.requested())
            return {1u,
                CapabilityMode::DiagnosticFailure,
                false,
                false,
                false,
                false,
                "RHI-ORIGINAL-HEAP-REGISTRATION-OPT-IN"};
        if (const auto* id = request.diagnostic())
            return {1u, CapabilityMode::DiagnosticFailure, false, false, false, false, id};
        return semantics::ResourceLowering::OriginalHeapRegistration_lowering<Decision>(backend);
    }

    static constexpr Decision queryLowering(
        Backend backend, const OriginalQueryRegistrationRequest& request) noexcept
    {
        if (!request.requested())
            return {1u,
                CapabilityMode::DiagnosticFailure,
                false,
                false,
                false,
                false,
                "RHI-ORIGINAL-QUERY-REGISTRATION-OPT-IN"};
        if (const auto* id = request.diagnostic())
            return {1u, CapabilityMode::DiagnosticFailure, false, false, false, false, id};
        return semantics::ResourceLowering::OriginalQueryRegistration_lowering<Decision>(backend);
    }

    // CPU factory identity/custody only. Neither this request nor a sampler
    // record authorizes descriptor writes, native loss joins or GPU execution.
    static constexpr Decision samplerLowering(
        Backend backend, const OriginalSamplerRegistrationRequest& request) noexcept
    {
        if (!request.requested())
            return {1u,
                CapabilityMode::DiagnosticFailure,
                false,
                false,
                false,
                false,
                "RHI-ORIGINAL-SAMPLER-REGISTRATION-OPT-IN"};
        if (const auto* id = request.diagnostic())
            return {1u, CapabilityMode::DiagnosticFailure, false, false, false, false, id};
        return semantics::ResourceLowering::OriginalSamplerRegistration_lowering<Decision>(backend);
    }
};
class OriginalResourceRegistration;
class OriginalResourceRegistrationRegistry;
class OriginalResourceRegistrationBinding;

// A copyable weak receipt for an original factory record, never a resource owner.
class ARP_API OriginalResourceRegistrationTicket final {
    friend class GpuDevice;

    friend class OriginalResourceRegistrationBinding;

public:
    OriginalResourceRegistrationTicket() = default;
    const char* diagnostic() const noexcept;
    bool matchesIdentity(
        const void* object, std::uint64_t id, OriginalRegisteredResourceKind kind) const noexcept;
    bool matchesObjectIdentity(
        const void* object, OriginalRegisteredResourceKind kind) const noexcept;
    bool matchesParent(const OriginalResourceRegistrationTicket& parent) const noexcept;
    std::uint64_t generation() const noexcept;
    const char* independentCpuQuotaDiagnostic(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;

    bool nativeExecutionProven() const noexcept { return false; }

private:
    explicit OriginalResourceRegistrationTicket(
        const std::shared_ptr<OriginalResourceRegistration>& record) noexcept
        : record_(record)
    {}

    std::weak_ptr<OriginalResourceRegistration> record_;
};

// Embedded in the original wrapper; sole persistent strong owner of its record.
class OriginalResourceRegistrationBinding final {
    friend class GpuDevice;

public:
    OriginalResourceRegistrationBinding() = default;
    OriginalResourceRegistrationBinding(const OriginalResourceRegistrationBinding&) = delete;
    OriginalResourceRegistrationBinding& operator=(
        const OriginalResourceRegistrationBinding&) = delete;

    OriginalResourceRegistrationTicket ticket() const noexcept
    {
        return OriginalResourceRegistrationTicket(record_);
    }

private:
    std::shared_ptr<OriginalResourceRegistration> record_;
};

// No synthetic GPU ID. Only the original device can bind a cold typed factory
// candidate; inheritance or a caller-authored kind never grants a receipt.
class OriginalRegisteredObject {
    friend class GpuDevice;

public:
    OriginalResourceRegistrationTicket originalResourceRegistration() const noexcept
    {
        return originalRegistration_.ticket();
    }

    OriginalRegisteredResourceKind originalRegisteredKind() const noexcept { return originalKind_; }

protected:
    explicit OriginalRegisteredObject(OriginalRegisteredResourceKind kind) noexcept
        : originalKind_(kind)
    {}

    ~OriginalRegisteredObject() = default;

private:
    const OriginalRegisteredResourceKind originalKind_;
    OriginalResourceRegistrationBinding originalRegistration_;
};

} // namespace arp::rhi
