include_guard(GLOBAL)

# The logical queue adapter is a scene-domain module, never a renderer source.
# Also correct the generated source inventory when it sees the relocated file.
get_target_property(_arp_metadata_scene_sources arp_scene SOURCES)
list(FILTER _arp_metadata_scene_sources EXCLUDE REGEX "(^|/)scene_runtime_metadata\\.cpp$")
set_property(TARGET arp_scene PROPERTY SOURCES "${_arp_metadata_scene_sources}")
add_library(arp_scene_runtime_metadata STATIC
    src/scene/presentation/scene_runtime_metadata.cpp)
target_include_directories(arp_scene_runtime_metadata PUBLIC src)
target_link_libraries(arp_scene_runtime_metadata PUBLIC
    arp_scene arp_3d arp_2d arp_ui_runtime)
target_compile_definitions(arp_scene_runtime_metadata PUBLIC ARP_STATIC_LINK=1)

# The former empty world draw is explicitly test-only and refuses native devices.
add_library(arp_scene_runtime_null_fixture STATIC
    tests/fixtures/scene_runtime_null_pipeline.cpp)
target_include_directories(arp_scene_runtime_null_fixture PUBLIC . src)
target_link_libraries(arp_scene_runtime_null_fixture PUBLIC arp_renderer arp_rhi_null)
target_compile_definitions(arp_scene_runtime_null_fixture PUBLIC ARP_STATIC_LINK=1)

foreach(contract IN ITEMS renderer_frame pipeline_payload custom_pipeline)
    add_executable(arp_scene_runtime_${contract}_tests
        tests/integration/scene_runtime_${contract}_tests.cpp)
    target_link_libraries(arp_scene_runtime_${contract}_tests PRIVATE
        arp_scene_runtime_metadata arp_scene_runtime_null_fixture arp_script_runtime)
    target_compile_definitions(arp_scene_runtime_${contract}_tests PRIVATE
        ARP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(MSVC)
        target_compile_options(arp_scene_runtime_${contract}_tests PRIVATE /UNDEBUG)
    else()
        target_compile_options(arp_scene_runtime_${contract}_tests PRIVATE -UNDEBUG)
    endif()
    arp_add_mingw_static_runtime(arp_scene_runtime_${contract}_tests)
    add_test(NAME arp_scene_runtime_${contract}_contract
        COMMAND arp_scene_runtime_${contract}_tests)
    set_tests_properties(arp_scene_runtime_${contract}_contract PROPERTIES
        TIMEOUT 30 LABELS "render-world;scene-runtime;contract")
endforeach()

add_executable(arp_render_frame_director_tests
    tests/integration/render_frame_director_tests.cpp)
target_link_libraries(arp_render_frame_director_tests PRIVATE
    arp_scene_runtime_metadata arp_scene_runtime_null_fixture arp_script_runtime)
if(MSVC)
    target_compile_options(arp_render_frame_director_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_render_frame_director_tests PRIVATE -UNDEBUG)
endif()
arp_add_mingw_static_runtime(arp_render_frame_director_tests)
add_test(NAME arp_render_frame_director_contract COMMAND arp_render_frame_director_tests)
set_tests_properties(arp_render_frame_director_contract PROPERTIES
    TIMEOUT 30 LABELS "render-world;scene-runtime;contract")

foreach(consumer IN ITEMS arp_scene_runtime_rhi_planner_tests
        arp_render_frame_intent_ownership_tests arp_ui_scene_runtime_smoke)
    if(TARGET ${consumer})
        target_link_libraries(${consumer} PRIVATE arp_scene_runtime_metadata)
    endif()
endforeach()
target_link_libraries(arp_scene_runtime_rhi_planner_tests PRIVATE arp_scene_runtime_null_fixture)

add_test(NAME arp_scene_runtime_architecture_boundary_contract
    COMMAND arp_architecture_boundary_tests --scene-runtime-planning)
set_tests_properties(arp_scene_runtime_architecture_boundary_contract PROPERTIES
    TIMEOUT 30 LABELS "render-world;scene-runtime;contract;tooling")
