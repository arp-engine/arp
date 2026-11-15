#pragma once
#include "buffer_declaration_type_layout_fixture.h"
#include "core/io/file_io.h"
#include "original_runtime_length_fixture.h"
#include "original_target_memory_fixture.h"
#include "runtime_array_length_operations_fixture.h"
#include "shader/wgsl_buffer_declaration_layout.h"
#include "spirv_wgsl_buffer_memory_lowering_fixture.h"
#include "webgpu_raw_physical_metadata_fixture.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>

// Test-only direct native observations. This is not an RHI proof issuer.
extern "C" int arpTestWgslBufferMinimum(
    const char* code, int uniformMin, int inputMin, int outputMin);
extern "C" int arpTestRuntimeArrayLength(const char* code);
#endif

namespace arp::test {
class WgslBufferMinimumNativeFixture final {
public:
    static void verify(const char* path)
    {
#ifdef __EMSCRIPTEN__
        BufferDeclarationTypeLayoutFixture::verify();
        BufferDeclarationTypeLayoutFixture::real(
            path, "/buffer-layout-probe/buffer_layout_probe.spv");
        SpirvWgslBufferMemoryLoweringFixture::verify();
        SpirvWgslBufferMemoryLoweringFixture::real(
            path, "/buffer-layout-probe/buffer_layout_probe.spv");
        WebGpuRawPhysicalMetadataFixture::verify();
        OriginalTargetMemoryFixture::entry(
            "/buffer-layout-probe/buffer_layout_probe.computeMain.entry.yaml", true);
        OriginalTargetMemoryFixture::module(
            "/ordinary-pipeline-fixture/ordinary_graphics_storage_read/ordinary_graphics_storage_read.graphics.module.yaml");
        OriginalTargetMemoryFixture::module(
            "/ordinary-pipeline-fixture/ordinary_graphics_storage/ordinary_graphics_storage.graphics.module.yaml");
        OriginalTargetMemoryFixture::module(
            "/ordinary-pipeline-fixture/ordinary_graphics_push/ordinary_graphics_push.graphics.module.yaml");
        OriginalTargetMemoryFixture::module(
            "/ordinary-pipeline-fixture/ordinary_graphics_uniform/ordinary_graphics_uniform.graphics.module.yaml");
        for (const auto* variant : {"structured", "rwstructured", "byteaddress", "rwbyteaddress"}) {
            core::pmr::String publication(
                "/runtime-length-fixture/original/", &core::defaultCpuMemoryResource());
            publication += variant;
            publication += "/runtime_length_";
            publication += variant;
            publication += ".computeMain.entry.yaml";
            OriginalRuntimeLengthFixture::verify(publication.c_str());
        }
        OriginalRuntimeLengthFixture::verify(
            "/runtime-length-fixture/original/graphics/runtime_length_graphics.graphics.module.yaml",
            true);
        RuntimeArrayLengthOperationsFixture::real(
            "/runtime-length-fixture/structured.spv", "/runtime-length-fixture/structured.wgsl");
        RuntimeArrayLengthOperationsFixture::real("/runtime-length-fixture/rwstructured.spv",
            "/runtime-length-fixture/rwstructured.wgsl",
            true);
        RuntimeArrayLengthOperationsFixture::real("/runtime-length-fixture/byteaddress.spv",
            "/runtime-length-fixture/byteaddress.wgsl",
            false,
            true);
        RuntimeArrayLengthOperationsFixture::real("/runtime-length-fixture/rwbyteaddress.spv",
            "/runtime-length-fixture/rwbyteaddress.wgsl",
            true,
            true);
        auto lengthCode = core::readBinaryFile("/runtime-length-fixture/structured.wgsl",
            std::filesystem::file_size("/runtime-length-fixture/structured.wgsl"));
        assert(lengthCode.success);
        lengthCode.bytes.push_back(0u);
        assert(arpTestRuntimeArrayLength(reinterpret_cast<const char*>(lengthCode.bytes.data())));
        std::puts(
            "BINDLESS_RHI_RUNTIME_LENGTH_NATIVE_OBSERVATION_OK actual-slang finite-size base-dynamic partial-stride-tails counts1-2-2-3-3 stride16 no-original-rhi-authority");
        auto file = core::readBinaryFile(path, std::filesystem::file_size(path));
        assert(file.success);
        core::pmr::Vector<shader::WgslBufferDeclarationLayout> output{
            &core::defaultCpuMemoryResource()};
        const std::string_view source(
            reinterpret_cast<const char*>(file.bytes.data()), file.bytes.size());
        assert(!shader::WgslBufferDeclarationLayoutVerifier::verify(source, 3u, output)
            && output.size() == 3u);
        std::uint32_t minima[3]{};
        for (const auto& f : output) {
            assert(f.group == 0u && f.binding < 3u && !minima[f.binding]
                && f.minimumBindingBytes <= UINT32_MAX);
            minima[f.binding] = static_cast<std::uint32_t>(f.minimumBindingBytes);
            assert(f.addressSpace
                == static_cast<shader::WgslBufferDeclarationLayout::AddressSpace>(f.binding + 1u));
        }
        assert(minima[0] == 4u && minima[1] == 48u && minima[2] == 4u);
        file.bytes.push_back(0u);
        assert(arpTestWgslBufferMinimum(
            reinterpret_cast<const char*>(file.bytes.data()), minima[0], minima[1], minima[2]));
        std::puts(
            "BINDLESS_RHI_WGSL_DECLARATION_MINIMUM_OK actual-slang uniform4 storage48 early-errors3 deferred-error1 base-dynamic-slice47 no-original-native-authority");
#else
        (void)path;
#endif
    }
};
} // namespace arp::test
