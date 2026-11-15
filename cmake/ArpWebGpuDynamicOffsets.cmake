# Backend-only ABI fixture; generated Slang GUI WGSL is supplied to the driver.
if(EMSCRIPTEN)
    add_executable(arp_webgpu_dynamic_offsets_browser_smoke
        tests/integration/webgpu_dynamic_offsets_browser_smoke.cpp
        src/rhi/backends/webgpu/webgpu_native_dynamic_offsets.cpp)
    target_include_directories(arp_webgpu_dynamic_offsets_browser_smoke PRIVATE src)
    target_compile_options(arp_webgpu_dynamic_offsets_browser_smoke PRIVATE --use-port=emdawnwebgpu)
    target_link_options(arp_webgpu_dynamic_offsets_browser_smoke PRIVATE
        --use-port=emdawnwebgpu --no-entry -lembind
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=16777216 -sMAXIMUM_MEMORY=134217728
        "-sEXPORTED_FUNCTIONS=_fixtureBind,_malloc,_free" -sEXPORTED_RUNTIME_METHODS=HEAPU8)
endif()
