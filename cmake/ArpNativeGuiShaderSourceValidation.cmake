include_guard(GLOBAL)

function(arp_add_native_gui_shader_source_validation)
    if(EMSCRIPTEN)
        if(NOT ARP_WEB_EXCEPTION_HANDLING STREQUAL "wasm" OR NOT SLANGC_EXECUTABLE)
            return()
        endif()
        set(directory "${CMAKE_CURRENT_BINARY_DIR}/gui-webgpu-shaders")
        set(publication "${directory}/gui_overlay.artifact-set.yaml")
        add_custom_command(OUTPUT "${publication}"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py"
                ${ARP_SHADER_TOOL_INPUT_ARGS} --slangc "${SLANGC_EXECUTABLE}"
                --module gui_overlay --out-dir "${directory}"
            DEPENDS shaders/gui/overlay.slang scripts/compile_shaders.py ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES}
            VERBATIM)
        add_custom_target(arp_gui_webgpu_shader_fixture DEPENDS "${publication}")
        add_executable(arp_gui_webgpu_smoke tests/integration/gui_webgpu_smoke.cpp)
        add_dependencies(arp_gui_webgpu_smoke arp_gui_webgpu_shader_fixture)
        target_include_directories(arp_gui_webgpu_smoke PRIVATE . src)
        target_link_libraries(arp_gui_webgpu_smoke PRIVATE arp_renderer arp_rhi arp_rhi_webgpu)
        target_compile_options(arp_gui_webgpu_smoke PRIVATE -UNDEBUG --use-port=emdawnwebgpu)
        target_link_options(arp_gui_webgpu_smoke PRIVATE -sJSPI -sEXIT_RUNTIME=1
            -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--preload-file=${directory}@/gui-webgpu-shaders"
            "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
            "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js")
        set_property(TARGET arp_gui_webgpu_smoke APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/gui_webgpu_browser.html"
            "${publication}")
        add_custom_command(TARGET arp_gui_webgpu_smoke POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/gui_webgpu_browser.html"
                "$<TARGET_FILE_DIR:arp_gui_webgpu_smoke>/gui_webgpu_browser.html")
        if(ARP_WEBGPU_BROWSER_EXECUTABLE)
            add_test(NAME arp_gui_webgpu_smoke
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/gui_webgpu_browser_smoke.py"
                    --directory "$<TARGET_FILE_DIR:arp_gui_webgpu_smoke>"
                    --browser "${ARP_WEBGPU_BROWSER_EXECUTABLE}"
                    --output "${CMAKE_CURRENT_BINARY_DIR}/gui-webgpu-browser")
            set_tests_properties(arp_gui_webgpu_smoke PROPERTIES TIMEOUT 70)
        endif()
        return()
    endif()
    if(NOT SLANGC_EXECUTABLE OR NOT SPIRV_REFLECT_EXECUTABLE)
        return()
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/native-gui-source-fixture")
    set(publication "${directory}/gui_overlay.artifact-set.yaml")
    add_custom_command(OUTPUT "${publication}"
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py" ${ARP_SHADER_TOOL_INPUT_ARGS}
            --slangc "${SLANGC_EXECUTABLE}" --spirv-reflect "${SPIRV_REFLECT_EXECUTABLE}"
            --out-dir "${directory}" --module gui_overlay --graphics-module
        DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES} scripts/compile_shaders.py scripts/spirv_layout.py scripts/shader_bindings_codegen.py
            shaders/gui/overlay.slang "${SLANGC_EXECUTABLE}" "${SPIRV_REFLECT_EXECUTABLE}"
        VERBATIM)
    add_custom_target(arp_native_gui_shader_source_fixture DEPENDS "${publication}")
    add_executable(arp_renderer_prepared_shader_tests tests/contract/renderer_prepared_shader_tests.cpp)
    target_link_libraries(arp_renderer_prepared_shader_tests PRIVATE arp_2d_renderer)
    target_include_directories(arp_renderer_prepared_shader_tests PRIVATE . src)
    if(APPLE)
        target_link_libraries(arp_renderer_prepared_shader_tests PRIVATE
            arp_renderer arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d)
        target_link_libraries(arp_renderer_prepared_shader_tests PRIVATE arp_rhi_null)
    else()
        target_link_libraries(arp_renderer_prepared_shader_tests PRIVATE
            arp_renderer "$<LINK_GROUP:RESCAN,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_ui_render_resources,arp_sprite_resources>"
            "$<LINK_GROUP:RESCAN,arp_renderer_rhi_contracts,arp_rhi,arp_rhi_semantics,arp_rhi_null,arp_rhi_conformance>")
    endif()
    target_compile_options(arp_renderer_prepared_shader_tests PRIVATE -UNDEBUG)
    arp_add_mingw_static_runtime(arp_renderer_prepared_shader_tests)
    add_dependencies(arp_renderer_prepared_shader_tests arp_native_gui_shader_source_fixture)
    add_test(NAME arp_renderer_prepared_shader_tests COMMAND arp_renderer_prepared_shader_tests "${directory}")
    add_test(NAME arp_renderer_prepared_shader_null_smoke COMMAND arp_renderer_prepared_shader_tests "${directory}" --smoke)
    set_tests_properties(arp_renderer_prepared_shader_tests arp_renderer_prepared_shader_null_smoke
        PROPERTIES TIMEOUT 120 LABELS "renderer;shader;io;null;smoke")
    if(TARGET arp_rhi_vulkan)
        target_compile_definitions(arp_renderer_prepared_shader_tests PRIVATE ARP_GUI_VULKAN_SMOKE=1)
        target_link_libraries(arp_renderer_prepared_shader_tests PRIVATE arp_rhi_vulkan)
        if(WIN32 AND EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
            target_include_directories(arp_renderer_prepared_shader_tests PRIVATE "C:/Program Files/RenderDoc")
            target_compile_definitions(arp_renderer_prepared_shader_tests PRIVATE ARP_RENDERDOC_APP_AVAILABLE=1)
        endif()
        add_test(NAME arp_gui_vulkan_retention_smoke
            COMMAND arp_renderer_prepared_shader_tests "${directory}" --vulkan)
        set_tests_properties(arp_gui_vulkan_retention_smoke PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS "renderer;gui;vulkan;native-retention;smoke")
    endif()
    if(TARGET arp_build_a_queen_scene)
        add_executable(arp_queen_native_shader_sources_tests tests/contract/queen_native_shader_sources_tests.cpp)
        target_include_directories(arp_queen_native_shader_sources_tests PRIVATE . src)
        if(APPLE)
            target_link_libraries(arp_queen_native_shader_sources_tests PRIVATE arp_build_a_queen_scene
                arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d
                arp_renderer_rhi_contracts arp_rhi arp_rhi_semantics)
        else()
            target_link_libraries(arp_queen_native_shader_sources_tests PRIVATE arp_build_a_queen_scene
                "$<LINK_GROUP:RESCAN,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_ui_render_resources,arp_sprite_resources>"
                "$<LINK_GROUP:RESCAN,arp_renderer_rhi_contracts,arp_rhi,arp_rhi_semantics,arp_rhi_null,arp_rhi_conformance>")
        endif()
        target_compile_options(arp_queen_native_shader_sources_tests PRIVATE -UNDEBUG)
        arp_add_mingw_static_runtime(arp_queen_native_shader_sources_tests)
        add_dependencies(arp_queen_native_shader_sources_tests arp_compile_shaders)
        add_test(NAME arp_queen_native_shader_host_http_smoke
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/queen_native_shader_host_http_smoke.py"
                "$<TARGET_FILE:arp_build_a_queen>" "${CMAKE_CURRENT_BINARY_DIR}/shaders")
        set_tests_properties(arp_queen_native_shader_host_http_smoke PROPERTIES
            TIMEOUT 180 RUN_SERIAL TRUE LABELS "example;shader;io;vulkan;smoke")
        add_test(NAME arp_queen_native_shader_sources_tests COMMAND arp_queen_native_shader_sources_tests "${CMAKE_CURRENT_BINARY_DIR}/shaders")
        add_test(NAME arp_queen_native_shader_sources_smoke COMMAND arp_queen_native_shader_sources_tests "${CMAKE_CURRENT_BINARY_DIR}/shaders" --smoke)
        set_tests_properties(arp_queen_native_shader_sources_tests arp_queen_native_shader_sources_smoke
            PROPERTIES TIMEOUT 120 LABELS "shader;resource;io;example;smoke")
    endif()
endfunction()
cmake_language(DEFER CALL arp_add_native_gui_shader_source_validation)
