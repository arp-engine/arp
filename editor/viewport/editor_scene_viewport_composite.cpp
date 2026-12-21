#include "editor/viewport/editor_scene_viewport_composite.h"

namespace arp::editor {

bool EditorSceneViewportComposite::create(
    rhi::GpuDevice& device, const rhi::Extent2D extent, EditorSceneViewportSurfaceProfile profile)
{
    if (!profile.valid() || extent.width == 0u || extent.height == 0u
        || (ownerDevice_ != nullptr && ownerDevice_ != &device))
        return false;

    rhi::TextureDesc colorDesc;
    colorDesc.label = "ArpEditorSceneViewportColor";
    colorDesc.extent = {extent.width, extent.height, 1u};
    colorDesc.format = profile.color;
    colorDesc.usage = rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled;
    colorDesc.initialState = rhi::ResourceState::Undefined;
    auto textureCreation0 = device.createTexture(colorDesc);
    auto color = (textureCreation0 ? std::move(textureCreation0).takeValue()
                                   : decltype(std::move(textureCreation0).takeValue()){});

    rhi::TextureDesc depthDesc;
    depthDesc.label = "ArpEditorSceneViewportDepth";
    depthDesc.extent = colorDesc.extent;
    depthDesc.format = profile.depth;
    depthDesc.usage = rhi::TextureUsage::RenderAttachment;
    depthDesc.initialState = rhi::ResourceState::Undefined;
    auto textureCreation1 = device.createTexture(depthDesc);
    auto depth = (textureCreation1 ? std::move(textureCreation1).takeValue()
                                   : decltype(std::move(textureCreation1).takeValue()){});
    if (!color || !depth)
        return false;

    auto target = core::shareUnique(std::move(color));
    auto image = core::makeUnique<renderer::GuiExternalImage>();
    if (!image->create(device, target, rhi::SamplerFilter::Linear).success)
        return false;

    ownerDevice_ = &device;
    colorTarget_ = std::move(target);
    depthTarget_ = std::move(depth);
    guiImage_ = std::move(image);
    return valid();
}

bool EditorSceneViewportComposite::valid() const noexcept
{
    return ownerDevice_ != nullptr && colorTarget_ && depthTarget_ && guiImage_;
}

rhi::Extent2D EditorSceneViewportComposite::extent() const noexcept
{
    if (!colorTarget_)
        return {};
    const auto extent3d = colorTarget_->desc().extent;
    return {extent3d.width, extent3d.height};
}

renderer::GuiExternalTextureSetBinding EditorSceneViewportComposite::guiBinding() noexcept
{
    return guiImage_ ? guiImage_->binding(kEditorSceneViewportTextureId)
                     : renderer::GuiExternalTextureSetBinding{};
}

} // namespace arp::editor
