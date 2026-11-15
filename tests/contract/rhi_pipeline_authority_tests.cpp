#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/device/compute_dispatch_domain_issuer.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/pipeline/pipeline_creation_authority.h"
#include "rhi/frontend/pipeline/pipeline_issuers.h"

#include <cassert>
#include <string_view>
#include <type_traits>

namespace {
using namespace arp::rhi;

static_assert(std::is_same_v<decltype(&OriginalOrderedGraphicsExecution::createCanvas),
    Result<arp::core::UniquePtr<Swapchain>> (OriginalOrderedGraphicsExecution::*)(
        const SwapchainDesc&)>);
static_assert(std::is_same_v<decltype(&OriginalOrderedGraphicsExecution::pipelineDefinition),
    Result<const RenderPipelineDesc*> (OriginalOrderedGraphicsExecution::*)(const RenderPipeline&)
        const>);
static_assert(std::is_same_v<decltype(&OriginalOrderedGraphicsExecution::recycleCanvas),
    Status (OriginalOrderedGraphicsExecution::*)(
        Swapchain&, const AcquiredFrame&, arp::core::UniquePtr<GpuTexture>&)>);
static_assert(std::is_same_v<decltype(&OriginalOrderedGraphicsExecution::prepare),
    Result<arp::core::UniquePtr<CommandEncoder>> (OriginalOrderedGraphicsExecution::*)(
        arp::core::ArrayView<std::shared_ptr<RenderPipeline>>,
        arp::core::ArrayView<OrderedGraphicsTarget>,
        const semantics::PreparedGraphicsCommandsRequest&,
        const std::shared_ptr<arp::core::CpuMemoryQuota>&)>);

template <class Issuer, class = void> struct PublicComputeCreationIssuer : std::false_type {};

template <class Issuer>
struct PublicComputeCreationIssuer<Issuer,
    std::void_t<decltype(Issuer::compute(std::declval<const std::shared_ptr<PipelineLayout>&>()))>>
    : std::true_type {};

template <class Issuer, class = void> struct PublicGraphicsCreationIssuer : std::false_type {};

template <class Issuer>
struct PublicGraphicsCreationIssuer<Issuer,
    std::void_t<decltype(Issuer::graphics(std::declval<const std::shared_ptr<PipelineLayout>&>()))>>
    : std::true_type {};

template <class Issuer, class Pipeline, class Creation, class = void>
struct PublicPipelineSeal : std::false_type {};

template <class Issuer, class Session, class = void>
struct PublicValidationWrap : std::false_type {};

template <class Issuer, class = void> struct PublicOrderedGraphicsKey : std::false_type {};

template <class Issuer>
struct PublicOrderedGraphicsKey<Issuer, std::void_t<decltype(Issuer::orderedGraphicsKey())>>
    : std::true_type {};

template <class Issuer, class Session>
struct PublicValidationWrap<Issuer,
    Session,
    std::void_t<decltype(std::declval<Issuer&>().wrapSession(
        std::declval<std::shared_ptr<Session>>(),
        std::declval<const std::shared_ptr<arp::core::CpuMemoryQuota>&>()))>> : std::true_type {};

template <class Issuer, class Pipeline, class Creation>
struct PublicPipelineSeal<Issuer,
    Pipeline,
    Creation,
    std::void_t<decltype(Issuer::seal(std::declval<Pipeline&>(),
        std::declval<const std::shared_ptr<const Creation>&>(),
        std::declval<const OriginalDescriptorBufferBindingContract::Limits&>()))>>
    : std::true_type {};

// Positive controls ensure the access probes reject private access rather than
// merely failing to recognize the intended operations.
struct PublicIssuerProbe {
    static void orderedGraphicsKey();
    static void compute(const std::shared_ptr<PipelineLayout>&);
    static void graphics(const std::shared_ptr<PipelineLayout>&);
    static void seal(ComputePipeline&,
        const std::shared_ptr<const OriginalComputePipelineCreation>&,
        const OriginalDescriptorBufferBindingContract::Limits&);
    void wrapSession(
        std::shared_ptr<PublicIssuerProbe>, const std::shared_ptr<arp::core::CpuMemoryQuota>&);
};

static_assert(PublicComputeCreationIssuer<PublicIssuerProbe>::value);
static_assert(PublicOrderedGraphicsKey<PublicIssuerProbe>::value);
static_assert(!PublicOrderedGraphicsKey<DeviceRuntime>::value);
static_assert(!std::is_default_constructible_v<OriginalOrderedGraphicsExecution>);
static_assert(!std::is_copy_constructible_v<OriginalOrderedGraphicsExecution>);
static_assert(!std::is_constructible_v<OriginalOrderedGraphicsExecution,
    arp::core::UniquePtr<OriginalOrderedGraphicsExecution::Payload>,
    semantics::GraphicsWorkloadRequirements>);
static_assert(PublicGraphicsCreationIssuer<PublicIssuerProbe>::value);
static_assert(PublicValidationWrap<PublicIssuerProbe, PublicIssuerProbe>::value);
static_assert(
    PublicPipelineSeal<PublicIssuerProbe, ComputePipeline, OriginalComputePipelineCreation>::value);

// Including internal definitions does not give a caller issuance authority.
static_assert(!std::is_default_constructible_v<PipelineCreationAuthority>);
static_assert(!std::is_copy_constructible_v<PipelineCreationAuthority>);
static_assert(!std::is_copy_assignable_v<PipelineCreationAuthority>);
static_assert(std::is_nothrow_move_constructible_v<PipelineCreationAuthority>);
static_assert(!std::is_move_assignable_v<PipelineCreationAuthority>);
static_assert(!std::is_constructible_v<PipelineCreationAuthority,
    OriginalRegisteredResourceKind,
    std::shared_ptr<PipelineLayout>,
    OriginalResourceRegistrationTicket>);
static_assert(!std::is_default_constructible_v<ComputeDispatchDomainIssuer>);
static_assert(!std::is_copy_constructible_v<ComputeDispatchDomainIssuer>);
static_assert(!PublicValidationWrap<ComputeDispatchDomainIssuer, PublicIssuerProbe>::value);
static_assert(!PublicComputeCreationIssuer<PipelineCreationIssuer>::value);
static_assert(!PublicGraphicsCreationIssuer<PipelineCreationIssuer>::value);
static_assert(!PublicPipelineSeal<PipelinePublicationIssuer,
    ComputePipeline,
    OriginalComputePipelineCreation>::value);
static_assert(!PublicPipelineSeal<PipelinePublicationIssuer,
    RenderPipeline,
    OriginalGraphicsPipelineCreation>::value);
} // namespace

int main()
{
    // Empty caller-owned references cannot become original creation evidence.
    assert(std::string_view(OriginalComputePipelineCreation::validateOriginal({}))
        == "RHI-ORIGINAL-COMPUTE-CREATION-OWNER");
    assert(std::string_view(OriginalGraphicsPipelineCreation::validateOriginal({}))
        == "RHI-ORIGINAL-GRAPHICS-CREATION-OWNER");
}
