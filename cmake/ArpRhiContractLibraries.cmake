# Shared source ownership for root and standalone WebGL production builds.
include_guard(GLOBAL)

function(arp_add_rhi_semantics_library)
    add_library(arp_rhi_semantics
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/bindless_lowering.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/gpu_timing_lowering.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/native_backend_capabilities.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/native_command_lowering.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/native_pipeline_state_lowering.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/native_platform_lifecycle_lowering.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/push_constant_validation.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/viewport_scissor_validation.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/vulkan_device_capability_query.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/webgpu_canvas_lifecycle_bridge.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/semantics/webgpu_runtime_capability_bridge.cpp"
    )
    target_include_directories(arp_rhi_semantics PUBLIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src")
    target_link_libraries(arp_rhi_semantics PUBLIC arp_rhi_contracts arp_core)
endfunction()

function(arp_add_rhi_conformance_library)
    add_library(arp_rhi_conformance
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/frame_resource_accounting.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/memory_lifetime_validation.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/clear_workload.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/sampled_workload.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/storage_mrt_workload.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/matrix.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/rhi/conformance/runner.cpp"
    )
    target_link_libraries(arp_rhi_conformance PUBLIC arp_rhi)
endfunction()

# Test-owned graph recording exercises production graph/RHI objects without
# adding a conformance dependency or workload API to the production graph.
function(arp_add_rhi_conformance_graph_fixture graph_target)
    add_library(arp_rhi_conformance_graph_fixture STATIC
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/fixtures/conformance_graph_recorder.cpp")
    target_include_directories(arp_rhi_conformance_graph_fixture PUBLIC
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    target_link_libraries(arp_rhi_conformance_graph_fixture PUBLIC ${graph_target} arp_rhi_conformance)
endfunction()
