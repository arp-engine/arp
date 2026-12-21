include_guard(GLOBAL)

add_executable(arp_particle_scene_draw_input_tests tests/contract/particle_scene_draw_input_tests.cpp)
target_link_libraries(arp_particle_scene_draw_input_tests PRIVATE arp_2d_renderer arp_renderer arp_rhi_null)
target_include_directories(arp_particle_scene_draw_input_tests PRIVATE .)
target_compile_definitions(arp_particle_scene_draw_input_tests PRIVATE
    ARP_STATIC_LINK=1 ARP_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders")
if(MSVC)
    target_compile_options(arp_particle_scene_draw_input_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_particle_scene_draw_input_tests PRIVATE -UNDEBUG)
endif()
arp_add_mingw_static_runtime(arp_particle_scene_draw_input_tests)
if(TARGET arp_compile_shaders)
    add_dependencies(arp_particle_scene_draw_input_tests arp_compile_shaders)
endif()
add_test(NAME arp_particle_scene_draw_input_contract COMMAND arp_particle_scene_draw_input_tests)
add_test(NAME arp_particle_scene_draw_input_null_hidden_frame
    COMMAND arp_particle_scene_draw_input_tests --null-hidden-frame)
set_tests_properties(arp_particle_scene_draw_input_contract arp_particle_scene_draw_input_null_hidden_frame
    PROPERTIES TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    LABELS "render-world;particles;ownership;contract")

add_test(NAME arp_particle_shader_contract COMMAND arp_shader_tests --particle-shaders)
set_tests_properties(arp_particle_shader_contract PROPERTIES TIMEOUT 30
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" LABELS "render-world;particles;shader;contract")
