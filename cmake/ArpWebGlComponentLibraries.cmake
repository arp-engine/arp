# Production implementation components shared by root runtime and integration validation.
include("${CMAKE_CURRENT_LIST_DIR}/ArpWebMemoryViews.cmake")
function(arp_webgl_track_preload_inputs target)
    foreach(directory IN LISTS ARGN)
        if(IS_DIRECTORY "${directory}")
            file(GLOB_RECURSE preload_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES false "${directory}/*")
        else()
            set(preload_inputs "${directory}")
        endif()
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${preload_inputs})
    endforeach()
endfunction()

function(arp_add_webgl_component_libraries)
    set(arp_component_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    set(ARP_THIRD_PARTY_DIR "${arp_component_root}/3rd")
    include("${arp_component_root}/cmake/ArpMimalloc.cmake")
    add_library(arp_core_foundation STATIC
        "${arp_component_root}/src/core/text/text_decoder.cpp"
        "${arp_component_root}/src/core/time/deadline_waiter.cpp"
        "${arp_component_root}/src/core/memory/cpu_allocator.cpp"
        "${arp_component_root}/src/core/memory/shared_fixed_storage.cpp"
        "${arp_component_root}/src/core/runtime/completion_queue.cpp"
        "${arp_component_root}/src/core/runtime/work_service.cpp"
        "${arp_component_root}/src/core/hash/sha256.cpp"
        "${arp_component_root}/src/core/encoding/base64.cpp"
    )
    target_include_directories(arp_core_foundation PUBLIC "${arp_component_root}/src")
    target_link_libraries(arp_core_foundation PUBLIC arp_mimalloc)
    target_compile_features(arp_core_foundation PUBLIC cxx_std_17)
    target_compile_definitions(arp_core_foundation PUBLIC ARP_STATIC_LINK=1)
    target_compile_options(arp_core_foundation PUBLIC -fexceptions)
    target_link_options(arp_core_foundation PUBLIC -fexceptions)
    include("${arp_component_root}/cmake/ArpNetworkHttpTransport.cmake")
    arp_add_network_http_transport("${arp_component_root}")
    add_library(arp_core STATIC
        "${arp_component_root}/src/core/io/file_io.cpp"
        "${arp_component_root}/src/core/io/blocking_file_reader.cpp"
        "${arp_component_root}/src/core/io/file_service.cpp"
        "${arp_component_root}/src/core/io/thread_pool_file_backend.cpp"
        "${arp_component_root}/src/core/io/memory_file_backend.cpp"
        "${arp_component_root}/src/core/io/mounted_file_backend.cpp"
        "${arp_component_root}/src/core/io/file_query_contract.cpp"
        "${arp_component_root}/src/core/io/http_file_contract.cpp"
        "${arp_component_root}/src/core/io/http_file_backend.cpp"
        "${arp_component_root}/src/core/io/workspace_file_backend.cpp"
        "${arp_component_root}/src/core/io/native_directory_file_backend.cpp"
        "${arp_component_root}/src/core/io/detail/native_directory_access.cpp"
        "${arp_component_root}/src/core/runtime/async_runtime.cpp"
    )
    target_include_directories(arp_core PUBLIC "${arp_component_root}/src")
    target_include_directories(arp_core PRIVATE "${arp_component_root}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_link_libraries(arp_core PUBLIC arp_core_foundation arp_network_http_transport)
    target_compile_features(arp_core PUBLIC cxx_std_17)
    target_compile_definitions(arp_core PUBLIC ARP_STATIC_LINK=1)
    target_compile_options(arp_core PUBLIC -fexceptions)
    target_link_options(arp_core PUBLIC -fexceptions)
    include("${arp_component_root}/cmake/ArpRenderWorldContracts.cmake")
    arp_add_render_world_contracts()
    add_library(arp_fkyaml_headers INTERFACE)
    target_include_directories(arp_fkyaml_headers INTERFACE "${arp_component_root}/3rd/fkYAML/include")
    include("${arp_component_root}/cmake/ArpShaderLibrary.cmake")
    arp_add_shader_library(arp_shader arp_core arp_fkyaml_headers)
    include("${arp_component_root}/cmake/ArpRhiContractLibraries.cmake")
    add_library(arp_rhi_contracts INTERFACE)
    target_include_directories(arp_rhi_contracts INTERFACE "${arp_component_root}/src")
    target_link_libraries(arp_rhi_contracts INTERFACE arp_core arp_fkyaml_headers)
    arp_add_rhi_semantics_library()
    add_library(arp_rhi STATIC
        "${arp_component_root}/src/rhi/frontend/device/device_runtime.cpp"
        "${arp_component_root}/src/rhi/frontend/transfer/index_range_copy.cpp"
        "${arp_component_root}/src/rhi/frontend/submission/gpu_queue.cpp"
        "${arp_component_root}/src/rhi/frontend/command/command_recording.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_creation.cpp"
        "${arp_component_root}/src/rhi/frontend/device/device_resource_registration.cpp"
        "${arp_component_root}/src/rhi/frontend/device/gpu_device.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_validation.cpp"
        "${arp_component_root}/src/rhi/frontend/query/query_observation.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_single_entry_input.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_graphics_input.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_lowering_input.cpp"
        "${arp_component_root}/src/rhi/frontend/resource/resource_identity.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_package_reflection.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/generated_shader_package_input.cpp"
        "${arp_component_root}/src/rhi/frontend/descriptor/descriptor_descriptors.cpp"
        "${arp_component_root}/src/rhi/frontend/descriptor/descriptor_completed_texture.cpp"
        "${arp_component_root}/src/rhi/frontend/descriptor/descriptor_set.cpp"
        "${arp_component_root}/src/rhi/frontend/descriptor/descriptor_original_buffer_range.cpp"
        "${arp_component_root}/src/rhi/frontend/pipeline/pipeline_cache.cpp"
        "${arp_component_root}/src/rhi/frontend/descriptor/descriptor_cache.cpp"
    )
    target_include_directories(arp_rhi PUBLIC "${arp_component_root}/src")
    target_link_libraries(arp_rhi PUBLIC arp_rhi_contracts arp_rhi_semantics arp_core)
    target_link_libraries(arp_rhi PRIVATE arp_shader)
    arp_add_rhi_conformance_library()
    include("${arp_component_root}/cmake/ArpWebGlRuntime.cmake")
    arp_add_webgl_runtime(arp_core arp_shader)
    target_link_libraries(arp_rhi_webgl PUBLIC arp_rhi)
    add_library(arp_ordered_graphics STATIC
        "${arp_component_root}/src/renderer/render_graph/original_frame_graph_execution.cpp"
        "${arp_component_root}/src/renderer/render_graph/compiled_retirement_source.cpp"
        "${arp_component_root}/src/renderer/render_graph/frame_graph_ordered_execution.cpp"
        "${arp_component_root}/src/renderer/render_graph/frame_graph_resource_pool.cpp"
        "${arp_component_root}/src/renderer/render_graph/frame_graph_uniform_ring_buffer.cpp"
        "${arp_component_root}/src/renderer/render_graph/render_graph.cpp"
        "${arp_component_root}/src/renderer/render_graph/transient_resource_allocator.cpp"
        "${arp_component_root}/src/platform/common/render_system_ordered_graphics.cpp")
    target_link_libraries(arp_ordered_graphics PUBLIC arp_rhi)
    arp_add_rhi_conformance_graph_fixture(arp_ordered_graphics)
    add_library(arp_platform STATIC
        "${arp_component_root}/src/platform/web/render_system_webgl.cpp")
    target_link_libraries(arp_platform PUBLIC arp_rhi_webgl arp_ordered_graphics)
    include("${arp_component_root}/cmake/ArpReflectionLibrary.cmake")
    arp_add_reflection_library(arp_reflection arp_core arp_fkyaml_headers)
    # Original product implementations, with no asset importer/editor/native
    # graphics dependency. The same classes are used by the native 2D target.
    add_library(arp_sprite_product STATIC
        "${arp_component_root}/src/renderer/pipeline/basic_forward_contract.cpp"
        "${arp_component_root}/src/renderer/pipeline/basic_forward_pipeline.cpp"
        "${arp_component_root}/src/renderer/shader_package_reflection.cpp"
        "${arp_component_root}/src/renderer/pipeline/render_pipeline.cpp"
        "${arp_component_root}/src/ui/ui_bitmap_font_resource.cpp"
        "${arp_component_root}/src/renderer/gui/gui_ordered_renderer.cpp"
        "${arp_component_root}/src/assets/image_decoder.cpp"
        "${arp_component_root}/src/resource/resource_contract.cpp"
        "${arp_component_root}/src/resource/material_content_fingerprint.cpp"
        "${arp_component_root}/src/resource/resource_manager.cpp"
        "${arp_component_root}/src/resource/resource_domain.cpp"
        "${arp_component_root}/src/resource/resource_graph_plan.cpp"
        "${arp_component_root}/src/resource/resource_graph_executor.cpp"
        "${arp_component_root}/src/resource/shader_artifact_resource.cpp"
        "${arp_component_root}/src/2d/sprite_resources.cpp"
        "${arp_component_root}/src/renderer/scene_2d_renderer.cpp"
        "${arp_component_root}/src/renderer/scene_2d_ordered.cpp")
    target_include_directories(arp_sprite_product PRIVATE "${arp_component_root}/3rd/stb")
    target_link_libraries(arp_sprite_product PUBLIC arp_ordered_graphics arp_reflection arp_render_world_contracts)
endfunction()
