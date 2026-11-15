#include "core/cpu_allocator.h"
#include "rhi/gpu_result.h"

#include <array>
#include <cassert>
#include <string_view>
#include <type_traits>

namespace {
using namespace arp;
using namespace arp::rhi;

template <class Operation> void rejects(Operation operation, std::string_view expected)
{
    bool rejected = false;
    try {
        operation();
    } catch (const core::DiagnosticError& error) {
        rejected = error.what() == expected;
    }
    assert(rejected);
}

struct Owned final {
    explicit Owned(unsigned& destroyed) : destroyed_(destroyed) {}

    ~Owned() { ++destroyed_; }

    unsigned& destroyed_;
};

void diagnosticCustody()
{
    auto status = Status::success();
    assert(status && !status.diagnosticId() && status.contextCount() == 0);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        std::array<char, 24> transient{"RHI-TEST-CREATE-FAILED"};
        status = Status::failure(transient.data(),
            {{DiagnosticContextField::RequestedBytes, 256},
                {DiagnosticContextField::AvailableBytes, 128},
                {DiagnosticContextField::ResourceIdentity, 17},
                {DiagnosticContextField::DeviceGeneration, 3}});
        transient.fill('x');
    }
    assert(!status && std::string_view(status.diagnosticId()) == "RHI-TEST-CREATE-FAILED");
    assert(Status::success().diagnosticIdView().empty());
    assert(status.contextCount() == 4);
    assert(status.context()[0].field == DiagnosticContextField::RequestedBytes);
    assert(status.context()[0].value == 256);
    assert(status.context()[3].field == DiagnosticContextField::DeviceGeneration);
    assert(status.context()[3].value == 3);
    for (unsigned i = 0; i < 10000; ++i) {
        auto result = Result<unsigned>::failure(status);
        assert(!result && result.status().context()[2].value == 17);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);

    rejects(
        [&] {
            status.requireSuccess();
        },
        "RHI-TEST-CREATE-FAILED");

    std::array<char, Status::maxDiagnosticIdBytes> boundary;
    boundary.fill('a');
    assert(!Status::failure(std::string_view(boundary.data(), boundary.size() - 1)));
    rejects(
        [&] {
            Status::failure(std::string_view(boundary.data(), boundary.size()));
        },
        "RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
    rejects(
        [] {
            Status::failure(nullptr);
        },
        "RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
    rejects(
        [] {
            Status::failure("");
        },
        "RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
    rejects(
        [] {
            Status::failure(std::string_view("RHI\0INVALID", 11));
        },
        "RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
    rejects(
        [] {
            Status::failure("RHI-TEST",
                {{DiagnosticContextField::RequestedBytes, 1},
                    {DiagnosticContextField::RequestedBytes, 2},
                    {DiagnosticContextField::RequestedBytes, 3},
                    {DiagnosticContextField::RequestedBytes, 4},
                    {DiagnosticContextField::RequestedBytes, 5}});
        },
        "RHI-RESULT-CONTEXT-CAPACITY");
}

void valueCustody()
{
    using Output = Result<core::UniquePtr<Owned>>;
    static_assert(!std::is_copy_constructible_v<Output>);
    static_assert(std::is_nothrow_move_constructible_v<Output>);
    static_assert(std::is_nothrow_move_assignable_v<Output>);
    unsigned destroyed = 0;
    {
        auto first = Output::success(core::makeUnique<Owned>(destroyed));
        auto* original = first.value().get();
        auto second = std::move(first);
        assert(!first && second && second.value().get() == original);
        rejects(
            [&] {
                (void)first.value();
            },
            "RHI-RESULT-VALUE-UNAVAILABLE");
        auto third = Output::success(core::makeUnique<Owned>(destroyed));
        third = std::move(second);
        assert(destroyed == 1 && !second && third.value().get() == original);
        auto owner = std::move(third).takeValue();
        assert(owner.get() == original && !third);
        assert(std::string_view(third.status().diagnosticId()) == "RHI-RESULT-CONSUMED");
        rejects(
            [&] {
                (void)std::move(third).takeValue();
            },
            "RHI-RESULT-VALUE-UNAVAILABLE");
    }
    assert(destroyed == 2);
    auto failed = Output::failure("RHI-TEST-FAILURE");
    rejects(
        [&] {
            (void)failed.value();
        },
        "RHI-RESULT-VALUE-UNAVAILABLE");
    auto occupied = Output::success(core::makeUnique<Owned>(destroyed));
    occupied = std::move(failed);
    assert(destroyed == 3 && !occupied && !failed);
    assert(std::string_view(occupied.status().diagnosticId()) == "RHI-TEST-FAILURE");
    rejects(
        [] {
            Output::failure(Status::success());
        },
        "RHI-RESULT-FAILURE-STATUS-REQUIRED");
}
} // namespace

int main()
{
    diagnosticCustody();
    valueCustody();
}
