#include "core/io/filesystem_path.h"
#include "icon_binding.h"
#include "platform/render_system.h"
#include "platform/renderdoc_capture_scope.h"
#include "renderer/gui/bitmap_text_resolver.h"
#include "renderer/sprites/sprite_view.h"
#include "renderer/ui/gui_renderer.h"
#include "scene/scene.h"
#include "ui/draw_plan_lowerer.h"
#include "ui/ui_document_resource.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>

namespace {
using namespace arp;
using Kind = ui::UiInputEventKind;
using Draw = renderer::ui::UiDrawCommand;
using DrawKind = renderer::ui::UiDrawCommandKind;
constexpr auto atlasId = "36236de0-5cd5-42b1-a6e1-9f25554dbcc5";
constexpr auto fontId = "5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee";

void require(bool ok, const char* id, const char* detail = "")
{
    if (!ok) {
        std::fprintf(stderr, "%s %s\n", id, detail);
        throw std::runtime_error(id);
    }
}

struct Options {
    unsigned width = 640, height = 360, score = 42;
    std::optional<unsigned> updateScore;
    std::optional<float> cameraX;
    std::optional<core::Vec2> click;
    bool next = false, show = false;
    bool fontCharacters = false;
    core::pmr::String icon{&core::defaultCpuMemoryResource()};
    core::pmr::String capture;
};

// This project owns the mapping from gameplay data and menu actions to
// authored node IDs. Do not mutate the shared resource's initial draw plan.
class PauseMenu final {
public:
    void load(const std::filesystem::path& assets, const Options& options)
    {
        ui::UiDocumentResourceLoadDesc desc;
        desc.documentPath = assets / "menu.arpui";
        desc.resourceId = "e97f17e8-dc55-4785-bc86-ff44a3fb66be";
        desc.alias = "ui/pause";
        desc.status = "Prototype Complete";
        desc.documentContract = "ui.document/v1";
        desc.maxDocumentBytes = 64u * 1024;
        const auto loaded = ui::loadUiDocumentResource(resources_, desc);
        require(loaded.success, "ARP-MENU-DOCUMENT", loaded.diagnostics.c_str());
        const auto document = resources_.find<ui::UiDocumentResource>(desc.resourceId);
        require(document.ready() && document.get()->data, "ARP-MENU-DOCUMENT");
        view_ = ui::instantiateUiDocument(document.get()->data->document, nullptr, 16);
        require(view_.ok() && view_.hasRuntime(),
            "ARP-MENU-CONTROLS",
            view_.diagnostic().message.c_str());
        const auto& canvas = view_.document().canvas();
        require(
            mapping_.configure(options.width, options.height, {canvas.width, canvas.height}, false),
            "ARP-MENU-EXTENT");
        const auto bind = [&](const char* id, ui::UiControlType type, const char* role) {
            const auto widget = view_.widgetIdForSourceNodeId(id);
            const auto* control = view_.runtime().findControl(widget);
            require(widget.valid() && control && control->type() == type, "ARP-MENU-BINDING", id);
            for (const auto& binding : document.get()->data->bindings)
                if (binding.sourceId == id && binding.eventRole == role)
                    return widget;
            throw std::runtime_error("ARP-MENU-ROLE");
        };
        resume_ = bind("resume", ui::UiControlType::Button, "continue");
        restart_ = bind("restart", ui::UiControlType::Button, "reset");
        score_ = bind("score", ui::UiControlType::Label, "none");
        if (options.cameraX) {
            title_ = bind("title", ui::UiControlType::Label, "none");
            projectTitle(*options.cameraX);
        }
        require(view_.runtime().requestFocus(resume_).ok(), "ARP-MENU-FOCUS");

        // The placeholder belongs to this project's score label, not the
        // ArpUI schema. Read the authored text once, before the first update.
        constexpr std::string_view slot = "{score}";
        for (const auto& node : view_.document().nodes()) {
            if (node.sourceId == "score") {
                const std::string_view text = node.text;
                const auto pos = text.find(slot);
                require(pos != text.npos && text.find_first_of("{}") == pos
                        && text.find_first_of("{}", pos + slot.size()) == text.npos,
                    "ARP-MENU-SCORE-TEMPLATE");
                prefix_ = text.substr(0, pos);
                suffix_ = text.substr(pos + slot.size());
            }
        }
        if (options.fontCharacters) {
            // Export the text domain before loading any existing font. A
            // newly translated label may require glyphs it does not have.
            for (const auto& node : view_.document().nodes()) {
                if (node.sourceId == "score")
                    std::printf("%s0123456789%s", prefix_.c_str(), suffix_.c_str());
                else
                    std::fputs(node.text.c_str(), stdout);
            }
            require(!std::ferror(stdout), "ARP-MENU-CHARACTERS");
            return;
        }

        resource::ResourceLoadContext context;
        context.maxDecodedBytes = 16u * 1024 * 1024;
        const auto atlas = resources_.load<scene2d::SpriteAtlasResource>(context,
            atlasId,
            core::FilePath::utf8(assets / "font.atlas.yaml"),
            core::FilePath::utf8(assets / "font.png"),
            context.maxDecodedBytes);
        require(atlas.success, "ARP-MENU-ATLAS", atlas.diagnostics.c_str());
        const auto result = resources_.load<ui::UiBitmapFontResource>(
            context, fontId, core::FilePath::utf8(assets / "font.yaml"), atlasId, 128u * 1024, 95u);
        require(result.success, "ARP-MENU-FONT", result.diagnostics.c_str());
        require(font().valid(), "ARP-MENU-FONT");
        if (!options.icon.empty()) {
            const auto loadedIcon = resources_.load<scene2d::SpriteAtlasResource>(context,
                iconAtlasId,
                core::FilePath::utf8(assets / "atlas.yaml"),
                core::FilePath::utf8(assets / "atlas.png"),
                context.maxDecodedBytes);
            require(loadedIcon.success, "ARP-MENU-ICON-ATLAS", loadedIcon.diagnostics.c_str());
            const auto handle = resources_.find<scene2d::SpriteAtlasResource>(iconAtlasId);
            require(handle.ready(), "ARP-MENU-ICON-ATLAS");
            const auto* slice = handle.get()->slice(options.icon);
            require(slice != nullptr, "ARP-MENU-ICON-SLICE", options.icon.c_str());
            // Center one native-size slice in the 48x40 slot left of the title.
            require(slice->width <= 48 && slice->height <= 40, "ARP-MENU-ICON-SIZE");
            iconAtlas_ = handle.get()->renderImage();
            const auto& image = iconAtlas_->image();
            auto& icon = icon_.emplace();
            icon.kind = DrawKind::Image;
            icon.rect = icon.clipRect = {float(32u - slice->width / 2u),
                float(68u - slice->height / 2u),
                float(slice->width),
                float(slice->height)};
            for (float& channel : icon.color)
                channel = 1.f;
            icon.textureSource = renderer::ui::UiTextureSource::External;
            icon.textureResourceId = iconAtlasId;
            icon.hasTextureSourceRect = true;
            icon.textureSourceRect = {float(slice->x) / image.width,
                float(slice->y) / image.height,
                float(slice->width) / image.width,
                float(slice->height) / image.height};
        }
        setScore(options.score);
        if (options.next)
            dispatch(Kind::KeyboardNext);
    }

    void setScore(unsigned score)
    {
        char digits[6];
        const auto result = std::to_chars(digits, digits + sizeof(digits), score);
        require(result.ec == std::errc{}, "ARP-MENU-SCORE");
        core::pmr::String label(prefix_, &core::defaultCpuMemoryResource());
        label.append(digits, result.ptr);
        label.append(suffix_);
        const auto bound = view_.runtime().setValue(
            score_, ui::UiControlValue::fromText(std::move(label)), ui::UiNotifyPolicy::Silent);
        require(bound.ok(), "ARP-MENU-VALUE", bound.diagnostic().message.c_str());
        value_ = score;
        dirty_ = true;
    }

    void dispatch(Kind kind, core::Vec2 pixel = {})
    {
        ui::UiEvent event;
        event.kind = kind;
        if (kind == Kind::PointerMove || kind == Kind::PointerDown || kind == Kind::PointerUp) {
            // Invert the draw transform. Do not clamp the letterbox onto a widget:
            // a release outside the canvas must still reach the UI capture owner.
            const auto origin = mapping_.origin();
            event.x = (pixel.x - origin.x) / mapping_.scale();
            event.y = (pixel.y - origin.y) / mapping_.scale();
        }
        auto& runtime = view_.runtime();
        if (!runtime.focusedControl().valid() && kind == Kind::KeyboardActivate)
            return;
        const auto result = runtime.dispatch(event);
        require(result.ok(), "ARP-MENU-INPUT", result.diagnostic().message.c_str());
        dirty_ = true;
        if (kind == Kind::KeyboardActivate)
            require(result.clicked(), "ARP-MENU-ACTIVATE");
        if (result.clicked()) {
            if (result.focusedWidget() == restart_) {
                setScore(0);
                action_ = "reset";
            } else {
                require(result.focusedWidget() == resume_, "ARP-MENU-FOCUS");
                action_ = "continue";
            }
        }
    }

    const renderer::SpriteAtlasLease& iconAtlas() const { return iconAtlas_; }

    const ui::UiBitmapFontResource& font() const
    {
        const auto handle = resources_.find<ui::UiBitmapFontResource>(fontId);
        require(handle.ready(), "ARP-MENU-FONT");
        return *handle.get();
    }

    const core::pmr::Vector<Draw>& commands()
    {
        if (!dirty_)
            return commands_;
        const auto planned = ui::buildUiDrawPlan(view_);
        require(planned.ok(), "ARP-MENU-LAYOUT", planned.diagnostic().message.c_str());
        const auto& canvas = view_.document().canvas();
        renderer::ui::UiDrawPlanLoweringDesc style;
        style.extent = {static_cast<unsigned>(canvas.width), static_cast<unsigned>(canvas.height)};
        style.styleColors = {{"background", {.055f, .071f, .102f, 1}},
            {"title", {1, 1, 1, 1}},
            {"score", {1, .795f, .34f, 1}},
            {"option", {.17f, .206f, .275f, 1}}};
        const auto lowered = ui::DrawPlanLowerer().lower(planned.plan(), style);
        require(lowered.ok(), "ARP-MENU-STYLE", lowered.diagnostics().c_str());
        auto authored = lowered.commands();
        const auto focused = view_.runtime().focusedControl();
        for (auto& c : authored) {
            require(c.kind == DrawKind::Text || c.kind == DrawKind::Box, "ARP-MENU-KIND");
            if (anchor_ && c.widgetId == title_) {
                c.rect = *anchor_;
                c.clipRect = *anchor_;
            }
            if (c.styleId != "option")
                continue;
            const bool selected = c.widgetId == focused;
            if (c.kind == DrawKind::Text) {
                c.rect.x += 24;
                c.rect.y += 16;
                c.color[0] = c.color[1] = c.color[2] = selected ? .055f : 1.f;
            } else if (selected) {
                c.color[0] = .34f;
                c.color[1] = .878f;
                c.color[2] = .745f;
            }
        }
        const auto resolved =
            renderer::BitmapTextResolver::resolve(authored, font(), 128, commands_);
        require(resolved.success, "ARP-MENU-TEXT", resolved.diagnostics.c_str());
        if (icon_)
            commands_.push_back(*icon_);
        // Resolve bitmap metrics in authored pixels before applying the same
        // aspect-preserving viewport to geometry and scissor rectangles.
        const auto map = [&](ui::LayoutRect& r) {
            const auto origin = mapping_.origin();
            r.x = origin.x + r.x * mapping_.scale();
            r.y = origin.y + r.y * mapping_.scale();
            r.width *= mapping_.scale();
            r.height *= mapping_.scale();
        };
        for (auto& c : commands_) {
            map(c.rect);
            map(c.clipRect);
        }
        dirty_ = false;
        return commands_;
    }

    void report()
    {
        const auto focus = view_.runtime().focusedControl();
        std::printf("{");
        if (icon_)
            std::printf("\"externalImages\":1,");
        if (anchor_)
            std::printf("\"anchorX\":%g,\"anchorY\":%g,", anchor_->x, anchor_->y);
        std::printf("\"score\":%u,\"focus\":\"%s\",\"action\":\"%s\",\"scale\":%g,"
                    "\"x\":%g,\"y\":%g,\"quads\":%zu}\n",
            value_,
            focus == resume_        ? "resume"
                : focus == restart_ ? "restart"
                                    : "none",
            action_,
            mapping_.scale(),
            mapping_.origin().x,
            mapping_.origin().y,
            commands_.size());
    }

private:
    // This static shot projects once. For moving objects reproject the live
    // scene snapshot when either transform changes, before lowering the UI.
    void projectTitle(float cameraX)
    {
        const auto& canvas = view_.runtime().canvas();
        const auto& bounds = canvas.findWidget(title_)->desc().localRect;
        const auto& hud = canvas.findWidget(score_)->desc().localRect;
        scene::Scene world;
        auto& target = world.createObject("Waypoint");
        target.transform().setLocalTranslation({-3, 3, 0});
        target.addComponent<ui::World2DAnchorComponent>(
            ui::WorldAnchorComponentDesc{title_, {bounds.width, bounds.height}, {}});
        auto& eye = world.createObject("Orthographic");
        eye.transform().setLocalTranslation({cameraX, 0, -10});
        auto camera = scene::CameraComponentDesc::orthographic(9, .1f, 100);
        const auto viewport = canvas.desc().viewport;
        camera.aspectPolicy = scene::CameraAspectPolicy::fixed(viewport.width / viewport.height);
        eye.addComponent<scene::CameraComponent>(camera);
        const auto snapshot = world.extractTraversalSnapshot({3});
        require(snapshot.ok(), "ARP-MENU-SNAPSHOT");
        const auto resolved = scene::CameraResolver().resolve(world, snapshot);
        require(resolved.ok() && resolved.cameras().size() == 1, "ARP-MENU-CAMERA");
        const auto projected =
            ui::WorldAnchorProjector().project(world, snapshot, resolved.cameras()[0], canvas);
        require(projected.ok() && projected.anchors().size() == 1
                && projected.anchors()[0].widgetId == title_,
            "ARP-MENU-ANCHOR");
        const auto rect = projected.anchors()[0].screenRect;
        require(rect.x >= 0 && rect.x + rect.width <= hud.x && rect.y >= 0
                && rect.y + rect.height <= canvas.findWidget(resume_)->desc().localRect.y,
            "ARP-MENU-ANCHOR-BOUNDS");
        anchor_ = rect;
    }

    resource::ResourceManager resources_;
    renderer::SpriteAtlasLease iconAtlas_;
    std::optional<Draw> icon_;
    ui::UiArpuiRuntimeLoadResult view_;
    renderer::Viewport2DMapping mapping_;
    ui::WidgetId resume_, restart_, score_, title_;
    std::optional<ui::LayoutRect> anchor_;
    core::pmr::String prefix_, suffix_;
    unsigned value_ = 0;
    const char* action_ = "none";
    bool dirty_ = true;
    core::pmr::Vector<Draw> commands_;
};

void run(PauseMenu& menu, const Options& options, const std::filesystem::path& shaders)
{
    platform::WindowSystem windows;
    require(windows.initialize().success, "ARP-MENU-WINDOW-SYSTEM");
    auto window = windows.createWindow({"Pause Menu",
        static_cast<int>(options.width),
        static_cast<int>(options.height),
        !options.show,
        true,
        false,
        false});
    require(window.valid() && window.pixelWidth() == options.width
            && window.pixelHeight() == options.height,
        "ARP-MENU-WINDOW");
    const rhi::semantics::UploadStagingMetadataBudget staging{1, 65536};
    auto system = platform::createDefaultRenderSystem(
        windows, window, "Pause Menu", rhi::PresentationMode::VSync, nullptr, nullptr, &staging);
    require(system.valid() && system.gpuDevice() && system.swapchain(),
        "ARP-MENU-DEVICE",
        system.diagnostics().c_str());
    const auto drain = [&] {
        rhi::semantics::ShutdownDrainRequest request;
        request.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const auto result = system.drainGpuForShutdown(request);
        require(result.completed(), "ARP-MENU-DRAIN", result.diagnosticId.c_str());
    };
    try {
        auto& device = *system.gpuDevice();
        renderer::GuiRenderer gui(device);
        renderer::GuiRendererDesc desc;
        desc.shaderPath = core::FilePath::utf8(shaders / "gui_overlay.slang");
        desc.colorFormat = system.colorFormat();
        desc.extent = {options.width, options.height};
        desc.hasAtlasTexture = true;
        const auto& image = menu.font().atlas().get()->image();
        desc.atlasTexture.resourceId = atlasId;
        desc.atlasTexture.extent = {image.width, image.height};
        desc.atlasTexture.rgba8 = image.rgba8;
        desc.atlasTexture.srgb = false;
        const auto created = gui.create(desc);
        require(created.success, "ARP-MENU-PIPELINE", created.diagnostics.c_str());
        renderer::GuiExternalImage icon;
        core::pmr::Vector<renderer::GuiExternalTextureSetBinding> bindings{
            &core::defaultCpuMemoryResource()};
        if (menu.iconAtlas()) {
            const auto& pixels = menu.iconAtlas()->image();
            const auto packed = renderer::packRgba8TextureRows(pixels.rgba8.data(),
                pixels.rgba8.size(),
                pixels.width,
                pixels.height,
                16u * 1024 * 1024);
            require(packed.success(), "ARP-MENU-ICON-PACK", packed.diagnostics.c_str());
            auto texture = device.createTexture({"MenuIcon",
                {pixels.width, pixels.height, 1},
                pixels.srgb ? rhi::TextureFormat::Rgba8UnormSrgb : rhi::TextureFormat::Rgba8Unorm,
                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::Undefined});
            require(texture.ok(), "ARP-MENU-ICON-TEXTURE");
            auto owner = core::shareUnique(std::move(texture).takeValue());
            const auto uploaded = renderer::uploadTextureRgba8Graph(device, owner, packed);
            require(uploaded.success, "ARP-MENU-ICON-UPLOAD", uploaded.diagnostics.c_str());
            const auto bound = icon.create(device, owner, rhi::SamplerFilter::Nearest);
            require(bound.success, "ARP-MENU-ICON-BINDING", bound.diagnostics.c_str());
            bindings.push_back(icon.binding(iconAtlasId));
        }
        render_graph::FrameGraph graph(
            device, nullptr, render_graph::FrameGraph::BarrierTracing::Disabled);
        graph.reserveBuildStorage(2, 1 + bindings.size(), 2);
        platform::RenderDocCaptureScope capture;
        platform::WindowEventBatch events;
        bool done = false;
        for (unsigned index = 0; !done && (options.show || index < 3); ++index) {
            events.clear();
            windows.pumpEvents(events);
            for (const auto& e : events.windowEvents)
                if (e.type == platform::WindowEventType::CloseRequested)
                    done = true;
            if (done)
                break;
            if (options.show) {
                using Key = platform::WindowKey;
                using Event = platform::WindowInputEvent::Kind;
                for (const auto& e : events.inputEvents) {
                    if (e.kind == Event::FocusLost)
                        menu.dispatch(Kind::WindowFocusLost);
                    if (e.kind == Event::PointerMoved
                        || ((e.kind == Event::MouseButtonDown || e.kind == Event::MouseButtonUp)
                            && e.mouseButton == platform::WindowMouseButton::Left)) {
                        require(e.kind == Event::PointerMoved || e.hasPosition,
                            "ARP-MENU-POINTER-POSITION");
                        require(window.width() > 0 && window.height() > 0, "ARP-MENU-EXTENT");
                        const core::Vec2 pixel{e.x * window.pixelWidth() / window.width(),
                            e.y * window.pixelHeight() / window.height()};
                        const auto kind = e.kind == Event::PointerMoved ? Kind::PointerMove
                            : e.kind == Event::MouseButtonDown          ? Kind::PointerDown
                                                                        : Kind::PointerUp;
                        menu.dispatch(kind, pixel);
                    }
                    if (e.kind != Event::KeyDown)
                        continue;
                    if (e.key == Key::Tab || e.key == Key::ArrowDown)
                        menu.dispatch(Kind::KeyboardNext);
                    else if (e.key == Key::ArrowUp)
                        menu.dispatch(Kind::KeyboardPrevious);
                    else if (e.key == Key::Enter)
                        menu.dispatch(Kind::KeyboardActivate);
                    else if (e.key == Key::Escape)
                        done = true;
                }
            } else if (index == 1) {
                if (options.updateScore)
                    menu.setScore(*options.updateScore);
                if (options.click) {
                    menu.dispatch(Kind::PointerDown, *options.click);
                    menu.dispatch(Kind::PointerUp, *options.click);
                } else
                    menu.dispatch(Kind::KeyboardActivate);
            }
            require(window.pixelWidth() == options.width && window.pixelHeight() == options.height,
                "ARP-MENU-EXTENT");
            const auto& commands = menu.commands();
            const bool capturing = index == 1 && !options.capture.empty();
            if (capturing)
                require(capture.begin(options.capture), "ARP-MENU-CAPTURE-BEGIN");
            const auto acquired = system.swapchain()->acquireNextFrame();
            require(acquired.success, "ARP-MENU-ACQUIRE");
            auto target = system.swapchain()->acquiredImage(acquired);
            require(target.success && target.texture, "ARP-MENU-IMAGE");
            graph.resetForNextFrame();
            rhi::CommandEncoderDesc recording{"PauseMenu"};
            // Clear and overlay scopes, transitions, pipeline, descriptor and
            // index bindings, plus push constants and an indexed draw per quad.
            recording.maxRecordedCommandCount = 16u + 2u * static_cast<unsigned>(commands.size())
                + static_cast<unsigned>(bindings.size());
            if (device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation)
                recording.maxResourceOwners = 8u + 3u * static_cast<unsigned>(bindings.size());
            recording.maxIndexContentObservations = 1;
            recording.maxIndexContentMetadataBytes =
                rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1);
            graph.setCommandEncoderDesc(std::move(recording));
            const auto color = graph.importSwapchainTexture(std::move(target.texture), target.ref);
            graph.addPass("MenuClear")
                .writeAttachment(color,
                    rhi::ResourceState::ColorAttachment,
                    rhi::LoadOp::Clear,
                    rhi::StoreOp::Store,
                    {},
                    {0, 0, 0, 1})
                .executeRenderPass([](render_graph::RenderPassContext&) {});
            auto pass = graph.addPass("Menu");
            const auto inputs = gui.declareGraphInputs(graph, pass, bindings);
            require(inputs.success, "ARP-MENU-GRAPH", inputs.diagnostics.c_str());
            pass.writeAttachment(color,
                    rhi::ResourceState::ColorAttachment,
                    rhi::LoadOp::Load,
                    rhi::StoreOp::Store)
                .execute([&](render_graph::RenderContext& context) {
                    renderer::RenderFrameContext frame;
                    frame.frame = acquired;
                    frame.colorTexture = &graph.texture(color);
                    frame.colorTarget = {"Menu",
                        frame.colorTexture->id(),
                        desc.extent,
                        desc.colorFormat,
                        rhi::ResourceState::Present};
                    const auto result = bindings.empty()
                        ? gui.recordPass(context, frame, commands)
                        : gui.recordPassWithExternalTextures(context, frame, commands, bindings);
                    require(result.success, "ARP-MENU-RECORD", result.diagnostics.c_str());
                });
            graph.execute();
            require(graph.submissionCompletion()
                    && system.swapchain()
                        ->present(acquired, {graph.submissionCompletion()})
                        .success,
                "ARP-MENU-PRESENT");
            if (capturing)
                require(capture.end(), "ARP-MENU-CAPTURE-END");
        }
    } catch (...) {
        drain();
        throw;
    }
    drain();
}
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    Options options;
    const auto number = [](const wchar_t* arg) {
        const auto s = arp::core::FilePath::utf8(arg);
        const auto end = s.data() + s.size();
        unsigned n = 0;
        const auto r = std::from_chars(s.data(), end, n);
        require(r.ec == std::errc{} && r.ptr == end, "ARP-MENU-NUMBER");
        return n;
    };
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--size" && i + 2 < argc) {
            options.width = number(argv[++i]);
            options.height = number(argv[++i]);
            require(options.width >= 320 && options.height >= 180 && options.width <= 3840
                    && options.height <= 2160,
                "ARP-MENU-EXTENT");
        } else if (arg == L"--click" && i + 2 < argc && !options.click) {
            options.click = core::Vec2{float(number(argv[++i])), float(number(argv[++i]))};
        } else if ((arg == L"--score" || arg == L"--update-score") && i + 1 < argc) {
            const auto value = number(argv[++i]);
            require(value <= 999999, "ARP-MENU-SCORE");
            if (arg == L"--score")
                options.score = value;
            else
                options.updateScore = value;
        } else if (arg == L"--camera-x" && i + 1 < argc && !options.cameraX) {
            const auto value = core::FilePath::utf8(argv[++i]);
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, options.cameraX.emplace());
            require(
                parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(*options.cameraX),
                "ARP-MENU-CAMERA");
        } else if (arg == L"--icon" && i + 1 < argc && options.icon.empty()) {
            options.icon = core::FilePath::utf8(argv[++i]);
            require(!options.icon.empty(), "ARP-MENU-ARGS");
        } else if (arg == L"--font-characters" && argc == 2) {
            options.fontCharacters = true;
        } else if (arg == L"--next")
            options.next = true;
        else if (arg == L"--show")
            options.show = true;
        else if (arg == L"--capture" && i + 1 < argc)
            options.capture = arp::core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
        else
            throw std::runtime_error("ARP-MENU-ARGS");
    }
    const auto root = std::filesystem::absolute(argv[0]).parent_path();
    require(!options.show || !options.updateScore, "ARP-MENU-UPDATE-MODE");
    if (options.click) {
        require(!options.show && !options.next, "ARP-MENU-CLICK-MODE");
        require(options.click->x < options.width && options.click->y < options.height,
            "ARP-MENU-CLICK-BOUNDS");
    }
    PauseMenu menu;
    menu.load(root / "assets", options);
    if (options.fontCharacters)
        return 0;
    menu.commands();
    run(menu, options, root / "shaders");
    menu.report();
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
