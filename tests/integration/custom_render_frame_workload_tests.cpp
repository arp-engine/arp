#include "core/memory/cpu_allocator.h"
#include "renderer/pipeline/custom_render_frame_workload.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/owned_render_payload.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace payload_test {
struct Values {
    Values() = default;

    Values(const Values& other) : values(other.values, &arp::core::defaultCpuMemoryResource()) {}

    arp::core::pmr::Vector<int> values{&arp::core::defaultCpuMemoryResource()};
};

inline char mutableLabel[] = "tests/MutableLabel";

struct MutableLabelStorage {
    int value = 8;
};

struct SpoofUi {
    int value = 7;
};
} // namespace payload_test

namespace arp::renderer {
template <> struct RenderPayloadTraits<payload_test::Values> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::SceneDrawPlan;
    static constexpr auto name = "tests/OwnedValues";
    static constexpr std::uint32_t version = 1;

    static const char* validate(const payload_test::Values& value) noexcept
    {
        return value.values.empty() ? "TEST-PAYLOAD-EMPTY" : nullptr;
    }
};

// Deliberately reuse the UI wire name: extraction must authenticate concrete
// storage as well as matching metadata, before accessing any draw input.
template <> struct RenderPayloadTraits<payload_test::MutableLabelStorage> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::SceneDrawPlan;
    static constexpr const char* name = payload_test::mutableLabel;
    static constexpr std::uint32_t version = 1;

    static const char* validate(const payload_test::MutableLabelStorage&) noexcept
    {
        return nullptr;
    }
};

template <> struct RenderPayloadTraits<payload_test::SpoofUi> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::UiDrawPlan;
    static constexpr auto name = kCustomUiGraphPayloadContract;
    static constexpr auto version = kCustomUiGraphPayloadVersion;

    static const char* validate(const payload_test::SpoofUi&) noexcept { return nullptr; }
};
} // namespace arp::renderer

namespace {

struct ParticleTag {
    static constexpr auto name = arp::renderer::kCustomParticleGraphPayloadContract;
};

struct WorkloadTag {
    static constexpr auto name = "tests/custom_render_frame_workload";
};

template <arp::renderer::CustomWorkloadPayloadKind Kind>
arp::renderer::OwnedRenderPayload makeOwnedToken()
{
    return arp::test::captureRenderPayload(arp::test::RenderPayloadToken<Kind, WorkloadTag>{});
}

arp::renderer::OwnedRenderPayload makePayload(arp::renderer::CustomWorkloadPayloadKind kind)
{
    using Kind = arp::renderer::CustomWorkloadPayloadKind;
    switch (kind) {
    case Kind::SceneDrawPlan:
        return makeOwnedToken<Kind::SceneDrawPlan>();
    case Kind::ParticleDrawPlan:
        return makeOwnedToken<Kind::ParticleDrawPlan>();
    case Kind::GuiDrawData:
        return makeOwnedToken<Kind::GuiDrawData>();
    case Kind::UiDrawPlan:
        return makeOwnedToken<Kind::UiDrawPlan>();
    case Kind::PostprocessSettings:
        return makeOwnedToken<Kind::PostprocessSettings>();
    case Kind::GlobalIlluminationPlan:
        return makeOwnedToken<Kind::GlobalIlluminationPlan>();
    case Kind::None:
        return {};
    }
    return {};
}

arp::renderer::CustomRenderFrameWorkloadDesc makeBaseDesc()
{
    using namespace arp::renderer;

    CustomRenderFrameWorkloadDesc desc;
    desc.extent = arp::rhi::Extent2D{640, 360};
    desc.colorFormat = arp::rhi::TextureFormat::Bgra8Unorm;
    desc.frameSerial = 42u;
    desc.backbufferState = arp::rhi::ResourceState::Present;
    desc.gui = CustomWorkloadSection::enabled(makePayload(CustomWorkloadPayloadKind::GuiDrawData));
    return desc;
}

arp::renderer::CustomResourceContract makeExplicitTextureUpload()
{
    using namespace arp::renderer;

    CustomResourceContract resource;
    resource.name = "SceneAlbedo";
    resource.semantic = CustomResourceSemantic::ExplicitTextureUpload;
    resource.uploadMetadata = CustomUploadMetadataSource::ExplicitContract;
    resource.extent = arp::rhi::Extent2D{4, 4};
    resource.format = arp::rhi::TextureFormat::Rgba8Unorm;
    resource.bytesPerRow = 16u;
    resource.rowsPerImage = 4u;
    return resource;
}

arp::renderer::CustomResourceContract makePrototypeLegacyFallback()
{
    using namespace arp::renderer;

    CustomResourceContract resource;
    resource.name = "PrototypeLegacyPreviewPath";
    resource.semantic = CustomResourceSemantic::PrototypeLegacyFallback;
    resource.prototypeLegacyFallbackReason =
        "test explicitly marks this workload as a prototype legacy fallback";
    return resource;
}

void assertContains(const std::pmr::string& haystack, const char* needle)
{
    assert(haystack.find(needle) != std::pmr::string::npos);
}

std::filesystem::path projectRoot()
{
#ifdef ARP_SOURCE_DIR
    return std::filesystem::path(ARP_SOURCE_DIR);
#else
    auto current = std::filesystem::current_path();
    for (;;) {
        if (std::filesystem::exists(current / "CMakeLists.txt")
            && std::filesystem::exists(current / "src" / "renderer")) {
            return current;
        }
        if (!current.has_parent_path() || current == current.parent_path()) {
            break;
        }
        current = current.parent_path();
    }
    return std::filesystem::current_path();
#endif
}

std::pmr::string readText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream stream;
    stream << file.rdbuf();
    return arp::core::toPmrString(stream.str());
}

void assertValidationFails(
    arp::renderer::CustomRenderFrameWorkloadDesc desc, const char* diagnostic)
{
    const arp::renderer::CustomRenderFrameWorkload workload(desc);
    const auto result = workload.validate();
    assert(!result.success);
    assertContains(result.diagnostics, diagnostic);
}

void assertExplicitFrameContract()
{
    using namespace arp::renderer;

    auto desc = makeBaseDesc();
    desc.scene =
        CustomWorkloadSection::enabled(makePayload(CustomWorkloadPayloadKind::SceneDrawPlan));
    desc.particles =
        CustomWorkloadSection::enabled(makePayload(CustomWorkloadPayloadKind::ParticleDrawPlan));
    desc.postprocess =
        CustomWorkloadSection::enabled(makePayload(CustomWorkloadPayloadKind::PostprocessSettings));
    desc.globalIllumination = CustomWorkloadSection::enabled(
        makePayload(CustomWorkloadPayloadKind::GlobalIlluminationPlan));
    desc.resourceContracts[0] = makeExplicitTextureUpload();
    desc.resourceContractCount = 1u;

    const CustomRenderFrameWorkload workload(desc);
    const auto result = workload.validate();
    assert(result.success);
    assert(result.diagnostics.empty());
    assert(workload.extent().width == 640u);
    assert(workload.extent().height == 360u);
    assert(workload.colorFormat() == arp::rhi::TextureFormat::Bgra8Unorm);
    assert(workload.frameSerial() == 42u);
    assert(workload.backbufferState() == arp::rhi::ResourceState::Present);
    assert(workload.scene().enabled());
    assert(workload.particles().enabled());
    assert(workload.gui().enabled());
    assert(workload.postprocess().enabled());
    assert(workload.globalIllumination().enabled());
    assert(workload.resourceContractCount() == 1u);
    assert(!workload.allowsPrototypeLegacyFallback());
}

void assertPrototypeLegacyFallbackRequiresExplicitContract()
{
    using namespace arp::renderer;

    const CustomRenderFrameWorkload ordinary(makeBaseDesc());
    assert(!ordinary.allowsPrototypeLegacyFallback());

    auto desc = makeBaseDesc();
    desc.resourceContracts[0] = makePrototypeLegacyFallback();
    desc.resourceContractCount = 1u;
    const CustomRenderFrameWorkload prototypeLegacy(desc);
    const auto result = prototypeLegacy.validate();
    assert(result.success);
    assert(prototypeLegacy.allowsPrototypeLegacyFallback());
}

void assertParticlePayloadSourceIsExplicit()
{
    using namespace arp;
    using namespace arp::renderer;
    constexpr std::size_t bytes = 65536;
    particles::ParticleResourceCaptureDesc desc{
        1, 8, 2048, 2048, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)};
    core::pmr::Vector<ParticleInstance> source(1);
    source[0].position.x = 42;
    core::SharedPtr<const particles::ParticleDrawResource> frozen;
    core::SharedPtr<const particles::ParticleMaterialResource> material;
    assert(!particles::ParticleResourceCapture::captureParticles(source, desc, frozen));
    assert(!particles::ParticleResourceCapture::captureMaterial(std::nullopt, desc, material));
    RenderResourceRegistry registry({2, 4, bytes, 0});
    const auto values = registry.publish({0, 1, 1}, frozen);
    const auto mat = registry.publish({1, 1, 1}, material);
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.payload = ParticleProxy{values.lease, mat.lease};
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(1);
    RenderView view;
    view.cull = false;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    CustomParticleGraphPayload payload;
    assert(!payload.isValid());
    assert(!particles::ParticleSceneDrawInput::build(packet,
        registry,
        SceneConstants{},
        {1, 1, 8, bytes, core::makeShared<core::CpuMemoryQuota>(bytes)},
        payload.draws));
    source.clear();
    payload.preparation = {2,
        1,
        8,
        8,
        bytes,
        bytes,
        bytes,
        1,
        bytes,
        core::makeShared<core::CpuMemoryQuota>(bytes),
        false,
        4,
        bytes};
    assert(payload.isValid() && payload.draws.blocks()[0].particles->values()[0].position.x == 42);
    const auto section = CustomWorkloadSection::enabled(arp::test::captureRenderPayload(payload));
    payload = {};
    const auto* retained = customParticleGraphPayloadFrom(section);
    assert(retained && retained->draws.blocks()[0].particles->values()[0].position.x == 42);
    // Unlike the immutable owning draw input, a preparation quota is live policy.
    // Changing it must invalidate extraction without discarding the captured owners.
    auto preparationQuota = retained->preparation.quota;
    preparationQuota->setLimitBytes(bytes - 1u);
    assert(!customParticleGraphPayloadFrom(section));
    preparationQuota->setLimitBytes(bytes);
    assert(customParticleGraphPayloadFrom(section) == retained);
    const auto old = CustomWorkloadSection::enabled(arp::test::captureRenderPayload(arp::test::
            RenderPayloadToken<CustomWorkloadPayloadKind::ParticleDrawPlan, ParticleTag, 2>{}));
    assert(!customParticleGraphPayloadFrom(old));
}

arp::renderer::ui::UiSceneDrawInput makeUiInput(bool withPlan)
{
    using namespace arp::renderer;
    arp::gui::DebugDrawData debug;
    auto plan = ui::UiDrawPlanLowerResult::success({});
    auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(65536);
    const ui::UiDrawResourceCaptureDesc capture{1, 8, 8, 8, 1024, 65536, quota};
    arp::core::SharedPtr<const ui::UiDrawResource> resource;
    assert(
        !ui::UiDrawResourceCapture::capture(withPlan ? &plan : nullptr, &debug, capture, resource));
    RenderResourceRegistry registry({1, 1, 65536, 0});
    const auto admitted = registry.publish({0, 1, 1}, resource);
    assert(admitted.status == RenderResourceStatus::Success);
    RenderScene scene(1, &registry);
    RenderSceneUpdateBatch batch(1);
    batch.revision = 1;
    RenderProxy proxy;
    proxy.properties.id = {0, 1};
    proxy.properties.screenSpace = true;
    proxy.payload = UiDrawProxy{admitted.lease};
    batch.upserts.push_back(proxy);
    assert(scene.apply(batch) == RenderSceneStatus::Success);
    RenderDrawPacket packet(1);
    RenderView view;
    view.cull = false;
    assert(scene.buildDrawPacket(view, packet) == RenderSceneStatus::Success);
    auto inputQuota = arp::core::makeShared<arp::core::CpuMemoryQuota>(65536);
    ui::UiSceneDrawInput input;
    assert(!ui::UiSceneDrawInput::build(packet, registry, {1, 1, 65536, inputQuota}, input));
    return input;
}

struct UiTag {
    static constexpr auto name = arp::renderer::kCustomUiGraphPayloadContract;
};

struct EmptyTag {
    static constexpr auto name = "";
};

template <class T, class = void> struct HasObjectTransport : std::false_type {};

template <class T>
struct HasObjectTransport<T, std::void_t<decltype(std::declval<T&>().object)>> : std::true_type {};

template <class T, class = void> struct HasWritableLabel : std::false_type {};

template <class T>
struct HasWritableLabel<T, std::void_t<decltype(std::declval<T&>().contractName = "borrowed")>>
    : std::true_type {};

template <class T, class = void> struct HasWritableKind : std::false_type {};

template <class T>
struct HasWritableKind<T,
    std::void_t<decltype(std::declval<T&>().kind =
                             arp::renderer::CustomWorkloadPayloadKind::SceneDrawPlan)>>
    : std::true_type {};

template <class T, class = void> struct HasWritableVersion : std::false_type {};

template <class T>
struct HasWritableVersion<T, std::void_t<decltype(std::declval<T&>().contractVersion = 2u)>>
    : std::true_type {};

void assertTypedPayloadRefsPreserveContracts()
{
    using namespace arp::renderer;
    static_assert(!HasObjectTransport<OwnedRenderPayload>::value);
    static_assert(!HasWritableLabel<OwnedRenderPayload>::value);
    static_assert(!HasWritableKind<OwnedRenderPayload>::value);
    static_assert(!HasWritableVersion<OwnedRenderPayload>::value);
    static_assert(!std::is_constructible_v<OwnedRenderPayload, const void*>);
    static_assert(!std::is_constructible_v<OwnedRenderPayload,
        CustomWorkloadPayloadKind,
        const void*,
        const char*,
        std::uint32_t>);
    CustomGuiGraphPayload guiPayload{makeUiInput(false)};
    const auto typedGui = arp::test::captureRenderPayload(guiPayload);
    assert(typedGui.valid());
    const auto guiSection = CustomWorkloadSection::enabled(typedGui);
    assert(customGuiGraphPayloadFrom(guiSection)->draws.revision() == guiPayload.draws.revision());
    CustomUiGraphPayload uiPayload{makeUiInput(true)};
    const auto typedUi = arp::test::captureRenderPayload(uiPayload);
    assert(typedUi.valid());
    const auto uiSection = CustomWorkloadSection::enabled(typedUi);
    assert(customUiGraphPayloadFrom(uiSection)->draws.revision() == uiPayload.draws.revision());
    CustomGuiGraphPayload wrongGui{uiPayload.draws};
    assert(!wrongGui.isValid());
    constexpr std::size_t captureBytes = 65536u;
    const RenderPayloadCaptureDesc capture{
        1u, captureBytes, arp::core::makeShared<arp::core::CpuMemoryQuota>(captureBytes)};
    auto preserved = typedGui;
    const auto* admittedGui = preserved.as<CustomGuiGraphPayload>();
    assert(std::string_view(captureCustomWorkloadPayload(wrongGui, capture, preserved))
        == "RENDER-PAYLOAD-GUI-INVALID");
    assert(preserved.as<CustomGuiGraphPayload>() == admittedGui);
    assert(
        std::string_view(captureCustomWorkloadPayload(CustomUiGraphPayload{}, capture, preserved))
        == "RENDER-PAYLOAD-UI-INVALID");
    assert(preserved.as<CustomGuiGraphPayload>() == admittedGui);
    const auto oldVersion = arp::test::captureRenderPayload(
        arp::test::RenderPayloadToken<CustomWorkloadPayloadKind::UiDrawPlan, UiTag, 1>{});
    assert(oldVersion.valid() && oldVersion.contractVersion() == 1);
    assert(!customUiGraphPayloadFrom(CustomWorkloadSection::enabled(oldVersion)));
    const auto scene = makeOwnedToken<CustomWorkloadPayloadKind::SceneDrawPlan>();
    assert(scene.valid() && scene.kind() == CustomWorkloadPayloadKind::SceneDrawPlan);
    assert(std::strcmp(scene.contractName(), WorkloadTag::name) == 0);
    assert(scene.contractVersion() == 1u);
}

void assertOwnedPayloadCustodyAndTransactionalFailures()
{
    using namespace arp;
    using namespace arp::renderer;
    static_assert(!RenderPayloadTraits<int*>::registered);
    static_assert(!RenderPayloadTraits<core::pmr::Vector<int>>::registered);
    constexpr std::size_t bytes = 65536;
    auto quota = core::makeShared<core::CpuMemoryQuota>(bytes);
    const RenderPayloadCaptureDesc desc{1, bytes, quota};
    OwnedRenderPayload retained;
    {
        payload_test::Values source;
        source.values = {11, 22, 33};
        assert(!captureCustomWorkloadPayload(source, desc, retained));
        source.values[0] = -1;
        source.values.clear();
    }
    auto named = arp::test::captureRenderPayload(payload_test::MutableLabelStorage{});
    payload_test::mutableLabel[0] = 'X';
    assert(named.valid() && std::strcmp(named.contractName(), "tests/MutableLabel") == 0);
    payload_test::mutableLabel[0] = 't';
    assert(retained.valid());
    const auto* stored = retained.as<payload_test::Values>();
    const auto retainedBytes = quota->liveBytes();
    assert(retainedBytes > 0);
    assert(stored && stored->values[0] == 11);
    assert(!retained.as<CustomUiGraphPayload>());
    payload_test::Values invalid;
    assert(std::strcmp(captureCustomWorkloadPayload(invalid, desc, retained), "TEST-PAYLOAD-EMPTY")
        == 0);
    assert(retained.as<payload_test::Values>() == stored);
    payload_test::Values source;
    source.values.resize(bytes, 9);
    assert(std::strcmp(captureCustomWorkloadPayload(source, desc, retained),
               "RENDER-PAYLOAD-CAPTURE-CPU-BUDGET")
        == 0);
    assert(retained.as<payload_test::Values>() == stored);
    auto badVersion = desc;
    badVersion.contractVersion = 0;
    assert(std::strcmp(captureCustomWorkloadPayload(source, badVersion, retained),
               "RENDER-PAYLOAD-CAPTURE-VERSION")
        == 0);
    auto badBudget = desc;
    badBudget.maxCpuBytes = 1;
    assert(std::strcmp(captureCustomWorkloadPayload(source, badBudget, retained),
               "RENDER-PAYLOAD-CAPTURE-BUDGET")
        == 0);
    assert(retained.as<payload_test::Values>() == stored);

    const auto invalidRegistration = [&](const auto& value) {
        assert(std::strcmp(captureCustomWorkloadPayload(value, desc, retained),
                   "RENDER-PAYLOAD-REGISTRATION")
            == 0);
        assert(retained.as<payload_test::Values>() == stored);
        assert(quota->liveBytes() == retainedBytes);
    };
    invalidRegistration(
        arp::test::RenderPayloadToken<CustomWorkloadPayloadKind::SceneDrawPlan, EmptyTag>{});
    invalidRegistration(
        arp::test::RenderPayloadToken<CustomWorkloadPayloadKind::SceneDrawPlan, WorkloadTag, 0>{});
    invalidRegistration(
        arp::test::RenderPayloadToken<CustomWorkloadPayloadKind::None, WorkloadTag>{});
    auto spoof = arp::test::captureRenderPayload(payload_test::SpoofUi{});
    assert(spoof.valid());
    assert(!customUiGraphPayloadFrom(CustomWorkloadSection::enabled(spoof)));
    // Wire identity is fixed by the admitted storage; only its exact registered
    // C++ type can extract it. A forged UI wire name above still cannot do so.
    assert(retained.kind() == RenderPayloadTraits<payload_test::Values>::kind);
    assert(std::string_view(retained.contractName())
        == RenderPayloadTraits<payload_test::Values>::name);
    assert(retained.contractVersion() == RenderPayloadTraits<payload_test::Values>::version);
    assert(retained.as<payload_test::Values>() == stored);
    assert(!retained.as<payload_test::SpoofUi>());

    // Copies and moves retain the immutable storage after the immediate wrapper
    // is cleared; no metadata address can be replaced independently of custody.
    auto copied = retained;
    auto moved = std::move(copied);
    assert(moved.as<payload_test::Values>() == stored);
    moved = {};
    copied = {};
    int result = 0;
    {
        auto device = rhi::createNullDevice();
        render_graph::FrameGraph graph(*device);
        graph.addPass("DeferredOwnedPayload")
            .externalSideEffects()
            .execute([owner = retained, &result](render_graph::RenderContext&) {
                const auto* values = owner.as<payload_test::Values>();
                result = values->values[0] + values->values[1] + values->values[2];
            });
        retained = {};
        assert(result == 0);
        graph.execute();
        assert(result == 66);
    }
    assert(quota->liveBytes() == 0);
}

void assertRuntimeCallersRetainOwningUiDrawInputs()
{
    const auto root = projectRoot();
    for (const auto* relative : {"src/platform/native/render_system_vulkan.cpp",
             "src/platform/native/render_system_native_shared.cpp"}) {
        const auto text = readText(root / relative);
        assertContains(text, "draws = std::move(draws)");
        assertContains(text, "for (const auto& block : draws.blocks())");
        assert(text.find("[&, guiPayload, uiPayload]") == std::pmr::string::npos);
        assert(text.find("uiPayload->loweredPlan") == std::pmr::string::npos);
    }
}

void assertDeterministicValidationFailures()
{
    using namespace arp::renderer;

    auto missingExtent = makeBaseDesc();
    missingExtent.extent.reset();
    assertValidationFails(missingExtent, "explicit extent");

    auto unknownFormat = makeBaseDesc();
    unknownFormat.colorFormat = arp::rhi::TextureFormat::Unknown;
    assertValidationFails(unknownFormat, "known color format");

    auto missingSerial = makeBaseDesc();
    missingSerial.frameSerial.reset();
    assertValidationFails(missingSerial, "explicit frame serial");

    auto missingBackbufferState = makeBaseDesc();
    missingBackbufferState.backbufferState.reset();
    assertValidationFails(missingBackbufferState, "explicit backbuffer state");

    auto missingScenePayload = makeBaseDesc();
    missingScenePayload.scene = CustomWorkloadSection::enabled({});
    assertValidationFails(missingScenePayload, "scene payload");

    auto guessedUpload = makeBaseDesc();
    guessedUpload.resourceContracts[0] = makeExplicitTextureUpload();
    guessedUpload.resourceContracts[0].uploadMetadata = CustomUploadMetadataSource::GuessedFallback;
    guessedUpload.resourceContractCount = 1u;
    assertValidationFails(guessedUpload, "explicit upload metadata");

    auto unsupportedSemantic = makeBaseDesc();
    unsupportedSemantic.resourceContracts[0] = makeExplicitTextureUpload();
    unsupportedSemantic.resourceContracts[0].semantic = CustomResourceSemantic::Unsupported;
    unsupportedSemantic.resourceContractCount = 1u;
    assertValidationFails(unsupportedSemantic, "unsupported resource semantics");

    auto unlabeledPrototypeLegacy = makeBaseDesc();
    unlabeledPrototypeLegacy.resourceContracts[0] = makePrototypeLegacyFallback();
    unlabeledPrototypeLegacy.resourceContracts[0].prototypeLegacyFallbackReason.clear();
    unlabeledPrototypeLegacy.resourceContractCount = 1u;
    assertValidationFails(unlabeledPrototypeLegacy,
        "Prototype/Legacy fallback requires an explicit diagnostic label");
}

void assertEverySectionRequiresOwnershipEvenWithLegacyOptIn()
{
    using namespace arp::renderer;

    struct SectionCase {
        CustomWorkloadSection CustomRenderFrameWorkloadDesc::* member;
        CustomWorkloadPayloadKind kind;
    };

    const SectionCase sections[] = {
        {&CustomRenderFrameWorkloadDesc::scene, CustomWorkloadPayloadKind::SceneDrawPlan},
        {&CustomRenderFrameWorkloadDesc::legacySceneFallback,
            CustomWorkloadPayloadKind::SceneDrawPlan},
        {&CustomRenderFrameWorkloadDesc::particles, CustomWorkloadPayloadKind::ParticleDrawPlan},
        {&CustomRenderFrameWorkloadDesc::gui, CustomWorkloadPayloadKind::GuiDrawData},
        {&CustomRenderFrameWorkloadDesc::gui, CustomWorkloadPayloadKind::UiDrawPlan},
        {&CustomRenderFrameWorkloadDesc::postprocess,
            CustomWorkloadPayloadKind::PostprocessSettings},
        {&CustomRenderFrameWorkloadDesc::globalIllumination,
            CustomWorkloadPayloadKind::GlobalIlluminationPlan},
    };
    for (const auto& section : sections) {
        for (bool allowLegacy : {false, true}) {
            auto desc = makeBaseDesc();
            if (allowLegacy) {
                desc.resourceContracts[0] = makePrototypeLegacyFallback();
                desc.resourceContractCount = 1;
            }
            desc.*section.member = CustomWorkloadSection::enabled({});
            assertValidationFails(desc, "captured owning storage is required");
            auto owned = makePayload(section.kind);
            desc.*section.member = CustomWorkloadSection::enabled(owned);
            assert(CustomRenderFrameWorkload(desc).validate().success);
            owned = {};
            // The accepted section retains custody after the producer drops it.
            assert(CustomRenderFrameWorkload(desc).validate().success);
            desc.*section.member = CustomWorkloadSection::enabled(
                makePayload(section.kind == CustomWorkloadPayloadKind::SceneDrawPlan
                        ? CustomWorkloadPayloadKind::ParticleDrawPlan
                        : CustomWorkloadPayloadKind::SceneDrawPlan));
            assertValidationFails(desc, "payload kind does not match");
        }
    }
}

void runNullGraphSmoke(const arp::renderer::CustomRenderFrameWorkload& workload)
{
    const auto validation = workload.validate();
    assert(validation.success);

    auto device = arp::rhi::createNullDevice();
    arp::render_graph::FrameGraph graph(*device);
    auto backbuffer = graph.createTexture(arp::rhi::TextureDesc{
        "CustomBackbuffer",
        {workload.extent().width, workload.extent().height, 1u},
        workload.colorFormat(),
        arp::rhi::TextureUsage::RenderAttachment,
        arp::rhi::MemoryUsage::GpuOnly,
        workload.backbufferState(),
        1u,
    });

    if (workload.scene().enabled()) {
        graph.addPass("MainScene")
            .write(backbuffer, arp::rhi::ResourceState::ColorAttachment)
            .execute([](arp::render_graph::RenderContext&) {});
    }

    if (workload.gui().enabled()) {
        graph.addPass("Gui")
            .write(backbuffer, arp::rhi::ResourceState::ColorAttachment)
            .execute([](arp::render_graph::RenderContext&) {});
    }

    graph.addPass("Present")
        .write(backbuffer, arp::rhi::ResourceState::Present)
        .kind(arp::render_graph::PassKind::Present)
        .queue(arp::render_graph::QueueRole::Present)
        .execute([](arp::render_graph::RenderContext&) {});

    graph.execute();
    assert(graph.texture(backbuffer).state() == arp::rhi::ResourceState::Present);
    assert(!graph.executionTrace().empty());
    assert(graph.executionTrace().back() == std::pmr::string("Present"));
}

void assertNullGraphSmokePath()
{
    using namespace arp::renderer;

    const CustomRenderFrameWorkload guiOnly(makeBaseDesc());
    runNullGraphSmoke(guiOnly);

    auto sceneAndGuiDesc = makeBaseDesc();
    sceneAndGuiDesc.scene =
        CustomWorkloadSection::enabled(makePayload(CustomWorkloadPayloadKind::SceneDrawPlan));
    const CustomRenderFrameWorkload sceneAndGui(sceneAndGuiDesc);
    runNullGraphSmoke(sceneAndGui);
}

void assertResourceMetadataSurvivesItsProducer()
{
    using namespace arp;
    using namespace arp::renderer;
    constexpr std::size_t bytes = 65536;
    auto quota = core::makeShared<core::CpuMemoryQuota>(bytes);
    std::optional<CustomRenderFrameWorkload> retained;
    {
        // Force heap storage, then destroy both the caller's labels and its
        // descriptor before validating and executing the copied workload.
        core::pmr::String name(192, 'N', &core::defaultCpuMemoryResource());
        core::pmr::String reason(256, 'R', &core::defaultCpuMemoryResource());
        auto desc = makeBaseDesc();
        desc.resourceContracts[0] = {name,
            CustomResourceSemantic::PrototypeLegacyFallback,
            CustomUploadMetadataSource::None,
            {},
            rhi::TextureFormat::Unknown,
            0,
            0,
            0,
            reason};
        desc.resourceContracts[1] = makeExplicitTextureUpload();
        desc.resourceContractCount = 2;
        name.assign(192, 'X');
        reason.assign(256, 'X');

        core::CpuMemoryQuotaScope scope(quota);
        // The public copy path must still use core's allocator. A process
        // embedding ARP is allowed to install a foreign PMR default.
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        try {
            retained.emplace(desc);
        } catch (...) {
            std::pmr::set_default_resource(previous);
            throw;
        }
        std::pmr::set_default_resource(previous);
        assert(quota->liveBytes() >= 192 + 256);
        desc.resourceContracts[0].name.clear();
        desc.resourceContracts[0].prototypeLegacyFallbackReason.clear();
    }
    assert(retained->validate().success && retained->allowsPrototypeLegacyFallback());
    assert(retained->resourceContractCount() == 2);
    assert(retained->resourceContract(0).name == core::pmr::String(192, 'N'));
    assert(
        retained->resourceContract(0).prototypeLegacyFallbackReason == core::pmr::String(256, 'R'));
    assert(retained->resourceContract(1).name == "SceneAlbedo");
    assert(retained->resourceContract(1).bytesPerRow == 16);

    // Copy/move assignment and deferred graph consumption retain independent
    // metadata after the original owning workload has also gone away.
    auto copy = *retained;
    auto moved = std::move(copy);
    auto assigned = CustomRenderFrameWorkload(makeBaseDesc());
    assigned = moved;
    auto moveAssigned = CustomRenderFrameWorkload(makeBaseDesc());
    moveAssigned = std::move(assigned);
    retained.reset();
    assert(quota->liveBytes() == 0);
    assert(moveAssigned.resourceContract(0).name == core::pmr::String(192, 'N'));
    assert(moveAssigned.resourceContract(0).prototypeLegacyFallbackReason
        == core::pmr::String(256, 'R'));
    runNullGraphSmoke(moveAssigned);
}

} // namespace

int main()
{
    assertExplicitFrameContract();
    assertPrototypeLegacyFallbackRequiresExplicitContract();
    assertParticlePayloadSourceIsExplicit();
    assertTypedPayloadRefsPreserveContracts();
    assertOwnedPayloadCustodyAndTransactionalFailures();
    assertRuntimeCallersRetainOwningUiDrawInputs();
    assertDeterministicValidationFailures();
    assertEverySectionRequiresOwnershipEvenWithLegacyOptIn();
    assertNullGraphSmokePath();
    assertResourceMetadataSurvivesItsProducer();
    return 0;
}
