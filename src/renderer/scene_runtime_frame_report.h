#pragma once

#include "core/api.h"
#include "core/container/array_view.h"

#include <array>
#include <cstddef>

namespace arp::renderer {

enum class RendererSceneRuntimeStatusLabel {
    DiagnosticFailure,
    ContractComplete,
};

enum class RendererSceneRuntimeQueueKind {
    Scene3D,
    Scene2D,
    UI,
};

struct RendererSceneRuntimeQueueRecord {
    RendererSceneRuntimeQueueKind kind = RendererSceneRuntimeQueueKind::Scene3D;
    std::size_t order = 0;
    std::size_t drawItemCount = 0;
    std::size_t materialResourceCount = 0;
    std::size_t textureResourceCount = 0;
    bool compatibleWithOnePass = true;
};

class ARP_API RendererSceneRuntimeFrame final {
public:
    RendererSceneRuntimeStatusLabel statusLabel() const { return statusLabel_; }

    arp::core::ArrayView<RendererSceneRuntimeQueueRecord> queueRecords() const
    {
        return {queueRecords_.data(), queueCount_};
    }

    std::size_t drawItemCount() const { return drawItemCount_; }

    std::size_t materialResourceCount() const { return materialResourceCount_; }

    std::size_t textureResourceCount() const { return textureResourceCount_; }

    std::size_t resolvedCameraCount() const { return resolvedCameraCount_; }

    bool compatibleOnePassIntent() const { return compatibleOnePassIntent_; }

    bool exposesBackendHandles() const { return backendHandleExposureCount_ != 0; }

    std::size_t backendHandleExposureCount() const { return backendHandleExposureCount_; }

    bool copiesStaticGeometryPayloadInHotPath() const
    {
        return staticGeometryPayloadCopyCount_ != 0;
    }

    std::size_t staticGeometryPayloadCopyCount() const { return staticGeometryPayloadCopyCount_; }

private:
    friend class RendererSceneRuntimeFrameBuilder;
    friend class RendererSceneRuntimeFrameResult;

    RendererSceneRuntimeStatusLabel statusLabel_ =
        RendererSceneRuntimeStatusLabel::DiagnosticFailure;
    std::array<RendererSceneRuntimeQueueRecord, 3> queueRecords_{};
    std::size_t queueCount_ = 0;
    std::size_t drawItemCount_ = 0;
    std::size_t materialResourceCount_ = 0;
    std::size_t textureResourceCount_ = 0;
    std::size_t resolvedCameraCount_ = 0;
    bool compatibleOnePassIntent_ = false;
    std::size_t backendHandleExposureCount_ = 0;
    std::size_t staticGeometryPayloadCopyCount_ = 0;
};

} // namespace arp::renderer
