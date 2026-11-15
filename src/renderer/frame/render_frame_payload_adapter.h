#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/frame/render_frame_intent.h"
#include "renderer/pipeline/owned_render_payload.h"

#include <cstdint>
#include <cstring>

namespace arp::renderer {

struct RenderFramePayloadAdapterKey {
    CustomWorkloadPayloadKind kind = CustomWorkloadPayloadKind::None;
    arp::core::pmr::String contractName;
    std::uint32_t contractVersion = 0;
};

enum class RenderFramePayloadAdapterDiagnosticCode {
    None,
    MissingContractName,
    MissingContractVersion,
    InvalidAdapterKey,
    DuplicateAdapter,
    UnknownAdapter,
    VersionMismatch,
    PayloadValidationFailed,
};

struct RenderFramePayloadAdapterDiagnostic {
    RenderFramePayloadAdapterDiagnosticCode code = RenderFramePayloadAdapterDiagnosticCode::None;
    arp::core::pmr::String message;
};

struct RenderFramePayloadAdapterRegistrationResult {
    bool success = false;
    arp::core::pmr::Vector<RenderFramePayloadAdapterDiagnostic> diagnostics;
};

struct RenderFramePayloadAdapterResult {
    bool success = false;
    RenderFrameIntent intent;
    arp::core::pmr::Vector<RenderFramePayloadAdapterDiagnostic> diagnostics;
};

class IRenderFramePayloadAdapter {
public:
    virtual ~IRenderFramePayloadAdapter() = default;
    virtual RenderFramePayloadAdapterKey key() const = 0;
    virtual RenderFramePayloadAdapterResult adapt(const OwnedRenderPayload& payload) const = 0;
};

// Domain adapters see only their registered, validated owning storage type.
// Neither a forged wire name nor a legacy borrowed object can reach adaptStorage.
template <class Storage> class TypedRenderFramePayloadAdapter : public IRenderFramePayloadAdapter {
    static_assert(RenderPayloadTraits<Storage>::registered);

public:
    RenderFramePayloadAdapterKey key() const final
    {
        return {RenderPayloadTraits<Storage>::kind,
            RenderPayloadTraits<Storage>::name,
            RenderPayloadTraits<Storage>::version};
    }

    RenderFramePayloadAdapterResult adapt(const OwnedRenderPayload& payload) const final
    {
        if (!payload.valid())
            return reject("RENDER-ADAPTER-OWNED-PAYLOAD-REQUIRED");
        if (payload.kind() != RenderPayloadTraits<Storage>::kind)
            return reject("RENDER-ADAPTER-PAYLOAD-KIND-MISMATCH");
        if (std::strcmp(payload.contractName(), RenderPayloadTraits<Storage>::name) != 0)
            return reject("RENDER-ADAPTER-CONTRACT-NAME-MISMATCH");
        if (payload.contractVersion() != RenderPayloadTraits<Storage>::version)
            return reject("RENDER-ADAPTER-CONTRACT-VERSION-MISMATCH");
        const auto* storage = payload.as<Storage>();
        if (!storage)
            return reject("RENDER-ADAPTER-STORAGE-TYPE-MISMATCH");
        if (const auto* diagnostic = RenderPayloadTraits<Storage>::validate(*storage))
            return reject(diagnostic);
        return adaptStorage(*storage);
    }

protected:
    virtual RenderFramePayloadAdapterResult adaptStorage(const Storage& storage) const = 0;

private:
    static RenderFramePayloadAdapterResult reject(const char* diagnostic)
    {
        RenderFramePayloadAdapterResult result;
        result.diagnostics.push_back(
            {RenderFramePayloadAdapterDiagnosticCode::PayloadValidationFailed, diagnostic});
        return result;
    }
};

class ARP_API RenderFramePayloadAdapterRegistry final {
public:
    RenderFramePayloadAdapterRegistrationResult registerAdapter(
        const IRenderFramePayloadAdapter& adapter);

    RenderFramePayloadAdapterResult adaptPayload(const OwnedRenderPayload& payload) const;

private:
    arp::core::pmr::Vector<const IRenderFramePayloadAdapter*> adapters_;
};

} // namespace arp::renderer
