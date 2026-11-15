#pragma once

#include "core/memory/cpu_allocator.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace arp::renderer {

enum class CustomWorkloadPayloadKind {
    None,
    SceneDrawPlan,
    ParticleDrawPlan,
    GuiDrawData,
    UiDrawPlan,
    PostprocessSettings,
    GlobalIlluminationPlan
};

// A specialization is a domain-owned registration of an owning storage type,
// its wire identity and its validator. Sources with borrowed fields must first
// be converted to owning storage; neither pointers nor game callbacks are input.
template <class Storage> struct RenderPayloadTraits {
    static constexpr bool registered = false;
};

struct RenderPayloadCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

// Copies retain immutable, type-authenticated storage, including when a request
// or a graph outlives the producer. There is no public erased pointer constructor.
class OwnedRenderPayload final {
    struct StorageBase {
        StorageBase(CustomWorkloadPayloadKind kind, const char* name, std::uint32_t version)
            : kind(kind), name(name, &core::defaultCpuMemoryResource()), version(version)
        {}

        virtual ~StorageBase() = default;
        const CustomWorkloadPayloadKind kind;
        const core::pmr::String name;
        const std::uint32_t version;
    };

    template <class T> struct StorageValue final : StorageBase {
        explicit StorageValue(const T& value)
            : StorageBase(RenderPayloadTraits<T>::kind,
                  RenderPayloadTraits<T>::name,
                  RenderPayloadTraits<T>::version),
              value(value)
        {}

        const T value;
    };

public:
    bool valid() const noexcept { return bool(storage_); }

    CustomWorkloadPayloadKind kind() const noexcept
    {
        return storage_ ? storage_->kind : CustomWorkloadPayloadKind::None;
    }

    const char* contractName() const noexcept
    {
        return storage_ ? storage_->name.c_str() : nullptr;
    }

    std::uint32_t contractVersion() const noexcept { return storage_ ? storage_->version : 0; }

    template <class T> const T* as() const noexcept
    {
        if constexpr (RenderPayloadTraits<T>::registered) {
            const auto* stored = dynamic_cast<const StorageValue<T>*>(storage_.get());
            return stored ? &stored->value : nullptr;
        } else {
            return nullptr;
        }
    }

    template <class T>
    static const char* capture(
        const T& value, const RenderPayloadCaptureDesc& desc, OwnedRenderPayload& output)
    try {
        static_assert(std::is_class_v<T> && !std::is_invocable_v<T>,
            "Render payload storage must be an owning record, not a pointer or callback");
        static_assert(RenderPayloadTraits<T>::registered,
            "Register an owning render storage type before publishing it");
        static_assert(noexcept(RenderPayloadTraits<T>::validate(value)),
            "Render payload validators must be noexcept");
        if (desc.contractVersion != 1)
            return "RENDER-PAYLOAD-CAPTURE-VERSION";
        if (!desc.maxCpuBytes || !desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "RENDER-PAYLOAD-CAPTURE-BUDGET";
        if (!RenderPayloadTraits<T>::name || !RenderPayloadTraits<T>::name[0]
            || !RenderPayloadTraits<T>::version
            || RenderPayloadTraits<T>::kind == CustomWorkloadPayloadKind::None)
            return "RENDER-PAYLOAD-REGISTRATION";
        if (const auto* diagnostic = RenderPayloadTraits<T>::validate(value))
            return diagnostic;
        if (sizeof(StorageValue<T>) > desc.maxCpuBytes)
            return "RENDER-PAYLOAD-CAPTURE-BUDGET";
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<StorageValue<T>>(value);
        output.storage_ = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "RENDER-PAYLOAD-CAPTURE-CPU-BUDGET";
    }

private:
    core::SharedPtr<const StorageBase> storage_;
};

} // namespace arp::renderer
