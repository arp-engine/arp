#include "rhi/frontend/transfer/cold_texture_initialization.h"

#include "rhi/gpu_device.h"

namespace arp::rhi {

Result<core::UniquePtr<GpuTexture>> ColdTextureInitializationFactory::create(
    GpuDevice& device, const TextureDesc& desc, const ColdTextureInitialization& input)
{
    auto result = createImpl(device, desc, input);
    if (!result)
        device.reportDiagnostic(result.status(), DiagnosticOperation::ResourceCreation);
    return result;
}

Result<core::UniquePtr<GpuTexture>> ColdTextureInitializationFactory::createImpl(
    GpuDevice& device, const TextureDesc& desc, const ColdTextureInitialization& input)
{
    using Output = Result<core::UniquePtr<GpuTexture>>;
    if (const auto* diagnostic =
            semantics::ColdTextureInitializationContract::validate(desc, input))
        return Output::failure(diagnostic);
    const auto decision = semantics::ColdTextureInitializationContract::lowering(
        device.backend(), input.contractVersion);
    if (decision.diagnostic)
        return Output::failure(decision.diagnostic);
    if (const auto state = device.availability(); !state.active())
        return Output::failure(Status::failure(
            state.diagnosticId, {{DiagnosticContextField::DeviceGeneration, state.generation}}));
    auto* native = dynamic_cast<ColdTextureInitializationBackend*>(&device);
    if (!native) {
        return Output::failure("RHI-COLD-TEXTURE-NATIVE-PAYLOAD");
    }
    // Freeze before allocating/issuing anything native. Only this stack owns
    // the original wrapper until the complete native operation returns.
    try {
        core::pmr::Vector<std::uint8_t> snapshot(
            input.pixels.begin(), input.pixels.end(), &core::defaultCpuMemoryResource());
        auto frozen = input;
        frozen.pixels = {snapshot.data(), snapshot.size()};
        auto result = native->createPrivateColdTexture(desc, frozen);
        if (result.ok() && !result.value())
            return Output::failure("RHI-COLD-TEXTURE-CREATION");
        return result;
    } catch (const std::bad_alloc&) {
        return Output::failure(Status::failure("RHI-COLD-TEXTURE-CPU-ALLOCATION",
            {{DiagnosticContextField::RequestedBytes, input.pixels.size()}}));
    }
}

} // namespace arp::rhi
