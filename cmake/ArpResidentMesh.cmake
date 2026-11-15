add_executable(arp_resident_mesh_resource_tests tests/contract/resident_mesh_resource_tests.cpp)
target_link_libraries(arp_resident_mesh_resource_tests PRIVATE arp_rhi arp_rhi_null arp_test_null_hidden_frame)
target_include_directories(arp_resident_mesh_resource_tests PRIVATE .)
target_compile_options(arp_resident_mesh_resource_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_resident_mesh_resource_tests)
add_test(NAME arp_resident_mesh_resource_contract COMMAND arp_resident_mesh_resource_tests)
add_test(NAME arp_resident_mesh_resource_null_smoke COMMAND arp_resident_mesh_resource_tests --null-hidden-frame)
set_tests_properties(arp_resident_mesh_resource_contract arp_resident_mesh_resource_null_smoke
    PROPERTIES TIMEOUT 30 LABELS "renderer;render-world;ownership;transfer"
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
if(Python3_EXECUTABLE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_test(NAME arp_resident_mesh_factory_access
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/resident_mesh_factory_access_tests.py"
            --compiler "${CMAKE_CXX_COMPILER}" --include-root "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_tests_properties(arp_resident_mesh_factory_access PROPERTIES TIMEOUT 30 LABELS "renderer;ownership;boundary")
endif()

if(TARGET arp_rhi_vulkan AND Python3_EXECUTABLE AND SLANGC_EXECUTABLE AND SPIRV_REFLECT_EXECUTABLE)
    set(resident_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/resident-mesh-shader")
    set(resident_shader_publication "${resident_shader_dir}/vertex_stream_instancing.artifact-set.yaml")
    add_custom_command(OUTPUT "${resident_shader_publication}"
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py"
            ${ARP_SHADER_TOOL_INPUT_ARGS} --slangc "${SLANGC_EXECUTABLE}"
            --spirv-reflect "${SPIRV_REFLECT_EXECUTABLE}" --fixture vertex_stream_instancing
            --graphics-module --out-dir "${resident_shader_dir}"
        DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES} scripts/compile_shaders.py
            tests/fixtures/vertex_stream_instancing.slang scripts/spirv_layout.py scripts/shader_bindings_codegen.py
        VERBATIM)
    add_custom_target(arp_resident_mesh_shader_fixture DEPENDS "${resident_shader_publication}")
    add_executable(arp_resident_mesh_vulkan_tests tests/integration/resident_mesh_vulkan_tests.cpp)
    target_link_libraries(arp_resident_mesh_vulkan_tests PRIVATE arp_rhi_vulkan arp_rhi arp_shader)
    target_include_directories(arp_resident_mesh_vulkan_tests PRIVATE .)
    target_compile_options(arp_resident_mesh_vulkan_tests PRIVATE -UNDEBUG)
    target_compile_definitions(arp_resident_mesh_vulkan_tests PRIVATE
        ARP_RESIDENT_MESH_SHADER_DIR="${resident_shader_dir}")
    add_dependencies(arp_resident_mesh_vulkan_tests arp_resident_mesh_shader_fixture)
    arp_add_mingw_static_runtime(arp_resident_mesh_vulkan_tests)
    if(WIN32 AND EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
        target_include_directories(arp_resident_mesh_vulkan_tests PRIVATE "C:/Program Files/RenderDoc")
        target_compile_definitions(arp_resident_mesh_vulkan_tests PRIVATE ARP_RENDERDOC_APP_AVAILABLE=1)
    endif()
    add_test(NAME arp_resident_mesh_vulkan_native COMMAND arp_resident_mesh_vulkan_tests)
    set_tests_properties(arp_resident_mesh_vulkan_native PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60 LABELS "renderer;render-world;ownership;native")
endif()
