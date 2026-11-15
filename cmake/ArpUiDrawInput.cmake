include_guard(GLOBAL)

add_executable(arp_ui_scene_draw_input_tests tests/contract/ui_scene_draw_input_tests.cpp)
target_link_libraries(arp_ui_scene_draw_input_tests PRIVATE
    arp_render_world_contracts arp_render_graph arp_rhi_null arp_shader arp_fkyaml_headers arp_test_null_hidden_frame)
target_include_directories(arp_ui_scene_draw_input_tests PRIVATE .)
target_compile_definitions(arp_ui_scene_draw_input_tests PRIVATE ARP_STATIC_LINK=1)

add_executable(arp_custom_render_frame_workload_tests
    tests/integration/custom_render_frame_workload_tests.cpp)
target_include_directories(arp_custom_render_frame_workload_tests PRIVATE .)

target_link_libraries(arp_custom_render_frame_workload_tests PRIVATE arp_renderer arp_rhi_null)
target_compile_definitions(arp_custom_render_frame_workload_tests PRIVATE
    ARP_STATIC_LINK=1 ARP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

foreach(target IN ITEMS arp_ui_scene_draw_input_tests arp_custom_render_frame_workload_tests)
    if(MSVC)
        target_compile_options(${target} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endif()
    arp_add_mingw_static_runtime(${target})
endforeach()
add_test(NAME arp_ui_scene_draw_input_contract COMMAND arp_ui_scene_draw_input_tests)
add_test(NAME arp_ui_scene_draw_input_null_hidden_frame
    COMMAND arp_ui_scene_draw_input_tests --null-hidden-frame)
set_tests_properties(arp_ui_scene_draw_input_null_hidden_frame PROPERTIES
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME arp_custom_render_frame_workload_contract COMMAND arp_custom_render_frame_workload_tests)
set_tests_properties(arp_ui_scene_draw_input_contract arp_ui_scene_draw_input_null_hidden_frame
    arp_custom_render_frame_workload_contract PROPERTIES TIMEOUT 30 LABELS "render-world;ui;ownership;contract")
