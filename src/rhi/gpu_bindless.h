#pragma once

#include "core/memory/cpu_allocator.h"
#include "core/ownership/lifetime_epoch.h"
#include "rhi/frontend/model/bindless_types.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/semantics/bindless_workload_resource_types.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace arp::rhi {

class BindlessShaderPackage;
class BindlessSnapshot;
class BindlessAuthorization;
class BindlessIndirectPacket;
class BindlessIndirectProcessorIntentPool;
class GpuDevice;
class BindlessIndirectProcessorPool;
class BindlessComputeBindingPool;
class BindlessComputeBindingOwners;
class BindlessPreparedComputeBinding;
class BindlessGraphicsBindingPool;
class BindlessGraphicsBindingOwners;
class BindlessPreparedGraphicsBinding;
class BindlessBindingPreparationPool;
class OriginalBindlessRootExecution;
class OriginalInitializedGeometrySource;
struct OriginalInitializedBufferRequest;
struct OriginalBindlessRootExecutionInputs;
struct OriginalBindlessRootExecutionBudget;
struct OriginalBindlessRootFenceExecutionInputs;
struct OriginalBindlessRootFenceExecutionBudget;
class OriginalBindlessGraphicsExecution;
struct OriginalBindlessGraphicsExecutionInputs;
struct OriginalBindlessGraphicsExecutionBudget;
struct BindlessIndirectProcessorBudget;
class ComputePipeline;
class RenderPipeline;
struct RenderPipelineDesc;
struct RenderPassDesc;
ARP_API ValidationResult validateBindlessRenderPass(
    const RenderPipelineDesc&, const RenderPassDesc&);
struct PipelineValidationReport;
ARP_API ValidationResult validateBindlessRenderPass(
    const PipelineValidationReport&, const RenderPassDesc&);

class ARP_API BindlessCrossExtension {
public:
    BindlessCrossExtension() = default;
    BindlessCrossExtension(const BindlessCrossExtension&) = delete;
    virtual ~BindlessCrossExtension() = default;
    virtual const BindlessCapabilities& capabilities() const noexcept = 0;

    // Read-only issuer liveness. This cannot mutate the epoch or authorize GPU work.
    core::LifetimeEpoch::Ticket lifetimeTicket() const noexcept { return lifetime_.ticket(); }

    // Cold immutable buffer creation uses the existing HostGeometry/1 and
    // Shader/2 contracts. Query before budgeting; creation never grants work.
    std::uint64_t queryOriginalInitializedBufferAllocation(
        GpuDevice&, const BufferDesc&, std::uint32_t contentVersion, const char*& diagnostic) const;
    std::shared_ptr<const OriginalInitializedGeometrySource> prepareOriginalInitializedBuffer(
        GpuDevice&, const OriginalInitializedBufferRequest&, const char*& diagnostic) const;

    // Cold SnapshotAllocation/1 (Compute) or /2 (also Vertex/Fragment) query.
    // Returns the resident envelope for
    // a local artifact projection, never edits the immutable shader package.
    // Query failure returns zero. Ordinary execution and mode selection are
    // unaffected. /1 needs Preparation9; /2 needs queried device limits and
    // authentic backend allocation queries, independent of mixed-image execution.
    std::uint64_t queryOriginalMixedSnapshotAllocation(
        const BindlessShaderArtifact&, std::uint32_t version, const char*& diagnostic) const;

    BindlessLoweringPlan plan(
        const BindlessRequirements& request, const BindlessShaderArtifact& artifact) const
    {
        return planBindless(capabilities(), request, artifact);
    }

    std::shared_ptr<const BindlessAuthorization> authorize(
        std::shared_ptr<const BindlessShaderPackage>,
        const BindlessSnapshot&,
        core::pmr::String& diagnostic) const;
    virtual core::UniquePtr<ComputePipeline> createComputePipeline(
        std::shared_ptr<const BindlessAuthorization>,
        std::string_view entry,
        core::pmr::String& diagnostic) const;
    // State only: layout/package/shader fields must be empty. Entries come
    // from the retained authorized package, never caller-authored reflection.
    virtual core::UniquePtr<RenderPipeline> createRenderPipeline(
        std::shared_ptr<const BindlessAuthorization>,
        const RenderPipelineDesc& state,
        std::string_view vertexEntry,
        std::string_view fragmentEntry,
        core::pmr::String& diagnostic) const;
    virtual core::UniquePtr<RenderPipeline> createRenderPipeline(
        std::shared_ptr<const BindlessAuthorization>,
        const RenderPipelineDesc& state,
        std::string_view vertexEntry,
        std::string_view fragmentEntry,
        const BindlessGraphicsPushRequest&,
        core::pmr::String& diagnostic) const;
    virtual core::UniquePtr<BindlessIndirectProcessorPool> createIndirectProcessorPool(
        GpuDevice&, const BindlessIndirectProcessorBudget&, core::pmr::String& diagnostic) const;

    // Explicit scoped OriginalExecution/1. This does not widen general scene
    // Emulated capability or authorize a preparation-only snapshot.
    std::shared_ptr<const OriginalBindlessRootExecution> prepareOriginalRootExecution(GpuDevice&,
        const OriginalBindlessRootExecutionInputs&,
        const OriginalBindlessRootExecutionBudget&,
        core::pmr::String& diagnostic) const;

    std::shared_ptr<const OriginalBindlessGraphicsExecution> prepareOriginalGraphicsExecution(
        GpuDevice&,
        const OriginalBindlessGraphicsExecutionInputs&,
        const OriginalBindlessGraphicsExecutionBudget&,
        core::pmr::String& diagnostic) const;

    std::shared_ptr<const OriginalBindlessRootExecution> prepareOriginalRootExecution(GpuDevice&,
        const OriginalBindlessRootFenceExecutionInputs&,
        const OriginalBindlessRootFenceExecutionBudget&,
        core::pmr::String& diagnostic) const;

protected:
    virtual std::shared_ptr<const OriginalInitializedGeometrySource>
    prepareOriginalInitializedBufferPayload(
        GpuDevice&, const OriginalInitializedBufferRequest&, const char*& diagnostic) const;

    virtual std::uint64_t queryOriginalSnapshotBufferAllocation(
        const BufferDesc&, const char*& diagnostic) const
    {
        diagnostic = "RHI-BINDLESS-SNAPSHOT-ALLOCATION-BACKEND";
        return 0u;
    }

    virtual std::shared_ptr<const OriginalBindlessRootExecution>
    prepareOriginalRootExecutionPayload(GpuDevice&,
        const OriginalBindlessRootFenceExecutionInputs&,
        const OriginalBindlessRootFenceExecutionBudget&,
        core::pmr::String& diagnostic) const;
    virtual std::shared_ptr<const OriginalBindlessGraphicsExecution>
    prepareOriginalGraphicsExecutionPayload(GpuDevice&,
        const OriginalBindlessGraphicsExecutionInputs&,
        const OriginalBindlessGraphicsExecutionBudget&,
        core::pmr::String& diagnostic) const;
    virtual std::shared_ptr<const OriginalBindlessRootExecution>
    prepareOriginalRootExecutionPayload(GpuDevice&,
        const OriginalBindlessRootExecutionInputs&,
        const OriginalBindlessRootExecutionBudget&,
        core::pmr::String& diagnostic) const;
    friend class BindlessBindingPreparationPool;
    friend class BindlessGraphicsBindingPool;
    virtual std::shared_ptr<const BindlessPreparedGraphicsBinding> prepareGraphicsBinding(
        std::shared_ptr<const BindlessGraphicsBindingOwners>,
        const BindlessGraphicsBindingBudget&,
        core::pmr::String& diagnostic) const;
    friend class BindlessComputeBindingPool;
    virtual std::shared_ptr<const BindlessPreparedComputeBinding> prepareComputeBinding(
        std::shared_ptr<const BindlessComputeBindingOwners>,
        const BindlessComputeBindingBudget&,
        core::pmr::String& diagnostic) const;
    friend class BindlessSnapshot;
    friend class BindlessIndirectPacketPool;
    friend class BindlessIndirectProcessorIntentPool;

    // Preparation validates ownership only; producer execution remains an
    // independent capability and must retain its own approved native payload.
    virtual ValidationResult validateIndirectProcessorSource(const GpuBuffer&) const
    {
        return {false, "RHI-BINDLESS-INDIRECT-PROCESSOR-PREPARATION-UNAVAILABLE"};
    }

    virtual ValidationResult validateIndirectPacketCreation(const BindlessLoweringPlan&) const
    {
        return {false, "RHI-BINDLESS-INDIRECT-PACKET-STORAGE-UNAVAILABLE"};
    }

    // Final candidate gate: same-device registered storage, complete native
    // extents/usages and write seals. Allocation success alone is insufficient.
    virtual ValidationResult validateIndirectPacketPayload(const BindlessIndirectPacket&) const
    {
        return {false, "RHI-BINDLESS-INDIRECT-PACKET-PAYLOAD-UNAVAILABLE"};
    }

    // A backend may issue snapshots only after it owns the complete physical
    // allocation, upload, fault-collection and completion contract.
    virtual ValidationResult validateSnapshotCreation(const BindlessLoweringPlan&) const
    {
        return {false, "RHI-BINDLESS-SNAPSHOT-EXECUTION-UNAVAILABLE"};
    }

    // Called only after the sealed snapshot reproduces the retained package's
    // plan. The owning backend must prove storage and completion ownership
    // before it may issue an executable authorization.
    virtual ValidationResult validateAuthorization(
        const BindlessShaderPackage&, const BindlessSnapshot&) const
    {
        return {false, "RHI-BINDLESS-AUTHORIZATION-EXECUTION-UNAVAILABLE"};
    }

private:
    core::LifetimeEpoch lifetime_;
};

// Device-owned discovery surface for backends whose indexed execution path is
// still closed. It never grants a snapshot or executable authorization.
class ARP_API DiagnosticBindlessCrossExtension final : public BindlessCrossExtension {
public:
    DiagnosticBindlessCrossExtension() { caps_.deviceIdentity = allocateGpuResourceId().value; }

    const BindlessCapabilities& capabilities() const noexcept override { return caps_; }

private:
    BindlessCapabilities caps_;
};

struct BindlessResourceHandle {
    std::uint64_t generation = 0;
    std::uint32_t tableId = 0;
    std::uint32_t index = 0;
};

enum class BindlessAccessKind { Buffer, Texture };

struct BindlessResourceAccess {
    GpuResourceId resource;
    BindlessAccessKind kind = BindlessAccessKind::Buffer;
    ShaderStage stages = ShaderStage::None;
    PipelineStage pipelineStages = PipelineStage::None;
    ResourceAccess access = ResourceAccess::None;
    ResourceState state = ResourceState::Undefined;
    std::uint64_t bufferOffset = 0;
    std::uint64_t bufferSize = 0;
    TextureSubresourceRange textureRange;
};

// Synchronously consumed declaration view. Implementations must keep the same
// contents throughout validation; neither snapshots nor commands retain it.
class BindlessAccessDeclarations {
public:
    virtual ~BindlessAccessDeclarations() = default;
    virtual bool valid() const noexcept = 0;
    virtual std::size_t size() const noexcept = 0;
    virtual bool read(std::size_t index, BindlessResourceAccess&) const = 0;
};

class BindlessAccessArray final : public BindlessAccessDeclarations {
public:
    BindlessAccessArray(const BindlessResourceAccess* data, std::size_t size)
        : data_(data), size_(size)
    {}

    bool valid() const noexcept override { return data_ || !size_; }

    std::size_t size() const noexcept override { return size_; }

    bool read(std::size_t index, BindlessResourceAccess& result) const override
    {
        if (!data_ || index >= size_)
            return false;
        result = data_[index];
        return true;
    }

private:
    const BindlessResourceAccess* data_;
    std::size_t size_;
};

class ARP_API BindlessAuthorization final : public core::SharedObjectIdentity {
    class ConstructionKey {
        friend class BindlessCrossExtension;

        // User-provided: '= default' remains aggregate-initializable in C++17.
        ConstructionKey() {}

    public:
        ConstructionKey(const ConstructionKey&) = default;
    };
    friend class BindlessCrossExtension;

public:
    BindlessAuthorization(ConstructionKey,
        const BindlessCrossExtension* issuer,
        core::LifetimeEpoch::Ticket lifetime,
        std::shared_ptr<const BindlessShaderPackage> package,
        BindlessLoweringPlan plan)
        : issuer_(issuer), lifetime_(std::move(lifetime)), package_(std::move(package)), plan_(plan)
    {}

    bool current() const noexcept;

    bool current(const std::shared_ptr<const BindlessAuthorization>& owner) const noexcept
    {
        return sharedOwnerMatches(owner) && current();
    }

    bool issuedBy(const BindlessCrossExtension* issuer) const noexcept
    {
        return current() && issuer == issuer_;
    }

    bool issuedBy(const BindlessCrossExtension* issuer,
        const std::shared_ptr<const BindlessAuthorization>& owner) const noexcept
    {
        return sharedOwnerMatches(owner) && issuedBy(issuer);
    }

    const BindlessLoweringPlan& plan() const noexcept { return plan_; }

    const BindlessShaderPackage& package() const noexcept { return *package_; }

    const std::shared_ptr<const BindlessShaderPackage>& originalPackageOwner() const noexcept
    {
        return package_;
    }

private:
    const BindlessCrossExtension* issuer_;
    core::LifetimeEpoch::Ticket lifetime_;
    std::shared_ptr<const BindlessShaderPackage> package_;
    BindlessLoweringPlan plan_;
};

// Queried on pass encoders using kExtensionBindlessCross. Default backends expose
// no such command interface until both binding and consume gates are implemented.
class BindlessIndirectProcessor;
class BindlessPreparedComputeBinding;

class ARP_API BindlessPassExtension {
public:
    virtual ~BindlessPassExtension() = default;
    virtual std::uint64_t recordingIdentity() const noexcept = 0;

    virtual CommandValidationResult bindPreparedComputeBinding(
        std::shared_ptr<const BindlessPreparedComputeBinding>, const BindlessAccessDeclarations&)
    {
        return arp::rhi::CommandValidationResult::failure(
            "RHI-BINDLESS-PREPARED-COMPUTE-UNAVAILABLE", 0u);
    }

    virtual CommandValidationResult bindPreparedGraphicsBinding(
        std::shared_ptr<const BindlessPreparedGraphicsBinding>, const BindlessAccessDeclarations&)
    {
        return arp::rhi::CommandValidationResult::failure(
            "RHI-BINDLESS-PREPARED-GRAPHICS-UNAVAILABLE", 0u);
    }

    // Fixed record zero, one indexed draw. The issuing backend must prove
    // same-encoder production and exact snapshot/package correspondence.
    virtual CommandValidationResult drawIndirectPacket(const BindlessIndirectProcessor&)
    {
        return arp::rhi::CommandValidationResult::failure(
            "RHI-BINDLESS-INDIRECT-PROCESSOR-EXECUTION-UNAVAILABLE", 0u);
    }

    virtual CommandValidationResult bindSnapshot(std::shared_ptr<const BindlessSnapshot>,
        const BindlessLoweringPlan&,
        std::uint64_t generation,
        const BindlessAccessDeclarations&) = 0;

    CommandValidationResult bindSnapshot(std::shared_ptr<const BindlessSnapshot> snapshot,
        const BindlessLoweringPlan& plan,
        std::uint64_t generation,
        const BindlessResourceAccess* access,
        std::size_t count)
    {
        return bindSnapshot(
            std::move(snapshot), plan, generation, BindlessAccessArray(access, count));
    }
};

// Queried on a finished command buffer. Reports are keyed by immutable
// snapshot generation and remain Pending until completion-gated readback.
class ARP_API BindlessCommandBufferExtension {
public:
    virtual ~BindlessCommandBufferExtension() = default;
    virtual BindlessFaultReport faultReport(std::uint64_t snapshotGeneration) const noexcept = 0;

    virtual BindlessFaultReport processorFaultReport(std::uint64_t) const noexcept
    {
        return {0u, BindlessFaultValidationStatus::Unavailable, 0u};
    }
};

} // namespace arp::rhi
