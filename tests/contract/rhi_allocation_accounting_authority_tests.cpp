#include "../fixtures/capability_override_device.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/memory/allocation_lifetime.h"
#include "rhi/frontend/resource/resource_device_validation.h"

#include <cassert>
#include <cstdio>
#include <string_view>
#include <type_traits>

namespace {
using namespace arp;
using namespace arp::rhi;

static_assert(!std::is_default_constructible_v<OriginalAllocationAccountingDomain>);
static_assert(!std::is_copy_constructible_v<OriginalAllocationAccountingDomain>);
static_assert(!std::is_default_constructible_v<OriginalAllocationAccountingRegistration>);
static_assert(!std::is_copy_constructible_v<OriginalAllocationAccountingRegistration>);
static_assert(std::is_same_v<
    decltype(std::declval<const GpuDevice&>().createOriginalAllocationAccountingDomain()),
    Result<OriginalAllocationAccountingDomain>>);
static_assert(
    std::is_same_v<decltype(std::declval<const GpuDevice&>().originalPoolAllocationReceipt(
                       std::declval<const GpuBuffer&>())),
        Result<const OriginalPoolAllocationReceipt*>>);
static_assert(
    std::is_same_v<decltype(std::declval<const GpuDevice&>().registerOriginalAllocationAccounting(
                       std::declval<const GpuBuffer&>(),
                       std::declval<const OriginalAllocationAccountingDomain&>())),
        Result<OriginalAllocationAccountingRegistration>>);

void refused(const Status& status, std::string_view expected)
{
    if (status || !status.diagnosticId() || status.diagnosticId() != expected)
        std::fprintf(stderr,
            "expected diagnostic %.*s, actual %s\n",
            static_cast<int>(expected.size()),
            expected.data(),
            status.diagnosticId() ? status.diagnosticId() : "<success>");
    assert(!status && status.diagnosticId() && status.diagnosticId() == expected);
}

class Receipt final : public OriginalPoolAllocationReceipt {
public:
    explicit Receipt(OriginalAllocationAccountingRegistration registration)
        : OriginalPoolAllocationReceipt(std::move(registration))
    {}
};

void prepare(GpuDevice& device)
{
    constexpr std::uint64_t bytes = 65536u;
    assert(device
            .prepareOriginalDeviceLifetime(
                {1u, true, 1u, 2u, bytes}, core::makeShared<core::CpuMemoryQuota>(bytes))
            .ok());
    assert(device
            .prepareOriginalResourceRegistration(
                {1u, true, 4u, 4u, 0u, 19u, bytes}, core::makeShared<core::CpuMemoryQuota>(bytes))
            .ok());
}

void loweringMatrix()
{
    for (const auto backend : {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU}) {
        const auto decision = OriginalResourceRegistrationContract::lowering(backend, 1u);
        assert(decision.mode == CapabilityMode::Equivalent && !decision.diagnostic);
        assert(decision.typedLifetimeIssuerAvailable);
        assert(!decision.originalStateIssuerAvailable && !decision.nativeLossObserved
            && !decision.executionAvailable);
    }
    const auto refusedWebGl = OriginalResourceRegistrationContract::lowering(Backend::WebGL, 1u);
    assert(refusedWebGl.mode == CapabilityMode::DiagnosticFailure);
    assert(!refusedWebGl.typedLifetimeIssuerAvailable && !refusedWebGl.executionAvailable);
    assert(std::string_view(refusedWebGl.diagnostic)
        == "RHI-WEBGL1-ORIGINAL-REGISTRATION-UNAVAILABLE");
}

// Explicit validator injection: proves frontend availability admission only.
class LostAccountingDevice final : public tests::CapabilityOverrideDevice {
public:
    explicit LostAccountingDevice(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

    void lose() noexcept { lost_ = true; }

private:
    bool backendDeviceLost() const noexcept override { return lost_; }

    bool lost_ = false;
};

void availabilityAdmission()
{
    auto inner = createNullDevice();
    LostAccountingDevice device(*inner);
    prepare(device);
    auto domain = device.createOriginalAllocationAccountingDomain();
    auto buffer = device.createBuffer({"loss accounting", 64u, ResourceUsage::CopySrc}).takeValue();
    assert(domain && buffer);
    auto granted = device.registerOriginalAllocationAccounting(*buffer, domain.value());
    assert(granted);
    auto receipt = core::makeShared<Receipt>(std::move(granted).takeValue());
    refused(device.originalPoolAllocationReceipt(*buffer).status(),
        "RG-POOL-ALLOCATION-RECEIPT-MISSING");
    assert(receipt.use_count() == 1u);
    const auto generation = device.availability().generation;
    const auto& caps = device.capabilities();
    device.lose();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 10000u; ++i) {
        auto rejected = device.registerOriginalAllocationAccounting(*buffer, domain.value());
        refused(rejected.status(), "RHI-DEVICE-LOST");
        assert(rejected.status().contextCount() == 2u);
        assert(rejected.status().context()[0].value == generation);
        assert(rejected.status().context()[1].value == buffer->id().value);
        refused(device.bindOriginalPoolAllocationReceipt(*buffer, receipt), "RHI-DEVICE-LOST");
        const auto domainFailure = device.createOriginalAllocationAccountingDomain();
        refused(domainFailure.status(), "RHI-DEVICE-LOST");
        assert(domainFailure.status().contextCount() == 1u);
        assert(domainFailure.status().context()[0].value == generation);
        const auto observation = device.originalPoolAllocationReceipt(*buffer);
        refused(observation.status(), "RHI-DEVICE-LOST");
        assert(observation.status().contextCount() == 2u);
        assert(observation.status().context()[0].value == generation);
        assert(observation.status().context()[1].value == buffer->id().value);
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    assert(&caps == &device.capabilities());
    assert(receipt.use_count() == 1u); // No publication acquired a slot owner.
    refused(device.originalPoolAllocationReceipt(*buffer).status(), "RHI-DEVICE-LOST");
}

void receiptOwnerAdmission()
{
    auto device = createNullDevice();
    prepare(*device);
    auto domain = device->createOriginalAllocationAccountingDomain();
    auto buffer = device->createBuffer({"receipt owner", 64u, ResourceUsage::CopySrc}).takeValue();
    assert(domain && buffer);
    auto registration = device->registerOriginalAllocationAccounting(*buffer, domain.value());
    assert(registration);
    Receipt stack(std::move(registration).takeValue());
    const std::shared_ptr<const OriginalPoolAllocationReceipt> stackAlias(
        std::shared_ptr<void>{}, &stack);
    auto unrelated = core::makeShared<unsigned>(0u);
    const std::shared_ptr<const OriginalPoolAllocationReceipt> stackForeign(unrelated, &stack);
    auto fresh = device->registerOriginalAllocationAccounting(*buffer, domain.value());
    assert(fresh);
    auto canonical = core::makeShared<Receipt>(std::move(fresh).takeValue());
    const std::shared_ptr<const OriginalPoolAllocationReceipt> owner(canonical, canonical.get());
    const std::shared_ptr<const OriginalPoolAllocationReceipt> ownerless(
        std::shared_ptr<void>{}, canonical.get());
    const std::shared_ptr<const OriginalPoolAllocationReceipt> foreign(unrelated, canonical.get());
    assert(stackAlias.use_count() == 0 && ownerless.use_count() == 0);
    assert(stackForeign.use_count() > 0 && foreign.use_count() > 0);
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    core::CpuMemoryQuotaLease full(quota, quota->limitBytes());
    assert(full.charged());
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaScope scope(quota);
        for (unsigned i = 0u; i < 10000u; ++i) {
            for (const auto* candidate : {&stackAlias, &stackForeign, &ownerless, &foreign}) {
                const auto rejected =
                    device->bindOriginalPoolAllocationReceipt(*buffer, *candidate);
                refused(rejected, "RHI-ALLOCATION-ACCOUNTING-RECEIPT-OWNER");
                assert(rejected.contextCount() == 2u);
                assert(rejected.context()[0].value == device->availability().generation);
                assert(rejected.context()[1].value == buffer->id().value);
                refused(device->originalPoolAllocationReceipt(*buffer).status(),
                    "RG-POOL-ALLOCATION-RECEIPT-MISSING");
            }
        }
        assert(device->bindOriginalPoolAllocationReceipt(*buffer, owner));
        const auto observed = device->originalPoolAllocationReceipt(*buffer);
        assert(observed && observed.value() == canonical.get());
        // Preserve existing rejection precedence even for a foreign alias.
        refused(device->bindOriginalPoolAllocationReceipt(*buffer, foreign),
            "RG-POOL-ALLOCATION-ALREADY-BOUND");
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    assert(canonical.use_count() == 3u); // Typed owner, base alias and allocation slot.
    buffer.reset();
    assert(canonical.use_count() == 2u);
}
} // namespace

int main()
{
    loweringMatrix();
    availabilityAdmission();
    receiptOwnerAdmission();
    auto local = createNullDevice();
    auto foreign = createNullDevice();
    assert(!local->createOriginalAllocationAccountingDomain());
    prepare(*local);
    prepare(*foreign);
    auto domain = local->createOriginalAllocationAccountingDomain();
    assert(domain);
    auto otherDomain = local->createOriginalAllocationAccountingDomain();
    assert(otherDomain);
    auto foreignDomain = foreign->createOriginalAllocationAccountingDomain();
    assert(foreignDomain);
    const BufferDesc desc{"accounting authority",
        64u,
        ResourceUsage::CopySrc,
        MemoryUsage::CpuToGpu,
        ResourceState::Undefined};
    auto first = local->createBuffer(desc).takeValue();
    auto second = local->createBuffer(desc).takeValue();
    auto foreignBuffer = foreign->createBuffer(desc).takeValue();
    assert(first && second && foreignBuffer);

    auto foreignJoin = local->registerOriginalAllocationAccounting(*first, foreignDomain.value());
    refused(foreignJoin.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-FOREIGN-DEVICE");
    refused(local->registerOriginalAllocationAccounting(*foreignBuffer, domain.value()).status(),
        "RHI-ORIGINAL-REGISTRATION-FOREIGN-DEVICE");
    auto consumedDomain = std::move(otherDomain).takeValue();
    refused(otherDomain.status(), "RHI-RESULT-CONSUMED");
    auto movedDomain = std::move(consumedDomain);
    refused(local->registerOriginalAllocationAccounting(*first, consumedDomain).status(),
        "RHI-ALLOCATION-ACCOUNTING-DOMAIN-CONSUMED");

    const auto before = core::defaultCpuAllocator().stats().allocationCount;
    auto registration = local->registerOriginalAllocationAccounting(*first, domain.value());
    assert(registration);
    assert(core::defaultCpuAllocator().stats().allocationCount == before);
    auto token = std::move(registration).takeValue();
    assert(!registration);
    refused(registration.status(), "RHI-RESULT-CONSUMED");
    auto receipt = core::makeShared<Receipt>(std::move(token));
    auto consumed = core::makeShared<Receipt>(std::move(token));
    assert(!receipt->nativeExecutionProven());
    assert(receipt->belongsToAccountingDomain(domain.value()));
    assert(!receipt->belongsToAccountingDomain(movedDomain));
    assert(!receipt->belongsToAccountingDomain(foreignDomain.value()));
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    core::CpuMemoryQuotaLease full(quota, quota->limitBytes());
    assert(full.charged());
    const auto hotAllocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaScope scope(quota);
        for (unsigned i = 0; i < 10000u; ++i) {
            auto issuedDomain = local->createOriginalAllocationAccountingDomain();
            assert(issuedDomain);
            auto ownedDomain = std::move(issuedDomain).takeValue();
            assert(!issuedDomain);
            refused(issuedDomain.status(), "RHI-RESULT-CONSUMED");
            assert(local->registerOriginalAllocationAccounting(*second, ownedDomain));
            assert(local->registerOriginalAllocationAccounting(*second, domain.value()));
            refused(
                local->registerOriginalAllocationAccounting(*first, foreignDomain.value()).status(),
                "RHI-ORIGINAL-DEVICE-LIFETIME-FOREIGN-DEVICE");
            refused(local->bindOriginalPoolAllocationReceipt(*first, consumed),
                "RHI-ALLOCATION-ACCOUNTING-REGISTRATION-CONSUMED");
            refused(local->bindOriginalPoolAllocationReceipt(*second, receipt),
                "RG-POOL-ALLOCATION-RECEIPT-RESOURCE");
        }
        assert(!foreign->bindOriginalPoolAllocationReceipt(*first, receipt));
        assert(local->bindOriginalPoolAllocationReceipt(*first, receipt).ok());
        refused(local->bindOriginalPoolAllocationReceipt(*first, receipt),
            "RG-POOL-ALLOCATION-ALREADY-BOUND");
        refused(local->registerOriginalAllocationAccounting(*first, domain.value()).status(),
            "RG-POOL-ALLOCATION-ALREADY-BOUND");
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == hotAllocations);
    refused(foreignJoin.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-FOREIGN-DEVICE");

    const auto queryBefore = core::defaultCpuAllocator().stats().allocationCount;
    const auto owners = receipt.use_count();
    {
        core::CpuMemoryQuotaScope scope(quota);
        for (unsigned i = 0; i < 10000u; ++i) {
            const auto observed = local->originalPoolAllocationReceipt(*first);
            assert(observed && observed.value() == receipt.get());
            assert(receipt->belongsToAccountingDomain(domain.value()));
        }
    }
    assert(receipt.use_count() == owners);
    const auto foreignObservation = local->originalPoolAllocationReceipt(*foreignBuffer);
    refused(foreignObservation.status(), "RHI-ORIGINAL-REGISTRATION-FOREIGN-DEVICE");
    assert(core::defaultCpuAllocator().stats().allocationCount == queryBefore);
    auto pending = local->registerOriginalAllocationAccounting(*second, domain.value());
    assert(pending);
    auto pendingReceipt = core::makeShared<Receipt>(std::move(pending).takeValue());
    local->retireOriginalDeviceLifetime();
    assert(!receipt->belongsToAccountingDomain(domain.value()));
    const auto publicationFailure =
        local->bindOriginalPoolAllocationReceipt(*second, pendingReceipt);
    assert(!publicationFailure);
    const auto copiedFailure = publicationFailure;
    auto retiredJoin = local->registerOriginalAllocationAccounting(*second, domain.value());
    refused(retiredJoin.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
    const auto retiredDomain = local->createOriginalAllocationAccountingDomain();
    refused(retiredDomain.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED");
    const auto retiredObservation = local->originalPoolAllocationReceipt(*first);
    refused(retiredObservation.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
    local.reset();
    refused(retiredDomain.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED");
    refused(retiredObservation.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
    refused(retiredJoin.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
    assert(std::string_view(copiedFailure.diagnosticId()) == publicationFailure.diagnosticId());
    refused(foreignJoin.status(), "RHI-ORIGINAL-DEVICE-LIFETIME-FOREIGN-DEVICE");
}
