#pragma once
#include "core/api.h"
#include "core/diagnostics/diagnostic_error.h"
#include "core/memory/cpu_allocator.h"
#include "core/ownership/shared_owner_projection.h"
#include "rhi/frontend/model/device_availability.h"
#include "rhi/frontend/model/pipeline_creation_requirements.h"
#include "rhi/frontend/model/transfer_policy.h"
#include "rhi/frontend/resource/resource_device_native_loss.h"
#include "rhi/frontend/submission/submit_result.h"
#include "rhi/gpu_commands.h"
#include "rhi/gpu_common.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_diagnostics.h"
#include "rhi/gpu_frame_capture.h"
#include "rhi/gpu_lifetime.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/gpu_resources.h"
#include "rhi/gpu_swapchain.h"

#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>

namespace arp::rhi {
namespace semantics {
struct PhysicalBudgetLedgerReport;
struct DirectObjectTelemetryReport;
struct ShutdownDrainRequest;
struct ShutdownDrainReport;
} // namespace semantics
struct AllocatorBackingObservation;
class OriginalAllocationLifetime;
class OriginalAllocationAccountingDomain;
class OriginalAllocationAccountingRegistration;
class OriginalPoolAllocationReceipt;
struct IndexBufferUpload;
struct IndexBufferUploadDesc;
struct IndexBufferUploadBudget;
struct IndexRangeCopy;
struct IndexRangeCopyDesc;
struct IndexRangeCopyBudget;
class GpuDevice;

class ComputeDispatchDomainIssuer;
class OriginalComputeDispatchValidation;
class ComputeDispatchValidationDomain;
class ComputeDispatchValidationReservation;
struct ComputeDispatchValidationRequest;
struct ComputeDispatchValidationDomainBudget;
struct ComputeDispatchValidationSessionBudget;
struct ComputeDispatchValidationSessionQuotas;
class DeviceRuntime;
class OriginalDeviceLifetime;
class OriginalDeviceNativeLossReceiver;
class OriginalDeviceNativeLossObservation;
struct OriginalDeviceLifetimeBudget;
struct OriginalDeviceNativeLossObserverRequest;
struct OriginalTypedNativeLossJoinRequest;

class DeviceDiagnosticChannel;
class ColdTextureInitializationFactory;
class PipelineCache;
class DescriptorCache;
class QueryPoolInputSnapshot;
struct OriginalQueryPoolCreationBudget;

/// L2 synchronization primitive: a fence is a CPU-visible completion signal.
/// The upper layer can poll isSignaled() (non-blocking, hot-path) or wait()
/// (blocking, shutdown/drain only). The fence does not expose native handles;
/// backend implementations own the native object internally.
/// wait() returns normally only on successful completion. A failed/lost or
/// unsubmitted command-owned completion rejects with core::DiagnosticError;
/// reporting a diagnostic and returning as if drained is forbidden. Immutable
/// command-owned fences reject signal/reset; generic fence creation capability
/// is independent of this command-scoped completion contract.
class ARP_API GpuFence {
public:
    virtual ~GpuFence() = default;
    // Production completion fences reject host signal: only the original native
    // submission can establish completion. Null keeps explicit validator behavior.
    virtual void signal() = 0;
    virtual bool isSignaled() const = 0;
    virtual void wait() = 0;
    virtual void reset() = 0;
};

/// L2 synchronization primitive: a semaphore is a GPU-side ordering signal
/// used for queue-to-queue synchronization (e.g. async compute -> graphics).
/// The upper layer signals and waits through the L2 interface; no native
/// handle is exposed.
class ARP_API GpuSemaphore {
public:
    virtual ~GpuSemaphore() = default;
    virtual void signal() = 0;
    virtual void wait() = 0;
    virtual void reset() = 0;
};

/// L2 timeline synchronization primitive: a monotonic counter semaphore
/// for GPU-side ordering across queues and CPU-side host wait (fence
/// replacement). Supports signal/wait by uint64_t value; one object
/// replaces multiple binary semaphores across frames. Backends that lack
/// native timeline support must return null unless an explicit executable
/// fallback is part of the backend's published lowering contract.
class ARP_API GpuTimelineSemaphore {
public:
    virtual ~GpuTimelineSemaphore() = default;
    /// Explicit host signal; advances the counter, never proves queue completion.
    virtual Status signal(uint64_t value) = 0;
    /// Explicit blocking host wait. GPU ordering uses GpuQueue::submit instead.
    virtual Status wait(uint64_t value) = 0;
    /// CPU poll: returns the last signaled value visible to the host.
    virtual Result<std::uint64_t> getValue() const = 0;
    /// CPU blocking wait: waits until the semaphore reaches or exceeds value.
    /// timeoutNs = 0 means return immediately; UINT64_MAX means wait forever.
    virtual Status hostWait(uint64_t value, uint64_t timeoutNs) = 0;
};

/// L2 memory-heap abstraction: a single GPU-visible memory allocation that
/// can host multiple placed resources (textures and buffers). Used for
/// transient resource aliasing where several pass-scope textures share the
/// same physical memory region without overlapping in time.
///
/// Backends that support aliasing (Vulkan VK_IMAGE_CREATE_ALIAS_BIT, Metal
/// heap aliasing) share one native allocation across members. Backends that
/// do not support a placed-resource primitive keep this object out of the
/// alias-plan path and use ordinary pool allocation instead. The capability
/// flag makes that degradation explicit; no silent fallback is permitted.
class ARP_API GpuMemoryHeap {
public:
    virtual ~GpuMemoryHeap() = default;
    virtual GpuResourceId id() const = 0;
    virtual std::uint64_t sizeBytes() const = 0;
    virtual std::uint64_t alignmentBytes() const = 0;
    virtual bool supportsAliasing() const = 0;

    OriginalResourceRegistrationTicket originalResourceRegistration() const noexcept
    {
        return originalRegistration_.ticket();
    }

    bool originalPoolAllocationCharged() const noexcept;

protected:
    void bindOriginalAllocationLifetime(OriginalAllocationLifetime& lifetime) noexcept
    {
        originalAllocationLifetime_ = originalAllocationLifetimeBound_ ? nullptr : &lifetime;
        originalAllocationLifetimeBound_ = true;
    }

private:
    friend class GpuDevice;

    OriginalResourceRegistrationBinding originalRegistration_;
    OriginalAllocationLifetime* originalAllocationLifetime_ = nullptr;
    bool originalAllocationLifetimeBound_ = false;
};

class ARP_API QueryPool : public OriginalRegisteredObject {
public:
    QueryPool() : OriginalRegisteredObject(OriginalRegisteredResourceKind::QueryPool) {}

    virtual ~QueryPool() = default;
    virtual std::uint32_t count() const = 0;
    virtual QueryType type() const = 0;

    virtual std::shared_ptr<const QueryPoolInputSnapshot> originalInput() const noexcept
    {
        return {};
    }

    bool matchesOriginalFactoryOwner(const std::shared_ptr<const QueryPool>& owner) const noexcept
    {
        return owner && owner.get() == this
            && core::SharedOwnerProjection::sameOwner(originalFactoryOwner_.lock(), owner);
    }

    const auto& originalQueryOwnerQuota() const noexcept { return originalOwnerQuota_; }

    /// Observe execution without changing slot state, waiting or proving completion.
    /// Failure to observe is separate from a successfully observed failed GPU slot.
    Result<QueryExecutionStatus> executionStatus() const;

    /// Clear backend-owned query state after all commands that referenced the
    /// pool have completed. A backend must reject reset while a recorded query
    /// is still in flight; callers must not infer completion from CPU submit.
    Status reset();

protected:
    // Unpublished native candidates have no factory owner quota yet. Once the
    // common factory publishes a record, retirement/loss/expiry must fail closed
    // before reset or observation even if the native runtime remains healthy.
    const char* originalFactoryLifetimeDiagnostic() const noexcept
    {
        return originalOwnerQuota_ ? originalResourceRegistration().diagnostic() : nullptr;
    }

private:
    virtual Status executeReset();
    virtual Result<QueryExecutionStatus> executeStatusObservation() const;
    friend class GpuDevice;

    std::weak_ptr<const QueryPool> originalFactoryOwner_;
    std::shared_ptr<core::CpuMemoryQuota> originalOwnerQuota_;
};

/// Queue family role for multi-queue submission. Used by GpuQueue::role()
/// and CompileFrameGraph queue assignment. Mirrors render_graph::QueueRole.
enum class GpuQueueRole { Graphics, Compute, Transfer };

class ARP_API GpuQueue {
public:
    virtual ~GpuQueue() = default;

    /// Which queue family this queue belongs to (Graphics/Compute/Transfer).
    virtual GpuQueueRole role() const = 0;

    SubmitResult submit(const CommandBuffer& commandBuffer);
    /// Submit with an optional fence to signal upon completion. When
    /// signalFence is null, behaves identically to the single-argument
    /// overload. A non-null fence requires a lowering that proves genuine GPU
    /// completion; unsupported backends must reject it, never signal at submit.
    SubmitResult submit(const CommandBuffer& commandBuffer, GpuFence* signalFence);
    /// Submit with timeline semaphore ordering. waitSemaphore/waitValue
    /// block execution start; signalSemaphore/signalValue fire on completion.
    /// signalFence is optional CPU fence (nullptr = no fence).
    SubmitResult submit(const CommandBuffer& commandBuffer,
        GpuTimelineSemaphore* waitSemaphore,
        uint64_t waitValue,
        GpuTimelineSemaphore* signalSemaphore,
        uint64_t signalValue,
        GpuFence* signalFence = nullptr);
    virtual std::uint32_t submitCount() const = 0;

protected:
    GpuQueue() = default;

    // Observe shared admission failure only; this hook cannot authorize issue.
    virtual void observeRejectedSubmission(const DeviceAvailability&) noexcept {}

    virtual SubmitResult executeSubmit(const CommandBuffer&) = 0;
    virtual SubmitResult executeSubmit(const CommandBuffer&, GpuFence*) = 0;
    virtual SubmitResult executeSubmit(const CommandBuffer&,
        GpuTimelineSemaphore*,
        std::uint64_t,
        GpuTimelineSemaphore*,
        std::uint64_t,
        GpuFence*) = 0;

private:
    friend class GpuDevice;
    template <class Execute> SubmitResult submitWithAdmission(Execute&&);
    const GpuDevice* device_ = nullptr;
};

class ARP_API GpuDevice {
    friend class GpuQueue;
    friend class DeviceRuntime;

public:
    explicit GpuDevice(std::shared_ptr<const DiagnosticSink> sink = {});
    GpuDevice(const GpuDevice&) = delete;
    GpuDevice& operator=(const GpuDevice&) = delete;
    GpuDevice(GpuDevice&&) = delete;
    GpuDevice& operator=(GpuDevice&&) = delete;
    virtual ~GpuDevice();
    /// Cold, explicit Prototype prerequisite. No resource registration, original
    /// state/control, native loss callback or GPU execution authority is issued.
    Status prepareOriginalDeviceLifetime(
        const OriginalDeviceLifetimeBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota);
    OriginalDeviceLifetimeTicket originalDeviceLifetimeTicket() const noexcept;
    const char* validateOriginalDeviceLifetime(
        const OriginalDeviceLifetimeTicket& ticket) const noexcept;
    Result<std::shared_ptr<OriginalComputeDispatchValidation>>
    prepareOriginalComputeDispatchValidation(const ComputeDispatchValidationRequest&,
        const ComputeDispatchValidationSessionBudget&,
        ComputeDispatchValidationSessionQuotas);
    Result<std::shared_ptr<const ComputeDispatchValidationDomain>>
    issueOriginalComputeDispatchDomain(const std::shared_ptr<OriginalComputeDispatchValidation>&,
        const ComputeDispatchValidationDomainBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    Result<std::shared_ptr<const ComputeDispatchValidationReservation>>
    reserveOriginalComputeDispatchValidation(const ComputeDispatchValidationRequest&,
        const ComputeDispatchValidationSessionBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    // Coverage admission only. Recording must separately consume this exact
    // issuer/domain and a supported ordinary preparation payload.
    const char* validateOriginalComputeDispatchDomain(
        const std::shared_ptr<const ComputeDispatchValidationDomain>& domain,
        Extent3D workgroup,
        Extent3D groups) const noexcept;
    /// Permanently retires this facade and its opt-in logical domain. Neither
    /// can be reopened. This is neither a GPU drain nor a native-loss report;
    /// accepted work and its completion custody must still be retained.
    void retireOriginalDeviceLifetime() noexcept;
    Status prepareOriginalDeviceNativeLoss(
        const OriginalDeviceNativeLossBudget& budget, std::shared_ptr<core::CpuMemoryQuota> quota);
    Status prepareOriginalDeviceNativeResultLoss(const OriginalDeviceNativeResultLossBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota);
    /// Explicit separately admitted observer storage; no observer receiver or
    /// GPU proof can be issued through this preparation API.
    Status prepareOriginalDeviceNativeLoss(const OriginalDeviceNativeLossBudget& budget,
        const OriginalDeviceNativeLossObserverRequest& request,
        std::shared_ptr<core::CpuMemoryQuota> quota);

private:
    friend class ColdTextureInitializationFactory;
    friend class PipelineCache;
    friend class DescriptorCache;
    void reportDiagnostic(const Status&, DiagnosticOperation) const noexcept;
    Status preparationStatus(
        Status, DiagnosticOperation = DiagnosticOperation::Preparation) const noexcept;
    Status preparationStatus(
        const char*, DiagnosticOperation = DiagnosticOperation::Preparation) const noexcept;
    virtual Result<core::UniquePtr<GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, MemoryUsage usage) = 0;

    friend class ComputeDispatchDomainIssuer;
    Result<std::shared_ptr<const ComputeDispatchValidationReservation>>
    reserveOriginalComputeDispatchValidationImpl(const ComputeDispatchValidationRequest&,
        const ComputeDispatchValidationSessionBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    Result<std::shared_ptr<const ComputeDispatchValidationDomain>>
    issueOriginalComputeDispatchDomain(const ComputeDispatchValidationRequest&,
        const OriginalDeviceLifetimeTicket&,
        const OriginalDeviceNativeLossObservation&,
        const ComputeDispatchValidationDomainBudget&,
        std::shared_ptr<core::CpuMemoryQuota>,
        std::shared_ptr<const void>,
        const char* (*proofDiagnostic)(const void*) noexcept);
    template <class Bind>
    Status prepareOriginalLossBinding(std::shared_ptr<core::CpuMemoryQuota> quota, Bind&& bind);

public:
    const char* originalDeviceNativeLossDiagnostic() const noexcept;
    Result<OriginalDeviceNativeLossObservation> observeOriginalDeviceNativeLoss() const noexcept;
    const char* validateOriginalDeviceNativeLoss(
        const OriginalDeviceNativeLossObservation& observation) const noexcept;
    const char* validateOriginalTypedNativeLossJoin(
        const OriginalDeviceNativeLossObservation& observation) const noexcept;
    const char* validateOriginalTypedNativeLossJoin(
        const OriginalDeviceNativeLossObservation& observation,
        const OriginalTypedNativeLossJoinRequest& request) const noexcept;
    Status detachOriginalDeviceNativeLoss() noexcept;
    /// One-shot cold opt-in for factory-issued logical resource lifetimes only.
    Status prepareOriginalResourceRegistration(const OriginalResourceRegistrationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota);
    // /7 requires a separate request and the exact already-armed device-issued
    // observation. CPU parents remain metadata; native factories stay gated.
    Status prepareOriginalTypedNativeLossRegistration(
        const OriginalTypedNativeLossJoinRequest& request,
        const OriginalResourceRegistrationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota,
        const OriginalDeviceNativeLossObservation& loss);

private:
    const char* originalNativeLossObservationDiagnostic() const noexcept;
    const char* prepareOriginalResourceRegistrationImpl(
        const OriginalResourceRegistrationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> quota,
        std::weak_ptr<const OriginalDeviceNativeLossBinding> loss);
    template <class Pipeline>
    const char* validateOriginalTypedNativeLossGroupInputs(const DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas,
        const OriginalTypedNativeLossJoinRequest* synchronousJoin = nullptr) const noexcept;

public:
    const char* validateOriginalResourceRegistration(
        const OriginalResourceRegistrationTicket& ticket) const noexcept;
    const char* validateOriginalResourceRegistration(const GpuBuffer& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const GpuTexture& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const GpuTextureView& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const GpuSampler& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const PipelineLayout& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const RenderPipeline& resource) const noexcept;
    const char* validateOriginalResourceRegistration(
        const ComputePipeline& resource) const noexcept;
    const char* validateOriginalResourceRegistration(
        const DescriptorArena& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const DescriptorSet& resource) const noexcept;
    const char* validateOriginalResourceRegistration(
        const DescriptorTable& resource) const noexcept;
    const char* validateOriginalResourceRegistration(const QueryPool& resource) const noexcept;
    Result<std::shared_ptr<QueryPool>> createOriginalQueryPool(
        std::shared_ptr<const QueryPoolInputSnapshot> input,
        const OriginalQueryPoolCreationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> ownerQuota);
    // OriginalRuntimeLengthIntervalDiagnostic/1: exact original metadata join
    // only. A success cannot authorize a descriptor write or native command.
    const char* diagnoseOriginalRuntimeLengthInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeLengthInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeLengthInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeLengthInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeProfileBufferInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeProfileBufferInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeProfileBufferInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalRuntimeProfileBufferInterval(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalTargetMemoryBufferInterval(
        const OriginalTargetMemoryIntervalRequest& request,
        const std::shared_ptr<ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalTargetMemoryIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalTargetMemoryBufferInterval(
        const OriginalTargetMemoryIntervalRequest& request,
        const std::shared_ptr<RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalTargetMemoryIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalTargetMemoryBufferInterval(
        const OriginalTargetMemoryIntervalRequest& request,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalTargetMemoryIntervalObservation& output) const noexcept;
    const char* diagnoseOriginalTargetMemoryBufferInterval(
        const OriginalTargetMemoryIntervalRequest& request,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalTargetMemoryIntervalObservation& output) const noexcept;

private:
    template <bool targetMemory, class Request, class Pipeline, class Observation>
    const char* diagnoseOriginalRuntimeProfileBufferIntervalImpl(const Request& request,
        const std::shared_ptr<Pipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        Observation& output,
        bool requireOperation) const noexcept;

public:
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteDescriptorSourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteTargetMemoryWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalFiniteDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteTargetMemoryWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* diagnoseOriginalFiniteTargetMemoryDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteTargetMemoryDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteTargetMemoryDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* diagnoseOriginalFiniteTargetMemoryDescriptorSource(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<const RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* beginOriginalFiniteTargetMemoryDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteTargetMemoryWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalFiniteTargetMemoryDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteTargetMemoryWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalWholeDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<ComputePipeline>& pipeline,
        std::uint32_t set,
        const OriginalWholeDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalWholeDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* beginOriginalWholeDescriptorWrite(DescriptorSet& object,
        const std::shared_ptr<RenderPipeline>& pipeline,
        std::uint32_t set,
        const OriginalWholeDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalWholeDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    const char* originalResourceRegistrationDiagnostic() const noexcept;
    Status prepareOriginalDescriptorNativeLossRegistration(
        const OriginalTypedNativeLossJoinRequest&,
        const OriginalResourceRegistrationBudget&,
        std::shared_ptr<core::CpuMemoryQuota>,
        const OriginalDeviceNativeLossObservation&);
    const char* beginOriginalGeneralDescriptorWrite(DescriptorSet&,
        const std::shared_ptr<ComputePipeline>&,
        const std::shared_ptr<const OriginalCommandResourceSources>&,
        std::uint32_t,
        const OriginalCommandDescriptorSetElement*,
        std::size_t,
        const OriginalGeneralDescriptorWriteRequest&,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>&) const;
    const char* beginOriginalGeneralDescriptorWrite(DescriptorSet&,
        const std::shared_ptr<RenderPipeline>&,
        const std::shared_ptr<const OriginalCommandResourceSources>&,
        std::uint32_t,
        const OriginalCommandDescriptorSetElement*,
        std::size_t,
        const OriginalGeneralDescriptorWriteRequest&,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>&) const;
    virtual Backend backend() const = 0;
    const DeviceCapabilities& capabilities() const noexcept;
    DeviceAvailability availability() const noexcept;

    // Dynamic admission uses lifecycle as well as the immutable capability.
    bool timestampQueriesSupported() const noexcept
    {
        return availability().active() && capabilities().features.timestampQueries;
    }

    bool transientAliasingSupported() const noexcept
    {
        return availability().active() && capabilities().features.transientAliasing;
    }

    virtual MemoryStats memoryStats() const = 0;

    // AllocatorBackingObservation/1. Cold diagnostic, externally quiescent
    // creation/destruction only. Never substitute this for an enforced budget.
    virtual AllocatorBackingObservation observeAllocatorBacking(std::uint32_t version = 1u) const;

    /// PhysicalBudgetLedger/1 reports only backend-owned scalar accounting.
    /// The default preserves correctness for a backend that has not published
    /// an observer: every category is Unknown, never a synthetic zero budget.
    virtual semantics::PhysicalBudgetLedgerReport physicalBudgetLedger() const;
    /// DirectObjectTelemetry/1 observes L2 objects created directly through
    /// this device. It is deliberately not a physical budget until a
    /// workload-owned capacity policy is configured and enforced.
    virtual semantics::DirectObjectTelemetryReport directObjectTelemetry() const;
    /// Most recently completed GPU timing sample. Backends return Pending
    /// while timestamp data is in flight and Unsupported when the API/device
    /// cannot expose it. This default keeps the contract safe for Null and
    /// partially implemented backends.
    virtual GpuTimingSample latestGpuTiming() const;
    /// Completion credential for work that returned a typed upload-staging
    /// Deferred result. It exposes no queue serial or native synchronization
    /// object. Consumers retry only after this epoch advances.
    virtual semantics::UploadStagingReadiness uploadStagingReadiness() const;
    /// Optional offline frame capture. The default is deterministic failure;
    /// a backend may only override it after publishing an executable lowering.
    virtual FrameCaptureCapability frameCaptureCapability(FrameCaptureTool tool) const;
    virtual FrameCaptureResult beginFrameCapture(const FrameCaptureRequest&);
    virtual FrameCaptureResult endFrameCapture();
    /// Most recently completed pipeline-statistics snapshot. Backends return
    /// Pending while the native counter result is in flight and Unsupported
    /// when the capability or query contract is unavailable.
    virtual GpuPipelineStatisticsSample latestPipelineStatistics() const;
    /// Read one explicit pipeline-statistics query result. The result is
    /// asynchronous: backends return NotRecorded, Pending, Available, or a
    /// deterministic unsupported/failure status and never synthesize CPU data.
    virtual GpuPipelineStatisticsSample readPipelineStatistics(
        const QueryPool& queryPool, std::uint32_t queryIndex) const;
    virtual GpuQueue& queue() = 0;
    /// Explicit teardown/diagnostic boundary.  It must never be called from a
    /// normal frame hot path.  Backends keep all native synchronization
    /// private while making the L2 lifetime boundary expressible.
    /// Returns normally only after native completion, or Null validator completion.
    /// Unsupported or failed waits throw core::DiagnosticError; return is never
    /// a best-effort signal. Callers must preserve ownership on failure.
    virtual void waitIdle();
    /// ShutdownDrain/1 is the bounded replacement for waitIdle at externally
    /// observable teardown boundaries.  Callers supply one absolute deadline
    /// shared with thread/readback/resource-retirement stages.  A backend that
    /// cannot prove completion before that deadline must fail closed.
    virtual semantics::ShutdownDrainReport drainForShutdown(
        const semantics::ShutdownDrainRequest& request);
    /// Async compute queue. Returns nullptr when the backend only has
    /// a single graphics queue. Callers must check for null before use.
    virtual GpuQueue* computeQueue();
    /// Native placement requirements for a transient texture. Backends with a
    /// native query (Vulkan vkGetImageMemoryRequirements2, Metal
    /// heapTextureSizeAndAlignWithDescriptor) override this to return precise
    /// size/alignment (row pitch, compression block size, backend alignment).
    /// The default returns an L2 estimate (mip chain + array + cube + MSAA);
    /// Null uses it. The FrameGraph compiler skips alias group generation when
    /// features.transientAliasing is false, producing an empty alias plan and
    /// taking the pool-allocation path. Metal publishes this capability only
    /// after its native MTLHeap placement/completion contract is available;
    /// WebGPU remains degraded. Backends that alias should override before
    /// claiming Backend Validated aliasing.
    Result<TexturePlacementRequirements> queryTexturePlacementRequirements(const TextureDesc& desc);
    Result<core::UniquePtr<GpuBuffer>> createBuffer(const BufferDesc& desc);
    // Host/queue write acceptance, never a submission-completion credential.
    Status writeBuffer(GpuBuffer& buffer,
        const void* data,
        std::uint64_t sizeBytes,
        std::uint64_t offsetBytes = 0);
    // Cold whole-buffer initialization. Captures the exact bytes uploaded by
    // the existing backend write, seals GPU writes and permits versioned host
    // updates. This grants neither a command profile nor native completion.
    Status writeIndexBuffer(GpuBuffer& buffer,
        const void* data,
        std::uint64_t sizeBytes,
        IndexFormat format,
        std::uint64_t maxAnalysisIndices);
    // Cold owning device-local upload. Content analysis remains closed until
    // the exact accepted upload completes; display consumers only poll.
    Result<IndexBufferUpload> uploadIndexBuffer(const IndexBufferUploadDesc&,
        const IndexBufferUploadBudget&,
        std::shared_ptr<core::CpuMemoryQuota> contentQuota);
    Result<IndexRangeCopy> copyIndexRanges(const IndexRangeCopyDesc&,
        const IndexRangeCopyBudget&,
        core::SharedPtr<core::CpuMemoryQuota> contentQuota,
        core::SharedPtr<core::CpuMemoryQuota> preparationQuota);
    Result<core::UniquePtr<GpuBufferView>> createBufferView(
        const GpuBuffer& buffer, const BufferViewDesc& desc);
    Result<core::UniquePtr<GpuTexture>> createTexture(const TextureDesc& desc);
    // Explicit cold factory; ordinary TextureDesc never enables this intent.
    // Exact native exclusive creation/registration precede content issuance.
    // Exact native image-allocation requirement for ContentCreation3/4. Zero is
    // failure, never a logical-footprint or placed/alias-image fallback.
    Result<std::uint64_t> queryOriginalContentTextureAllocation(
        const TextureDesc& desc, std::uint32_t creationVersion = 3u);
    Result<core::UniquePtr<GpuTexture>> createOriginalContentTexture(const TextureDesc& desc,
        const OriginalTextureContentCreationBudget& budget,
        std::shared_ptr<core::CpuMemoryQuota> contentQuota);
    bool overlapsOriginalDeviceCpuOwner(
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    const char* originalPoolAllocationRegistrationDiagnostic() const noexcept;
    const char* originalPoolHeapAllocationRegistrationDiagnostic() const noexcept;
    Result<OriginalAllocationAccountingDomain>
    createOriginalAllocationAccountingDomain() const noexcept;
    Result<OriginalAllocationAccountingRegistration> registerOriginalAllocationAccounting(
        const GpuBuffer& resource, const OriginalAllocationAccountingDomain& domain) const noexcept;
    Result<OriginalAllocationAccountingRegistration> registerOriginalAllocationAccounting(
        const GpuTexture& resource,
        const OriginalAllocationAccountingDomain& domain) const noexcept;
    Result<OriginalAllocationAccountingRegistration> registerOriginalAllocationAccounting(
        const GpuMemoryHeap& resource,
        const OriginalAllocationAccountingDomain& domain) const noexcept;
    const char* validateOriginalResourceRegistration(const GpuMemoryHeap& heap) const noexcept;
    const char* originalMemoryHeapPlacementDiagnostic(const GpuMemoryHeap& heap) const noexcept;
    Status bindOriginalPoolAllocationReceipt(GpuBuffer& resource,
        std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept;
    Status bindOriginalPoolAllocationReceipt(GpuTexture& resource,
        std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept;
    Status bindOriginalPoolAllocationReceipt(GpuMemoryHeap& resource,
        std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept;
    Result<const OriginalPoolAllocationReceipt*> originalPoolAllocationReceipt(
        const GpuBuffer& resource) const noexcept;
    Result<const OriginalPoolAllocationReceipt*> originalPoolAllocationReceipt(
        const GpuTexture& resource) const noexcept;
    Result<const OriginalPoolAllocationReceipt*> originalPoolAllocationReceipt(
        const GpuMemoryHeap& resource) const noexcept;
    /// Completion-gated pool reuse hook. The backend must discard prior
    /// contents and normalize the logical state to Undefined. Failure means
    /// the resource must be destroyed instead of cached after completion.
    /// The caller establishes completion; Status never proves completion.
    /// Inactive devices and foreign wrappers are rejected before normalization.
    Status prepareTextureForPoolReuse(GpuTexture& texture);
    Status prepareBufferForPoolReuse(GpuBuffer& buffer);
    /// Create a memory heap suitable for placing transient aliased resources.
    /// Backends that support aliasing create a single native allocation (e.g.
    /// VkDeviceMemory, MTLHeap). Backends without a placed-resource primitive
    /// must return a failed Result here; the capability-gated caller uses ordinary pool
    /// allocations instead of treating a size-only wrapper as aliasing.
    Result<core::UniquePtr<GpuMemoryHeap>> createMemoryHeap(
        std::uint64_t sizeBytes, std::uint64_t alignmentBytes, MemoryUsage usage);
    /// Create a texture placed at the given offset within a memory heap. On
    /// backends with true aliasing, this reuses the heap's native allocation.
    /// On backends without aliasing, this operation is unsupported and must
    /// fail closed. Placed textures retain the allocation lease through native
    /// image destruction; releasing the public heap cannot release live memory.
    /// PlacedTextureResidency/1: Transient placement expresses heap lifetime
    /// and alias eligibility, not tile-memory residency. Usage remains intact.
    /// Vulkan uses device memory, Metal uses private placement heaps; Null is
    /// validator-only and WebGPU without placement support rejects this path.
    Result<core::UniquePtr<GpuTexture>> createPlacedTexture(
        const TextureDesc& desc, const GpuMemoryHeap& heap, std::uint64_t offsetBytes);
    Result<core::UniquePtr<GpuTextureView>> createTextureView(
        const GpuTexture& texture, const TextureViewDesc& desc);
    Result<core::UniquePtr<GpuSampler>> createSampler(const SamplerDesc& desc);
    Result<core::UniquePtr<PipelineLayout>> createPipelineLayout(const PipelineLayoutDesc& desc);
    virtual PipelineValidationReport validateRenderPipeline(const RenderPipelineDesc& desc) = 0;
    virtual PipelineValidationReport validateComputePipeline(const ComputePipelineDesc& desc) = 0;
    Result<core::UniquePtr<RenderPipeline>> createRenderPipeline(const RenderPipelineDesc& desc);
    Result<core::UniquePtr<ComputePipeline>> createComputePipeline(const ComputePipelineDesc& desc);
    // OriginalResourceRegistration/2: explicit cold lifetime factories. These
    // never adopt ordinary wrappers and grant no canonical typed execution.
    Result<core::UniquePtr<PipelineLayout>> createOriginalPipelineLayout(
        const PipelineLayoutDesc& desc);
    Result<core::UniquePtr<RenderPipeline>> createOriginalRenderPipeline(
        const RenderPipelineDesc& desc, const std::shared_ptr<PipelineLayout>& layout);
    Result<core::UniquePtr<ComputePipeline>> createOriginalComputePipeline(
        const ComputePipelineDesc& desc, const std::shared_ptr<PipelineLayout>& layout);
    Result<core::UniquePtr<ComputePipeline>> createOriginalArtifactComputePipeline(
        const std::shared_ptr<const OriginalComputePipelineCreation>& creation,
        OriginalAcceptedPipelineFactoryBudget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);
    Result<core::UniquePtr<RenderPipeline>> createOriginalArtifactGraphicsPipeline(
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation,
        OriginalAcceptedPipelineFactoryBudget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);

    Result<std::shared_ptr<const OriginalComputePipelineCreation>>
    createOriginalSynchronousComputeCreation(
        const std::shared_ptr<const OriginalSingleEntryPipelineInput>& input,
        const std::shared_ptr<PipelineLayout>& layout,
        const ComputePipelineDesc& desc,
        const OriginalSynchronousComputeCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota);

    Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
    createOriginalSynchronousGraphicsCreation(
        const std::shared_ptr<const OriginalGraphicsPipelineInput>& input,
        const std::shared_ptr<PipelineLayout>& layout,
        const RenderPipelineDesc& desc,
        const OriginalSynchronousGraphicsCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota);

    Result<core::UniquePtr<ComputePipeline>> createOriginalTableExpansionComputePipeline(
        const std::shared_ptr<const OriginalComputePipelineCreation>& creation,
        OriginalAcceptedTableExpansionPipelineBudget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);
    Result<core::UniquePtr<RenderPipeline>> createOriginalTableExpansionGraphicsPipeline(
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>& creation,
        OriginalAcceptedTableExpansionPipelineBudget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota);
    Result<core::UniquePtr<DescriptorArena>> createDescriptorArena(const DescriptorArenaDesc& desc);
    Result<core::UniquePtr<DescriptorArena>> createOriginalDescriptorArena(
        const DescriptorArenaDesc& desc);
    Result<core::UniquePtr<DescriptorSet>> allocateOriginalDescriptorSet(
        const std::shared_ptr<DescriptorArena>& arena, const DescriptorSetDesc& desc);
    Result<core::UniquePtr<DescriptorTable>> allocateOriginalDescriptorTable(
        const std::shared_ptr<DescriptorArena>& arena, const DescriptorTableDesc& desc);

    Result<core::UniquePtr<CommandEncoder>> createCommandEncoder(const CommandEncoderDesc& desc);
    Result<core::UniquePtr<SecondaryCommandEncoder>> createSecondaryCommandEncoder(
        const SecondaryCommandEncoderDesc& desc);
    Result<core::UniquePtr<RenderBundleEncoder>> createRenderBundleEncoder(
        const RenderBundleDesc& desc);
    Result<core::UniquePtr<Swapchain>> createSwapchain(const SwapchainDesc& desc);
    // Explicit host/native synchronization object. Submitted resource lifetime
    // is observed exclusively through SubmitResult::completion().
    Result<core::UniquePtr<GpuFence>> createFence();
    Result<core::UniquePtr<GpuSemaphore>> createSemaphore();
    Result<core::UniquePtr<GpuTimelineSemaphore>> createTimelineSemaphore(
        uint64_t initialValue = 0);
    virtual PipelineCache& pipelineCache() = 0;
    virtual DescriptorCache& descriptorCache() = 0;
    Result<core::UniquePtr<QueryPool>> createQueryPool(const QueryPoolDesc& desc);

    /// Optional extension interface query. Returns nullptr when the backend
    /// does not support the requested extension. Core rendering paths must
    /// not depend on extensions; use capabilities() for the baseline.
    /// Extension IDs are defined in gpu_extensions.h.
    virtual void* queryInterface(std::string_view extensionId) noexcept;

protected:
    void bindSubmissionQueue(GpuQueue&) const;
    // Call only after authenticating the backend's issuing registry. Reads the
    // creation-bound logical controls; never proves GPU completion or mutates.
    static const char* poolReuseStateDiagnostic(const GpuBuffer& buffer) noexcept;
    static const char* poolReuseStateDiagnostic(const GpuTexture& texture) noexcept;

    // Callback contexts retain this immutable lease until their detach/drain
    // contract ends. It never grants submission or resource authority.
    std::shared_ptr<const DeviceDiagnosticChannel> diagnosticLease() const noexcept;

    void publishCapabilities(DeviceCapabilities capabilities);

    // Reads only already observed backend loss state; no discovery/probe here.
    virtual bool backendDeviceLost() const noexcept { return false; }

    virtual Result<std::shared_ptr<const OriginalComputePipelineCreation>>
    executeOriginalSynchronousComputeCreation(
        const std::shared_ptr<const OriginalSingleEntryPipelineInput>& input,
        const std::shared_ptr<PipelineLayout>& layout,
        const ComputePipelineDesc& desc,
        const OriginalSynchronousComputeCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota);

    virtual Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
    executeOriginalSynchronousGraphicsCreation(
        const std::shared_ptr<const OriginalGraphicsPipelineInput>& input,
        const std::shared_ptr<PipelineLayout>& layout,
        const RenderPipelineDesc& desc,
        const OriginalSynchronousGraphicsCreationBudget& budget,
        const std::shared_ptr<core::CpuMemoryQuota>& ownerQuota,
        const std::shared_ptr<core::CpuMemoryQuota>& nativeQuota);

    virtual Result<std::shared_ptr<QueryPool>> createOriginalQueryPoolCandidate(
        std::shared_ptr<const QueryPoolInputSnapshot>,
        const OriginalQueryPoolCreationBudget&,
        std::shared_ptr<core::CpuMemoryQuota>)
    {
        return Result<std::shared_ptr<QueryPool>>::failure(
            "RHI-ORIGINAL-QUERY-FACTORY-UNAVAILABLE");
    }

    virtual const char* validateOriginalQueryPoolCandidate(
        const std::shared_ptr<const QueryPool>&) const noexcept
    {
        return "RHI-ORIGINAL-QUERY-FACTORY-UNAVAILABLE";
    }

    virtual Result<core::UniquePtr<RenderPipeline>> createAcceptedOriginalGraphicsPipeline(
        const RenderPipelineDesc&,
        const std::shared_ptr<const OriginalGraphicsPipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&);
    virtual Result<core::UniquePtr<ComputePipeline>> createAcceptedOriginalComputePipeline(
        const ComputePipelineDesc&,
        const std::shared_ptr<const OriginalComputePipelineCreation>&,
        const std::shared_ptr<core::CpuMemoryQuota>&);
    virtual Result<core::UniquePtr<GpuTexture>> createOriginalContentTexturePayload(
        const TextureDesc&,
        const OriginalTextureContentCreationContract::Decision&,
        const OriginalTextureContentCreationBudget&);
    virtual Result<std::uint64_t> queryOriginalContentTextureAllocationPayload(const TextureDesc&);
    void closeOriginalDeviceLifetimeForShutdown() noexcept;
    virtual Result<std::shared_ptr<OriginalComputeDispatchValidation>>
    prepareOriginalComputeDispatchValidationPayload(const ComputeDispatchValidationRequest&,
        const ComputeDispatchValidationSessionBudget&,
        ComputeDispatchValidationSessionQuotas);
    virtual Result<std::shared_ptr<OriginalDeviceNativeLossBinding>> bindOriginalDeviceNativeLoss(
        const OriginalDeviceNativeLossReceiver&,
        const OriginalDeviceNativeLossBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    virtual Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>
    bindOriginalDeviceNativeResultLoss(const OriginalDeviceNativeLossReceiver&,
        const OriginalDeviceNativeResultLossBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    virtual Result<std::shared_ptr<OriginalDeviceNativeLossBinding>> bindOriginalObservedNativeLoss(
        const OriginalDeviceNativeLossReceiver&,
        const OriginalDeviceNativeLossBudget&,
        const OriginalDeviceNativeLossObserverRequest&,
        std::shared_ptr<core::CpuMemoryQuota>);
    virtual const char* validateOriginalNativeLossResource(const GpuBuffer&) const noexcept;
    virtual const char* validateOriginalNativeLossResource(const GpuTexture&) const noexcept;
    virtual const char* validateOriginalNativeLossResource(const GpuTextureView&) const noexcept;
    virtual const char* validateOriginalNativeLossResource(const GpuSampler&) const noexcept;
    virtual const char* validateOriginalNativeLossPipeline(const ComputePipeline&) const noexcept;
    virtual const char* validateOriginalNativeLossPipeline(const RenderPipeline&) const noexcept;
    virtual const char* validateOriginalNativeLossDescriptor(const DescriptorArena&) const noexcept;
    virtual const char* validateOriginalNativeLossDescriptor(const DescriptorSet&) const noexcept;
    // Consume only a newly created unpublished factory candidate. Upper layers
    // cannot adopt borrowed objects or caller-created records into this issuer.
    Result<core::UniquePtr<GpuBuffer>> completeOriginalResourceCreation(
        core::UniquePtr<GpuBuffer> resource, const GpuTexture* parent = nullptr);
    Result<core::UniquePtr<GpuTexture>> completeOriginalResourceCreation(
        core::UniquePtr<GpuTexture> resource, const GpuTexture* parent = nullptr);
    Result<core::UniquePtr<GpuTextureView>> completeOriginalResourceCreation(
        core::UniquePtr<GpuTextureView> resource, const GpuTexture* parent = nullptr);
    Result<core::UniquePtr<GpuSampler>> completeOriginalResourceCreation(
        core::UniquePtr<GpuSampler> resource, const GpuTexture* parent = nullptr);

    template <class Factory>
    Result<core::UniquePtr<GpuMemoryHeap>> createOriginalMemoryHeap(Factory&& factory)
    {
        return createOriginalMemoryHeapImpl(&factory, [](void* context) {
            return (*static_cast<std::remove_reference_t<Factory>*>(context))();
        });
    }

    const char* originalMemoryHeapCreationDiagnostic() const noexcept;

private:
    virtual Result<TexturePlacementRequirements> executeTexturePlacementQuery(const TextureDesc&);
    template <class Object, class Factory>
    Result<core::UniquePtr<Object>> createOrdinaryObject(
        Factory&& factory, DiagnosticOperation operation);
    virtual Result<core::UniquePtr<PipelineLayout>> executePipelineLayoutCreation(
        const PipelineLayoutDesc&) = 0;
    virtual Result<core::UniquePtr<RenderPipeline>> executeRenderPipelineCreation(
        const RenderPipelineDesc&) = 0;
    virtual Result<core::UniquePtr<ComputePipeline>> executeComputePipelineCreation(
        const ComputePipelineDesc&) = 0;
    virtual Result<core::UniquePtr<DescriptorArena>> executeDescriptorArenaCreation(
        const DescriptorArenaDesc&) = 0;
    virtual Result<core::UniquePtr<CommandEncoder>> executeCommandEncoderCreation(
        const CommandEncoderDesc&) = 0;
    virtual Result<core::UniquePtr<SecondaryCommandEncoder>> executeSecondaryCommandEncoderCreation(
        const SecondaryCommandEncoderDesc&) = 0;
    virtual Result<core::UniquePtr<RenderBundleEncoder>> executeRenderBundleEncoderCreation(
        const RenderBundleDesc&) = 0;
    virtual Result<core::UniquePtr<Swapchain>> executeSwapchainCreation(const SwapchainDesc&) = 0;
    virtual Result<core::UniquePtr<GpuFence>> executeFenceCreation() = 0;
    virtual Result<core::UniquePtr<GpuSemaphore>> executeSemaphoreCreation() = 0;
    virtual Result<core::UniquePtr<GpuTimelineSemaphore>> executeTimelineSemaphoreCreation(
        std::uint64_t) = 0;
    template <class Resource, class Factory>
    Result<core::UniquePtr<Resource>> createOrdinaryResource(
        Factory&& factory, const GpuTexture* parent = nullptr);
    virtual Result<core::UniquePtr<GpuTexture>> executeTextureCreation(const TextureDesc&) = 0;
    virtual Result<core::UniquePtr<GpuTexture>> executePlacedTextureCreation(
        const TextureDesc&, const GpuMemoryHeap&, std::uint64_t) = 0;
    virtual Result<core::UniquePtr<GpuTextureView>> executeTextureViewCreation(
        const GpuTexture&, const TextureViewDesc&) = 0;
    virtual Result<core::UniquePtr<GpuBuffer>> executeBufferCreation(const BufferDesc&) = 0;
    virtual Result<core::UniquePtr<GpuBufferView>> executeBufferViewCreation(
        const GpuBuffer&, const BufferViewDesc&) = 0;
    virtual Result<core::UniquePtr<GpuSampler>> executeSamplerCreation(const SamplerDesc&) = 0;
    virtual Status executeBufferWrite(GpuBuffer&, const void*, std::uint64_t, std::uint64_t) = 0;
    virtual Status executeTexturePoolReuse(GpuTexture& texture);
    virtual Status executeBufferPoolReuse(GpuBuffer& buffer);
    virtual Result<core::UniquePtr<QueryPool>> executeQueryPoolCreation(
        const QueryPoolDesc& desc) = 0;
    // Reserve existing registry capacities and quota before any backend call.
    // A reserved record is unpublished and fails ticket validation until bound.
    Result<std::shared_ptr<OriginalResourceRegistration>> reserveOriginalPipelineRegistration(
        OriginalRegisteredResourceKind kind, const std::shared_ptr<PipelineLayout>& layout);
    // Shared cold issuance machinery for /1 resources and /2 typed objects.
    // Factory-specific identity/parent/domain checks stay at their boundaries.
    Result<std::shared_ptr<OriginalResourceRegistration>> reserveOriginalRegistrationRecord(
        OriginalRegisteredResourceKind kind,
        const std::shared_ptr<OriginalResourceRegistration>& parent,
        const void* object,
        std::uint64_t id,
        core::LifetimeEpoch::Ticket epoch = {});
    Result<std::shared_ptr<OriginalResourceRegistration>> reserveOriginalDescriptorRegistration(
        OriginalRegisteredResourceKind kind, const std::shared_ptr<DescriptorArena>& arena);
    template <class T>
    Result<core::UniquePtr<T>> publishOriginalDescriptorCandidate(
        core::UniquePtr<T> candidate, std::shared_ptr<OriginalResourceRegistration> record);
    template <class T, class Factory, class Validate>
    Result<core::UniquePtr<T>> allocateOriginalDescriptor(
        const std::shared_ptr<DescriptorArena>& arena,
        OriginalRegisteredResourceKind kind,
        Factory&& factory,
        Validate&& validate);
    // Accepted typed factories share the exact same registry/domain admission.
    template <class Pipeline,
        class Contract,
        bool TableExpansion = false,
        class Creation,
        class Budget,
        class Factory>
    Result<core::UniquePtr<Pipeline>> createOriginalAcceptedArtifactPipeline(
        const std::shared_ptr<const Creation>& creation,
        Budget budget,
        const std::shared_ptr<core::CpuMemoryQuota>& wrapperQuota,
        std::uint32_t minimumRegistryVersion,
        const char* registryId,
        const char* quotaId,
        const char* domainId,
        OriginalRegisteredResourceKind kind,
        Factory&& factory);
    template <class Pipeline, class Desc, class Factory>
    Result<core::UniquePtr<Pipeline>> createOriginalPipeline(const Desc& desc,
        const std::shared_ptr<PipelineLayout>& layout,
        OriginalRegisteredResourceKind kind,
        Factory&& factory,
        std::shared_ptr<const OriginalComputePipelineCreation> creation = {},
        std::shared_ptr<const OriginalGraphicsPipelineCreation> graphicsCreation = {});
    template <class Control>
    static const char* bindOriginalControlDomain(
        const Control* control, const OriginalDeviceLifetimeTicket& ticket) noexcept;
    static const char* bindOriginalStateDomain(
        GpuBuffer& object, const OriginalDeviceLifetimeTicket& ticket) noexcept;
    static const char* bindOriginalStateDomain(
        GpuTexture& object, const OriginalDeviceLifetimeTicket& ticket) noexcept;
    static const char* bindOriginalStateDomain(
        GpuTextureView&, const OriginalDeviceLifetimeTicket&) noexcept;
    static const char* bindOriginalStateDomain(
        GpuSampler&, const OriginalDeviceLifetimeTicket&) noexcept;
    template <class T>
    Result<OriginalAllocationAccountingRegistration> registerOriginalAllocationAccountingImpl(
        const T& resource, const OriginalAllocationAccountingDomain& domain) const noexcept;
    template <class T>
    Status bindOriginalPoolAllocationReceiptImpl(
        T& resource, std::shared_ptr<const OriginalPoolAllocationReceipt> receipt) const noexcept;
    template <class T>
    Result<const OriginalPoolAllocationReceipt*> originalPoolAllocationReceiptImpl(
        const T& resource) const noexcept;
    template <class T>
    const char* validateOriginalResourceRegistrationImpl(const T& resource) const noexcept;
    template <class T>
    Result<core::UniquePtr<T>> completeOriginalResourceCreationImpl(
        core::UniquePtr<T> resource, const GpuTexture* parent = nullptr);
    template <class Pipeline>
    const char* diagnoseOriginalRuntimeLengthIntervalImpl(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<Pipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    template <class Pipeline>
    const char* diagnoseOriginalRuntimeProfileBufferIntervalImpl(
        const OriginalDescriptorBufferIntervalRequest& request,
        const std::shared_ptr<Pipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalDescriptorBufferIntervalObservation& output) const noexcept;
    template <class Pipeline>
    const char* diagnoseOriginalTargetMemoryBufferIntervalImpl(
        const OriginalTargetMemoryIntervalRequest& request,
        const std::shared_ptr<Pipeline>& pipeline,
        const std::shared_ptr<const OriginalCommandBufferLease>& buffer,
        std::uint32_t set,
        std::uint32_t binding,
        const DescriptorBufferBindingRange& range,
        std::uint32_t dynamicOffset,
        OriginalTargetMemoryIntervalObservation& output) const noexcept;
    template <class Pipeline>
    const char* diagnoseOriginalFiniteTargetMemoryDescriptorSourceImpl(
        const OriginalFiniteTargetMemorySourceDiagnosticRequest& request,
        const DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    template <class Pipeline>
    const char* beginOriginalFiniteTargetMemoryDescriptorWriteImpl(DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalFiniteTargetMemoryWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    template <class Pipeline>
    const char* beginOriginalWholeDescriptorWriteImpl(DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        std::uint32_t set,
        const OriginalWholeDescriptorBufferWrite* writes,
        std::size_t count,
        const OriginalWholeDescriptorWriteRequest& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    template <class Pipeline>
    const char* beginOriginalGeneralDescriptorWriteImpl(DescriptorSet&,
        const std::shared_ptr<Pipeline>&,
        const std::shared_ptr<const OriginalCommandResourceSources>&,
        std::uint32_t,
        const OriginalCommandDescriptorSetElement*,
        std::size_t,
        const OriginalGeneralDescriptorWriteRequest&,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>&) const;
    template <class Pipeline, class Request = OriginalFiniteDescriptorSourceDiagnosticRequest>
    const char* diagnoseOriginalFiniteDescriptorSourceImpl(const Request& request,
        const DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const std::shared_ptr<core::CpuMemoryQuota>& quota) const noexcept;
    template <class Pipeline, class Request = OriginalFiniteDescriptorWriteRequest>
    const char* beginOriginalFiniteDescriptorWriteImpl(DescriptorSet& object,
        const std::shared_ptr<Pipeline>& pipeline,
        std::uint32_t set,
        const OriginalFiniteDescriptorBufferWrite* writes,
        std::size_t count,
        const Request& request,
        const std::array<std::shared_ptr<core::CpuMemoryQuota>, 3u>& quotas) const;
    Result<core::UniquePtr<GpuMemoryHeap>> createOriginalMemoryHeapImpl(
        void* context, Result<core::UniquePtr<GpuMemoryHeap>> (*factory)(void*));
    core::UniquePtr<DeviceRuntime> runtime_;
};

// One accepted submission group per mutable input slot. Native storage remains
// backend-owned. See GpuInputSlotLease/1; no CPU wait or allocation here.
class GpuInputSlotLease final {
public:
    GpuInputSlotLease() = default;
    GpuInputSlotLease(const GpuInputSlotLease&) = delete;
    GpuInputSlotLease& operator=(const GpuInputSlotLease&) = delete;
    GpuInputSlotLease(GpuInputSlotLease&&) = default;
    GpuInputSlotLease& operator=(GpuInputSlotLease&&) = default;

    bool ready() const { return !completion_ || completion_->completed(); }

    bool matches(const std::shared_ptr<const GpuCompletion>& completion) const noexcept
    {
        return completion && completion_ == completion;
    }

    bool canRetain(const std::shared_ptr<const GpuCompletion>& completion) const
    {
        return completion && (matches(completion) || ready());
    }

    bool retain(const std::shared_ptr<const GpuCompletion>& completion)
    {
        if (!canRetain(completion))
            return false;
        completion_ = completion;
        return true;
    }

private:
    std::shared_ptr<const GpuCompletion> completion_;
};

} // namespace arp::rhi
