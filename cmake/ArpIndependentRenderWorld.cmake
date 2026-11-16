include_guard(GLOBAL)

if(NOT CMAKE_CROSSCOMPILING AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_test(NAME arp_public_render_header_delivery_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_LIST_DIR}/../tests/tooling/public_render_header_delivery_smoke.py"
            --compiler "${CMAKE_CXX_COMPILER}")
    set_tests_properties(arp_public_render_header_delivery_smoke PROPERTIES
        TIMEOUT 240 LABELS "render-world;public-headers;smoke")
endif()

# These existing animation fixtures evaluate the operation under assert().
# Keep that evaluation enabled in Release as well as Debug configurations.
function(arp_enable_prepared_animation_assertions)
    foreach(target arp_foot_ik_tests arp_animation_pose_blend_tests)
        if(MSVC)
            target_compile_options(${target} PRIVATE /UNDEBUG)
        else()
            target_compile_options(${target} PRIVATE -UNDEBUG)
        endif()
    endforeach()
endfunction()
cmake_language(DEFER CALL arp_enable_prepared_animation_assertions)

# The tree is core-only geometry, shared by authoring and render registries.
# Remove it from the generated arp_3d source list so there is one implementation.
get_target_property(_arp_scene_sources arp_3d SOURCES)
list(FILTER _arp_scene_sources EXCLUDE REGEX "(^|/)dynamic_aabb_tree\\.cpp$")
list(FILTER _arp_scene_sources EXCLUDE REGEX "(^|/)bvh\\.cpp$")
list(FILTER _arp_scene_sources EXCLUDE REGEX "(^|/)cloud_types\\.cpp$")
list(FILTER _arp_scene_sources EXCLUDE REGEX "(^|/)fog_types\\.cpp$")
set_property(TARGET arp_3d PROPERTY SOURCES "${_arp_scene_sources}")
include("${CMAKE_CURRENT_LIST_DIR}/ArpRenderWorldContracts.cmake")
arp_add_render_world_contracts()
target_link_libraries(arp_3d PUBLIC arp_render_spatial arp_cloud_value_contracts arp_fog_value_contracts)
target_link_libraries(arp_renderer PUBLIC arp_render_world_contracts)

# Scene traversal and identity mapping remain on the publishing side.
add_library(arp_scene_render_publisher INTERFACE)
target_include_directories(arp_scene_render_publisher INTERFACE "${CMAKE_CURRENT_LIST_DIR}/../src")
target_link_libraries(arp_scene_render_publisher INTERFACE arp_scene arp_render_world_contracts)

add_library(arp_3d_render_capture INTERFACE)
target_link_libraries(arp_3d_render_capture INTERFACE arp_3d arp_scene_render_publisher)

add_library(arp_renderer_animation INTERFACE)
target_link_libraries(arp_renderer_animation INTERFACE arp_animation arp_assets arp_render_world_contracts)

# Producer-only animation intent adapter combines the existing scene mapping
# with immutable playback facts; GPU consumers never depend on this target.
add_library(arp_animated_scene_render_publisher INTERFACE)
target_link_libraries(arp_animated_scene_render_publisher INTERFACE arp_3d_render_capture arp_renderer_animation)

add_executable(arp_animated_render_world_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/animated_render_world_tests.cpp")
target_include_directories(arp_animated_render_world_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/..")
target_link_libraries(arp_animated_render_world_tests PRIVATE arp_animated_scene_render_publisher arp_rhi_null arp_shader arp_fkyaml_headers arp_test_null_hidden_frame arp_script_runtime)
if(MSVC)
    target_compile_options(arp_animated_render_world_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_animated_render_world_tests PRIVATE -UNDEBUG)
endif()
if(MINGW)
    target_link_options(arp_animated_render_world_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_animated_render_world_contract COMMAND arp_animated_render_world_tests)
add_test(NAME arp_animated_render_world_null_hidden_frame COMMAND arp_animated_render_world_tests --null-hidden-frame)
set_tests_properties(arp_animated_render_world_contract arp_animated_render_world_null_hidden_frame
    PROPERTIES TIMEOUT 30 LABELS "render-world;animation;ownership;contract"
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(arp_animation_pose_capture_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/animation_pose_capture_tests.cpp")
target_include_directories(arp_animation_pose_capture_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/..")
target_link_libraries(arp_animation_pose_capture_tests PRIVATE arp_renderer_animation arp_rhi_null arp_shader arp_fkyaml_headers arp_test_null_hidden_frame)
if(MSVC)
    target_compile_options(arp_animation_pose_capture_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_animation_pose_capture_tests PRIVATE -UNDEBUG)
endif()
if(MINGW)
    target_link_options(arp_animation_pose_capture_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_animation_pose_capture_contract COMMAND arp_animation_pose_capture_tests)
add_test(NAME arp_animation_pose_capture_null_hidden_frame COMMAND arp_animation_pose_capture_tests --null-hidden-frame)
set_tests_properties(arp_animation_pose_capture_contract arp_animation_pose_capture_null_hidden_frame
    PROPERTIES TIMEOUT 30 LABELS "render-world;animation;ownership;contract")
set_tests_properties(arp_animation_pose_capture_null_hidden_frame
    PROPERTIES WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(arp_animator_playback_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/animator_playback_tests.cpp")
target_include_directories(arp_animator_playback_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/..")
target_link_libraries(arp_animator_playback_tests PRIVATE arp_animation arp_assets)
if(MSVC)
    target_compile_options(arp_animator_playback_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_animator_playback_tests PRIVATE -UNDEBUG)
endif()
if(MINGW)
    target_link_options(arp_animator_playback_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_animator_playback_contract COMMAND arp_animator_playback_tests)
add_test(NAME arp_animator_playback_smoke COMMAND arp_animator_playback_tests --smoke)
set_tests_properties(arp_animator_playback_contract arp_animator_playback_smoke
    PROPERTIES TIMEOUT 30 LABELS "render-world;animation;contract")

add_executable(arp_light_render_capture_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/light_render_capture_tests.cpp")
target_link_libraries(arp_light_render_capture_tests PRIVATE arp_3d_render_capture arp_script_runtime)
if(MSVC)
    target_compile_options(arp_light_render_capture_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_light_render_capture_tests PRIVATE -UNDEBUG)
endif()
if(MINGW)
    target_link_options(arp_light_render_capture_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_light_render_capture_contract COMMAND arp_light_render_capture_tests)
set_tests_properties(arp_light_render_capture_contract PROPERTIES TIMEOUT 30 LABELS "render-world;contract;scene-publisher")

add_executable(arp_surface_render_capture_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/surface_render_capture_tests.cpp")
target_link_libraries(arp_surface_render_capture_tests PRIVATE arp_3d_render_capture arp_renderer arp_rhi_null arp_shader arp_fkyaml_headers arp_script_runtime)
target_include_directories(arp_surface_render_capture_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/..")
if(MSVC)
    target_compile_options(arp_surface_render_capture_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_surface_render_capture_tests PRIVATE -UNDEBUG)
endif()
if(MINGW)
    target_link_options(arp_surface_render_capture_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_surface_render_capture_contract COMMAND arp_surface_render_capture_tests)
add_test(NAME arp_surface_render_capture_null_hidden_frame COMMAND arp_surface_render_capture_tests --null-hidden-frame)
set_tests_properties(arp_surface_render_capture_contract arp_surface_render_capture_null_hidden_frame
    PROPERTIES TIMEOUT 30 LABELS "render-world;contract;ownership;scene-publisher"
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(arp_independent_render_world_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/independent_render_world_tests.cpp")
target_link_libraries(arp_independent_render_world_tests PRIVATE arp_render_world_contracts arp_rhi_null arp_shader arp_fkyaml_headers)
if(MINGW)
    target_link_options(arp_independent_render_world_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
target_compile_definitions(arp_independent_render_world_tests PRIVATE ARP_STATIC_LINK=1)
if(MSVC)
    target_compile_options(arp_independent_render_world_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_independent_render_world_tests PRIVATE -UNDEBUG)
endif()
add_test(NAME arp_independent_render_world_tests COMMAND arp_independent_render_world_tests)

add_test(NAME arp_independent_render_world_null_hidden_frame
    COMMAND arp_independent_render_world_tests --null-hidden-frame)
set_tests_properties(arp_independent_render_world_tests arp_independent_render_world_null_hidden_frame
    PROPERTIES TIMEOUT 30 LABELS "render-world;contract")

set_tests_properties(arp_independent_render_world_null_hidden_frame
    PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_test(NAME arp_independent_render_world_boundaries
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tests/tooling/independent_render_world_boundary_tests.py")
set_tests_properties(arp_independent_render_world_boundaries PROPERTIES TIMEOUT 30 LABELS "render-world;tooling")

add_executable(arp_scene_render_publisher_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/contract/scene_render_publisher_tests.cpp")
target_link_libraries(arp_scene_render_publisher_tests PRIVATE arp_scene_render_publisher arp_rhi_null arp_shader arp_fkyaml_headers)
target_compile_definitions(arp_scene_render_publisher_tests PRIVATE ARP_STATIC_LINK=1)
if(MINGW)
    target_link_options(arp_scene_render_publisher_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
if(MSVC)
    target_compile_options(arp_scene_render_publisher_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_scene_render_publisher_tests PRIVATE -UNDEBUG)
endif()
add_test(NAME arp_scene_render_publisher_contract COMMAND arp_scene_render_publisher_tests)
add_test(NAME arp_scene_render_publisher_null_hidden_frame COMMAND arp_scene_render_publisher_tests --null-hidden-frame)
set_tests_properties(arp_scene_render_publisher_contract arp_scene_render_publisher_null_hidden_frame
    PROPERTIES TIMEOUT 30 LABELS "render-world;contract;scene-publisher")
set_tests_properties(arp_scene_render_publisher_null_hidden_frame PROPERTIES WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

# UI tree/style interpretation stays in ui; the owning command result and GPU
# include closure remain independent from Canvas, GameObject and Component.
add_executable(arp_ui_draw_ownership_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/integration/ui_text_style_font_token_tests.cpp")
target_link_libraries(arp_ui_draw_ownership_tests PRIVATE arp_ui_runtime arp_script_runtime)
target_compile_definitions(arp_ui_draw_ownership_tests PRIVATE ARP_STATIC_LINK=1)
if(MINGW)
    target_link_options(arp_ui_draw_ownership_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
if(MSVC)
    target_compile_options(arp_ui_draw_ownership_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_ui_draw_ownership_tests PRIVATE -UNDEBUG)
endif()
add_test(NAME arp_ui_draw_ownership_contract COMMAND arp_ui_draw_ownership_tests)
set_tests_properties(arp_ui_draw_ownership_contract PROPERTIES TIMEOUT 30 LABELS "render-world;ui;ownership;contract")

# Planning keeps value-only renderer metadata after the legacy extraction
# scope ends. The fixture constructs that scope and destroys it before reads.
add_executable(arp_render_frame_intent_ownership_tests
    "${CMAKE_CURRENT_LIST_DIR}/../tests/integration/render_frame_payload_adapter_tests.cpp")
target_include_directories(arp_render_frame_intent_ownership_tests PRIVATE .)

target_link_libraries(arp_render_frame_intent_ownership_tests PRIVATE arp_renderer arp_script_runtime)
target_compile_definitions(arp_render_frame_intent_ownership_tests PRIVATE ARP_STATIC_LINK=1)
if(MINGW)
    target_link_options(arp_render_frame_intent_ownership_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
if(MSVC)
    target_compile_options(arp_render_frame_intent_ownership_tests PRIVATE /UNDEBUG)
else()
    target_compile_options(arp_render_frame_intent_ownership_tests PRIVATE -UNDEBUG)
endif()
add_test(NAME arp_render_frame_intent_ownership_contract COMMAND arp_render_frame_intent_ownership_tests)
set_tests_properties(arp_render_frame_intent_ownership_contract
    PROPERTIES TIMEOUT 30 LABELS "render-world;ownership;contract")
