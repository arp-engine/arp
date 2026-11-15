add_executable(arp_cold_texture_initialization_tests tests/contract/cold_texture_initialization_tests.cpp)
target_include_directories(arp_cold_texture_initialization_tests PRIVATE src)
target_link_libraries(arp_cold_texture_initialization_tests PRIVATE arp_rhi arp_rhi_semantics)
target_link_libraries(arp_cold_texture_initialization_tests PRIVATE arp_rhi_null)
target_compile_options(arp_cold_texture_initialization_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-UNDEBUG>)
if(MINGW)
    target_link_options(arp_cold_texture_initialization_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_cold_texture_initialization_tests COMMAND arp_cold_texture_initialization_tests)

if(EMSCRIPTEN AND ARP_WEB_EXCEPTION_HANDLING STREQUAL "wasm")
    add_executable(arp_cold_texture_initialization_browser_smoke
        tests/integration/cold_texture_initialization_browser_smoke.cpp)
    target_include_directories(arp_cold_texture_initialization_browser_smoke PRIVATE . src)
    target_link_libraries(arp_cold_texture_initialization_browser_smoke PRIVATE arp_rhi arp_rhi_webgpu)
    target_compile_options(arp_cold_texture_initialization_browser_smoke PRIVATE -UNDEBUG --use-port=emdawnwebgpu)
    target_link_options(arp_cold_texture_initialization_browser_smoke PRIVATE -sJSPI -sEXIT_RUNTIME=1
        -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js")
    set_property(TARGET arp_cold_texture_initialization_browser_smoke APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/cold_texture_initialization_browser.html"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js")
    add_custom_command(TARGET arp_cold_texture_initialization_browser_smoke POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/cold_texture_initialization_browser.html"
        "$<TARGET_FILE_DIR:arp_cold_texture_initialization_browser_smoke>/cold_texture_initialization_browser.html")
    if(ARP_WEBGPU_BROWSER_EXECUTABLE)
        add_test(NAME arp_cold_texture_initialization_browser_smoke
            COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/cold_texture_initialization_browser_smoke.py"
            --directory "$<TARGET_FILE_DIR:arp_cold_texture_initialization_browser_smoke>"
            --browser "${ARP_WEBGPU_BROWSER_EXECUTABLE}"
            --output "${CMAKE_CURRENT_BINARY_DIR}/cold-texture-browser")
        set_tests_properties(arp_cold_texture_initialization_browser_smoke PROPERTIES TIMEOUT 70)
    endif()
endif()

