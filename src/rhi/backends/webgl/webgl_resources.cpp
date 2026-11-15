#include "core/ownership/shared_owner_projection.h"
#include "rhi/backends/webgl/webgl_execution.h"
#include "rhi/backends/webgl/webgl_resources_internal.h"
#include "rhi/frontend/memory/buffer_placement.h"

#include <cstring>
#include <stdexcept>

#ifdef __EMSCRIPTEN__
#define GL_GLEXT_PROTOTYPES
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#endif

#include "core/hash/sha256.h"
#include "core/text/number_format.h"
#include "rhi/backends/webgl/webgl_program_internal.h"

#include <algorithm>

#ifdef __EMSCRIPTEN__
#include <GLES2/gl2.h>
#endif

#include "rhi/backends/webgl/webgl_canvas_internal.h"
#include "rhi/frontend/frame/swapchain_policy_input.h"
#ifdef __EMSCRIPTEN__
#include <GLES2/gl2.h>
#endif

#include "rhi/backends/webgl/webgl_canvas_internal.h"

#ifdef __EMSCRIPTEN__
#include <GLES2/gl2.h>
#endif

#include "rhi/backends/webgl/webgl_descriptors_internal.h"
#include "rhi/backends/webgl/webgl_pipeline_internal.h"
#include "rhi/frontend/pipeline/graphics_contract_input.h"
#include "rhi/semantics/webgl_descriptor_creation.h"
#include "rhi/semantics/webgl_shader_coordinates.h"

#ifdef __EMSCRIPTEN__
#define GL_GLEXT_PROTOTYPES
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#endif

// Webgl resources
namespace arp::rhi::webgl {
using namespace semantics;

const char* WebGlResourceDomain::currentDiagnostic() const noexcept
{
    if (!active)
        return "RHI-WEBGL1-RESOURCE-DOMAIN-RETIRED";
    if (metadataQuota->limitBytes() != request.budget.capacity.cpuMetadataBytes
        || uploadQuota->limitBytes() != request.budget.capacity.cpuUploadBytes)
        return "RHI-WEBGL1-RESOURCE-CPU-QUOTAS";
    if (const auto* id = runtime->currentDiagnostic())
        return id;
    if (!extensionDecision.executable)
        return extensionDecision.diagnostic ? extensionDecision.diagnostic
                                            : "RHI-WEBGL1-EXTENSION-EXECUTION-CLOSED";
    if (!contextEpoch.isCurrent())
        return "RHI-WEBGL1-RESOURCE-CONTEXT-GENERATION-STALE";
    if (const auto* id = runtime->surfaceDiagnostic())
        return id;
    return failed ? "RHI-WEBGL1-RESOURCE-NATIVE-DOMAIN-FAILED" : nullptr;
}

const char* WebGlResourceDomain::preflight(std::uint64_t buffer, std::uint64_t texture) noexcept
{
    lastDiagnostic = currentDiagnostic();
    if (lastDiagnostic)
        return lastDiagnostic;
    WebGlMemoryRequest addition;
    addition.contractVersion = 1;
    addition.addition.logicalBufferBytes = buffer;
    addition.addition.logicalTextureBytes = texture;
    addition.addition.objectCount = 1;
    auto observation = live;
    observation.cpuMetadataBytes = metadataQuota->liveBytes();
    observation.cpuUploadBytes = uploadQuota->liveBytes();
    return lastDiagnostic =
               WebGlMemoryBudgetContract::assess(request.budget, observation, addition);
}

const char* WebGlResourceDomain::publish(const std::shared_ptr<WebGlResourcePayload>& p) noexcept
{
    p->registration = registry.emplace(p);
    if (!p->registration)
        return registry.diagnostic()
                && std::string_view(registry.diagnostic()) == "CORE-POOL-GENERATION-EXHAUSTED"
            ? "RHI-WEBGL1-RESOURCE-GENERATION-EXHAUSTED"
            : "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    live.logicalBufferBytes += p->bufferBytes;
    live.logicalTextureBytes += p->textureBytes;
    ++live.objectCount;
    telemetry.observe(live);
    return nullptr;
}

std::shared_ptr<WebGlResourcePayload> WebGlResourceDomain::find(GpuResourceId id) const noexcept
{
    std::shared_ptr<WebGlResourcePayload> result;
    registry.forEach([&](core::PoolHandle, const auto& entry) {
        auto p = entry.lock();
        if (p && p->id == id && p->current())
            result = std::move(p);
    });
    return result;
}

void WebGlResourceDomain::retire(WebGlResourcePayload& p) noexcept
{
    if (!p.registration)
        return;
    if (!registry.erase(p.registration) || !live.objectCount
        || p.bufferBytes > live.logicalBufferBytes || p.textureBytes > live.logicalTextureBytes)
        std::terminate();
    live.logicalBufferBytes -= p.bufferBytes;
    live.logicalTextureBytes -= p.textureBytes;
    --live.objectCount;
}

void WebGlResourceDomain::deleteNative(WebGlObjectKind kind, std::uint32_t object) noexcept
{
#ifdef __EMSCRIPTEN__
    if (!object || !contextEpoch.isCurrent())
        return;
    // Destruction switches to this original context only for the native delete,
    // then restores a foreign current context. Never delete an equal numeric
    // handle in a different context. Context loss already retires its objects.
    const auto previous = runtime->beginNativeDestruction();
    if (previous < 0)
        return;
    switch (kind) {
    case WebGlObjectKind::Buffer:
        glDeleteBuffers(1, &object);
        break;
    case WebGlObjectKind::VertexArray:
        glDeleteVertexArraysOES(1, &object);
        break;
    case WebGlObjectKind::Texture:
        glDeleteTextures(1, &object);
        break;
    case WebGlObjectKind::PackedDepthStencil:
        glDeleteRenderbuffers(1, &object);
        break;
    case WebGlObjectKind::Framebuffer:
        glDeleteFramebuffers(1, &object);
        break;
    case WebGlObjectKind::Program:
        glDeleteProgram(object);
        break;
    case WebGlObjectKind::Shader:
        glDeleteShader(object);
        break;
    case WebGlObjectKind::TextureView:
    case WebGlObjectKind::Sampler:
    case WebGlObjectKind::PipelineLayout:
    case WebGlObjectKind::RenderPipeline:
    case WebGlObjectKind::DescriptorArena:
    case WebGlObjectKind::DescriptorSet:
    case WebGlObjectKind::CanvasDrawingBuffer:
        std::terminate();
    }
    runtime->endNativeDestruction(previous);
#else
    (void)kind;
    (void)object;
#endif
}

const char* WebGlResourceDomain::nativeResult() noexcept
{
#ifdef __EMSCRIPTEN__
    const auto error = nativeCall([&] {
        return glGetError();
    });
    lastDiagnostic = runtime->currentDiagnostic();
    if (!lastDiagnostic && error != GL_NO_ERROR)
        lastDiagnostic = error == GL_OUT_OF_MEMORY ? "RHI-WEBGL1-RESOURCE-NATIVE-OUT-OF-MEMORY"
                                                   : "RHI-WEBGL1-RESOURCE-NATIVE-ERROR";
    if (lastDiagnostic)
        failed = true;
    return lastDiagnostic;
#else
    return lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
#endif
}

WebGlResourcePayload::~WebGlResourcePayload()
{
    domain->deleteNative(kind, native);
    domain->retire(*this);
}

bool WebGlResourcePayload::current() const noexcept
{
    const auto* entry = domain->registry.get(registration);
    return !domain->currentDiagnostic() && entry && entry->lock().get() == this;
}

WebGlBufferPayload::WebGlBufferPayload(
    WebGlResourceFactoryKey key, std::shared_ptr<WebGlResourceDomain> d, const BufferDesc& desc)
    : WebGlResourcePayload(key, d, WebGlObjectKind::Buffer, desc.sizeBytes),
      desc{core::pmr::String(&core::defaultCpuMemoryResource())}, state(desc.initialState)
{
    this->desc = desc;
    core::CpuMemoryQuotaScope upload(d->uploadQuota);
    content =
        core::makeUnique<core::InitializedByteBuffer>(static_cast<std::size_t>(desc.sizeBytes));
}

WebGlTexturePayload::WebGlTexturePayload(WebGlResourceFactoryKey key,
    std::shared_ptr<WebGlResourceDomain> d,
    const TextureDesc& desc,
    std::uint64_t bytes)
    : WebGlResourcePayload(key, d, WebGlObjectKind::Texture, 0, bytes),
      desc{core::pmr::String(&core::defaultCpuMemoryResource())}, state(desc, desc.initialState)
{
    this->desc = desc;
    if (desc.format == TextureFormat::Depth24Stencil8) {
        if ((desc.usage & TextureUsage::Sampled) == TextureUsage::None)
            kind = WebGlObjectKind::PackedDepthStencil;
        return;
    }
    mipOffsets.reserve(desc.mipLevelCount);
    std::size_t offset = 0;
    for (std::uint32_t mip = 0; mip < desc.mipLevelCount; ++mip) {
        mipOffsets.push_back(offset);
        offset += static_cast<std::size_t>(bytesForTextureMip(desc.format,
            TextureTransferValidation::mipExtent(desc.extent.width, mip),
            TextureTransferValidation::mipExtent(desc.extent.height, mip),
            1));
    }
    core::CpuMemoryQuotaScope upload(d->uploadQuota);
    content = core::makeUnique<core::InitializedByteBuffer>(offset);
}

WebGlResources::WebGlResources(ConstructionKey, std::shared_ptr<WebGlResourceDomain> domain)
    : domain_(std::move(domain)), queue_(WebGlExecution::createQueue(*this))
{}

WebGlResources::~WebGlResources()
{
    domain_->active = false;
    domain_->lifetime.advance();
}

const char* WebGlResources::retireCpuDomain() noexcept
{
    const auto* id = domain_->runtime->currentDiagnostic();
    if (id && std::string_view(id) == "RHI-WEBGL1-CONTEXT-OWNER-THREAD")
        return id;
    if (domain_->active) {
        domain_->active = false;
        domain_->lifetime.advance();
    }
    return nullptr;
}

core::UniquePtr<WebGlResources> WebGlResources::create(core::UniquePtr<WebGlRuntime> original,
    const WebGlResourceOwnershipRequest& request,
    std::shared_ptr<core::CpuMemoryQuota> metadata,
    std::shared_ptr<core::CpuMemoryQuota> upload,
    const char*& diagnostic)
{
    diagnostic = WebGlResourceCreationContract::ownership(Backend::WebGL, request);
    if (diagnostic)
        return {};
    if (!original || (diagnostic = original->currentDiagnostic())) {
        if (!diagnostic)
            diagnostic = "RHI-WEBGL1-RESOURCE-ORIGINAL-CONTEXT";
        return {};
    }
    const auto extensions = WebGlExtensionExecutionContract::lower(
        Backend::WebGL, request.extensions, original->profile(), original->extensionOptIn());
    if (!extensions.executable) {
        diagnostic = extensions.diagnostic;
        return {};
    }
    if (!metadata || !upload || metadata == upload
        || metadata->limitBytes() != request.budget.capacity.cpuMetadataBytes
        || upload->limitBytes() != request.budget.capacity.cpuUploadBytes) {
        diagnostic = "RHI-WEBGL1-RESOURCE-CPU-QUOTAS";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(metadata);
        auto domain = core::makeShared<WebGlResourceDomain>(
            WebGlRuntime::shareOriginal(std::move(original)), request, metadata, upload);
        domain->extensionDecision = extensions;
        return core::makeUnique<WebGlResources>(ConstructionKey{}, std::move(domain));
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGL1-RESOURCE-METADATA-ALLOCATION";
    } catch (const std::length_error&) {
        diagnostic = "RHI-WEBGL1-RESOURCE-METADATA-ALLOCATION";
    }
    return {};
}

const char* WebGlResources::enableRecovery(const WebGlContextRecoveryRequest& request)
{
    if (const auto* id = domain_->currentDiagnostic())
        return domain_->lastDiagnostic = id;
    return domain_->lastDiagnostic = domain_->runtime->enableRecovery(request);
}

const char* WebGlResources::enableSurfaceLifecycle(const WebGlSurfaceLifecycleRequest& request)
{
    if (const auto* id = domain_->currentDiagnostic())
        return domain_->lastDiagnostic = id;
    if (!domain_->canvas.expired())
        return domain_->lastDiagnostic = "RHI-WEBGL1-SURFACE-LIFECYCLE-CANVAS-ALREADY-CREATED";
    return domain_->lastDiagnostic = domain_->runtime->enableSurfaceLifecycle(request);
}

WebGlContextPhase WebGlResources::contextPhase() const noexcept
{
    return domain_->runtime->phase();
}

core::UniquePtr<WebGlResources> WebGlResources::restore(
    const WebGlResourceOwnershipRequest& request,
    std::shared_ptr<core::CpuMemoryQuota> metadata,
    std::shared_ptr<core::CpuMemoryQuota> upload,
    const char*& diagnostic)
{
    diagnostic = WebGlResourceCreationContract::ownership(Backend::WebGL, request);
    if (diagnostic)
        return {};
    auto& old = *domain_;
    if (!old.active || old.replacementPublished) {
        diagnostic = "RHI-WEBGL1-RECOVERY-ORIGINAL-DOMAIN-REPLACED";
        return {};
    }
    if (old.runtime->phase() != WebGlContextPhase::RestorePending || old.contextEpoch.isCurrent()) {
        diagnostic = "RHI-WEBGL1-RECOVERY-NOT-PENDING";
        return {};
    }
    const auto& previous = old.request.extensions;
    if (request.extensions.contractVersion != previous.contractVersion
        || request.extensions.prototypeOptIn != previous.prototypeOptIn
        || !request.extensions.required.contains(previous.required)
        || !previous.required.contains(request.extensions.required)) {
        diagnostic = "RHI-WEBGL1-RECOVERY-EXTENSION-WORKLOAD-MISMATCH";
        return {};
    }
    const std::array quotas{metadata, upload, old.metadataQuota, old.uploadQuota};
    if (!metadata || !upload || metadata->limitBytes() != request.budget.capacity.cpuMetadataBytes
        || upload->limitBytes() != request.budget.capacity.cpuUploadBytes
        || !core::SharedOwnerProjection::hasIndependentOwners(
            quotas.size(), [&](std::size_t i) noexcept {
                return quotas[i];
            })) {
        diagnostic = "RHI-WEBGL1-RECOVERY-INDEPENDENT-CPU-QUOTAS";
        return {};
    }
    try {
        // Allocate the new registry/queue before requery. A failure here leaves
        // the original runtime RestorePending and consumes no native attempt.
        core::CpuMemoryQuotaScope scope(metadata);
        auto domain = core::makeShared<WebGlResourceDomain>(old.runtime, request, metadata, upload);
        auto result = core::makeUnique<WebGlResources>(ConstructionKey{}, std::move(domain));
        if ((diagnostic = old.runtime->restore()))
            return {};
        result->domain_->observedProfile = old.runtime->profileSnapshot();
        result->domain_->contextEpoch = old.runtime->epoch();
        result->domain_->extensionDecision = WebGlExtensionExecutionContract::lower(Backend::WebGL,
            request.extensions,
            old.runtime->profile(),
            old.runtime->extensionOptIn());
        if (!result->domain_->extensionDecision.executable) {
            diagnostic = result->domain_->extensionDecision.diagnostic;
            return {};
        }
        old.replacementPublished = true;
        return result;
    } catch (const std::bad_alloc&) {
        diagnostic = "RHI-WEBGL1-RECOVERY-DOMAIN-ALLOCATION";
    } catch (const std::length_error&) {
        diagnostic = "RHI-WEBGL1-RECOVERY-DOMAIN-ALLOCATION";
    }
    return {};
}

GpuQueue& WebGlResources::queue() noexcept
{
    return *queue_;
}

const char* WebGlResources::diagnostic() const noexcept
{
    return domain_->lastDiagnostic;
}

std::string_view WebGlResources::nativeDiagnostic() const noexcept
{
    return domain_->nativeDiagnostic;
}

const char* WebGlResources::currentDiagnostic() const noexcept
{
    return domain_->currentDiagnostic();
}

semantics::WebGlExecutionTelemetryReport WebGlResources::executionTelemetry() const noexcept
{
    auto live = counters();
    auto report = domain_->telemetry.report(live);
    report.peak.cpuMetadataBytes = domain_->metadataQuota->peakBytes();
    report.peak.cpuUploadBytes = domain_->uploadQuota->peakBytes();
    return report;
}

const WebGlRuntimeProfile& WebGlResources::profile() const noexcept
{
    return *domain_->observedProfile;
}

WebGlMemoryCounters WebGlResources::counters() const noexcept
{
    auto result = domain_->live;
    result.cpuMetadataBytes = domain_->metadataQuota->liveBytes();
    result.cpuUploadBytes = domain_->uploadQuota->liveBytes();
    return result;
}

core::UniquePtr<GpuBuffer> WebGlResources::createBuffer(const BufferDesc& desc)
{
    auto& d = *domain_;
    if ((d.lastDiagnostic =
                HostVisibleDeviceLocalBufferContract::validate(desc, Backend::WebGL, false)))
        return {};
    if ((d.lastDiagnostic = WebGlResourceCreationContract::buffer(desc))
        || d.preflight(desc.sizeBytes, 0))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto p = core::makeShared<WebGlBufferPayload>(WebGlResourceFactoryKey{}, domain_, desc);
        auto result = core::makeUnique<WebGlBuffer>(WebGlResourceFactoryKey{}, p);
#ifdef __EMSCRIPTEN__
        if (const auto* id = d.nativeResult()) {
            (void)id;
            return {};
        }
        if ((desc.usage & ResourceUsage::UniformBuffer) == ResourceUsage::None) {
            const auto target = (desc.usage & ResourceUsage::IndexBuffer) != ResourceUsage::None
                ? GL_ELEMENT_ARRAY_BUFFER
                : GL_ARRAY_BUFFER;
            glGenBuffers(1, &p->native);
            glBindBuffer(target, p->native);
            glBufferData(target,
                static_cast<GLsizeiptr>(desc.sizeBytes),
                nullptr,
                desc.memory == MemoryUsage::CpuToGpu ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
            if (d.nativeResult() || !p->native) {
                if (!d.lastDiagnostic)
                    d.lastDiagnostic = "RHI-WEBGL1-BUFFER-NATIVE-CREATE";
                return {};
            }
        }
#else
        d.lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
        return {};
#endif
        result->allocation_ = {desc.memory == MemoryUsage::CpuToGpu
                ? ResourceMemoryClass::Upload
                : ResourceMemoryClass::DeviceLocal,
            desc.sizeBytes,
            false,
            true};
        if ((d.lastDiagnostic = d.publish(p)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}

Status WebGlResources::writeBuffer(
    GpuBuffer& buffer, const void* source, std::uint64_t bytes, std::uint64_t offset)
{
    auto& d = *domain_;
    WebGlNativeCallScope nativeScope(d);
    const auto fail = [](const char* id) {
        return Status::failure(id);
    };
    if (const auto* id = d.currentDiagnostic())
        return fail(id);
    auto* b = dynamic_cast<WebGlBuffer*>(&buffer);
    if (!b || b->payload->domain != domain_ || !b->payload->current())
        return fail("RHI-WEBGL1-BUFFER-FOREIGN");
    auto& p = *b->payload;
    if (buffer.hostWritesSealed() || p.retainedReads || p.state.pending())
        return fail("RHI-WEBGL1-BUFFER-WRITE-SEALED");
    if (!source || !bytes || offset > p.desc.sizeBytes || bytes > p.desc.sizeBytes - offset)
        return fail("RHI-WEBGL1-BUFFER-WRITE-RANGE");
    if ((p.desc.usage & ResourceUsage::CopyDst) == ResourceUsage::None)
        return fail("RHI-WEBGL1-BUFFER-WRITE-USAGE");
    if (p.revision == UINT64_MAX)
        return fail("RHI-WEBGL1-RESOURCE-REVISION-EXHAUSTED");
#ifdef __EMSCRIPTEN__
    if (p.native) {
        if (const auto* id = d.nativeResult())
            return fail(id);
        const auto target = (p.desc.usage & ResourceUsage::IndexBuffer) != ResourceUsage::None
            ? GL_ELEMENT_ARRAY_BUFFER
            : GL_ARRAY_BUFFER;
        d.nativeCall([&] {
            return glBindBuffer(target, p.native);
        });
        d.nativeCall(
            [&] {
                return glBufferSubData(
                    target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(bytes), source);
            },
            &semantics::WebGlExecutionCounters::bufferUpdateCalls,
            &semantics::WebGlExecutionCounters::bufferUpdateBytes,
            bytes);
        if (const auto* id = d.nativeResult())
            return fail(id);
    }
#endif
    if (!p.content->write(
            static_cast<std::size_t>(offset), source, static_cast<std::size_t>(bytes)))
        std::terminate();
    ++p.revision;
    return Status::success();
}

core::UniquePtr<GpuTexture> WebGlResources::createTexture(const TextureDesc& desc)
{
    auto& d = *domain_;
    d.lastDiagnostic = WebGlResourceCreationContract::texture(profile(), desc, d.executionOptIn());
    if (d.lastDiagnostic)
        return {};
    const auto bytes = estimateTexturePlacementRequirements(desc).sizeBytes;
    if (d.preflight(0, bytes))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto p =
            core::makeShared<WebGlTexturePayload>(WebGlResourceFactoryKey{}, domain_, desc, bytes);
        auto result = core::makeUnique<WebGlTexture>(WebGlResourceFactoryKey{}, p);
#ifdef __EMSCRIPTEN__
        if (d.nativeResult())
            return {};
        if (p->kind == WebGlObjectKind::PackedDepthStencil) {
            glGenRenderbuffers(1, &p->native);
            glBindRenderbuffer(GL_RENDERBUFFER, p->native);
            glRenderbufferStorage(
                GL_RENDERBUFFER, GL_DEPTH_STENCIL_OES, desc.extent.width, desc.extent.height);
            GLint depth = 0, stencil = 0;
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_DEPTH_SIZE, &depth);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_STENCIL_SIZE, &stencil);
            if (d.nativeResult())
                return {};
            if (depth != 24 || stencil != 8) {
                d.lastDiagnostic = "RHI-WEBGL1-PACKED-DEPTH-EXACT-BITS";
                return {};
            }
        } else {
            glGenTextures(1, &p->native);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, p->native);
            // Complete explicit object state; the validated bound sampler is
            // applied by the eventual draw, never inferred from these values.
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(0x9240, GL_FALSE); // UNPACK_FLIP_Y_WEBGL
            glPixelStorei(0x9241, GL_FALSE); // UNPACK_PREMULTIPLY_ALPHA_WEBGL
            glPixelStorei(0x9243, GL_NONE);  // UNPACK_COLORSPACE_CONVERSION_WEBGL
            for (std::uint32_t mip = 0; mip < desc.mipLevelCount; ++mip)
                glTexImage2D(GL_TEXTURE_2D,
                    mip,
                    desc.format == TextureFormat::Depth24Stencil8      ? GL_DEPTH_STENCIL_OES
                        : desc.format == TextureFormat::Rgba8UnormSrgb ? GL_SRGB_ALPHA_EXT
                                                                       : GL_RGBA,
                    TextureTransferValidation::mipExtent(desc.extent.width, mip),
                    TextureTransferValidation::mipExtent(desc.extent.height, mip),
                    0,
                    desc.format == TextureFormat::Depth24Stencil8      ? GL_DEPTH_STENCIL_OES
                        : desc.format == TextureFormat::Rgba8UnormSrgb ? GL_SRGB_ALPHA_EXT
                                                                       : GL_RGBA,
                    desc.format == TextureFormat::Depth24Stencil8 ? GL_UNSIGNED_INT_24_8_OES
                                                                  : GL_UNSIGNED_BYTE,
                    nullptr);
        }
        if (d.nativeResult() || !p->native) {
            if (!d.lastDiagnostic)
                d.lastDiagnostic = "RHI-WEBGL1-TEXTURE-NATIVE-CREATE";
            return {};
        }
#else
        d.lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
        return {};
#endif
        result->allocation_ = {desc.memory == MemoryUsage::CpuToGpu
                ? ResourceMemoryClass::Upload
                : ResourceMemoryClass::DeviceLocal,
            bytes,
            false,
            true};
        if ((d.lastDiagnostic = d.publish(p)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}

CommandValidationResult WebGlResources::uploadTexture(
    GpuTexture& texture, const WebGlColdTextureUpload& upload)
{
    auto& d = *domain_;
    WebGlNativeCallScope nativeScope(d);
    const auto fail = [&](const char* id) -> CommandValidationResult {
        d.lastDiagnostic = id;
        return arp::rhi::CommandValidationResult::failure(id, 0);
    };
    if (const auto* id = d.currentDiagnostic())
        return fail(id);
    auto* t = dynamic_cast<WebGlTexture*>(&texture);
    if (!t || t->payload->domain != domain_ || !t->payload->current())
        return fail("RHI-WEBGL1-TEXTURE-FOREIGN");
    auto& p = *t->payload;
    if (const auto* id = WebGlResourceCreationContract::upload(p.desc, upload))
        return fail(id);
    if (p.retainedReads || p.state.pending())
        return fail("RHI-WEBGL1-TEXTURE-WRITE-SEALED");
    if (p.revision == UINT64_MAX)
        return fail("RHI-WEBGL1-RESOURCE-REVISION-EXHAUSTED");
#ifdef __EMSCRIPTEN__
    if (const auto* id = d.nativeResult())
        return fail(id);
    d.nativeCall([&] {
        return glActiveTexture(GL_TEXTURE0);
    });
    d.nativeCall([&] {
        return glBindTexture(GL_TEXTURE_2D, p.native);
    });
    d.nativeCall([&] {
        return glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    });
    d.nativeCall([&] {
        return glPixelStorei(0x9240, GL_FALSE);
    });
    d.nativeCall([&] {
        return glPixelStorei(0x9241, GL_FALSE);
    });
    d.nativeCall([&] {
        return glPixelStorei(0x9243, GL_NONE);
    });
    // WebGL1 has no UNPACK_ROW_LENGTH. Consume the declared padding exactly,
    // row by row, without a rescue allocation or a texture-sized staging copy.
    for (std::uint32_t row = 0; row < upload.extent.height; ++row) {
        d.nativeCall(
            [&] {
                return glTexSubImage2D(GL_TEXTURE_2D,
                    upload.mipLevel,
                    upload.origin.width,
                    upload.origin.height + row,
                    upload.extent.width,
                    1,
                    p.desc.format == TextureFormat::Rgba8UnormSrgb ? GL_SRGB_ALPHA_EXT : GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    upload.bytes.data() + std::size_t{row} * upload.bytesPerRow);
            },
            &semantics::WebGlExecutionCounters::textureUpdateCalls,
            &semantics::WebGlExecutionCounters::textureUpdateBytes,
            std::uint64_t{upload.extent.width} * bytesPerPixel(p.desc.format));
        if (const auto* id = d.nativeResult()) {
            p.nativeContentsValid = false;
            return fail(id);
        }
    }
#endif
    const auto width = TextureTransferValidation::mipExtent(p.desc.extent.width, upload.mipLevel);
    const auto bpp = bytesPerPixel(p.desc.format);
    for (std::uint32_t row = 0; row < upload.extent.height; ++row) {
        const auto offset = p.mipOffsets[upload.mipLevel]
            + (std::size_t{upload.origin.height + row} * width + upload.origin.width) * bpp;
        if (!p.content->write(offset,
                upload.bytes.data() + std::size_t{row} * upload.bytesPerRow,
                std::size_t{upload.extent.width} * bpp))
            std::terminate();
    }
    p.cpuContentCurrent = true;
    ++p.revision;
    d.lastDiagnostic = nullptr;
    return arp::rhi::CommandValidationResult::recorded(1);
}

core::UniquePtr<GpuTextureView> WebGlResources::createTextureView(
    const GpuTexture& texture, const TextureViewDesc& view)
{
    auto& d = *domain_;
    if (d.preflight(0, 0))
        return {};
    const auto* t = dynamic_cast<const WebGlTexture*>(&texture);
    if (!t || t->payload->domain != domain_ || !t->payload->current()) {
        d.lastDiagnostic = "RHI-WEBGL1-TEXTURE-FOREIGN";
        return {};
    }
    if ((d.lastDiagnostic = WebGlResourceCreationContract::view(t->desc(), view)))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto p = core::makeShared<WebGlTextureViewPayload>(
            WebGlResourceFactoryKey{}, domain_, t->payload, view);
        auto result =
            core::makeUnique<WebGlTextureView>(WebGlResourceFactoryKey{}, p, t->payload, view);
        if ((d.lastDiagnostic = d.publish(p)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}

core::UniquePtr<GpuSampler> WebGlResources::createSampler(const SamplerDesc& sampler)
{
    auto& d = *domain_;
    if (d.preflight(0, 0))
        return {};
    if ((d.lastDiagnostic = WebGlGraphicsRequestContract::samplerState(sampler)))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto p = core::makeShared<WebGlSamplerPayload>(WebGlResourceFactoryKey{}, domain_, sampler);
        auto result = core::makeUnique<WebGlSampler>(WebGlResourceFactoryKey{}, p, sampler);
        if ((d.lastDiagnostic = d.publish(p)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}
} // namespace arp::rhi::webgl

// Webgl program
namespace arp::rhi::webgl {

const char* WebGlResourceDomain::shaderAdmission(
    const shader::WebGlShaderProgramArtifact& artifact) const noexcept
{
    if (const auto* id = artifact.assess(runtime->shaderLimits()))
        return id;
    for (const auto* stage : {&artifact.vertex(), &artifact.fragment()})
        for (const auto& extension : stage->extensions) {
            if (extension == "GL_OES_standard_derivatives" && !extensionDecision.native.derivatives)
                return "RHI-WEBGL1-EXTENSION-EXECUTION-DERIVATIVES-CLOSED";
            if (extension == "GL_EXT_frag_depth" && !extensionDecision.native.fragmentDepth)
                return "RHI-WEBGL1-EXTENSION-EXECUTION-FRAGMENT-DEPTH-CLOSED";
        }
    return nullptr;
}

WebGlProgram::WebGlProgram(ConstructionKey, core::UniquePtr<Impl> impl) : impl_(std::move(impl))
{}

WebGlProgram::~WebGlProgram() = default;

GpuResourceId WebGlProgram::id() const noexcept
{
    return impl_->object->id;
}

const std::shared_ptr<const shader::WebGlShaderProgramArtifact>&
WebGlProgram::artifact() const noexcept
{
    return impl_->artifact;
}

const char* WebGlProgram::currentDiagnostic() const noexcept
{
    if (const auto* id = impl_->object->domain->currentDiagnostic())
        return id;
    if (const auto* id = shader::WebGlShaderProgramArtifact::validateOriginal(impl_->artifact))
        return id;
    return impl_->object->current() ? nullptr : "RHI-WEBGL1-PROGRAM-OWNER-RETIRED";
}

#ifdef __EMSCRIPTEN__
namespace {
using Uniform = WebGlProgram::Impl::Uniform;

GLenum uniformType(const shader::WebGlUniformLeaf& leaf) noexcept
{
    if (leaf.columns == 4 && leaf.components == 4 && !leaf.integer)
        return GL_FLOAT_MAT4;
    if (leaf.columns != 1 || leaf.components < 1 || leaf.components > 4)
        return 0;
    constexpr std::array<GLenum, 4> floating{GL_FLOAT, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4};
    constexpr std::array<GLenum, 4> integer{GL_INT, GL_INT_VEC2, GL_INT_VEC3, GL_INT_VEC4};
    return (leaf.integer ? integer : floating)[leaf.components - 1];
}

bool sameSource(const Uniform& old,
    const shader::WebGlUniformBlock& block,
    const shader::WebGlUniformLeaf& leaf) noexcept
{
    const auto& a = *old.leaf;
    const auto& b = *old.block;
    return b.push == block.push && b.set == block.set && b.binding == block.binding
        && a.offset == leaf.offset && a.size == leaf.size && a.components == leaf.components
        && a.columns == leaf.columns && a.matrixStride == leaf.matrixStride
        && a.integer == leaf.integer;
}

Uniform* findUniform(WebGlProgram::Impl& program, std::string_view name) noexcept
{
    for (auto& uniform : program.uniforms)
        if (uniform.name == name)
            return &uniform;
    return nullptr;
}

const char* declarations(WebGlProgram::Impl& p)
{
    for (const auto* stage : {&p.artifact->vertex(), &p.artifact->fragment()})
        for (const auto& block : stage->blocks)
            for (const auto& leaf : block.leaves) {
                if (auto* old = findUniform(p, leaf.name)) {
                    if (!old->leaf || !sameSource(*old, block, leaf))
                        return "SHADER-WEBGL1-CROSS-STAGE-UNIFORM";
                    old->required = old->required || leaf.required;
                    continue;
                }
                p.uniforms.emplace_back(leaf.name);
                auto& uniform = p.uniforms.back();
                uniform.block = &block;
                uniform.leaf = &leaf;
                uniform.required = leaf.required;
                uniform.type = uniformType(leaf);
                if (!uniform.type)
                    return "SHADER-WEBGL1-UNIFORM-TYPE";
            }
    const auto& units = p.artifact->textureUnits();
    for (std::size_t i = 0; i < units.size(); ++i) {
        if (findUniform(p, units[i]))
            return "SHADER-WEBGL1-UNIFORM-ALIAS";
        p.uniforms.emplace_back(units[i]);
        auto& uniform = p.uniforms.back();
        uniform.type = GL_SAMPLER_2D;
        uniform.textureUnit = static_cast<std::uint32_t>(i);
    }
    return nullptr;
}

const char* interfaces(WebGlProgram::Impl& p, const semantics::WebGlProgramCreationRequest& request)
{
    const auto native = p.object->native;
    GLint attributes = 0, uniforms = 0, attributeBytes = 0, uniformBytes = 0;
    glGetProgramiv(native, GL_ACTIVE_ATTRIBUTES, &attributes);
    glGetProgramiv(native, GL_ACTIVE_UNIFORMS, &uniforms);
    glGetProgramiv(native, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &attributeBytes);
    glGetProgramiv(native, GL_ACTIVE_UNIFORM_MAX_LENGTH, &uniformBytes);
    if (attributes < 0 || uniforms < 0 || attributeBytes < 0 || uniformBytes < 0
        || std::uint32_t(attributeBytes) > request.maxInterfaceNameBytes
        || std::uint32_t(uniformBytes) > request.maxInterfaceNameBytes)
        return "SHADER-WEBGL1-INTERFACE-NAME-BUDGET";
    const auto& inputs = p.artifact->vertex().inputs;
    if (static_cast<std::size_t>(attributes) != inputs.size())
        return "SHADER-WEBGL1-REQUIRED-ATTRIBUTE";
    p.attributes.assign(inputs.size(), -1);
    core::pmr::Vector<char> name{&core::defaultCpuMemoryResource()};
    name.resize(request.maxInterfaceNameBytes);
    for (GLint i = 0; i < attributes; ++i) {
        GLsizei length = 0, size = 0;
        GLenum type = 0;
        glGetActiveAttrib(
            native, i, static_cast<GLsizei>(name.size()), &length, &size, &type, name.data());
        if (length <= 0 || std::size_t(length) >= name.size())
            return "SHADER-WEBGL1-ACTIVE-ATTRIBUTE";
        const std::string_view observed{name.data(), static_cast<std::size_t>(length)};
        const auto found = std::find_if(inputs.begin(), inputs.end(), [&](const auto& a) {
            return a.name == observed;
        });
        if (found == inputs.end() || size != 1)
            return "SHADER-WEBGL1-ACTIVE-ATTRIBUTE";
        const auto location = glGetAttribLocation(native, name.data());
        shader::WebGlUniformLeaf leaf;
        leaf.columns = 1;
        leaf.components = found->components;
        const auto index = static_cast<std::size_t>(found - inputs.begin());
        if (type != uniformType(leaf) || location < 0 || std::uint32_t(location) != found->location
            || p.attributes[index] != -1)
            return "SHADER-WEBGL1-ACTIVE-ATTRIBUTE";
        p.attributes[index] = location;
    }
    for (GLint i = 0; i < uniforms; ++i) {
        GLsizei length = 0, size = 0;
        GLenum type = 0;
        glGetActiveUniform(
            native, i, static_cast<GLsizei>(name.size()), &length, &size, &type, name.data());
        if (length <= 0 || std::size_t(length) >= name.size() || size <= 0
            || static_cast<std::size_t>(size) > p.uniforms.size())
            return "SHADER-WEBGL1-ACTIVE-UNIFORM";
        const std::string_view observed{name.data(), static_cast<std::size_t>(length)};
        if (size > 1 && (observed.size() < 3 || observed.substr(observed.size() - 3) != "[0]"))
            return "SHADER-WEBGL1-ACTIVE-ARRAY";
        for (GLsizei j = 0; j < size; ++j) {
            core::pmr::String expanded{observed, &core::defaultCpuMemoryResource()};
            if (size > 1) {
                expanded.resize(expanded.size() - 3);
                expanded += '[';
                core::appendUnsigned(expanded, static_cast<std::uint32_t>(j));
                expanded += ']';
            }
            auto* uniform = findUniform(p, expanded);
            if (!uniform || uniform->active || uniform->type != type)
                return "SHADER-WEBGL1-ACTIVE-UNIFORM";
            uniform->location = glGetUniformLocation(native, expanded.c_str());
            if (uniform->location < 0)
                return "SHADER-WEBGL1-ACTIVE-UNIFORM";
            uniform->active = true;
        }
    }
    for (const auto& uniform : p.uniforms)
        if (uniform.required && !uniform.active)
            return "SHADER-WEBGL1-REQUIRED-UNIFORM";
    return nullptr;
}

struct ColdShaders final {
    explicit ColdShaders(WebGlResourceDomain& domain) : domain(domain) {}

    ~ColdShaders()
    {
        for (const auto shader : handles)
            if (shader)
                domain.deleteNative(WebGlObjectKind::Shader, shader);
    }

    WebGlResourceDomain& domain;
    std::array<GLuint, 2> handles{};
};

const char* nativeLog(WebGlResourceDomain& domain,
    GLuint object,
    bool isShader,
    const semantics::WebGlProgramCreationRequest& request,
    const shader::WebGlShaderProgramArtifact& artifact,
    const char* stage)
{
    const auto digest = [](const core::ByteBuffer& bytes) {
        return core::Sha256::hexDigest({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    };
    core::pmr::String header{&core::defaultCpuMemoryResource()};
    header = "programIdentitySha256=";
    header += digest(artifact.identity());
    header += "\nvertexSourceSha256=";
    header += digest(artifact.vertex().glsl);
    header += "\nfragmentSourceSha256=";
    header += digest(artifact.fragment().glsl);
    header += "\nstage=";
    header += stage;
    header += "\nlog=";
    if (header.size() > request.maxDiagnosticBytes)
        return "SHADER-WEBGL1-DIAGNOSTIC-BUDGET";
    domain.nativeDiagnostic = header;
    GLint bytes = 0;
    if (isShader)
        glGetShaderiv(object, GL_INFO_LOG_LENGTH, &bytes);
    else
        glGetProgramiv(object, GL_INFO_LOG_LENGTH, &bytes);
    if (bytes < 0 || static_cast<std::uint32_t>(bytes) > request.maxDiagnosticBytes - header.size())
        return "SHADER-WEBGL1-DIAGNOSTIC-BUDGET";
    domain.nativeDiagnostic.resize(header.size() + static_cast<std::size_t>(bytes));
    if (bytes) {
        GLsizei length = 0;
        if (isShader)
            glGetShaderInfoLog(
                object, bytes, &length, domain.nativeDiagnostic.data() + header.size());
        else
            glGetProgramInfoLog(
                object, bytes, &length, domain.nativeDiagnostic.data() + header.size());
        if (length < 0 || length > bytes)
            return "SHADER-WEBGL1-DIAGNOSTIC-LENGTH";
        domain.nativeDiagnostic.resize(header.size() + static_cast<std::size_t>(length));
    }
    return isShader ? "SHADER-WEBGL1-COMPILE" : "SHADER-WEBGL1-LINK";
}
} // namespace
#endif

core::UniquePtr<WebGlProgram> WebGlResources::createProgram(
    const std::shared_ptr<const shader::WebGlShaderProgramArtifact>& artifact,
    const semantics::WebGlProgramCreationRequest& request)
{
    auto& d = *domain_;
    if ((d.lastDiagnostic =
                semantics::WebGlProgramCreationContract::validate(Backend::WebGL, request))
        || (d.lastDiagnostic = shader::WebGlShaderProgramArtifact::validateOriginal(artifact))
        || d.preflight(0, 0))
        return {};
    if ((d.lastDiagnostic = d.shaderAdmission(*artifact)))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        d.nativeDiagnostic.clear();
        auto impl = core::makeUnique<WebGlProgram::Impl>();
        impl->object = core::makeShared<WebGlResourcePayload>(
            WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::Program);
        impl->artifact = artifact;
        auto result =
            core::makeUnique<WebGlProgram>(WebGlProgram::ConstructionKey{}, std::move(impl));
        auto& p = *result->impl_;
#ifdef __EMSCRIPTEN__
        if ((d.lastDiagnostic = declarations(p)))
            return {};
        for (const auto& uniform : p.uniforms)
            if (uniform.name.size() >= request.maxInterfaceNameBytes) {
                d.lastDiagnostic = "SHADER-WEBGL1-INTERFACE-NAME-BUDGET";
                return {};
            }
        if (d.nativeResult())
            return {};
        ColdShaders shaders(d);
        const std::array<const shader::WebGlShaderTarget*, 2> targets{
            &artifact->vertex(), &artifact->fragment()};
        for (std::size_t i = 0; i < targets.size(); ++i) {
            shaders.handles[i] = glCreateShader(i == 0 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
            if (!shaders.handles[i]) {
                d.lastDiagnostic = "SHADER-WEBGL1-NATIVE-SHADER";
                return {};
            }
            const auto& source = targets[i]->glsl;
            if (source.size() > std::size_t{INT32_MAX}) {
                d.lastDiagnostic = "SHADER-WEBGL1-SOURCE-BUDGET";
                return {};
            }
            const auto* bytes = reinterpret_cast<const GLchar*>(source.data());
            const GLint size = static_cast<GLint>(source.size());
            glShaderSource(shaders.handles[i], 1, &bytes, &size);
            glCompileShader(shaders.handles[i]);
            GLint success = GL_FALSE;
            glGetShaderiv(shaders.handles[i], GL_COMPILE_STATUS, &success);
            if (d.nativeResult())
                return {};
            if (!success) {
                d.lastDiagnostic = nativeLog(d,
                    shaders.handles[i],
                    true,
                    request,
                    *artifact,
                    i == 0 ? "vertex" : "fragment");
                return {};
            }
        }
        p.object->native = glCreateProgram();
        if (!p.object->native) {
            d.lastDiagnostic = "SHADER-WEBGL1-NATIVE-PROGRAM";
            return {};
        }
        for (const auto shader : shaders.handles)
            glAttachShader(p.object->native, shader);
        for (const auto& a : artifact->vertex().inputs)
            glBindAttribLocation(p.object->native, a.location, a.name.c_str());
        glLinkProgram(p.object->native);
        GLint linked = GL_FALSE;
        glGetProgramiv(p.object->native, GL_LINK_STATUS, &linked);
        if (d.nativeResult())
            return {};
        if (!linked) {
            d.lastDiagnostic = nativeLog(d, p.object->native, false, request, *artifact, "link");
            return {};
        }
        if ((d.lastDiagnostic = interfaces(p, request)))
            return {};
        for (const auto shader : shaders.handles)
            glDetachShader(p.object->native, shader);
        if (d.nativeResult())
            return {};
#else
        d.lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
        return {};
#endif
        if ((d.lastDiagnostic = d.publish(p.object)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}
} // namespace arp::rhi::webgl

// Webgl canvas
namespace arp::rhi::webgl {
const char* WebGlCanvasPayload::diagnostic() const noexcept
{
    if (!ownerActive || !current() || !state.active())
        return "RHI-WEBGL1-CANVAS-OWNER-RETIRED";
    if (const auto* id = domain->currentDiagnostic())
        return id;
    if (!surfaceEpoch.isCurrent())
        return "RHI-WEBGL1-CANVAS-SURFACE-GENERATION-STALE";
    Extent2D actual;
    if (const auto* id = domain->runtime->drawingBufferExtent(actual))
        return id;
    if (actual.width != extent.width || actual.height != extent.height)
        return "RHI-WEBGL1-CANVAS-EXTENT-CHANGED";
    return nullptr;
}

GpuResourceId WebGlFramebuffer::Impl::colorId() const noexcept
{
    return canvas ? canvas->id : color->id;
}

Extent3D WebGlFramebuffer::Impl::extent() const noexcept
{
    return canvas ? Extent3D{canvas->extent.width, canvas->extent.height, 1} : color->desc.extent;
}

WebGlCanvas::WebGlCanvas(std::shared_ptr<WebGlCanvasPayload> payload,
    core::UniquePtr<GpuTexture> image,
    std::shared_ptr<WebGlFramebuffer> framebuffer)
    : payload_(std::move(payload)), image_(std::move(image)), framebuffer_(std::move(framebuffer))
{}

WebGlCanvas::~WebGlCanvas()
{
    payload_->ownerActive = false;
    payload_->state.invalidate();
}

const char* WebGlCanvas::current() const noexcept
{
    return payload_->diagnostic();
}

AcquiredFrame WebGlCanvas::acquireNextFrame()
{
    if (const auto* id = current())
        return makeAcquireFailureResult(id, 0, 0);
    if (payload_->phase != WebGlCanvasPayload::Phase::Prepared)
        return makeAcquireFailureResult("RHI-WEBGL1-CANVAS-SINGLE-USE-LEASE", 0, 0);
    payload_->phase = WebGlCanvasPayload::Phase::Acquired;
    return makeAcquireSuccessResult(payload_->serial, 0);
}

bool WebGlCanvas::isFrameAcquired(const AcquiredFrame& frame) const noexcept
{
    return !current() && frame.success && frame.status == AcquireStatus::Acquired
        && frame.frameSerial == payload_->serial && frame.frameIndex == 0
        && (payload_->phase == WebGlCanvasPayload::Phase::Acquired
            || payload_->phase == WebGlCanvasPayload::Phase::Submitted);
}

AcquiredSwapchainImage WebGlCanvas::acquiredImage(const AcquiredFrame& frame)
{
    AcquiredSwapchainImage result;
    if (!isFrameAcquired(frame) || !image_) {
        result.diagnostics = "RHI-WEBGL1-CANVAS-IMAGE-LEASE";
        return result;
    }
    result.success = true;
    result.ref = {payload_->id,
        0,
        payload_->serial,
        payload_->extent,
        TextureFormat::Rgba8Unorm,
        ResourceState::ColorAttachment};
    result.texture = std::move(image_);
    return result;
}

FrameDiscardResult WebGlCanvas::discardFrame(const AcquiredFrame& frame)
{
    if (!isFrameAcquired(frame))
        return makeFrameDiscardFailureResult(
            "RHI-WEBGL1-CANVAS-DISCARD-LEASE", frame.frameSerial, frame.frameIndex);
    if (payload_->phase != WebGlCanvasPayload::Phase::Acquired)
        return makeFrameDiscardFailureResult(
            "RHI-WEBGL1-CANVAS-DISCARD-AFTER-SUBMIT", frame.frameSerial, frame.frameIndex);
    if (payload_->maxLeases > 1) {
        if (const auto* id = payload_->state.writeWhole(ResourceState::ColorAttachment, nullptr))
            return makeFrameDiscardFailureResult(id, frame.frameSerial, frame.frameIndex);
    } else
        payload_->state.invalidate();
    payload_->phase = WebGlCanvasPayload::Phase::Discarded;
    return makeFrameDiscardSuccessResult(frame.frameSerial, frame.frameIndex);
}

const char* WebGlCanvas::enableReuse(const semantics::WebGlCanvasReuseRequest& request) noexcept
{
    if (const auto* id = semantics::WebGlCanvasReuseContract::validate(Backend::WebGL, request))
        return id;
    if (const auto* id = current())
        return id;
    if (payload_->phase != WebGlCanvasPayload::Phase::Prepared || payload_->maxLeases != 1)
        return "RHI-WEBGL1-CANVAS-REUSE-ALREADY-STARTED";
    payload_->maxLeases = request.maxLeases;
    return nullptr;
}

const char* WebGlCanvas::recycle(
    const AcquiredFrame& frame, core::UniquePtr<GpuTexture>& image) noexcept
{
    if (const auto* id = current())
        return id;
    if (payload_->maxLeases == 1)
        return "RHI-WEBGL1-CANVAS-REUSE-OPT-IN-REQUIRED";
    if (!frame.success || frame.status != AcquireStatus::Acquired || frame.frameIndex != 0
        || frame.frameSerial != payload_->serial)
        return "RHI-WEBGL1-CANVAS-REUSE-STALE-LEASE";
    if (payload_->phase != WebGlCanvasPayload::Phase::Presented
        && payload_->phase != WebGlCanvasPayload::Phase::Discarded)
        return "RHI-WEBGL1-CANVAS-REUSE-UNRELEASED-LEASE";
    if (payload_->leaseOrdinal >= payload_->maxLeases)
        return "RHI-WEBGL1-CANVAS-REUSE-BUDGET-EXHAUSTED";
    if (framebuffer_.use_count() != 1 || payload_->state.pending())
        return "RHI-WEBGL1-CANVAS-REUSE-RETAINED-COMMAND";
    const auto* original = dynamic_cast<WebGlCanvasImage*>(image.get());
    if (image_ ? bool(image) : (!original || original->payload != payload_))
        return "RHI-WEBGL1-CANVAS-REUSE-ORIGINAL-IMAGE-RETURN";
    if (const auto* id = payload_->state.writeWhole(ResourceState::ColorAttachment, nullptr))
        return id;
    if (!image_)
        image_ = std::move(image);
    payload_->serial = allocateGpuResourceId().value;
    ++payload_->leaseOrdinal;
    payload_->phase = WebGlCanvasPayload::Phase::Prepared;
    return nullptr;
}

PresentResult WebGlCanvas::present(
    const AcquiredFrame& frame, const FramePresentationCompletion& completion)
{
    WebGlNativeCallScope nativeScope(*payload_->domain);
    if (payload_->state.pending())
        return makePresentFailureResult(
            "RHI-WEBGL1-CANVAS-PRESENT-STATE-PENDING", frame.frameSerial, frame.frameIndex);
    if (completion.renderCompletion)
        return makePresentFailureResult(
            "RHI-WEBGL1-GPU-COMPLETION-UNAVAILABLE", frame.frameSerial, frame.frameIndex);
    if (!isFrameAcquired(frame) || payload_->phase != WebGlCanvasPayload::Phase::Submitted)
        return makePresentFailureResult(
            "RHI-WEBGL1-CANVAS-PRESENT-UNSUBMITTED", frame.frameSerial, frame.frameIndex);
#ifdef __EMSCRIPTEN__
    if (const auto* id = payload_->domain->nativeResult())
        return makePresentFailureResult(id, frame.frameSerial, frame.frameIndex);
    (*payload_->domain).nativeCall([&] {
        return glFlush();
    });
    if (const auto* id = payload_->domain->nativeResult()) {
        payload_->phase = WebGlCanvasPayload::Phase::Failed;
        payload_->state.invalidate();
        return makePresentFailureResult(id, frame.frameSerial, frame.frameIndex);
    }
    if (const auto* id = payload_->state.writeWhole(ResourceState::Present, nullptr)) {
        payload_->phase = WebGlCanvasPayload::Phase::Failed;
        payload_->state.invalidate();
        return makePresentFailureResult(id, frame.frameSerial, frame.frameIndex);
    }
    payload_->phase = WebGlCanvasPayload::Phase::Presented;
    return makePresentSuccessResult(frame.frameSerial, frame.frameIndex);
#else
    return makePresentFailureResult(
        "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE", frame.frameSerial, frame.frameIndex);
#endif
}

const char* WebGlCanvas::lifecycleOwnerDiagnostic() const noexcept
{
    const auto& domain = *payload_->domain;
    if (!payload_->ownerActive || !domain.active || domain.failed
        || !domain.contextEpoch.isCurrent())
        return "RHI-WEBGL1-SURFACE-LIFECYCLE-OWNER-RETIRED";
    return domain.runtime->currentDiagnostic();
}

SwapchainLifecycleResult WebGlCanvas::lifecycleResult(const char* diagnostic) const
{
    SwapchainLifecycleResult result;
    result.extent = payload_->extent;
    result.success = !diagnostic;
    result.diagnostics = diagnostic ? diagnostic : "";
    result.swapchainRebuildRequired = result.success && !payload_->surfaceEpoch.isCurrent();
    result.releaseSurfaceResources = result.swapchainRebuildRequired;
    result.acquireAllowed =
        result.success && !current() && payload_->phase == WebGlCanvasPayload::Phase::Prepared;
    result.presentAllowed =
        result.success && !current() && payload_->phase == WebGlCanvasPayload::Phase::Submitted;
    return result;
}

SwapchainLifecycleResult WebGlCanvas::setSurfaceAvailable(bool available)
{
    if (const auto* id = lifecycleOwnerDiagnostic())
        return lifecycleResult(id);
    return lifecycleResult(payload_->domain->runtime->setSurfaceAvailable(available));
}

SwapchainLifecycleResult WebGlCanvas::resize(const Extent2D& extent)
{
    if (const auto* id = lifecycleOwnerDiagnostic())
        return lifecycleResult(id);
    if (payload_->phase == WebGlCanvasPayload::Phase::Acquired
        || payload_->phase == WebGlCanvasPayload::Phase::Submitted || !image_
        || framebuffer_.use_count() != 1 || payload_->state.pending())
        return lifecycleResult("RHI-WEBGL1-SURFACE-RESIZE-RETAINED-LEASE");
    auto result = lifecycleResult(payload_->domain->runtime->resizeSurface(extent));
    if (result.success)
        result.extent = extent;
    return result;
}

SwapchainLifecycleResult WebGlCanvas::reconfigure(const SwapchainReconfigureRequest&)
{
    return lifecycleResult("RHI-WEBGL1-SURFACE-RECONFIGURE-UNSUPPORTED");
}

SwapchainPresentationStatus WebGlCanvas::presentationStatus() const
{
    SwapchainPresentationStatus result;
    result.selectedBackendMode = "BrowserScheduledCanvas/1";
    return result;
}

core::UniquePtr<Swapchain> WebGlResources::createCanvas(const SwapchainDesc& desc)
{
    auto& d = *domain_;
    if (d.preflight(0, 0))
        return {};
    Extent2D actual;
    if ((d.lastDiagnostic = d.runtime->drawingBufferExtent(actual))
        || (d.lastDiagnostic = semantics::WebGlCanvasLeaseContract::validate(Backend::WebGL,
                buildSwapchainPolicyInput(desc),
                actual,
                d.runtime->canvasSelector(),
                profile().contextAttributes())))
        return {};
    if (!d.canvas.expired()) {
        d.lastDiagnostic = "RHI-WEBGL1-CANVAS-OWNER-ALREADY-EXISTS";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto payload =
            core::makeShared<WebGlCanvasPayload>(WebGlResourceFactoryKey{}, domain_, actual);
        if ((d.lastDiagnostic = d.publish(payload)))
            return {};
        auto image = core::makeUnique<WebGlCanvasImage>(WebGlResourceFactoryKey{}, payload);
        auto impl = core::makeUnique<WebGlFramebuffer::Impl>();
        impl->object = payload;
        impl->canvas = payload;
        auto framebuffer = core::shareUnique(core::makeUnique<WebGlFramebuffer>(
            WebGlFramebuffer::ConstructionKey{}, std::move(impl)));
        payload->framebuffer = framebuffer;
        auto result =
            core::makeUnique<WebGlCanvas>(payload, std::move(image), std::move(framebuffer));
        d.canvas = payload;
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-CANVAS-CPU-ALLOCATION";
        return {};
    }
}

std::shared_ptr<WebGlFramebuffer> WebGlResources::canvasFramebuffer(
    Swapchain& swapchain, const AcquiredFrame& frame)
{
    auto* canvas = dynamic_cast<WebGlCanvas*>(&swapchain);
    if (!canvas || canvas->payload()->domain != domain_ || !canvas->isFrameAcquired(frame)) {
        domain_->lastDiagnostic = "RHI-WEBGL1-CANVAS-FRAMEBUFFER-LEASE";
        return {};
    }
    return canvas->framebuffer();
}

const char* WebGlResources::enableCanvasReuse(
    Swapchain& swapchain, const semantics::WebGlCanvasReuseRequest& request)
{
    auto* canvas = dynamic_cast<WebGlCanvas*>(&swapchain);
    if (!canvas || canvas->payload()->domain != domain_)
        return domain_->lastDiagnostic = "RHI-WEBGL1-CANVAS-REUSE-FOREIGN-CANVAS";
    return domain_->lastDiagnostic = canvas->enableReuse(request);
}

const char* WebGlResources::recycleCanvas(
    Swapchain& swapchain, const AcquiredFrame& frame, core::UniquePtr<GpuTexture>& image)
{
    auto* canvas = dynamic_cast<WebGlCanvas*>(&swapchain);
    if (!canvas || canvas->payload()->domain != domain_)
        return domain_->lastDiagnostic = "RHI-WEBGL1-CANVAS-REUSE-FOREIGN-CANVAS";
    return domain_->lastDiagnostic = canvas->recycle(frame, image);
}
} // namespace arp::rhi::webgl

// Webgl framebuffer
namespace arp::rhi::webgl {

WebGlFramebuffer::WebGlFramebuffer(ConstructionKey, core::UniquePtr<Impl> impl)
    : impl_(std::move(impl))
{}

WebGlFramebuffer::~WebGlFramebuffer() = default;

std::shared_ptr<WebGlFramebuffer> WebGlResources::retainFramebuffer(
    GpuTexture& color, GpuTexture* depthStencil)
{
    if (const auto* image = dynamic_cast<WebGlCanvasImage*>(&color)) {
        if (depthStencil || image->payload->domain != domain_
            || image->payload != domain_->canvas.lock()
            || image->payload->phase != WebGlCanvasPayload::Phase::Acquired
            || (domain_->lastDiagnostic = image->payload->diagnostic())) {
            if (!domain_->lastDiagnostic)
                domain_->lastDiagnostic = "RHI-WEBGL1-CANVAS-FRAMEBUFFER-LEASE";
            return {};
        }
        return image->payload->framebuffer.lock();
    }
    return core::shareUnique(createFramebuffer(color, depthStencil));
}

GpuResourceId WebGlFramebuffer::id() const noexcept
{
    return impl_->object->id;
}

const char* WebGlFramebuffer::currentDiagnostic() const noexcept
{
    if (const auto* id = impl_->object->domain->currentDiagnostic())
        return id;
    if (impl_->canvas) {
        if (const auto* id = impl_->canvas->diagnostic())
            return id;
        return impl_->canvas->phase == WebGlCanvasPayload::Phase::Acquired
                || impl_->canvas->phase == WebGlCanvasPayload::Phase::Submitted
            ? nullptr
            : "RHI-WEBGL1-CANVAS-FRAMEBUFFER-LEASE";
    }
    return impl_->object->current() && impl_->color->current()
            && (!impl_->depthStencil || impl_->depthStencil->current())
        ? nullptr
        : "RHI-WEBGL1-FRAMEBUFFER-OWNER-RETIRED";
}

core::UniquePtr<WebGlFramebuffer> WebGlResources::createFramebuffer(
    GpuTexture& color, GpuTexture* depthStencil)
{
    auto& d = *domain_;
    if (d.preflight(0, 0))
        return {};
    const auto* c = dynamic_cast<WebGlTexture*>(&color);
    const auto* z = dynamic_cast<WebGlTexture*>(depthStencil);
    if (!c || c->payload->domain != domain_ || !c->payload->current()
        || (depthStencil && (!z || z->payload->domain != domain_ || !z->payload->current()))) {
        d.lastDiagnostic = "RHI-WEBGL1-FRAMEBUFFER-FOREIGN-ATTACHMENT";
        return {};
    }
    const auto& cd = c->desc();
    if (cd.format != TextureFormat::Rgba8Unorm || cd.mipLevelCount != 1
        || (cd.usage & TextureUsage::RenderAttachment) == TextureUsage::None
        || cd.extent.width > profile().limits().maxViewportWidth
        || cd.extent.height > profile().limits().maxViewportHeight
        || (z
            && (z->desc().format != TextureFormat::Depth24Stencil8
                || z->desc().extent != cd.extent))) {
        d.lastDiagnostic = "RHI-WEBGL1-FRAMEBUFFER-ATTACHMENT-LAYOUT";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto impl = core::makeUnique<WebGlFramebuffer::Impl>();
        impl->object = core::makeShared<WebGlResourcePayload>(
            WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::Framebuffer);
        impl->color = c->payload;
        if (z)
            impl->depthStencil = z->payload;
        auto result = core::makeUnique<WebGlFramebuffer>(
            WebGlFramebuffer::ConstructionKey{}, std::move(impl));
        auto& p = *result->impl_->object;
#ifdef __EMSCRIPTEN__
        if (d.nativeResult())
            return {};
        glGenFramebuffers(1, &p.native);
        glBindFramebuffer(GL_FRAMEBUFFER, p.native);
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c->payload->native, 0);
        if (z) {
            if (z->payload->kind == WebGlObjectKind::PackedDepthStencil)
                glFramebufferRenderbuffer(
                    GL_FRAMEBUFFER, 0x821A, GL_RENDERBUFFER, z->payload->native);
            else
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER, 0x821A, GL_TEXTURE_2D, z->payload->native, 0);
        }
        const auto complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (d.nativeResult())
            return {};
        if (!p.native || !complete) {
            d.lastDiagnostic = "RHI-WEBGL1-FRAMEBUFFER-INCOMPLETE";
            return {};
        }
#else
        d.lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
        return {};
#endif
        if ((d.lastDiagnostic = d.publish(result->impl_->object)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
    } catch (const std::length_error&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-REGISTRY-CAPACITY";
    }
    return {};
}
} // namespace arp::rhi::webgl

// Webgl descriptors
namespace arp::rhi::webgl {
namespace {
class WebGlDescriptorArena final : public DescriptorArena {
public:
    WebGlDescriptorArena(
        WebGlResourceFactoryKey key, std::shared_ptr<WebGlDescriptorArenaState> state)
        : key_(key), state_(std::move(state))
    {}

    ~WebGlDescriptorArena() override
    {
        state_->active = false;
        state_->epoch.advance();
    }

    DescriptorSetAllocation allocateSet(const DescriptorLayoutDesc&) override
    {
        return {false,
            core::pmr::String("RHI-WEBGL1-DESCRIPTOR-RAW-ALLOCATION-UNAVAILABLE",
                &core::defaultCpuMemoryResource())};
    }

    DescriptorTableAllocation allocateTable(const DescriptorTableDesc&) override
    {
        return {false,
            core::pmr::String(
                "RHI-WEBGL1-DESCRIPTOR-TABLE-UNAVAILABLE", &core::defaultCpuMemoryResource())};
    }

    Result<core::UniquePtr<DescriptorTable>> allocateDescriptorTable(
        const DescriptorTableDesc&) override
    {
        return Result<core::UniquePtr<DescriptorTable>>::failure(
            "RHI-WEBGL1-DESCRIPTOR-TABLE-UNAVAILABLE");
    }

    DescriptorArenaStats stats() const override { return state_->stats; }

    core::LifetimeEpoch::Ticket allocationEpochTicket() const noexcept override
    {
        return state_->epoch.ticket();
    }

    Status reset() override
    {
        state_->epoch.advance();
        state_->stats.allocatedSets = state_->stats.allocatedDescriptors = 0;
        return state_->epoch.isActive() ? Status::success()
                                        : Status::failure("RHI-DESCRIPTOR-GENERATION-EXHAUSTED");
    }

    Result<core::UniquePtr<DescriptorSet>> allocateDescriptorSet(
        const DescriptorSetDesc& desc) override
    {
        using Output = Result<core::UniquePtr<DescriptorSet>>;
        auto& d = *state_->object->domain;
        if (d.preflight(0, 0))
            return Output::failure(d.lastDiagnostic);
        const auto count = desc.layout.bindings.size();
        auto& s = state_->stats;
        if (!state_->active || !state_->epoch.isActive() || s.allocatedSets >= s.maxSets
            || count > s.maxDescriptors - s.allocatedDescriptors) {
            d.lastDiagnostic = "RHI-WEBGL1-DESCRIPTOR-ARENA-CAPACITY";
            return Output::failure(d.lastDiagnostic);
        }
        if (!validateDescriptorLayout(desc.layout).success) {
            d.lastDiagnostic = "RHI-WEBGL1-DESCRIPTOR-LAYOUT";
            return Output::failure(d.lastDiagnostic);
        }
        for (const auto& binding : desc.layout.bindings)
            if ((d.lastDiagnostic = semantics::WebGlDescriptorCreationContract::binding(binding)))
                return Output::failure(d.lastDiagnostic);
        try {
            core::CpuMemoryQuotaScope quota(d.metadataQuota);
            auto object = core::makeShared<WebGlResourcePayload>(
                key_, state_->object->domain, WebGlObjectKind::DescriptorSet);
            auto result =
                core::makeUnique<WebGlDescriptorSet>(key_, state_, object, desc, s.allocatedSets);
            if ((d.lastDiagnostic = d.publish(object)))
                return Output::failure(d.lastDiagnostic);
            ++s.allocatedSets;
            s.allocatedDescriptors += count;
            return Output::success(std::move(result));
        } catch (const std::bad_alloc&) {
            d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
            return Output::failure(d.lastDiagnostic);
        }
    }

private:
    WebGlResourceFactoryKey key_;
    std::shared_ptr<WebGlDescriptorArenaState> state_;
};
} // namespace

core::UniquePtr<DescriptorArena> WebGlResources::createDescriptorArena(
    const DescriptorArenaDesc& desc)
{
    auto& d = *domain_;
    if (d.preflight(0, 0)
        || (d.lastDiagnostic =
                semantics::WebGlDescriptorCreationContract::arena(Backend::WebGL, desc)))
        return {};
    try {
        core::CpuMemoryQuotaScope quota(d.metadataQuota);
        auto state = core::makeShared<WebGlDescriptorArenaState>();
        state->object = core::makeShared<WebGlResourcePayload>(
            WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::DescriptorArena);
        state->stats.maxSets = desc.maxSets;
        state->stats.maxDescriptors = desc.maxDescriptors;
        auto result = core::makeUnique<WebGlDescriptorArena>(WebGlResourceFactoryKey{}, state);
        if ((d.lastDiagnostic = d.publish(state->object)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
        return {};
    }
}

const WebGlDescriptorSet::Cell* WebGlDescriptorSet::cell(std::uint32_t binding) const noexcept
{
    for (std::size_t i = 0; i < definition.layout.bindings.size(); ++i)
        if (definition.layout.bindings[i].binding == binding)
            return &cells[i];
    return nullptr;
}

bool WebGlDescriptorSet::hasWrittenBinding(std::uint32_t b) const
{
    const auto* c = cell(b);
    return c && c->write.has_value();
}

ValidationResult WebGlDescriptorSet::validateBinding(std::uint32_t b) const
{
    const auto* c = cell(b);
    if (!isCurrentAllocation() || !c || !c->write || !c->object || !c->object->current())
        return {false, "RHI-WEBGL1-DESCRIPTOR-CONTENT-STALE"};
    return {true, ""};
}

DescriptorSetStats WebGlDescriptorSet::stats() const
{
    DescriptorSetStats s;
    s.bindingCount = cells.size();
    for (const auto& c : cells)
        if (c.write)
            ++s.writtenBindings;
    return s;
}

ValidationResult WebGlDescriptorSet::writeImpl(const DescriptorBindingWrite& w)
{
    if (!isCurrentAllocation())
        return {false, "RHI-WEBGL1-DESCRIPTOR-ALLOCATION-STALE"};
    const auto* target = cell(w.binding);
    if (!target || w.arrayElement || w.physicalLowering.enabled
        || w.resourceState != ResourceState::ShaderRead)
        return {false, "RHI-WEBGL1-DESCRIPTOR-WRITE-SCHEMA"};
    const auto index = static_cast<std::size_t>(target - cells.data());
    const auto& declaration = definition.layout.bindings[index];
    if (w.type != declaration.type)
        return {false, "RHI-WEBGL1-DESCRIPTOR-WRITE-TYPE"};
    auto owner = object->domain->find(w.resource);
    if (!owner)
        return {false, "RHI-WEBGL1-DESCRIPTOR-FOREIGN-RESOURCE"};
    if (w.type == DescriptorType::UniformBuffer) {
        auto p = std::dynamic_pointer_cast<WebGlBufferPayload>(owner);
        if (w.resourceKind != DescriptorResourceKind::Buffer || !p
            || (p->desc.usage & ResourceUsage::UniformBuffer) == ResourceUsage::None)
            return {false, "RHI-WEBGL1-DESCRIPTOR-BUFFER-USAGE"};
    } else if (w.type == DescriptorType::SampledTexture) {
        auto p = std::dynamic_pointer_cast<WebGlTextureViewPayload>(owner);
        if (w.resourceKind != DescriptorResourceKind::TextureView || !p || !p->texture->current()
            || (p->texture->desc.usage & TextureUsage::Sampled) == TextureUsage::None)
            return {false, "RHI-WEBGL1-DESCRIPTOR-TEXTURE-USAGE"};
    } else if (w.type == DescriptorType::Sampler) {
        if (w.resourceKind != DescriptorResourceKind::Sampler
            || !std::dynamic_pointer_cast<WebGlSamplerPayload>(owner))
            return {false, "RHI-WEBGL1-DESCRIPTOR-SAMPLER-USAGE"};
    } else
        return {false, "RHI-WEBGL1-DESCRIPTOR-WRITE-TYPE"};
    // Fixed cell storage, original owner retained, revision commit remains in
    // DescriptorSet::write. Rejecting a candidate changes neither old content.
    cells[index].write = w;
    cells[index].object = std::move(owner);
    return {true, ""};
}
} // namespace arp::rhi::webgl

// Webgl pipeline preparation
namespace arp::rhi::webgl {
bool WebGlRenderPipeline::compatiblePreparedInputs(const Impl& a, const Impl& b) noexcept
{
    if (a.layout != b.layout || program(a).artifact != program(b).artifact
        || a.definition.depthFormat != b.definition.depthFormat
        || !a.definition.dynamicViewportScissor || !b.definition.dynamicViewportScissor)
        return false;
    const auto& x = a.definition.vertexBuffers;
    const auto& y = b.definition.vertexBuffers;
    if (x.size() != y.size())
        return false;
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (x[i].slot != y[i].slot || x[i].strideBytes != y[i].strideBytes
            || x[i].inputRate != y[i].inputRate || x[i].attributes.size() != y[i].attributes.size())
            return false;
        for (std::size_t j = 0; j < x[i].attributes.size(); ++j) {
            const auto& u = x[i].attributes[j];
            const auto& v = y[i].attributes[j];
            if (u.shaderLocation != v.shaderLocation || u.offsetBytes != v.offsetBytes
                || u.format != v.format)
                return false;
        }
    }
    return true;
}

std::shared_ptr<WebGlRenderPipeline::Impl> WebGlRenderPipeline::prepare(
    const std::shared_ptr<WebGlResourceDomain>& domain,
    const RenderPipelineDesc& desc,
    const std::shared_ptr<PipelineLayout>& layout,
    const std::shared_ptr<const shader::WebGlShaderProgramArtifact>& artifact,
    const semantics::WebGlPipelineCreationRequest& request,
    const shader::WebGlShaderLimits& limits)
{
    auto& d = *domain;
    if (d.preflight(0, 0)
        || (d.lastDiagnostic = semantics::WebGlPipelineCreationContract::state(
                Backend::WebGL, ::arp::rhi::buildGraphicsPipelineStateInput(desc), request))
        || (d.lastDiagnostic = shader::WebGlShaderProgramArtifact::validateOriginal(artifact))
        || (d.lastDiagnostic = artifact->assess(limits))
        || (d.lastDiagnostic = d.shaderAdmission(*artifact)))
        return {};
    for (const auto& stream : desc.vertexBuffers) {
        if (stream.inputRate == VertexInputRate::Instance
            && !d.extensionDecision.native.instancing) {
            d.lastDiagnostic = "RHI-WEBGL1-EXTENSION-EXECUTION-INSTANCING-CLOSED";
            return {};
        }
    }
    auto original = std::dynamic_pointer_cast<WebGlPipelineLayout>(layout);
    if (!original || original->object->domain != domain || !original->object->current()
        || desc.layout != layout.get() || desc.shaderPackage) {
        d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-ORIGINAL-LAYOUT";
        return {};
    }
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto p = core::makeShared<WebGlRenderPipeline::Impl>(desc);
        p->layout = original;
        p->request = request;
        if ((d.lastDiagnostic = p->vertexInput.diagnostic()))
            return {};
        if (!validateSingleEntryVertexInput(p->vertexInput, *artifact->vertex().original).success) {
            d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-VERTEX-INTERFACE";
            return {};
        }
        const auto reflected = populateSelectedGraphicsShaderInterface(
            *artifact->vertex().original, artifact->fragment().original.get(), p->package);
        if (!reflected.success) {
            d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-ORIGINAL-INTERFACE";
            d.nativeDiagnostic = reflected.diagnostics;
            return {};
        }
        const auto& entries = p->package.entrypoints;
        if (entries.size() != 2 || !desc.vertexShader.matchesDefinition(entries[0])
            || !desc.fragmentShader.matchesDefinition(entries[1])
            || !validatePipelineLayoutAgainstShaderReflection(
                original->desc(), p->package.reflection)
                .success) {
            d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-INTERFACE-MISMATCH";
            return {};
        }
        p->definition.shaderPackage = &p->package;
        const auto state = validateRenderPipelineState(p->definition);
        if (!state.success) {
            d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-L2-STATE";
            d.nativeDiagnostic = state.diagnostics;
            return {};
        }
        for (const auto& a : p->vertexInput.attributes())
            if (a.layout.shaderLocation >= d.runtime->profile().limits().maxVertexAttributes) {
                d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-ATTRIBUTE-LIMIT";
                return {};
            }
        if (desc.hasViewport
            && (desc.viewport.width > d.runtime->profile().limits().maxViewportWidth
                || desc.viewport.height > d.runtime->profile().limits().maxViewportHeight)) {
            d.lastDiagnostic = "RHI-WEBGL1-PIPELINE-VIEWPORT-LIMIT";
            return {};
        }
        auto& r = p->report;
        r.backend = Backend::WebGL;
        r.entrypointCount = 2;
        r.descriptorBindingCount = p->package.reflection.descriptorBindings.size();
        r.descriptorLayoutCount = original->desc().descriptorLayouts.size();
        r.descriptorSetCount = original->descriptorSetCount();
        r.pushConstantBytes = original->pushConstantByteCount();
        r.shaderPackageValidated = r.reflectionMatched = true;
        r.colorTargetCount = state.colorTargetCount;
        r.colorFormats = state.colorFormats;
        r.depthStencilFormat = state.depthStencilFormat;
        r.sampleCount = 1;
        r.blendStateValidated = r.colorWriteMaskValidated = r.stencilStateValidated = true;
        r.depthBiasStateValidated = r.rasterStateValidated = r.topologyValidated = true;
        r.msaaStateValidated = r.resolveStateValidated = r.viewportScissorStateValidated = true;
        r.pipelineCacheKeyStable = true;
        r.pipelineCacheKey = state.pipelineCacheKey;
        r.pipelineCacheKey = hashShaderValue(r.pipelineCacheKey, request.contractVersion);
        r.pipelineCacheKey =
            hashShaderValue(r.pipelineCacheKey, request.stencilReference.has_value());
        r.pipelineCacheKey =
            hashShaderValue(r.pipelineCacheKey, request.stencilReference.value_or(0));
        const auto& extensions = d.extensionDecision.native;
        for (const bool enabled : {extensions.uint32Indices,
                 extensions.instancing,
                 extensions.vertexArrayObjects,
                 extensions.depthTextures,
                 extensions.derivatives,
                 extensions.fragmentDepth,
                 extensions.srgbTextures})
            r.pipelineCacheKey = hashShaderValue(r.pipelineCacheKey, enabled);
        for (const auto byte : artifact->identity())
            r.pipelineCacheKey = hashShaderValue(r.pipelineCacheKey, byte);
        r.success = true;
        return p;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
        return {};
    }
}
} // namespace arp::rhi::webgl

// Webgl pipeline
namespace arp::rhi::webgl {
namespace {
const char* layoutProfile(const PipelineLayoutDesc& d)
{
    if (!validatePipelineLayout(d).success || !d.descriptorTables.empty())
        return "RHI-WEBGL1-PIPELINE-LAYOUT";
    for (const auto& layout : d.descriptorLayouts)
        for (const auto& b : layout.bindings)
            if (const auto* id = semantics::WebGlDescriptorCreationContract::binding(b))
                return id;
    return nullptr;
}
} // namespace

core::UniquePtr<PipelineLayout> WebGlResources::createPipelineLayout(const PipelineLayoutDesc& desc)
{
    auto& d = *domain_;
    if (d.preflight(0, 0) || (d.lastDiagnostic = layoutProfile(desc)))
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        auto object = core::makeShared<WebGlResourcePayload>(
            WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::PipelineLayout);
        auto result =
            core::makeUnique<WebGlPipelineLayout>(WebGlResourceFactoryKey{}, object, desc);
        if ((d.lastDiagnostic = d.publish(object)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
        return {};
    }
}

core::UniquePtr<RenderPipeline> WebGlResources::createRenderPipeline(const RenderPipelineDesc& desc,
    const std::shared_ptr<PipelineLayout>& layout,
    const std::shared_ptr<const shader::WebGlShaderProgramArtifact>& artifact,
    const semantics::WebGlPipelineCreationRequest& request)
{
    auto& d = *domain_;
    auto p = WebGlRenderPipeline::prepare(
        domain_, desc, layout, artifact, request, domain_->runtime->shaderLimits());
    if (!p)
        return {};
    try {
        core::CpuMemoryQuotaScope scope(d.metadataQuota);
        p->program = createProgram(artifact, request.program);
        if (!p->program || d.preflight(0, 0))
            return {};
        if (d.extensionDecision.native.vertexArrayObjects) {
            p->vertexArray = core::makeShared<WebGlResourcePayload>(
                WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::VertexArray);
#ifdef __EMSCRIPTEN__
            if (d.nativeResult())
                return {};
            glGenVertexArraysOES(1, &p->vertexArray->native);
            if (d.nativeResult())
                return {};
            if (!p->vertexArray->native) {
                d.lastDiagnostic = "RHI-WEBGL1-VERTEX-ARRAY-NATIVE-CREATE";
                return {};
            }
#else
            d.lastDiagnostic = "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
            return {};
#endif
            if ((d.lastDiagnostic = d.publish(p->vertexArray)) || d.preflight(0, 0))
                return {};
        }
        p->object = core::makeShared<WebGlResourcePayload>(
            WebGlResourceFactoryKey{}, domain_, WebGlObjectKind::RenderPipeline);
        auto result = core::makeUnique<WebGlRenderPipeline>(WebGlResourceFactoryKey{}, p);
        if ((d.lastDiagnostic = d.publish(p->object)))
            return {};
        return result;
    } catch (const std::bad_alloc&) {
        d.lastDiagnostic = "RHI-WEBGL1-RESOURCE-CPU-ALLOCATION";
        return {};
    }
}

PipelineValidationReport WebGlResources::validateRenderPipeline(const RenderPipelineDesc& desc,
    const std::shared_ptr<PipelineLayout>& layout,
    const std::shared_ptr<const shader::WebGlShaderProgramArtifact>& artifact,
    const semantics::WebGlPipelineCreationRequest& request)
{
    auto p = WebGlRenderPipeline::prepare(
        domain_, desc, layout, artifact, request, domain_->runtime->shaderLimits());
    if (p)
        return p->report;
    PipelineValidationReport result;
    result.backend = Backend::WebGL;
    result.diagnostics = diagnostic() ? diagnostic() : "RHI-WEBGL1-PIPELINE-VALIDATION";
    return result;
}

const char* WebGlRenderPipeline::current(const Impl& p) noexcept
{
    if (!p.object || !p.layout || !p.program)
        return "RHI-WEBGL1-PIPELINE-ORIGINAL-PAYLOAD";
    if (const auto* id = p.object->domain->currentDiagnostic())
        return id;
    if (!p.object->current() || !p.layout->object->current())
        return "RHI-WEBGL1-PIPELINE-OWNER-RETIRED";
    if (p.object->domain->extensionDecision.native.vertexArrayObjects
        && (!p.vertexArray || !p.vertexArray->current() || !p.vertexArray->native))
        return "RHI-WEBGL1-VERTEX-ARRAY-OWNER-RETIRED";
    return p.program->currentDiagnostic();
}

#ifdef __EMSCRIPTEN__
namespace {
GLenum compare(CompareOp v) noexcept
{
    switch (v) {
    case CompareOp::Never:
        return GL_NEVER;
    case CompareOp::Less:
        return GL_LESS;
    case CompareOp::Equal:
        return GL_EQUAL;
    case CompareOp::LessEqual:
        return GL_LEQUAL;
    case CompareOp::Greater:
        return GL_GREATER;
    case CompareOp::NotEqual:
        return GL_NOTEQUAL;
    case CompareOp::GreaterEqual:
        return GL_GEQUAL;
    case CompareOp::Always:
        return GL_ALWAYS;
    }
    std::terminate();
}

GLenum op(StencilOp v) noexcept
{
    switch (v) {
    case StencilOp::Keep:
        return GL_KEEP;
    case StencilOp::Zero:
        return GL_ZERO;
    case StencilOp::Replace:
        return GL_REPLACE;
    case StencilOp::IncrementClamp:
        return GL_INCR;
    case StencilOp::DecrementClamp:
        return GL_DECR;
    case StencilOp::Invert:
        return GL_INVERT;
    }
    std::terminate();
}

GLenum factor(BlendFactor v) noexcept
{
    switch (v) {
    case BlendFactor::Zero:
        return GL_ZERO;
    case BlendFactor::One:
        return GL_ONE;
    case BlendFactor::SrcAlpha:
        return GL_SRC_ALPHA;
    case BlendFactor::OneMinusSrcAlpha:
        return GL_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::DstAlpha:
        return GL_DST_ALPHA;
    case BlendFactor::OneMinusDstAlpha:
        return GL_ONE_MINUS_DST_ALPHA;
    case BlendFactor::SrcColor:
        return GL_SRC_COLOR;
    case BlendFactor::OneMinusSrcColor:
        return GL_ONE_MINUS_SRC_COLOR;
    case BlendFactor::DstColor:
        return GL_DST_COLOR;
    case BlendFactor::OneMinusDstColor:
        return GL_ONE_MINUS_DST_COLOR;
    }
    std::terminate();
}

GLenum blend(BlendOp v) noexcept
{
    switch (v) {
    case BlendOp::Add:
        return GL_FUNC_ADD;
    case BlendOp::Subtract:
        return GL_FUNC_SUBTRACT;
    case BlendOp::ReverseSubtract:
        return GL_FUNC_REVERSE_SUBTRACT;
    case BlendOp::Min:
    case BlendOp::Max:
        break;
    }
    std::terminate();
}

void enabled(WebGlResourceDomain& domain, GLenum state, bool value) noexcept
{
    if (value)
        domain.nativeCall([&] {
            return glEnable(state);
        });
    else
        domain.nativeCall([&] {
            return glDisable(state);
        });
}
} // namespace
#endif

const char* WebGlRenderPipeline::issueState(const Impl& p) noexcept
{
    if (const auto* id = current(p))
        return id;
    auto& domain = *p.object->domain;
    if (const auto* id = domain.nativeResult())
        return id;
#ifdef __EMSCRIPTEN__
    const auto& d = p.definition;
    const auto& z = d.depthStencil;
    const auto& c = d.colorTargets[0];
    domain.nativeCall([&] {
        return glUseProgram(program(p).object->native);
    });
    enabled(domain, GL_CULL_FACE, d.cullMode != CullMode::None);
    domain.nativeCall([&] {
        return glCullFace(d.cullMode == CullMode::Front ? GL_FRONT : GL_BACK);
    });
    const bool clockwise = (d.frontFace == FrontFace::Clockwise)
        != semantics::WebGlShaderCoordinates::nativeFrontFaceReversed;
    domain.nativeCall([&] {
        return glFrontFace(clockwise ? GL_CW : GL_CCW);
    });
    enabled(domain, GL_DEPTH_TEST, z.depthTestEnabled);
    domain.nativeCall([&] {
        return glDepthMask(z.depthWriteEnabled ? GL_TRUE : GL_FALSE);
    });
    domain.nativeCall([&] {
        return glDepthFunc(compare(z.depthCompare));
    });
    enabled(domain, GL_STENCIL_TEST, z.stencilEnabled);
    const auto reference = p.request.stencilReference.value_or(0);
    const auto stencil = [&](GLenum face, const StencilFaceState& f) {
        domain.nativeCall([&] {
            return glStencilFuncSeparate(face, compare(f.compare), reference, z.stencilReadMask);
        });
        domain.nativeCall([&] {
            return glStencilMaskSeparate(face, z.stencilWriteMask);
        });
        domain.nativeCall([&] {
            return glStencilOpSeparate(face, op(f.failOp), op(f.depthFailOp), op(f.passOp));
        });
    };
    stencil(GL_FRONT, z.front);
    stencil(GL_BACK, z.back);
    enabled(domain, GL_POLYGON_OFFSET_FILL, z.depthBiasEnabled);
    domain.nativeCall([&] {
        return glPolygonOffset(z.depthBiasSlopeFactor, z.depthBiasConstantFactor);
    });
    enabled(domain, GL_BLEND, c.blendEnabled);
    domain.nativeCall([&] {
        return glBlendEquationSeparate(
            blend(c.colorBlend.operation), blend(c.alphaBlend.operation));
    });
    domain.nativeCall([&] {
        return glBlendFuncSeparate(factor(c.colorBlend.sourceFactor),
            factor(c.colorBlend.destinationFactor),
            factor(c.alphaBlend.sourceFactor),
            factor(c.alphaBlend.destinationFactor));
    });
    const auto mask = static_cast<std::uint32_t>(c.writeMask);
    domain.nativeCall([&] {
        return glColorMask(mask & 1, mask & 2, mask & 4, mask & 8);
    });
    // These states have no variable admitted L2 value in this single-sample
    // triangle profile. Explicit constants are its versioned lowering output.
    domain.nativeCall([&] {
        return glDisable(GL_DITHER);
    });
    domain.nativeCall([&] {
        return glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    });
    domain.nativeCall([&] {
        return glDisable(GL_SAMPLE_COVERAGE);
    });
    domain.nativeCall([&] {
        return glEnable(GL_SCISSOR_TEST);
    });
    return domain.nativeResult();
#else
    return "RHI-WEBGL1-CONTEXT-PLATFORM-UNAVAILABLE";
#endif
}
} // namespace arp::rhi::webgl
