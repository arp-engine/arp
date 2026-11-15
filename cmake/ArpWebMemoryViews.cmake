include_guard(GLOBAL)

# The supported browser path uses fixed ArrayBuffer views, refreshed by
# Emscripten after memory growth. Resizable Wasm views can be exposed even when
# TextDecoder rejects them (observed in the native WebGPU browser regression).
# This selects a memory-view ABI; it neither disables growth nor grants a GPU
# capability. Do not depend on the Emscripten auto-detection default.
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
    add_link_options(-sGROWABLE_ARRAYBUFFERS=0)
endif()
