get_filename_component(ARP_EDITOR_ENGINE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

add_library(arp_editor_cold_host_read STATIC io/editor_cold_host_read.cpp)
target_include_directories(arp_editor_cold_host_read PUBLIC "${ARP_EDITOR_ENGINE_ROOT}")
target_link_libraries(arp_editor_cold_host_read PUBLIC arp_core)
add_executable(arp_editor_cold_host_read_tests tests/cold_host_read_tests.cpp)
target_link_libraries(arp_editor_cold_host_read_tests PRIVATE arp_editor_cold_host_read)
target_compile_options(arp_editor_cold_host_read_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_cold_host_read_tests)
if(EMSCRIPTEN)
    target_link_options(arp_editor_cold_host_read_tests PRIVATE
        -sASSERTIONS=1 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=0 -sABORTING_MALLOC=0)
    find_program(ARP_EDITOR_COLD_HOST_NODE NAMES node REQUIRED)
endif()
add_test(NAME arp_editor_cold_host_read_tests
    COMMAND ${ARP_EDITOR_COLD_HOST_NODE} $<TARGET_FILE:arp_editor_cold_host_read_tests>)
add_test(NAME arp_editor_cold_host_read_smoke
    COMMAND ${ARP_EDITOR_COLD_HOST_NODE} $<TARGET_FILE:arp_editor_cold_host_read_tests> --smoke)
set_tests_properties(arp_editor_cold_host_read_tests arp_editor_cold_host_read_smoke PROPERTIES
    TIMEOUT 60 LABELS "editor;io;cold-host")

if(NOT EMSCRIPTEN)
    # Offline converter IO only; no project authoring model enters the engine.
    add_library(arp_editor_migration_io STATIC tools/migration_io.cpp)
    target_include_directories(arp_editor_migration_io PUBLIC "${ARP_EDITOR_ENGINE_ROOT}")
    target_link_libraries(arp_editor_migration_io PUBLIC arp_cold_tool_files)
    add_executable(arp_editor_migration_io_tests tests/migration_io_tests.cpp)
    target_link_libraries(arp_editor_migration_io_tests PRIVATE arp_editor_migration_io)
    target_compile_options(arp_editor_migration_io_tests PRIVATE -UNDEBUG)
    arp_add_mingw_static_runtime(arp_editor_migration_io_tests)
    add_test(NAME arp_editor_migration_io_tests COMMAND arp_editor_migration_io_tests)
    add_test(NAME arp_editor_migration_io_smoke COMMAND arp_editor_migration_io_tests --smoke)
    set_tests_properties(arp_editor_migration_io_tests arp_editor_migration_io_smoke PROPERTIES
        TIMEOUT 90 LABELS "editor;tools;io;smoke")
endif()

add_subdirectory(project)

add_library(arp_editor_workspace_io STATIC remote/editor_workspace_protocol.cpp)
target_include_directories(arp_editor_workspace_io PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_include_directories(arp_editor_workspace_io PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
target_link_libraries(arp_editor_workspace_io PUBLIC arp_core arp_network)
if(NOT EMSCRIPTEN)
    target_sources(arp_editor_workspace_io PRIVATE remote/editor_workspace_server.cpp)
    add_executable(arp_editor_workspace_service tools/workspace_service_main.cpp)
    target_link_libraries(arp_editor_workspace_service PRIVATE arp_editor_workspace_io arp_editor_project)
    arp_add_mingw_static_runtime(arp_editor_workspace_service)
endif()

add_executable(arp_editor_workspace_protocol_tests tests/workspace_protocol_tests.cpp)
target_include_directories(arp_editor_workspace_protocol_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/fkYAML/include")
target_link_libraries(arp_editor_workspace_protocol_tests PRIVATE arp_editor_workspace_io)
target_compile_options(arp_editor_workspace_protocol_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_workspace_protocol_tests)
if(EMSCRIPTEN)
    target_link_options(arp_editor_workspace_protocol_tests PRIVATE "-sSTACK_SIZE=1048576"
        "-sSTACK_OVERFLOW_CHECK=2" "-sINITIAL_MEMORY=67108864" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_workspace_protocol_tests COMMAND arp_editor_workspace_protocol_tests)
add_test(NAME arp_editor_workspace_protocol_smoke COMMAND arp_editor_workspace_protocol_tests --smoke)
set_tests_properties(arp_editor_workspace_protocol_tests arp_editor_workspace_protocol_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;workspace")
if(WIN32)
    add_test(NAME arp_editor_workspace_protocol_native_smoke COMMAND arp_editor_workspace_protocol_tests --native --smoke)
    set_tests_properties(arp_editor_workspace_protocol_native_smoke PROPERTIES TIMEOUT 120 LABELS "editor;io;workspace;smoke")
    add_executable(arp_editor_workspace_server_tests tests/workspace_server_tests.cpp)
    add_executable(arp_editor_workspace_backend_tests tests/workspace_backend_tests.cpp)
    target_include_directories(arp_editor_workspace_backend_tests PRIVATE
        "${ARP_EDITOR_ENGINE_ROOT}/3rd/fkYAML/include"
        "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_link_libraries(arp_editor_workspace_backend_tests PRIVATE arp_editor_workspace_io)
    target_compile_options(arp_editor_workspace_backend_tests PRIVATE -UNDEBUG)
    arp_add_mingw_static_runtime(arp_editor_workspace_backend_tests)
    add_test(NAME arp_editor_workspace_backend_tests COMMAND arp_editor_workspace_backend_tests)
    add_test(NAME arp_editor_workspace_backend_smoke COMMAND arp_editor_workspace_backend_tests --smoke)
    set_tests_properties(arp_editor_workspace_backend_tests arp_editor_workspace_backend_smoke
        PROPERTIES TIMEOUT 180 LABELS "core;editor;io;workspace;http;smoke")
    target_include_directories(arp_editor_workspace_server_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/fkYAML/include")
    target_link_libraries(arp_editor_workspace_server_tests PRIVATE arp_editor_workspace_io)
    target_compile_options(arp_editor_workspace_server_tests PRIVATE -UNDEBUG)
    arp_add_mingw_static_runtime(arp_editor_workspace_server_tests)
    add_test(NAME arp_editor_workspace_server_tests COMMAND arp_editor_workspace_server_tests)
    add_test(NAME arp_editor_workspace_server_smoke COMMAND arp_editor_workspace_server_tests --smoke)
    set_tests_properties(arp_editor_workspace_server_tests arp_editor_workspace_server_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;workspace;http;smoke")
    add_test(NAME arp_editor_workspace_service_cli_smoke COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/workspace_service_cli_smoke.py" "$<TARGET_FILE:arp_editor_workspace_service>")
    set_tests_properties(arp_editor_workspace_service_cli_smoke PROPERTIES TIMEOUT 30 LABELS "editor;io;workspace;cli;smoke")
    add_test(NAME arp_editor_workspace_service_budget_tests COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/workspace_service_budget_tests.py" "$<TARGET_FILE:arp_editor_workspace_service>")
    add_test(NAME arp_editor_workspace_service_budget_smoke COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/workspace_service_budget_tests.py" "$<TARGET_FILE:arp_editor_workspace_service>" --smoke)
    set_tests_properties(arp_editor_workspace_service_budget_tests arp_editor_workspace_service_budget_smoke
        PROPERTIES TIMEOUT 45 LABELS "editor;io;workspace;cli;budget")
endif()

add_executable(arp_editor_browser_workspace_tests tests/browser_workspace_tests.cpp web/browser_workspace.cpp)
target_include_directories(arp_editor_browser_workspace_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}")
target_link_libraries(arp_editor_browser_workspace_tests PRIVATE arp_editor_project arp_editor_cold_host_read)
target_compile_options(arp_editor_browser_workspace_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_browser_workspace_tests)
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_browser_workspace_tests PRIVATE ARP_SOURCE_DIR="/archive-fixture")
    target_link_options(arp_editor_browser_workspace_tests PRIVATE
        -sASSERTIONS=1 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=0 -sABORTING_MALLOC=0
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/editor/web/project/project.arp.yaml@/archive-fixture/editor/web/project/project.arp.yaml\"")
else()
    target_compile_definitions(arp_editor_browser_workspace_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
add_test(NAME arp_editor_browser_workspace_tests COMMAND arp_editor_browser_workspace_tests)
add_test(NAME arp_editor_browser_workspace_lifecycle_smoke COMMAND arp_editor_browser_workspace_tests --smoke)
set_tests_properties(arp_editor_browser_workspace_tests arp_editor_browser_workspace_lifecycle_smoke
    PROPERTIES TIMEOUT 60 LABELS "editor;io;archive")

add_library(arp_editor_script_authoring STATIC
    workspace/editor_script_hybrid_baselines.cpp
    workspace/editor_script_modules.cpp workspace/editor_script_component_catalog.cpp
    workspace/editor_scene_script_bindings.cpp workspace/editor_script_component_archive.cpp
    workspace/editor_script_component_form.cpp)
target_include_directories(arp_editor_script_authoring PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_script_authoring PUBLIC arp_editor_project arp_script_components
    arp_scene_script_reflection arp_scene2d_script_reflection arp_script_dynamic_package)

add_executable(arp_editor_script_modules_tests tests/script_modules_tests.cpp)
target_compile_definitions(arp_editor_script_modules_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_script_modules_tests PRIVATE -UNDEBUG)
target_link_libraries(arp_editor_script_modules_tests PRIVATE arp_editor_script_authoring arp_scene_script_reflection)
if(MINGW)
    arp_enable_script_hybrid_host(arp_editor_script_modules_tests)
    target_compile_definitions(arp_editor_script_modules_tests PRIVATE
        ARP_EDITOR_HYBRID_TEST_HOST="$<TARGET_FILE:arp_editor_script_modules_tests>"
        ARP_EDITOR_HYBRID_TEST_CACHE="${CMAKE_BINARY_DIR}/eh"
        ARP_EDITOR_HYBRID_TEST_AOTC="$<TARGET_FILE:arp_script_aotc>"
        ARP_EDITOR_HYBRID_TEST_CXX="${CMAKE_CXX_COMPILER}"
        ARP_EDITOR_HYBRID_TEST_NM="${CMAKE_NM}"
        ARP_EDITOR_HYBRID_TEST_OBJDUMP="${CMAKE_OBJDUMP}")
    add_dependencies(arp_editor_script_modules_tests arp_script_aotc)
    add_test(NAME arp_editor_hybrid_baseline_smoke COMMAND arp_editor_script_modules_tests --hybrid)
    set_tests_properties(arp_editor_hybrid_baseline_smoke PROPERTIES TIMEOUT 240)
endif()
add_test(NAME arp_editor_script_modules_tests COMMAND arp_editor_script_modules_tests)
add_test(NAME arp_editor_script_modules_smoke COMMAND arp_editor_script_modules_tests --smoke)
add_test(NAME arp_editor_script_catalog_tests COMMAND arp_editor_script_modules_tests --catalog)
add_test(NAME arp_editor_script_catalog_smoke COMMAND arp_editor_script_modules_tests --catalog-smoke)
set_tests_properties(arp_editor_script_modules_tests arp_editor_script_modules_smoke PROPERTIES TIMEOUT 60)
set_tests_properties(arp_editor_script_catalog_tests arp_editor_script_catalog_smoke PROPERTIES TIMEOUT 60)

add_executable(arp_editor_project_source_tests tests/project_source_tests.cpp)
target_link_libraries(arp_editor_project_source_tests PRIVATE arp_editor_script_authoring arp_scene_script_reflection)
target_compile_options(arp_editor_project_source_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_project_source_tests PRIVATE ARP_SOURCE_DIR="/project-source-fixture")
    target_link_options(arp_editor_project_source_tests PRIVATE
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/script_authoring_primary.arp@/project-source-fixture/tests/fixtures/script_authoring_primary.arp\"")
else()
    target_compile_definitions(arp_editor_project_source_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    add_test(NAME arp_editor_project_source_http_smoke
        COMMAND "${Python3_EXECUTABLE}" "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/project_source_http_smoke.py"
            "$<TARGET_FILE:arp_editor_project_source_tests>")
    set_tests_properties(arp_editor_project_source_http_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
    add_test(NAME arp_editor_project_source_native_smoke COMMAND arp_editor_project_source_tests --native)
    set_tests_properties(arp_editor_project_source_native_smoke PROPERTIES TIMEOUT 120 LABELS "editor;io;smoke")
endif()
add_test(NAME arp_editor_project_source_tests COMMAND arp_editor_project_source_tests)
add_test(NAME arp_editor_project_source_quick_tests COMMAND arp_editor_project_source_tests --quick)
set_tests_properties(arp_editor_project_source_tests arp_editor_project_source_quick_tests
    PROPERTIES TIMEOUT 120 LABELS "editor;io")

add_library(arp_editor_shell STATIC
    command/editor_command.cpp
    remote/editor_remote_protocol.cpp
    remote/editor_remote_server.cpp
    ingress/platform_input_adapter.cpp
    workspace/editor_presentation_state.cpp
    workspace/game_preview_model.cpp
    workspace/editor_shell.cpp
    workspace/editor_shell_commands.cpp
    workspace/editor_shell_scene_persistence.cpp
    workspace/editor_scene_presence.cpp
    workspace/editor_scene_presence_commands.cpp
    workspace/editor_scene_script_commands.cpp
    workspace/editor_scene_history.cpp
    workspace/editor_scene_transform_transaction.cpp
    workspace/editor_scene_transaction.cpp
    workspace/editor_shell_project.cpp
    workspace/editor_shell_scene.cpp
    workspace/editor_shell_scene_navigation.cpp
    workspace/editor_shell_reference_drag.cpp
    workspace/editor_shell_scene_transform.cpp
    workspace/editor_shell_scene_export.cpp
    workspace/editor_scene_export.cpp
    workspace/editor_scene_publication_preparation.cpp
    workspace/editor_project_panel.cpp
    workspace/editor_modal_session.cpp
    workspace/editor_scene_panel.cpp
    workspace/editor_scene_panel_presentation.cpp
    workspace/editor_scene_transform_panel.cpp
    workspace/editor_script_file_panel.cpp
    workspace/editor_script_inspector.cpp
    workspace/editor_script_input.cpp
    workspace/editor_scene_keyboard_input.cpp
    workspace/editor_script_pointer_input.cpp
    workspace/editor_exit_panel.cpp
    workspace/project_browser_model.cpp
    workspace/project_browser.cpp
    workspace/editor_project_resources.cpp
    workspace/editor_project_resource_sources.cpp
    workspace/editor_project_resource_planner.cpp
    workspace/editor_project_io_task.cpp
    workspace/editor_project_source_save_task.cpp
    workspace/editor_shell_project_source_save.cpp
    workspace/editor_shell_project_io.cpp
    workspace/editor_shell_script_reload.cpp
    workspace/editor_shell_source_receipt.cpp
    workspace/editor_terrain_preview.cpp
    workspace/editor_terrain_preview_vegetation.cpp
    workspace/editor_terrain_browser.cpp
    workspace/editor_shell_terrain.cpp
    workspace/editor_terrain_build.cpp
    workspace/editor_scene_component_registry.cpp
    workspace/editor_scene_document.cpp
    workspace/editor_scene_inspector.cpp
    workspace/editor_scene_inspector_selection.cpp
    workspace/editor_scene_reference_focus.cpp
    workspace/editor_scene_reference_assignment.cpp
    workspace/editor_scene_view_state.cpp
    workspace/editor_shell_view_state.cpp
    workspace/editor_shell_resource_navigation.cpp
    workspace/editor_shell_inspector_selection.cpp
    workspace/editor_scene_script_codec.cpp
    workspace/editor_scene_script_reload.cpp
    workspace/editor_scene_script_file_preparation.cpp
    workspace/editor_scene_property_codec.cpp
    workspace/editor_scene_authoring_codec.cpp
    workspace/editor_scene_persistence.cpp
    workspace/editor_scene_source_task.cpp
    workspace/editor_scene_source_save_task.cpp
    workspace/editor_shell_scene_sources.cpp
    workspace/editor_shell_source_authoring.cpp
    workspace/editor_recovery_codec.cpp
    workspace/editor_recovery_region.cpp
    workspace/editor_recovery_session.cpp
    workspace/editor_recovery_preparation.cpp
    workspace/editor_source_recovery_preparation.cpp
    workspace/editor_source_recovery_files.cpp
    workspace/editor_source_recovery_documents.cpp
    workspace/editor_source_recovery_capture.cpp
    workspace/editor_source_recovery_store.cpp
    workspace/editor_source_recovery_workspace.cpp
    workspace/editor_recovery_admission.cpp
    viewport/editor_scene_viewport_contract.cpp
    validation/editor_viewport_resource_smoke.cpp
    viewport/editor_scene_viewport_frame_builder.cpp
    viewport/editor_scene_viewport_physics_overlay.cpp
    viewport/editor_scene_component_gizmos.cpp
    viewport/editor_scene_viewport_camera.cpp
    viewport/editor_scene_selection_focus.cpp
    viewport/editor_scene_transform_frame.cpp
    viewport/editor_scene_transform_batch.cpp
    viewport/editor_scene_viewport_resource_resolver.cpp
    workspace/script_document_session.cpp
    workspace/script_document_source_recovery.cpp
    workspace/script_document.cpp
    workspace/editor_input.cpp
    workspace/editor_presentation.cpp)
target_sources(arp_editor_shell PRIVATE
    "${CMAKE_BINARY_DIR}/generated/reflection/arp_scene/arp_scene.reflection.gen.cpp"
    "${CMAKE_BINARY_DIR}/generated/reflection/arp_scene2d/arp_scene2d.reflection.gen.cpp"
    "${CMAKE_BINARY_DIR}/generated/reflection/arp_scene3d/arp_scene3d.reflection.gen.cpp"
    "${CMAKE_BINARY_DIR}/generated/reflection/arp_resources/arp_resources.reflection.gen.cpp")
add_dependencies(arp_editor_shell
    arp_script_plugin_scene_arp_scene_reflection_generated
    arp_script_plugin_scene2d_arp_scene2d_reflection_generated
    arp_script_plugin_scene3d_arp_scene3d_reflection_generated
    arp_resource_arp_resources_reflection_generated)
arp_reflection_generate(
    TARGET arp_editor_shell
    MODULE arp_editor_component_properties
    OUT_JSON "${CMAKE_BINARY_DIR}/generated/reflection/arp_editor_component_properties/arp_editor_component_properties.reflection.json"
    OUT_CPP "${CMAKE_BINARY_DIR}/generated/reflection/arp_editor_component_properties/arp_editor_component_properties.reflection.gen.cpp"
    HEADERS
        "${ARP_EDITOR_ENGINE_ROOT}/src/audio/audio_components.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/scene/runtime_components.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/ui/document_component_editor_properties.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/2d/screen_canvas_component.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/2d/sprite_animation_component.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/2d/tile_map_resource_component.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/2d/physics_components.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/3d/animator_component.h"
        "${ARP_EDITOR_ENGINE_ROOT}/src/scene/scene_asset_resource.h")
target_include_directories(arp_editor_shell PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_include_directories(arp_editor_shell PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
target_link_libraries(arp_editor_shell PRIVATE arp_editor_cold_host_read)
target_link_libraries(arp_editor_shell PUBLIC
    arp_editor_project arp_editor_script_authoring arp_ui_runtime arp_resource arp_network arp_3d arp_2d arp_physics2d arp_script_runtime)
add_library(arp_editor_startup_io STATIC app/editor_startup_resource_host.cpp)
target_include_directories(arp_editor_startup_io PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_startup_io PUBLIC arp_core arp_resource)
add_library(arp_editor_ui_sources STATIC ui/editor_ui_content.cpp ui/editor_ui_sources.cpp app/editor_ui_source_host.cpp)
target_include_directories(arp_editor_ui_sources PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_ui_sources PUBLIC arp_editor_startup_io arp_ui_runtime arp_resource arp_renderer arp_assets)
add_library(arp_editor_web_startup_sources STATIC web/editor_web_startup_sources.cpp app/editor_web_startup_host.cpp)
target_include_directories(arp_editor_web_startup_sources PUBLIC "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_web_startup_sources PUBLIC arp_editor_ui_sources)
include(tests/web_startup_validation.cmake)
option(ARP_EDITOR_UI_SOURCE_BROWSER_PROBE "Build the independent CPU UI Fetch probe" OFF)
if(EMSCRIPTEN AND ARP_EDITOR_UI_SOURCE_BROWSER_PROBE)
    include(tests/ui_source_browser_validation.cmake)
endif()
if(WIN32)
    set(ARP_EDITOR_UI_FONT_ROOT "C:/Windows/Fonts" CACHE PATH "Explicit root for windows-ui.sources.yaml fonts")
    add_executable(arp_editor_ui_sources_tests tests/ui_sources_tests.cpp ui/editor_ui_assets.cpp)
    target_link_libraries(arp_editor_ui_sources_tests PRIVATE arp_editor_ui_sources arp_editor_shell
        arp_editor_cold_host_read
        "$<LINK_GROUP:RESCAN,arp_rhi,arp_rhi_semantics>")
    target_compile_options(arp_editor_ui_sources_tests PRIVATE -UNDEBUG)
    target_compile_definitions(arp_editor_ui_sources_tests PRIVATE
        ARP_EDITOR_UI_RESOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources"
        ARP_EDITOR_UI_FONT_DIR="${ARP_EDITOR_UI_FONT_ROOT}"
        ARP_EDITOR_UI_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders")
    arp_add_mingw_static_runtime(arp_editor_ui_sources_tests)
    add_dependencies(arp_editor_ui_sources_tests arp_compile_shaders)
    foreach(mode IN ITEMS tests smoke native_smoke assets_smoke)
        if(mode STREQUAL "tests")
            set(ui_source_args)
        elseif(mode STREQUAL "smoke")
            set(ui_source_args --smoke)
        elseif(mode STREQUAL "native_smoke")
            set(ui_source_args --native)
        else()
            set(ui_source_args --assets)
        endif()
        add_test(NAME arp_editor_ui_sources_${mode} COMMAND arp_editor_ui_sources_tests ${ui_source_args})
        set_tests_properties(arp_editor_ui_sources_${mode} PROPERTIES TIMEOUT 180 LABELS "editor;ui;io")
    endforeach()
    add_test(NAME arp_editor_ui_sources_http_smoke
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_sources_http_smoke.py"
            "$<TARGET_FILE:arp_editor_ui_sources_tests>" "${CMAKE_CURRENT_SOURCE_DIR}/resources"
            "${ARP_EDITOR_UI_FONT_ROOT}" "${CMAKE_BINARY_DIR}/shaders")
    set_tests_properties(arp_editor_ui_sources_http_smoke PROPERTIES TIMEOUT 120 LABELS "editor;ui;io;http;smoke")
endif()

add_library(arp_editor_viewport_renderer STATIC
    viewport/editor_viewport_shader_sources.cpp
    app/editor_viewport_shader_host.cpp
    viewport/editor_scene_viewport_mesh_cache.cpp
    viewport/editor_scene_viewport_draw_executor.cpp
    viewport/editor_scene_viewport_texture_cache.cpp
    viewport/editor_scene_viewport_material_payload.cpp
    viewport/editor_scene_viewport_shader_binding_contract.cpp
    viewport/editor_scene_viewport_pipeline_contract.cpp
    viewport/editor_scene_viewport_composite.cpp
    viewport/editor_scene_viewport_sprite_extraction.cpp
    viewport/editor_scene_viewport_sprite_contract.cpp
    viewport/editor_scene_viewport_sprite_renderer.cpp
    viewport/editor_scene_viewport_environment_contract.cpp
    viewport/editor_scene_viewport_environment.cpp
    viewport/editor_scene_viewport_session.cpp
    viewport/editor_scene_viewport_shader_package.cpp)
target_include_directories(arp_editor_viewport_renderer PUBLIC
    "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_viewport_renderer PUBLIC arp_editor_shell arp_renderer arp_editor_startup_io)
if(MINGW)
    target_compile_options(arp_editor_shell PRIVATE "-Wa,-mbig-obj")
    target_compile_options(arp_editor_viewport_renderer PRIVATE "-Wa,-mbig-obj")
endif()
add_executable(arp_editor_tests tests/interaction_tests.cpp app/game_preview.cpp)
target_compile_definitions(arp_editor_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
else()
    target_link_libraries(arp_editor_tests PRIVATE "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_3d,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_tests COMMAND arp_editor_tests)
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_play_launch_tests tests/play_launch_tests.cpp app/game_preview.cpp)
    target_compile_definitions(arp_editor_play_launch_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_play_launch_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_play_launch_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_play_launch_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_3d,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_play_launch_tests COMMAND arp_editor_play_launch_tests)
    add_test(NAME arp_editor_play_launch_smoke COMMAND arp_editor_play_launch_tests --smoke)
    set_tests_properties(arp_editor_play_launch_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_replacement_preparation_tests tests/scene_replacement_preparation_tests.cpp)
    target_compile_options(arp_editor_scene_replacement_preparation_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_replacement_preparation_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_replacement_preparation_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_replacement_preparation_tests COMMAND arp_editor_scene_replacement_preparation_tests)
    add_test(NAME arp_editor_scene_replacement_preparation_smoke COMMAND arp_editor_scene_replacement_preparation_tests --smoke)
    set_tests_properties(arp_editor_scene_replacement_preparation_tests arp_editor_scene_replacement_preparation_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_batch_tests tests/transform_batch_tests.cpp)
    target_compile_options(arp_editor_transform_batch_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_batch_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_batch_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_batch_tests COMMAND arp_editor_transform_batch_tests)
    add_test(NAME arp_editor_transform_batch_smoke COMMAND arp_editor_transform_batch_tests --smoke)
    set_tests_properties(arp_editor_transform_batch_tests arp_editor_transform_batch_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_transaction_tests tests/transform_transaction_tests.cpp)
    target_compile_definitions(arp_editor_transform_transaction_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_transform_transaction_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_transaction_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_transaction_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_transaction_tests COMMAND arp_editor_transform_transaction_tests)
    add_test(NAME arp_editor_transform_transaction_smoke COMMAND arp_editor_transform_transaction_tests --smoke)
    set_tests_properties(arp_editor_transform_transaction_tests arp_editor_transform_transaction_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_selection_gesture_tests tests/transform_selection_gesture_tests.cpp)
    target_compile_definitions(arp_editor_transform_selection_gesture_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_transform_selection_gesture_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_transform_selection_gesture_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_selection_gesture_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_selection_gesture_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_selection_gesture_tests COMMAND arp_editor_transform_selection_gesture_tests)
    add_test(NAME arp_editor_transform_selection_gesture_smoke COMMAND arp_editor_transform_selection_gesture_tests --smoke)
    set_tests_properties(arp_editor_transform_selection_gesture_tests arp_editor_transform_selection_gesture_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_settings_tests tests/transform_settings_tests.cpp)
    target_include_directories(arp_editor_transform_settings_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_compile_definitions(arp_editor_transform_settings_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_transform_settings_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_transform_settings_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_settings_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_settings_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_settings_tests COMMAND arp_editor_transform_settings_tests)
    add_test(NAME arp_editor_transform_settings_smoke COMMAND arp_editor_transform_settings_tests --smoke)
    set_tests_properties(arp_editor_transform_settings_tests arp_editor_transform_settings_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_settings_panel_tests tests/transform_settings_panel_tests.cpp)
    target_include_directories(arp_editor_transform_settings_panel_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_compile_definitions(arp_editor_transform_settings_panel_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_transform_settings_panel_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_transform_settings_panel_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_settings_panel_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_settings_panel_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_settings_panel_tests COMMAND arp_editor_transform_settings_panel_tests)
    add_test(NAME arp_editor_transform_settings_panel_smoke COMMAND arp_editor_transform_settings_panel_tests --smoke)
    set_tests_properties(arp_editor_transform_settings_panel_tests arp_editor_transform_settings_panel_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_selection_ui_tests
        tests/inspector_selection_ui_tests.cpp validation/editor_inspector_selection_smoke.cpp)
    target_include_directories(arp_editor_inspector_selection_ui_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_compile_definitions(arp_editor_inspector_selection_ui_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_selection_ui_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_selection_ui_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_selection_ui_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_selection_ui_tests COMMAND arp_editor_inspector_selection_ui_tests)
    add_test(NAME arp_editor_inspector_selection_ui_smoke COMMAND arp_editor_inspector_selection_ui_tests --smoke)
    set_tests_properties(arp_editor_inspector_selection_ui_tests arp_editor_inspector_selection_ui_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_reference_focus_tests tests/reference_focus_tests.cpp
        validation/editor_reference_focus_smoke.cpp)
    target_compile_definitions(arp_editor_reference_focus_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_reference_focus_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_reference_focus_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_reference_focus_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_reference_focus_tests COMMAND arp_editor_reference_focus_tests)
    add_test(NAME arp_editor_reference_focus_smoke COMMAND arp_editor_reference_focus_tests --smoke)
    set_tests_properties(arp_editor_reference_focus_tests arp_editor_reference_focus_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_reference_assignment_tests tests/reference_assignment_tests.cpp)
    target_compile_definitions(arp_editor_reference_assignment_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_reference_assignment_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_reference_assignment_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_reference_assignment_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_reference_assignment_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_reference_assignment_tests COMMAND arp_editor_reference_assignment_tests)
    add_test(NAME arp_editor_reference_assignment_smoke COMMAND arp_editor_reference_assignment_tests --smoke)
    add_test(NAME arp_editor_material_reload_tests COMMAND arp_editor_reference_assignment_tests --probe-material-reload)
    set_tests_properties(arp_editor_material_reload_tests PROPERTIES TIMEOUT 60)
    set_tests_properties(arp_editor_reference_assignment_tests arp_editor_reference_assignment_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_reference_assignment_command_tests tests/reference_assignment_command_tests.cpp)
    target_compile_definitions(arp_editor_reference_assignment_command_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_reference_assignment_command_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_reference_assignment_command_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_reference_assignment_command_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_reference_assignment_command_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_reference_assignment_command_tests COMMAND arp_editor_reference_assignment_command_tests)
    add_test(NAME arp_editor_reference_assignment_command_smoke COMMAND arp_editor_reference_assignment_command_tests --smoke)
    set_tests_properties(arp_editor_reference_assignment_command_tests arp_editor_reference_assignment_command_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_resource_navigation_tests tests/resource_navigation_tests.cpp validation/editor_resource_navigation_smoke.cpp)
    target_compile_definitions(arp_editor_resource_navigation_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_resource_navigation_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_resource_navigation_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_resource_navigation_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_resource_navigation_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_resource_navigation_tests COMMAND arp_editor_resource_navigation_tests)
    add_test(NAME arp_editor_resource_navigation_smoke COMMAND arp_editor_resource_navigation_tests --smoke)
    set_tests_properties(arp_editor_resource_navigation_tests arp_editor_resource_navigation_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_selection_tests tests/inspector_selection_tests.cpp)
    target_compile_definitions(arp_editor_inspector_selection_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_selection_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_selection_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_selection_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_selection_tests COMMAND arp_editor_inspector_selection_tests)
    add_test(NAME arp_editor_inspector_selection_smoke COMMAND arp_editor_inspector_selection_tests --smoke)
    set_tests_properties(arp_editor_inspector_selection_tests arp_editor_inspector_selection_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_picker_tests
        tests/inspector_picker_tests.cpp validation/editor_inspector_picker_smoke.cpp
        validation/editor_inspector_resource_reference_smoke.cpp validation/editor_inspector_reference_smoke.cpp)
    target_compile_definitions(arp_editor_inspector_picker_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_picker_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_picker_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_picker_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_picker_tests COMMAND arp_editor_inspector_picker_tests)
    add_test(NAME arp_editor_inspector_picker_smoke COMMAND arp_editor_inspector_picker_tests --smoke)
    set_tests_properties(arp_editor_inspector_picker_tests arp_editor_inspector_picker_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_resource_reference_tests
        tests/inspector_resource_reference_tests.cpp validation/editor_inspector_resource_reference_smoke.cpp)
    target_compile_definitions(arp_editor_inspector_resource_reference_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_resource_reference_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_resource_reference_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_resource_reference_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_resource_reference_tests COMMAND arp_editor_inspector_resource_reference_tests)
    add_test(NAME arp_editor_inspector_resource_reference_smoke COMMAND arp_editor_inspector_resource_reference_tests --smoke)
    set_tests_properties(arp_editor_inspector_resource_reference_tests arp_editor_inspector_resource_reference_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_reference_tests
        tests/inspector_reference_tests.cpp validation/editor_inspector_reference_smoke.cpp)
    target_compile_definitions(arp_editor_inspector_reference_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_reference_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_reference_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_reference_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_reference_tests COMMAND arp_editor_inspector_reference_tests)
    add_test(NAME arp_editor_inspector_reference_smoke COMMAND arp_editor_inspector_reference_tests --smoke)
    set_tests_properties(arp_editor_inspector_reference_tests arp_editor_inspector_reference_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_inspector_safety_tests tests/inspector_safety_tests.cpp)
    target_compile_definitions(arp_editor_inspector_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_safety_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_safety_tests COMMAND arp_editor_inspector_safety_tests)
    add_test(NAME arp_editor_inspector_safety_smoke COMMAND arp_editor_inspector_safety_tests --smoke)
    set_tests_properties(arp_editor_inspector_safety_tests arp_editor_inspector_safety_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_transform_gesture_tests tests/transform_gesture_tests.cpp)
    target_compile_definitions(arp_editor_transform_gesture_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_transform_gesture_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_transform_gesture_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_transform_gesture_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_transform_gesture_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_transform_gesture_tests COMMAND arp_editor_transform_gesture_tests)
    add_test(NAME arp_editor_transform_gesture_smoke COMMAND arp_editor_transform_gesture_tests --smoke)
    add_test(NAME arp_editor_single_gesture_safety_tests COMMAND arp_editor_transform_gesture_tests --safety)
    add_test(NAME arp_editor_single_gesture_safety_smoke COMMAND arp_editor_transform_gesture_tests --safety-smoke)
    set_tests_properties(arp_editor_single_gesture_safety_tests arp_editor_single_gesture_safety_smoke PROPERTIES TIMEOUT 120)
    set_tests_properties(arp_editor_transform_gesture_tests arp_editor_transform_gesture_smoke PROPERTIES TIMEOUT 120)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_selection_focus_tests tests/selection_focus_tests.cpp)
    target_compile_definitions(arp_editor_selection_focus_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_selection_focus_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_selection_focus_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_selection_focus_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_selection_focus_tests COMMAND arp_editor_selection_focus_tests)
    add_test(NAME arp_editor_selection_focus_smoke COMMAND arp_editor_selection_focus_tests --smoke)
    set_tests_properties(arp_editor_selection_focus_tests arp_editor_selection_focus_smoke PROPERTIES TIMEOUT 120)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_live_service_session_tests tests/live_service_session_tests.cpp)
    target_compile_definitions(arp_editor_live_service_session_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_live_service_session_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_live_service_session_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_live_service_session_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_live_service_session_tests COMMAND arp_editor_live_service_session_tests)
    add_test(NAME arp_editor_live_service_session_smoke COMMAND arp_editor_live_service_session_tests --smoke)
    set_tests_properties(arp_editor_live_service_session_tests arp_editor_live_service_session_smoke PROPERTIES TIMEOUT 120)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_service_binding_tests tests/scene_service_binding_tests.cpp)
    target_compile_definitions(arp_editor_scene_service_binding_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_service_binding_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_service_binding_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_service_binding_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_service_binding_tests COMMAND arp_editor_scene_service_binding_tests)
    add_test(NAME arp_editor_scene_service_binding_smoke COMMAND arp_editor_scene_service_binding_tests --smoke)
    set_tests_properties(arp_editor_scene_service_binding_tests arp_editor_scene_service_binding_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_interaction_handoff_tests tests/scene_interaction_handoff_tests.cpp)
    target_compile_definitions(arp_editor_scene_interaction_handoff_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_interaction_handoff_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_interaction_handoff_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_interaction_handoff_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_interaction_handoff_tests COMMAND arp_editor_scene_interaction_handoff_tests)
    add_test(NAME arp_editor_scene_interaction_handoff_smoke COMMAND arp_editor_scene_interaction_handoff_tests --smoke)
    set_tests_properties(arp_editor_scene_interaction_handoff_tests arp_editor_scene_interaction_handoff_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_document_transaction_tests tests/document_transaction_tests.cpp)
    target_compile_definitions(arp_editor_document_transaction_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_document_transaction_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_document_transaction_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_document_transaction_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_document_transaction_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_document_transaction_tests COMMAND arp_editor_document_transaction_tests)
    add_test(NAME arp_editor_document_transaction_smoke COMMAND arp_editor_document_transaction_tests --smoke)
    add_test(NAME arp_editor_object_command_safety_tests COMMAND arp_editor_document_transaction_tests --safety)
    add_test(NAME arp_editor_object_command_safety_smoke COMMAND arp_editor_document_transaction_tests --safety-smoke)
    add_test(NAME arp_editor_scene_identity_history_tests COMMAND arp_editor_document_transaction_tests --identity-history)
    add_test(NAME arp_editor_scene_identity_history_smoke COMMAND arp_editor_document_transaction_tests --identity-smoke)
    add_test(NAME arp_editor_physics_authoring_history_tests COMMAND arp_editor_document_transaction_tests --physics-authoring)
    add_test(NAME arp_editor_physics_authoring_history_smoke COMMAND arp_editor_document_transaction_tests --physics-authoring-smoke)
    add_test(NAME arp_editor_scene_history_budget_tests COMMAND arp_editor_document_transaction_tests --history-budget)
    add_test(NAME arp_editor_scene_history_budget_smoke COMMAND arp_editor_document_transaction_tests --history-budget-smoke)
    set_tests_properties(arp_editor_scene_history_budget_tests arp_editor_scene_history_budget_smoke PROPERTIES TIMEOUT 120)
    set_tests_properties(arp_editor_physics_authoring_history_tests arp_editor_physics_authoring_history_smoke PROPERTIES TIMEOUT 120)
    add_test(NAME arp_editor_reparent_safety_tests COMMAND arp_editor_document_transaction_tests --reparent-safety)
    add_test(NAME arp_editor_reparent_safety_smoke COMMAND arp_editor_document_transaction_tests --reparent-smoke)
    set_tests_properties(arp_editor_object_command_safety_tests arp_editor_object_command_safety_smoke PROPERTIES TIMEOUT 120)
    set_tests_properties(arp_editor_document_transaction_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_script_file_safety_tests tests/script_file_safety_tests.cpp)
    target_compile_definitions(arp_editor_script_file_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_file_safety_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_file_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_file_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_file_safety_tests COMMAND arp_editor_script_file_safety_tests)
    add_test(NAME arp_editor_script_file_safety_smoke COMMAND arp_editor_script_file_safety_tests --smoke)
    set_tests_properties(arp_editor_script_file_safety_smoke PROPERTIES TIMEOUT 60)
    add_executable(arp_editor_script_mutation_safety_tests tests/script_mutation_safety_tests.cpp)
    target_compile_definitions(arp_editor_script_mutation_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_mutation_safety_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_mutation_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_mutation_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_mutation_safety_tests COMMAND arp_editor_script_mutation_safety_tests)
    add_test(NAME arp_editor_script_mutation_safety_smoke COMMAND arp_editor_script_mutation_safety_tests --smoke)
    set_tests_properties(arp_editor_script_mutation_safety_tests arp_editor_script_mutation_safety_smoke PROPERTIES TIMEOUT 120)
    add_executable(arp_editor_script_command_safety_tests tests/script_command_safety_tests.cpp
        validation/editor_script_command_smoke.cpp)
    target_compile_definitions(arp_editor_script_command_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_command_safety_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_script_command_safety_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_command_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_command_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_command_safety_tests COMMAND arp_editor_script_command_safety_tests)
    add_test(NAME arp_editor_script_command_safety_smoke COMMAND arp_editor_script_command_safety_tests --smoke)
    set_tests_properties(arp_editor_script_command_safety_tests arp_editor_script_command_safety_smoke PROPERTIES TIMEOUT 180)
    add_executable(arp_editor_script_input_safety_tests tests/script_input_safety_tests.cpp
        validation/editor_script_input_smoke.cpp)
    target_compile_definitions(arp_editor_script_input_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_input_safety_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_script_input_safety_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_input_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_input_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_input_safety_tests COMMAND arp_editor_script_input_safety_tests)
    add_test(NAME arp_editor_script_input_safety_smoke COMMAND arp_editor_script_input_safety_tests --smoke)
    set_tests_properties(arp_editor_script_input_safety_tests arp_editor_script_input_safety_smoke PROPERTIES TIMEOUT 180)
    add_executable(arp_editor_script_modal_safety_tests tests/script_modal_safety_tests.cpp
        validation/editor_script_modal_smoke.cpp)
    target_compile_definitions(arp_editor_script_modal_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_modal_safety_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_script_modal_safety_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_modal_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_modal_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_modal_safety_tests COMMAND arp_editor_script_modal_safety_tests)
    add_test(NAME arp_editor_script_modal_safety_smoke COMMAND arp_editor_script_modal_safety_tests --smoke)
    set_tests_properties(arp_editor_script_modal_safety_tests arp_editor_script_modal_safety_smoke PROPERTIES TIMEOUT 180)
    add_executable(arp_editor_modifier_state_tests tests/modifier_state_tests.cpp
        validation/editor_modifier_smoke.cpp)
    target_compile_definitions(arp_editor_modifier_state_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_modifier_state_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_modifier_state_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_modifier_state_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_modifier_state_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_modifier_state_tests COMMAND arp_editor_modifier_state_tests)
    add_test(NAME arp_editor_modifier_state_smoke COMMAND arp_editor_modifier_state_tests --smoke)
    set_tests_properties(arp_editor_modifier_state_tests arp_editor_modifier_state_smoke PROPERTIES TIMEOUT 180)
    add_executable(arp_editor_scene_keyboard_receipt_tests tests/scene_keyboard_receipt_tests.cpp
        validation/editor_scene_keyboard_smoke.cpp)
    target_compile_definitions(arp_editor_scene_keyboard_receipt_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_keyboard_receipt_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_scene_keyboard_receipt_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_keyboard_receipt_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_keyboard_receipt_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_keyboard_receipt_tests COMMAND arp_editor_scene_keyboard_receipt_tests)
    add_test(NAME arp_editor_scene_keyboard_receipt_smoke COMMAND arp_editor_scene_keyboard_receipt_tests --smoke)
    set_tests_properties(arp_editor_scene_keyboard_receipt_tests arp_editor_scene_keyboard_receipt_smoke PROPERTIES TIMEOUT 180)
    add_executable(arp_editor_scene_modal_safety_tests tests/scene_modal_safety_tests.cpp
        validation/editor_scene_modal_smoke.cpp)
    target_compile_definitions(arp_editor_scene_modal_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_modal_safety_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_scene_modal_safety_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_modal_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_modal_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_modal_safety_tests COMMAND arp_editor_scene_modal_safety_tests)
    add_test(NAME arp_editor_scene_modal_safety_smoke COMMAND arp_editor_scene_modal_safety_tests --smoke)
    set_tests_properties(arp_editor_scene_modal_safety_tests arp_editor_scene_modal_safety_smoke PROPERTIES TIMEOUT 180)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_exit_safety_tests tests/exit_safety_tests.cpp)
    target_compile_definitions(arp_editor_exit_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_exit_safety_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_exit_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_exit_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_exit_safety_tests COMMAND arp_editor_exit_safety_tests)
    add_test(NAME arp_editor_exit_safety_smoke COMMAND arp_editor_exit_safety_tests --smoke)
    set_tests_properties(arp_editor_exit_safety_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_script_close_tests tests/script_close_tests.cpp)
    target_compile_definitions(arp_editor_script_close_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_close_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_close_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_close_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_close_tests COMMAND arp_editor_script_close_tests)
    add_test(NAME arp_editor_script_close_smoke COMMAND arp_editor_script_close_tests --smoke)
    set_tests_properties(arp_editor_script_close_smoke PROPERTIES TIMEOUT 60)
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_file_safety_tests tests/scene_file_safety_tests.cpp)
    target_compile_definitions(arp_editor_scene_file_safety_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_file_safety_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_file_safety_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_file_safety_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_file_safety_tests COMMAND arp_editor_scene_file_safety_tests)
    add_test(NAME arp_editor_scene_file_safety_smoke COMMAND arp_editor_scene_file_safety_tests --smoke)
    add_test(NAME arp_editor_reflection_metadata_smoke COMMAND arp_editor_scene_file_safety_tests --metadata-smoke)
    set_tests_properties(arp_editor_reflection_metadata_smoke PROPERTIES TIMEOUT 120)
    set_tests_properties(arp_editor_scene_file_safety_smoke PROPERTIES TIMEOUT 60)
endif()
add_executable(arp_editor_source_recovery_preparation_tests tests/source_recovery_preparation_tests.cpp)
target_compile_options(arp_editor_source_recovery_preparation_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_preparation_tests)
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_source_recovery_preparation_tests PRIVATE ARP_SOURCE_DIR="/source-recovery-fixture")
    target_link_options(arp_editor_source_recovery_preparation_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
else()
    target_compile_definitions(arp_editor_source_recovery_preparation_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_preparation_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_preparation_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_source_recovery_preparation_tests COMMAND arp_editor_source_recovery_preparation_tests)
add_test(NAME arp_editor_source_recovery_preparation_smoke COMMAND arp_editor_source_recovery_preparation_tests --smoke)
set_tests_properties(arp_editor_source_recovery_preparation_tests arp_editor_source_recovery_preparation_smoke
    PROPERTIES TIMEOUT 180 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_preparation_native_smoke COMMAND arp_editor_source_recovery_preparation_tests --native)
    set_tests_properties(arp_editor_source_recovery_preparation_native_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;recovery;smoke")
endif()

add_executable(arp_editor_source_recovery_file_tests tests/source_recovery_file_tests.cpp)
target_compile_options(arp_editor_source_recovery_file_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_file_tests)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_file_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_file_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_source_recovery_file_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_source_recovery_file_tests COMMAND arp_editor_source_recovery_file_tests)
add_test(NAME arp_editor_source_recovery_file_smoke COMMAND arp_editor_source_recovery_file_tests --smoke)
set_tests_properties(arp_editor_source_recovery_file_tests arp_editor_source_recovery_file_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_file_native_smoke COMMAND arp_editor_source_recovery_file_tests --native)
    set_tests_properties(arp_editor_source_recovery_file_native_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery;smoke")
endif()

add_executable(arp_editor_source_recovery_document_tests tests/source_recovery_document_tests.cpp)
target_compile_options(arp_editor_source_recovery_document_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_document_tests)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_document_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_document_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_source_recovery_document_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_source_recovery_document_tests COMMAND arp_editor_source_recovery_document_tests)
add_test(NAME arp_editor_source_recovery_document_smoke COMMAND arp_editor_source_recovery_document_tests --smoke)
set_tests_properties(arp_editor_source_recovery_document_tests arp_editor_source_recovery_document_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_document_native_smoke COMMAND arp_editor_source_recovery_document_tests --native)
    set_tests_properties(arp_editor_source_recovery_document_native_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery;smoke")
endif()

add_executable(arp_editor_source_recovery_store_tests tests/source_recovery_store_tests.cpp)
target_compile_options(arp_editor_source_recovery_store_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_store_tests)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_store_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_store_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_source_recovery_store_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_source_recovery_store_tests COMMAND arp_editor_source_recovery_store_tests)
add_test(NAME arp_editor_source_recovery_store_smoke COMMAND arp_editor_source_recovery_store_tests --smoke)
set_tests_properties(arp_editor_source_recovery_store_tests arp_editor_source_recovery_store_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_store_native_smoke COMMAND arp_editor_source_recovery_store_tests --native --smoke)
    set_tests_properties(arp_editor_source_recovery_store_native_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery;smoke")
endif()

add_executable(arp_editor_source_recovery_workspace_tests tests/source_recovery_workspace_tests.cpp)
target_compile_options(arp_editor_source_recovery_workspace_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_workspace_tests)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_workspace_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_workspace_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_source_recovery_workspace_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_source_recovery_workspace_tests COMMAND arp_editor_source_recovery_workspace_tests)
add_test(NAME arp_editor_source_recovery_workspace_smoke COMMAND arp_editor_source_recovery_workspace_tests --smoke)
set_tests_properties(arp_editor_source_recovery_workspace_tests arp_editor_source_recovery_workspace_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_workspace_native_smoke COMMAND arp_editor_source_recovery_workspace_tests --native --smoke)
    set_tests_properties(arp_editor_source_recovery_workspace_native_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery;smoke")
endif()

add_executable(arp_editor_source_recovery_codec_tests tests/source_recovery_codec_tests.cpp)
target_compile_options(arp_editor_source_recovery_codec_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_source_recovery_codec_tests)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_recovery_codec_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_recovery_codec_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_source_recovery_codec_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_source_recovery_codec_tests COMMAND arp_editor_source_recovery_codec_tests)
add_test(NAME arp_editor_source_recovery_codec_smoke COMMAND arp_editor_source_recovery_codec_tests --smoke)
set_tests_properties(arp_editor_source_recovery_codec_tests arp_editor_source_recovery_codec_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery")
if(WIN32)
    add_test(NAME arp_editor_source_recovery_codec_native_smoke COMMAND arp_editor_source_recovery_codec_tests --native)
    set_tests_properties(arp_editor_source_recovery_codec_native_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io;recovery;smoke")
endif()
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_recovery_codec_tests tests/recovery_codec_tests.cpp)
    target_compile_definitions(arp_editor_recovery_codec_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_recovery_codec_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_recovery_codec_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_recovery_codec_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_recovery_codec_tests COMMAND arp_editor_recovery_codec_tests)
    add_test(NAME arp_editor_recovery_codec_smoke COMMAND arp_editor_recovery_codec_tests --smoke)
    set_tests_properties(arp_editor_recovery_codec_smoke PROPERTIES TIMEOUT 60)
    add_executable(arp_editor_recovery_session_tests tests/recovery_session_tests.cpp)
    target_compile_definitions(arp_editor_recovery_session_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_recovery_session_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_recovery_session_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_recovery_session_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_recovery_session_tests COMMAND arp_editor_recovery_session_tests)
    add_test(NAME arp_editor_recovery_session_smoke COMMAND arp_editor_recovery_session_tests --smoke)
    set_tests_properties(arp_editor_recovery_session_tests arp_editor_recovery_session_smoke PROPERTIES TIMEOUT 60)
    add_executable(arp_editor_recovery_preparation_tests tests/recovery_preparation_tests.cpp)
    target_compile_definitions(arp_editor_recovery_preparation_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_recovery_preparation_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_recovery_preparation_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_recovery_preparation_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_recovery_preparation_tests COMMAND arp_editor_recovery_preparation_tests)
    add_test(NAME arp_editor_recovery_preparation_smoke COMMAND arp_editor_recovery_preparation_tests --smoke)
    set_tests_properties(arp_editor_recovery_preparation_tests arp_editor_recovery_preparation_smoke PROPERTIES TIMEOUT 60)
    add_executable(arp_editor_script_recovery_identity_tests tests/script_recovery_identity_tests.cpp)
    target_compile_definitions(arp_editor_script_recovery_identity_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_recovery_identity_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_recovery_identity_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_script_recovery_identity_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_recovery_identity_tests COMMAND arp_editor_script_recovery_identity_tests)
    add_test(NAME arp_editor_script_recovery_identity_smoke COMMAND arp_editor_script_recovery_identity_tests --smoke)
    set_tests_properties(arp_editor_script_recovery_identity_tests arp_editor_script_recovery_identity_smoke PROPERTIES TIMEOUT 60)
    add_executable(arp_editor_recovery_admission_tests tests/recovery_admission_tests.cpp)
    target_compile_definitions(arp_editor_recovery_admission_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_recovery_admission_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_recovery_admission_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_recovery_admission_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_recovery_admission_tests COMMAND arp_editor_recovery_admission_tests)
    add_test(NAME arp_editor_recovery_admission_smoke COMMAND arp_editor_recovery_admission_tests --smoke)
    set_tests_properties(arp_editor_recovery_admission_tests arp_editor_recovery_admission_smoke PROPERTIES TIMEOUT 60)
endif()
add_executable(arp_editor_scene_command_tests tests/scene_command_tests.cpp)
target_compile_definitions(arp_editor_scene_command_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_command_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_command_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d arp_2d_resources)
else()
    target_link_libraries(arp_editor_scene_command_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_command_tests COMMAND arp_editor_scene_command_tests)
add_executable(arp_editor_project_workflow_tests tests/project_workflow_tests.cpp)
target_compile_definitions(arp_editor_project_workflow_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_project_workflow_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_project_workflow_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_project_workflow_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d arp_2d_resources)
else()
    target_link_libraries(arp_editor_project_workflow_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_project_workflow_tests COMMAND arp_editor_project_workflow_tests)
add_executable(arp_editor_project_io_shell_tests tests/project_io_shell_tests.cpp)
add_executable(arp_editor_workspace_connection_profile_tests
    tests/workspace_connection_profile_tests.cpp app/editor_workspace_connection_profile.cpp)
target_compile_options(arp_editor_workspace_connection_profile_tests PRIVATE -UNDEBUG)
arp_add_mingw_static_runtime(arp_editor_workspace_connection_profile_tests)
if(MINGW)
    target_compile_options(arp_editor_workspace_connection_profile_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_workspace_connection_profile_tests PRIVATE arp_editor_shell)
else()
    target_link_libraries(arp_editor_workspace_connection_profile_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    target_link_options(arp_editor_workspace_connection_profile_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
add_test(NAME arp_editor_workspace_connection_profile_tests COMMAND arp_editor_workspace_connection_profile_tests)
add_test(NAME arp_editor_workspace_connection_profile_smoke COMMAND arp_editor_workspace_connection_profile_tests --smoke)
set_tests_properties(arp_editor_workspace_connection_profile_tests arp_editor_workspace_connection_profile_smoke
    PROPERTIES TIMEOUT 60 LABELS "editor;io;workspace")
if(WIN32)
    add_executable(arp_editor_workspace_source_host_tests
        tests/workspace_source_host_tests.cpp tests/workspace_receipt_command_tests.cpp
        app/editor_project_source_host.cpp app/editor_workspace_connection_profile.cpp)
    target_compile_definitions(arp_editor_workspace_source_host_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_include_directories(arp_editor_workspace_source_host_tests PRIVATE
        "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_compile_options(arp_editor_workspace_source_host_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_workspace_source_host_tests PRIVATE -Wa,-mbig-obj)
    endif()
    target_link_libraries(arp_editor_workspace_source_host_tests PRIVATE arp_editor_workspace_io
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
    arp_add_mingw_static_runtime(arp_editor_workspace_source_host_tests)
    add_test(NAME arp_editor_workspace_source_host_tests COMMAND arp_editor_workspace_source_host_tests)
    add_test(NAME arp_editor_workspace_source_host_smoke COMMAND arp_editor_workspace_source_host_tests --smoke)
    set_tests_properties(arp_editor_workspace_source_host_tests arp_editor_workspace_source_host_smoke
        PROPERTIES TIMEOUT 240 LABELS "editor;io;workspace;http;smoke")
endif()
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_project_io_shell_tests PRIVATE ARP_SOURCE_DIR="/shell-source-fixture")
    target_link_options(arp_editor_project_io_shell_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0"
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/editor/resources@/shell-source-fixture/editor/resources\""
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/project_resources@/shell-source-fixture/tests/fixtures/project_resources\"")
else()
    target_compile_definitions(arp_editor_project_io_shell_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
target_compile_options(arp_editor_project_io_shell_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_project_io_shell_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_project_io_shell_tests PRIVATE arp_editor_shell)
else()
    target_link_libraries(arp_editor_project_io_shell_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_project_io_shell_tests COMMAND arp_editor_project_io_shell_tests)
add_test(NAME arp_editor_source_script_save_tests COMMAND arp_editor_project_io_shell_tests --source-save-contracts)
add_test(NAME arp_editor_source_script_save_smoke COMMAND arp_editor_project_io_shell_tests --source-save-smoke)
set_tests_properties(arp_editor_source_script_save_tests arp_editor_source_script_save_smoke
    PROPERTIES TIMEOUT 180 LABELS "editor;io;save")
add_test(NAME arp_editor_project_io_shell_smoke COMMAND arp_editor_project_io_shell_tests --smoke)
add_test(NAME arp_editor_script_source_input_smoke COMMAND arp_editor_project_io_shell_tests --script-input-smoke)
set_tests_properties(arp_editor_script_source_input_smoke PROPERTIES TIMEOUT 120 LABELS "editor;io;smoke")
set_tests_properties(arp_editor_project_io_shell_tests arp_editor_project_io_shell_smoke
    PROPERTIES TIMEOUT 180 LABELS "editor;io")
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_project_io_shell_native_smoke COMMAND arp_editor_project_io_shell_tests --native)
    add_test(NAME arp_editor_script_source_http_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/project_script_source_http_smoke.py"
            "$<TARGET_FILE:arp_editor_project_io_shell_tests>")
    set_tests_properties(arp_editor_script_source_http_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
    set_tests_properties(arp_editor_project_io_shell_native_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io")
endif()
add_executable(arp_editor_scene_source_shell_tests tests/scene_source_shell_tests.cpp)
target_compile_options(arp_editor_scene_source_shell_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_scene_source_shell_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_scene_source_shell_tests PRIVATE ARP_SOURCE_DIR="/scene-source-fixture")
    target_link_options(arp_editor_scene_source_shell_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0"
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/editor/resources@/scene-source-fixture/editor/resources\"")
else()
    target_compile_definitions(arp_editor_scene_source_shell_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_source_shell_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_source_shell_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_source_shell_tests COMMAND arp_editor_scene_source_shell_tests)
add_test(NAME arp_editor_scene_source_shell_smoke COMMAND arp_editor_scene_source_shell_tests --smoke)
set_tests_properties(arp_editor_scene_source_shell_tests arp_editor_scene_source_shell_smoke
    PROPERTIES TIMEOUT 180 LABELS "editor;io")
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_scene_source_shell_native_smoke COMMAND arp_editor_scene_source_shell_tests --native)
    add_test(NAME arp_editor_scene_source_file_http_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/scene_source_file_http_smoke.py"
            "$<TARGET_FILE:arp_editor_scene_source_shell_tests>")
    set_tests_properties(arp_editor_scene_source_shell_native_smoke arp_editor_scene_source_file_http_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
endif()
add_executable(arp_editor_source_scene_save_tests tests/source_scene_save_tests.cpp
    tests/source_script_reload_tests.cpp)
if(MINGW)
    arp_enable_script_hybrid_host(arp_editor_source_scene_save_tests)
    target_compile_definitions(arp_editor_source_scene_save_tests PRIVATE
        ARP_EDITOR_HYBRID_TEST_HOST="$<TARGET_FILE:arp_editor_source_scene_save_tests>"
        ARP_EDITOR_HYBRID_TEST_CACHE="${CMAKE_BINARY_DIR}/ehr"
        ARP_EDITOR_HYBRID_TEST_AOTC="$<TARGET_FILE:arp_script_aotc>"
        ARP_EDITOR_HYBRID_TEST_CXX="${CMAKE_CXX_COMPILER}"
        ARP_EDITOR_HYBRID_TEST_NM="${CMAKE_NM}"
        ARP_EDITOR_HYBRID_TEST_OBJDUMP="${CMAKE_OBJDUMP}")
    add_dependencies(arp_editor_source_scene_save_tests arp_script_aotc)
    add_test(NAME arp_editor_hybrid_reload_smoke COMMAND arp_editor_source_scene_save_tests --hybrid-reload)
    set_tests_properties(arp_editor_hybrid_reload_smoke PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
endif()
target_compile_options(arp_editor_source_scene_save_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_source_scene_save_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_source_scene_save_tests PRIVATE ARP_SOURCE_DIR="/scene-source-fixture")
    target_link_options(arp_editor_source_scene_save_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0"
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/editor/resources@/scene-source-fixture/editor/resources\"")
else()
    target_compile_definitions(arp_editor_source_scene_save_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_scene_save_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_scene_save_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_source_scene_save_tests COMMAND arp_editor_source_scene_save_tests)
add_test(NAME arp_editor_source_scene_save_smoke COMMAND arp_editor_source_scene_save_tests --smoke)
add_test(NAME arp_editor_source_script_reload_tests COMMAND arp_editor_source_scene_save_tests --reload)
add_test(NAME arp_editor_source_script_reload_smoke COMMAND arp_editor_source_scene_save_tests --reload-smoke)
set_tests_properties(arp_editor_source_script_reload_tests arp_editor_source_script_reload_smoke
    PROPERTIES TIMEOUT 300 LABELS "editor;io;script;reload")
if(WIN32)
    add_test(NAME arp_editor_source_script_reload_native_smoke COMMAND arp_editor_source_scene_save_tests --reload-native-smoke)
    set_tests_properties(arp_editor_source_script_reload_native_smoke
        PROPERTIES TIMEOUT 300 LABELS "editor;io;script;reload;smoke")
endif()
add_test(NAME arp_editor_source_project_save_tests COMMAND arp_editor_source_scene_save_tests --project)
add_test(NAME arp_editor_source_project_save_smoke COMMAND arp_editor_source_scene_save_tests --project-smoke)
set_tests_properties(arp_editor_source_project_save_tests arp_editor_source_project_save_smoke
    PROPERTIES TIMEOUT 300 LABELS "editor;io;save")
set_tests_properties(arp_editor_source_scene_save_tests arp_editor_source_scene_save_smoke
    PROPERTIES TIMEOUT 300 LABELS "editor;io;save")
if(WIN32)
    add_test(NAME arp_editor_source_scene_save_native_smoke COMMAND arp_editor_source_scene_save_tests --native)
    add_test(NAME arp_editor_source_project_save_native_smoke COMMAND arp_editor_source_scene_save_tests --project-native)
    set_tests_properties(arp_editor_source_project_save_native_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io;save;smoke")
    set_tests_properties(arp_editor_source_scene_save_native_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io;save;smoke")
endif()
# Compare actual legacy/native scene admission against the existing source save flow.
if(WIN32)
    add_executable(arp_editor_scene_save_admission_tests tests/scene_save_admission_tests.cpp)
    target_compile_options(arp_editor_scene_save_admission_tests PRIVATE -UNDEBUG -Wa,-mbig-obj)
    target_compile_definitions(arp_editor_scene_save_admission_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_link_libraries(arp_editor_scene_save_admission_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
    foreach(mode IN ITEMS memory memory-smoke native native-smoke)
        add_test(NAME arp_editor_scene_save_admission_${mode}
            COMMAND arp_editor_scene_save_admission_tests --${mode})
        set_tests_properties(arp_editor_scene_save_admission_${mode}
            PROPERTIES TIMEOUT 300 LABELS "editor;io;save;admission")
    endforeach()
endif()

add_executable(arp_editor_source_script_authoring_tests tests/source_script_authoring_tests.cpp)
target_compile_options(arp_editor_source_script_authoring_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_source_script_authoring_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN)
    target_compile_definitions(arp_editor_source_script_authoring_tests PRIVATE ARP_SOURCE_DIR="/scene-source-fixture")
    target_link_options(arp_editor_source_script_authoring_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0"
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/editor/resources@/scene-source-fixture/editor/resources\"")
else()
    target_compile_definitions(arp_editor_source_script_authoring_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_source_script_authoring_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_source_script_authoring_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_source_script_authoring_tests COMMAND arp_editor_source_script_authoring_tests)
add_test(NAME arp_editor_source_script_authoring_smoke COMMAND arp_editor_source_script_authoring_tests --smoke)
add_test(NAME arp_editor_source_script_preparation_failure_smoke COMMAND arp_editor_source_script_authoring_tests --failure-smoke)
set_tests_properties(arp_editor_source_script_preparation_failure_smoke PROPERTIES TIMEOUT 300 LABELS "editor;io;smoke")
set_tests_properties(arp_editor_source_script_authoring_tests arp_editor_source_script_authoring_smoke
    PROPERTIES TIMEOUT 300 LABELS "editor;io")
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_source_script_authoring_native_smoke COMMAND arp_editor_source_script_authoring_tests --native)
    add_test(NAME arp_editor_source_script_authoring_http_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/scene_source_file_http_smoke.py"
            "$<TARGET_FILE:arp_editor_source_script_authoring_tests>" --verify-only)
    set_tests_properties(arp_editor_source_script_authoring_native_smoke arp_editor_source_script_authoring_http_smoke
        PROPERTIES TIMEOUT 300 LABELS "editor;io;smoke")
endif()
add_executable(arp_editor_scene_export_tests tests/scene_export_tests.cpp)
if(MINGW)
    target_compile_options(arp_editor_scene_export_tests PRIVATE -Wa,-mbig-obj)
endif()
target_compile_definitions(arp_editor_scene_export_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_export_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_export_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d arp_2d_resources)
else()
    target_link_libraries(arp_editor_scene_export_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_export_tests COMMAND arp_editor_scene_export_tests)
add_test(NAME arp_editor_scene_export_smoke COMMAND arp_editor_scene_export_tests --smoke)
set_tests_properties(arp_editor_scene_export_smoke PROPERTIES TIMEOUT 60)
if(WIN32)
    add_test(NAME arp_editor_scene_export_io_bytes_tests
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/scene_export_io_tests.py"
            --executable "$<TARGET_FILE:arp_editor_scene_export_tests>"
            --report "${CMAKE_BINARY_DIR}/unified-io-evidence/i5-scene-export-io/byte-comparison.yaml")
    set_tests_properties(arp_editor_scene_export_io_bytes_tests PROPERTIES
        TIMEOUT 150 LABELS "editor;io;export")
endif()
add_executable(arp_editor_scene_publication_preparation_tests tests/scene_publication_preparation_tests.cpp)
target_compile_options(arp_editor_scene_publication_preparation_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_publication_preparation_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d arp_2d_resources)
else()
    target_link_libraries(arp_editor_scene_publication_preparation_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
endif()
if(EMSCRIPTEN)
    # The original Native producer needs exclusive directory publication.
    # Wasm validates its actual diagnostic/cleanup gate, never fake rename success.
    add_test(NAME arp_editor_scene_publication_preparation_tests
        COMMAND arp_editor_scene_publication_preparation_tests --native-publication-unavailable)
    add_test(NAME arp_editor_scene_publication_preparation_smoke
        COMMAND arp_editor_scene_publication_preparation_tests --native-publication-unavailable-smoke)
    set_tests_properties(arp_editor_scene_publication_preparation_tests arp_editor_scene_publication_preparation_smoke
        PROPERTIES LABELS "editor;io;wasm;native-publication-unsupported")
else()
    add_test(NAME arp_editor_scene_publication_preparation_tests COMMAND arp_editor_scene_publication_preparation_tests)
    add_test(NAME arp_editor_scene_publication_preparation_smoke COMMAND arp_editor_scene_publication_preparation_tests --smoke)
endif()
set_tests_properties(arp_editor_scene_publication_preparation_smoke PROPERTIES TIMEOUT 60)
add_test(NAME arp_editor_scene_document_smoke
    COMMAND arp_editor_project_workflow_tests --scene-document-smoke)
set_tests_properties(arp_editor_scene_document_smoke PROPERTIES TIMEOUT 60)
add_test(NAME arp_editor_scene_ui_smoke
    COMMAND arp_editor_project_workflow_tests --scene-ui-smoke)
set_tests_properties(arp_editor_scene_ui_smoke PROPERTIES TIMEOUT 60)
add_test(NAME arp_editor_scene_export_ui_contract_tests
    COMMAND arp_editor_project_workflow_tests --export-ui-contract)
add_test(NAME arp_editor_scene_export_ui_smoke
    COMMAND arp_editor_project_workflow_tests --export-ui-smoke)
set_tests_properties(arp_editor_scene_export_ui_contract_tests arp_editor_scene_export_ui_smoke PROPERTIES TIMEOUT 60)
add_test(NAME arp_editor_project_settings_smoke
    COMMAND arp_editor_project_workflow_tests --settings-smoke)
set_tests_properties(arp_editor_project_settings_smoke PROPERTIES TIMEOUT 60)
add_test(NAME arp_editor_scene_identity_contract_tests
    COMMAND arp_editor_project_workflow_tests --identity-contract)
add_test(NAME arp_editor_scene_identity_smoke
    COMMAND arp_editor_project_workflow_tests --identity-smoke)
set_tests_properties(arp_editor_scene_identity_smoke PROPERTIES TIMEOUT 60)

if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_migrate tools/scene_migrate.cpp)
    target_link_libraries(arp_editor_scene_migrate PRIVATE arp_editor_migration_io)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_migrate PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_scene_migrate PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    if(MINGW)
        target_link_options(arp_editor_scene_migrate PRIVATE -municode)
    endif()
    if(WIN32)
        add_test(NAME arp_editor_migration_io_cli_smoke COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/migration_io_cli_tests.py"
            --project-tool "$<TARGET_FILE:arp_editor_project_migrate>"
            --scene-tool "$<TARGET_FILE:arp_editor_scene_migrate>"
            --output "${CMAKE_CURRENT_BINARY_DIR}/migration-io-cli")
        set_tests_properties(arp_editor_migration_io_cli_smoke PROPERTIES
            TIMEOUT 180 LABELS "editor;tools;io;smoke")
    endif()
    add_test(NAME arp_editor_scene_migration_tests
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/scene_migration_tests.py"
            "$<TARGET_FILE:arp_editor_scene_migrate>")
    add_test(NAME arp_editor_scene_migration_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/scene_migration_tests.py"
            "$<TARGET_FILE:arp_editor_scene_migrate>"
            SceneMigrationTests.test_explicit_identity_and_preserve_source)
endif()
add_executable(arp_editor_scene_viewport_contract_tests tests/scene_viewport_contract_tests.cpp)
target_compile_definitions(arp_editor_scene_viewport_contract_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_include_directories(arp_editor_scene_viewport_contract_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_viewport_contract_tests PRIVATE
        arp_editor_viewport_renderer arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_renderer arp_rhi_semantics arp_rhi arp_2d_resources)
else()
    target_link_libraries(arp_editor_scene_viewport_contract_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_viewport_renderer,arp_editor_startup_io,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_renderer,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>"
        arp_rhi_semantics arp_rhi)
endif()
target_compile_options(arp_editor_scene_viewport_contract_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_scene_viewport_contract_tests COMMAND arp_editor_scene_viewport_contract_tests)
add_executable(arp_editor_terrain_preview_tests tests/terrain_preview_tests.cpp)
target_compile_definitions(arp_editor_terrain_preview_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_terrain_preview_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_terrain_preview_tests PRIVATE arp_editor_viewport_renderer arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_renderer arp_rhi_semantics arp_rhi arp_2d_resources)
else()
    target_link_libraries(arp_editor_terrain_preview_tests PRIVATE "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_viewport_renderer,arp_editor_startup_io,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_renderer,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>" arp_rhi_semantics arp_rhi)
endif()
add_test(NAME arp_editor_terrain_preview_tests COMMAND arp_editor_terrain_preview_tests)
add_executable(arp_editor_scene_viewport_sprite_pass_contract_tests
    tests/scene_viewport_sprite_pass_contract_tests.cpp)
target_include_directories(arp_editor_scene_viewport_sprite_pass_contract_tests PRIVATE
    "${ARP_EDITOR_ENGINE_ROOT}"
    "${ARP_EDITOR_ENGINE_ROOT}/src")
target_sources(arp_editor_scene_viewport_sprite_pass_contract_tests PRIVATE
    viewport/editor_scene_viewport_sprite_contract.cpp)
target_link_libraries(arp_editor_scene_viewport_sprite_pass_contract_tests PRIVATE arp_shader arp_rhi)
target_compile_definitions(arp_editor_scene_viewport_sprite_pass_contract_tests PRIVATE
    ARP_EDITOR_SPRITE_REFLECTION="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.reflection.yaml")
add_dependencies(arp_editor_scene_viewport_sprite_pass_contract_tests arp_compile_shaders)
target_compile_options(arp_editor_scene_viewport_sprite_pass_contract_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_scene_viewport_sprite_pass_contract_tests
    COMMAND arp_editor_scene_viewport_sprite_pass_contract_tests)
add_executable(arp_editor_scene_viewport_shader_binding_contract_tests
    tests/scene_viewport_shader_binding_contract_tests.cpp
    viewport/editor_scene_viewport_shader_binding_contract.cpp)
target_include_directories(arp_editor_scene_viewport_shader_binding_contract_tests PRIVATE
    "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_scene_viewport_shader_binding_contract_tests PRIVATE arp_shader arp_rhi)
target_compile_options(arp_editor_scene_viewport_shader_binding_contract_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_scene_viewport_shader_binding_contract_tests
    COMMAND arp_editor_scene_viewport_shader_binding_contract_tests)
add_executable(arp_editor_scene_viewport_pipeline_contract_tests
    tests/scene_viewport_pipeline_contract_tests.cpp)
target_compile_definitions(arp_editor_scene_viewport_pipeline_contract_tests PRIVATE
    ARP_EDITOR_VIEWPORT_PBR_REFLECTION="${CMAKE_BINARY_DIR}/shaders/editor_viewport_pbr.reflection.yaml"
    ARP_EDITOR_VIEWPORT_PBR_SOURCE="${CMAKE_BINARY_DIR}/shaders/editor_viewport_pbr.slang"
    ARP_EDITOR_VIEWPORT_PBR_SPIRV="${CMAKE_BINARY_DIR}/shaders/editor_viewport_pbr.spv"
    ARP_EDITOR_VIEWPORT_PBR_MSL="${CMAKE_BINARY_DIR}/shaders/editor_viewport_pbr.metal"
    ARP_EDITOR_VIEWPORT_PBR_WGSL="${CMAKE_BINARY_DIR}/shaders/editor_viewport_pbr.wgsl"
    ARP_EDITOR_VIEWPORT_SPRITE_REFLECTION="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.reflection.yaml"
    ARP_EDITOR_VIEWPORT_SPRITE_SOURCE="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.slang"
    ARP_EDITOR_VIEWPORT_SPRITE_SPIRV="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.spv"
    ARP_EDITOR_VIEWPORT_SPRITE_MSL="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.metal"
    ARP_EDITOR_VIEWPORT_SPRITE_WGSL="${CMAKE_BINARY_DIR}/shaders/editor_viewport_sprite.wgsl")
target_include_directories(arp_editor_scene_viewport_pipeline_contract_tests PRIVATE
    "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_link_libraries(arp_editor_scene_viewport_pipeline_contract_tests PRIVATE
    arp_editor_viewport_renderer arp_shader arp_rhi)
target_compile_options(arp_editor_scene_viewport_pipeline_contract_tests PRIVATE -UNDEBUG)
if(TARGET arp_compile_shaders)
    add_dependencies(arp_editor_scene_viewport_pipeline_contract_tests arp_compile_shaders)
endif()
add_test(NAME arp_editor_scene_viewport_pipeline_contract_tests
    COMMAND arp_editor_scene_viewport_pipeline_contract_tests)
foreach(viewport_contract_target IN ITEMS arp_editor_scene_viewport_sprite_pass_contract_tests
    arp_editor_scene_viewport_shader_binding_contract_tests arp_editor_scene_viewport_pipeline_contract_tests)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(${viewport_contract_target} PRIVATE arp_rhi_semantics)
    else()
        target_link_libraries(${viewport_contract_target} PRIVATE "$<LINK_GROUP:RESCAN,arp_rhi,arp_rhi_semantics>")
    endif()
endforeach()
# Selected-entry publication records the actual FS-only environment push ABI.
# Keep it separate from the legacy all-entry module output, whose stage mask
# conservatively includes every declared graphics entry.
set(editor_environment_program_dir "${CMAKE_BINARY_DIR}/shaders/editor_environment")
add_custom_command(OUTPUT "${editor_environment_program_dir}/editor_viewport_environment.graphics.module.yaml"
    BYPRODUCTS
        "${editor_environment_program_dir}/editor_viewport_environment.slang"
        "${editor_environment_program_dir}/editor_viewport_environment.spv"
        "${editor_environment_program_dir}/editor_viewport_environment.metal"
        "${editor_environment_program_dir}/editor_viewport_environment.wgsl"
        "${editor_environment_program_dir}/editor_viewport_environment.reflection.yaml"
        "${editor_environment_program_dir}/editor_viewport_environment.artifact-set.yaml"
    COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/scripts/compile_shaders.py" ${ARP_SHADER_TOOL_INPUT_ARGS}
        --slangc "${SLANGC_EXECUTABLE}" --spirv-reflect "${SPIRV_REFLECT_EXECUTABLE}"
        --out-dir "${editor_environment_program_dir}" --module editor_viewport_environment --graphics-module
    DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES} "${ARP_EDITOR_ENGINE_ROOT}/shaders/editor/viewport_environment.slang"
        "${ARP_EDITOR_ENGINE_ROOT}/scripts/compile_shaders.py"
    VERBATIM)
add_custom_target(arp_editor_environment_shader_artifacts
    DEPENDS "${editor_environment_program_dir}/editor_viewport_environment.graphics.module.yaml")
add_executable(arp_editor_scene_viewport_environment_tests tests/scene_viewport_environment_tests.cpp)
target_compile_definitions(arp_editor_scene_viewport_environment_tests PRIVATE
    ARP_EDITOR_ENVIRONMENT_SHADER_ROOT="${editor_environment_program_dir}")
target_link_libraries(arp_editor_scene_viewport_environment_tests PRIVATE arp_editor_viewport_renderer arp_shader arp_rhi)
target_compile_options(arp_editor_scene_viewport_environment_tests PRIVATE -UNDEBUG)
add_dependencies(arp_editor_scene_viewport_environment_tests arp_editor_environment_shader_artifacts)
add_test(NAME arp_editor_scene_viewport_environment_tests COMMAND arp_editor_scene_viewport_environment_tests)
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_viewport_shader_sources_tests tests/viewport_shader_sources_tests.cpp)
    target_link_libraries(arp_editor_viewport_shader_sources_tests PRIVATE arp_editor_viewport_renderer arp_rhi arp_rhi_semantics)
    target_compile_options(arp_editor_viewport_shader_sources_tests PRIVATE -UNDEBUG)
    target_compile_definitions(arp_editor_viewport_shader_sources_tests PRIVATE
        ARP_EDITOR_SHADER_SOURCE_ROOT="${CMAKE_BINARY_DIR}/shaders")
    arp_add_mingw_static_runtime(arp_editor_viewport_shader_sources_tests)
    add_dependencies(arp_editor_viewport_shader_sources_tests arp_compile_shaders arp_editor_environment_shader_artifacts)
    foreach(mode IN ITEMS tests smoke)
        if(mode STREQUAL "smoke")
            set(viewport_source_args --smoke)
        else()
            set(viewport_source_args)
        endif()
        add_test(NAME arp_editor_viewport_shader_sources_${mode}
            COMMAND arp_editor_viewport_shader_sources_tests "${CMAKE_BINARY_DIR}/shaders" ${viewport_source_args})
        set_tests_properties(arp_editor_viewport_shader_sources_${mode} PROPERTIES TIMEOUT 180 LABELS "editor;io;shader")
    endforeach()
    add_test(NAME arp_editor_viewport_shader_sources_http_smoke
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/viewport_shader_sources_http_smoke.py"
            "$<TARGET_FILE:arp_editor_viewport_shader_sources_tests>" "${CMAKE_BINARY_DIR}/shaders")
    set_tests_properties(arp_editor_viewport_shader_sources_http_smoke PROPERTIES TIMEOUT 90 LABELS "editor;io;shader;http;smoke")
endif()
add_executable(arp_editor_command_tests tests/command_tests.cpp)
target_compile_definitions(arp_editor_command_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_command_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_2d_resources)
else()
    target_link_libraries(arp_editor_command_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
target_compile_options(arp_editor_command_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_command_tests PRIVATE -Wa,-mbig-obj)
endif()
add_test(NAME arp_editor_command_tests COMMAND arp_editor_command_tests)
add_executable(arp_editor_command_receipt_tests tests/command_receipt_tests.cpp command/editor_command.cpp)
target_include_directories(arp_editor_command_receipt_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}")
target_link_libraries(arp_editor_command_receipt_tests PRIVATE arp_core arp_fkyaml_headers)
target_compile_options(arp_editor_command_receipt_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_command_receipt_tests COMMAND arp_editor_command_receipt_tests)
add_test(NAME arp_editor_command_receipt_smoke COMMAND arp_editor_command_receipt_tests --smoke)
set_tests_properties(arp_editor_command_receipt_tests arp_editor_command_receipt_smoke PROPERTIES TIMEOUT 60)
add_executable(arp_editor_remote_server_tests tests/remote_server_tests.cpp)
target_compile_definitions(arp_editor_remote_server_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_remote_server_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_remote_server_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
else()
    target_link_libraries(arp_editor_remote_server_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_remote_server_tests COMMAND arp_editor_remote_server_tests)
set_tests_properties(arp_editor_remote_server_tests PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
add_executable(arp_editor_support_tests tests/support_tests.cpp)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_support_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
else()
    target_link_libraries(arp_editor_support_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
target_include_directories(arp_editor_support_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_compile_options(arp_editor_support_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_support_tests COMMAND arp_editor_support_tests)
add_executable(arp_editor_project_resource_tests tests/project_resource_tests.cpp)
target_include_directories(arp_editor_project_resource_tests PRIVATE
    "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_project_resource_tests PRIVATE
        arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
else()
    target_link_libraries(arp_editor_project_resource_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
target_compile_options(arp_editor_project_resource_tests PRIVATE -UNDEBUG)
add_test(NAME arp_editor_project_resource_tests COMMAND arp_editor_project_resource_tests)

add_executable(arp_editor_project_resource_source_tests tests/project_resource_source_tests.cpp)
target_link_libraries(arp_editor_project_resource_source_tests PRIVATE arp_editor_shell)
target_compile_options(arp_editor_project_resource_source_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN)
    target_link_options(arp_editor_project_resource_source_tests PRIVATE
        "SHELL:--preload-file \"${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/project_resources@/project-resource-fixture\"")
endif()
add_test(NAME arp_editor_project_resource_source_tests COMMAND arp_editor_project_resource_source_tests)
add_test(NAME arp_editor_project_resource_source_smoke COMMAND arp_editor_project_resource_source_tests --smoke)
set_tests_properties(arp_editor_project_resource_source_tests arp_editor_project_resource_source_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io")
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_project_resource_source_native_smoke COMMAND arp_editor_project_resource_source_tests --native)
    add_test(NAME arp_editor_project_resource_source_http_smoke
        COMMAND "${Python3_EXECUTABLE}" "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/project_resource_source_http_smoke.py"
            "$<TARGET_FILE:arp_editor_project_resource_source_tests>")
    set_tests_properties(arp_editor_project_resource_source_native_smoke arp_editor_project_resource_source_http_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
endif()

add_executable(arp_editor_terrain_preview_source_tests tests/terrain_preview_source_tests.cpp)
target_link_libraries(arp_editor_terrain_preview_source_tests PRIVATE arp_editor_shell)
target_compile_options(arp_editor_terrain_preview_source_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN)
    set(ARP_EDITOR_TERRAIN_SOURCE_FIXTURE_ROOT
        "${ARP_EDITOR_ENGINE_ROOT}/build/unified-io-evidence/i3-terrain-preview-sources/fixture"
        CACHE PATH "Native-produced terrain preview source fixture for Wasm CPU validation")
    target_link_options(arp_editor_terrain_preview_source_tests PRIVATE
        "SHELL:--preload-file \"${ARP_EDITOR_TERRAIN_SOURCE_FIXTURE_ROOT}@/terrain-preview-source-fixture\"")
endif()
add_test(NAME arp_editor_terrain_preview_source_tests COMMAND arp_editor_terrain_preview_source_tests)
add_test(NAME arp_editor_terrain_preview_source_smoke COMMAND arp_editor_terrain_preview_source_tests --smoke)
add_test(NAME arp_editor_terrain_preview_source_failure_smoke COMMAND arp_editor_terrain_preview_source_tests --failure-smoke)
set_tests_properties(arp_editor_terrain_preview_source_tests arp_editor_terrain_preview_source_smoke arp_editor_terrain_preview_source_failure_smoke
    PROPERTIES TIMEOUT 120 LABELS "editor;io")
if(WIN32)
    add_test(NAME arp_editor_terrain_preview_legacy_read_tests COMMAND arp_editor_terrain_preview_source_tests --legacy-read)
    add_test(NAME arp_editor_terrain_preview_legacy_read_smoke COMMAND arp_editor_terrain_preview_source_tests --legacy-read-smoke)
    set_tests_properties(arp_editor_terrain_preview_legacy_read_tests arp_editor_terrain_preview_legacy_read_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;legacy;cpu")
endif()
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_terrain_preview_source_native_smoke COMMAND arp_editor_terrain_preview_source_tests --native)
    add_test(NAME arp_editor_terrain_preview_source_http_smoke
        COMMAND "${Python3_EXECUTABLE}" "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/terrain_preview_source_http_smoke.py"
            "$<TARGET_FILE:arp_editor_terrain_preview_source_tests>")
    set_tests_properties(arp_editor_terrain_preview_source_native_smoke arp_editor_terrain_preview_source_http_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
    add_test(NAME arp_editor_terrain_preview_source_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/terrain_preview_source_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>" "$<TARGET_FILE:arp_editor_terrain_preview_source_tests>")
    set_tests_properties(arp_editor_terrain_preview_source_cli_smoke
        PROPERTIES TIMEOUT 150 LABELS "editor;io;smoke")
    set(ARP_EDITOR_WOCC_WORKSPACE_ROOT "" CACHE PATH "Explicit staged WOCC verification root with adoption.yaml")
    if(ARP_EDITOR_WOCC_WORKSPACE_ROOT)
        if(NOT IS_DIRECTORY "${ARP_EDITOR_WOCC_WORKSPACE_ROOT}")
            message(FATAL_ERROR "EDITOR-WOCC-EXPLICIT-WORKSPACE-MISSING")
        endif()
        add_test(NAME arp_editor_wocc_workspace_cli_smoke
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/wocc_workspace_cli_smoke.py"
                --editor "$<TARGET_FILE:arp_editor>" --cli "$<TARGET_FILE:arp_editor_cli>"
                --root "${ARP_EDITOR_WOCC_WORKSPACE_ROOT}"
                --output "${CMAKE_BINARY_DIR}/editor-wocc-evidence/native-cli")
        set_tests_properties(arp_editor_wocc_workspace_cli_smoke
            PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS "editor;io;wocc;smoke")
    endif()
endif()

add_test(NAME arp_editor_build_contract_tests
    COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/tests/tooling/editor_build_contract_tests.py")
if(NOT EMSCRIPTEN AND NOT ANDROID AND NOT IOS AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    add_library(arp_editor_cli_source STATIC cli/cli_source.cpp)
    target_include_directories(arp_editor_cli_source PUBLIC "${ARP_EDITOR_ENGINE_ROOT}")
    target_link_libraries(arp_editor_cli_source PUBLIC arp_editor_cold_host_read)
    add_executable(arp_editor_cli_source_tests tests/cli_source_tests.cpp)
    target_link_libraries(arp_editor_cli_source_tests PRIVATE arp_editor_cli_source)
    target_compile_options(arp_editor_cli_source_tests PRIVATE -UNDEBUG)
    arp_add_mingw_static_runtime(arp_editor_cli_source_tests)
    add_test(NAME arp_editor_cli_source_tests COMMAND arp_editor_cli_source_tests)
    add_test(NAME arp_editor_cli_source_smoke COMMAND arp_editor_cli_source_tests --smoke)
    set_tests_properties(arp_editor_cli_source_tests arp_editor_cli_source_smoke PROPERTIES
        TIMEOUT 60 LABELS "editor;cli;io;smoke")
    add_executable(arp_editor_cli cli/main.cpp)
    target_include_directories(arp_editor_cli PRIVATE "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
    # Ship the interpreter program with its executable so the CLI and its
    # command implementation always have the same version.
    set(_arp_editor_cli_source "${CMAKE_CURRENT_SOURCE_DIR}/cli/arp_editor_cli.arp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_arp_editor_cli_source}")
    file(READ "${_arp_editor_cli_source}" _arp_editor_cli_program)
    string(FIND "${_arp_editor_cli_program}" ")ARP_CLI_SOURCE\"" _arp_editor_cli_delimiter)
    if(NOT _arp_editor_cli_delimiter EQUAL -1)
        message(FATAL_ERROR "The ARP Editor CLI source contains its C++ embedding delimiter")
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/arp_editor_cli_program.h" CONTENT
        "inline constexpr auto kEditorCliProgram = R\"ARP_CLI_SOURCE(@_arp_editor_cli_program@)ARP_CLI_SOURCE\";\n" @ONLY)
    target_include_directories(arp_editor_cli PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(arp_editor_cli PRIVATE
        arp_script_editor_runtime
        arp_script_host_plugin_runtime
        arp_script_plugin_network_static
        arp_network)
    if(WIN32 AND MINGW)
        arp_add_mingw_static_runtime(arp_editor_cli)
    endif()
    set_target_properties(arp_editor_cli PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
    target_compile_definitions(arp_editor_remote_server_tests PRIVATE
        ARP_EDITOR_CLI_EXECUTABLE="$<TARGET_FILE:arp_editor_cli>")
    add_dependencies(arp_editor_remote_server_tests arp_editor_cli)
    add_test(NAME arp_editor_cli_help_smoke COMMAND arp_editor_cli --help)
    set_tests_properties(arp_editor_cli_help_smoke PROPERTIES TIMEOUT 30)
    add_test(NAME arp_editor_project_io_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/project_io_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>")
    set_tests_properties(arp_editor_project_io_cli_smoke PROPERTIES TIMEOUT 150 LABELS "editor;io;smoke")
    add_test(NAME arp_editor_source_script_save_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/source_script_save_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>")
    set_tests_properties(arp_editor_source_script_save_cli_smoke PROPERTIES TIMEOUT 180 LABELS "editor;io;save;smoke")
    add_test(NAME arp_editor_source_scene_save_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/source_scene_save_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>" "$<TARGET_FILE:arp_editor_source_scene_save_tests>")
    set_tests_properties(arp_editor_source_scene_save_cli_smoke PROPERTIES TIMEOUT 240 LABELS "editor;io;save;smoke")
    add_test(NAME arp_editor_source_project_save_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/source_project_save_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>" "$<TARGET_FILE:arp_editor_source_scene_save_tests>"
            --output "${CMAKE_BINARY_DIR}/unified-io-evidence/i5-project-settings/cli")
    set_tests_properties(arp_editor_source_project_save_cli_smoke PROPERTIES TIMEOUT 240 LABELS "editor;io;save;smoke")
    add_test(NAME arp_editor_scene_source_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/scene_source_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>" "$<TARGET_FILE:arp_editor_scene_source_shell_tests>")
    set_tests_properties(arp_editor_scene_source_cli_smoke PROPERTIES TIMEOUT 150 LABELS "editor;io;smoke")
    add_test(NAME arp_editor_source_script_authoring_cli_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/source_script_authoring_cli_smoke.py"
            "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>" "$<TARGET_FILE:arp_editor_source_script_authoring_tests>")
    set_tests_properties(arp_editor_source_script_authoring_cli_smoke PROPERTIES TIMEOUT 150 LABELS "editor;io;smoke")
endif()
if(ARP_EDITOR_WEBGL_PRODUCT)
    add_executable(arp_editor app/editor_webgl_application.cpp
        ingress/editor_platform_input_router.cpp ui/editor_ui_assets.cpp)
else()
add_executable(arp_editor main.cpp
    ingress/editor_platform_input_router.cpp
    validation/editor_reference_drag_smoke.cpp
    validation/editor_inspector_resource_reference_smoke.cpp
    validation/editor_inspector_picker_smoke.cpp
    validation/editor_inspector_reference_smoke.cpp
    validation/editor_reference_focus_smoke.cpp
    validation/editor_resource_navigation_smoke.cpp
    validation/editor_transform_gesture_smoke.cpp
    validation/editor_transform_input_smoke.cpp
    validation/editor_transform_settings_smoke.cpp
    validation/editor_inspector_safety_smoke.cpp
    validation/editor_inspector_label_smoke.cpp
    validation/editor_script_command_smoke.cpp
    validation/editor_script_presence_smoke.cpp
    validation/editor_script_inspector_smoke.cpp
    validation/editor_script_input_smoke.cpp
    validation/editor_script_modal_smoke.cpp
    validation/editor_modifier_smoke.cpp
    validation/editor_scene_keyboard_smoke.cpp
    validation/editor_scene_modal_smoke.cpp
    validation/editor_object_view_smoke.cpp
    validation/editor_inspector_selection_smoke.cpp
    app/editor_application.cpp
    app/editor_project_source_host.cpp
    app/game_preview.cpp
    ui/editor_ui_assets.cpp
    "${ARP_EDITOR_ENGINE_ROOT}/src/platform/common/platform_lifecycle_state.cpp")
endif()
target_link_libraries(arp_editor PRIVATE arp_editor_ui_sources)
if(WIN32)
    target_compile_definitions(arp_editor PRIVATE ARP_EDITOR_UI_FONT_ROOT="${ARP_EDITOR_UI_FONT_ROOT}")
endif()
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_play_launch_cli_tests
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/play_launch_cli_tests.py" "$<TARGET_FILE:arp_editor>")
    set_tests_properties(arp_editor_play_launch_cli_tests PROPERTIES TIMEOUT 60)
    if(TARGET arp_editor_cli)
        add_test(NAME arp_editor_transform_pivot_cli_tests
            COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/transform_pivot_cli_tests.py"
                "$<TARGET_FILE:arp_editor_cli>")
        set_tests_properties(arp_editor_transform_pivot_cli_tests PROPERTIES TIMEOUT 60)
        add_test(NAME arp_editor_transform_settings_cli_tests
            COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/transform_settings_cli_tests.py"
                "$<TARGET_FILE:arp_editor_cli>")
        set_tests_properties(arp_editor_transform_settings_cli_tests PROPERTIES TIMEOUT 120)
        add_test(NAME arp_editor_source_receipt_cli_tests
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tests/source_receipt_cli_tests.py"
                "$<TARGET_FILE:arp_editor_cli>")
        set_tests_properties(arp_editor_source_receipt_cli_tests PROPERTIES TIMEOUT 120 LABELS "editor;io;cli")
        add_test(NAME arp_editor_selection_focus_cli_smoke
            COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/selection_focus_cli_tests.py"
                "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor_cli>")
        set_tests_properties(arp_editor_selection_focus_cli_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    endif()
endif()
target_include_directories(arp_editor PRIVATE "${ARP_EDITOR_ENGINE_ROOT}" "${ARP_EDITOR_ENGINE_ROOT}/src")
target_sources(arp_editor PRIVATE app/editor_workspace_connection_profile.cpp)
if(MINGW)
    # Generated Native packages import the same Value/allocator implementation
    # used by the static desktop host. No second runtime DLL is loaded.
    arp_enable_script_hybrid_host(arp_editor)
    # The dynamic loader consumes the import library beside the executable.
    set_target_properties(arp_editor PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
    foreach(phase before after)
        add_test(NAME arp_editor_hybrid_${phase}_hidden_smoke
            COMMAND arp_editor --smoke --inspector-safety-smoke script_hybrid_${phase})
        set_tests_properties(arp_editor_hybrid_${phase}_hidden_smoke
            PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    endforeach()
    target_compile_definitions(arp_editor PRIVATE
        ARP_EDITOR_HYBRID_HOST="$<TARGET_FILE:arp_editor>"
        ARP_EDITOR_HYBRID_CACHE="${CMAKE_BINARY_DIR}/editor-hybrid-cache"
        ARP_EDITOR_HYBRID_AOTC="$<TARGET_FILE:arp_script_aotc>"
        ARP_EDITOR_HYBRID_CXX="${CMAKE_CXX_COMPILER}"
        ARP_EDITOR_HYBRID_NM="${CMAKE_NM}"
        ARP_EDITOR_HYBRID_OBJDUMP="${CMAKE_OBJDUMP}"
        ARP_EDITOR_HYBRID_INCLUDE="${ARP_EDITOR_ENGINE_ROOT}/src")
    add_dependencies(arp_editor arp_script_aotc)
endif()
if(ARP_EDITOR_WEBGL_PRODUCT)
    include(web/EditorWebGl.cmake)
elseif(EMSCRIPTEN)
    set(ARP_EDITOR_WEB_MONO_FONT "" CACHE FILEPATH "Monospace font file preloaded by the ARP Editor Web build")
    set(ARP_EDITOR_WEB_CJK_FONT "" CACHE FILEPATH "CJK font file preloaded by the ARP Editor Web build")
    if(NOT ARP_EDITOR_WEB_MONO_FONT)
        foreach(_candidate IN ITEMS "C:/Windows/Fonts/consola.ttf" "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf" "/usr/share/fonts/truetype/liberation2/LiberationMono-Regular.ttf")
            if(EXISTS "${_candidate}")
                set(ARP_EDITOR_WEB_MONO_FONT "${_candidate}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT ARP_EDITOR_WEB_CJK_FONT)
        foreach(_candidate IN ITEMS "C:/Windows/Fonts/Deng.ttf" "C:/Windows/Fonts/msyh.ttc" "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc" "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc")
            if(EXISTS "${_candidate}")
                set(ARP_EDITOR_WEB_CJK_FONT "${_candidate}")
                break()
            endif()
        endforeach()
    endif()
    if(NOT ARP_EDITOR_WEB_MONO_FONT OR NOT ARP_EDITOR_WEB_CJK_FONT)
        message(FATAL_ERROR "ARP Editor Web build needs ARP_EDITOR_WEB_MONO_FONT and ARP_EDITOR_WEB_CJK_FONT font files")
    endif()
    target_compile_definitions(arp_editor PRIVATE ARP_SOURCE_DIR="/app" ARP_SHADER_DIR="/shaders")
    target_link_libraries(arp_editor PRIVATE arp_editor_viewport_renderer arp_editor_shell arp_assets arp_platform arp_renderer arp_render_graph arp_rhi arp_rhi_semantics arp_gui arp_ui_runtime arp_resource arp_2d_resources arp_script_runtime arp_script_ir arp_script_frontend arp_script_interpreter arp_script_aot_tooling)
    target_link_options(arp_editor PRIVATE
        "--pre-js=${ARP_EDITOR_ENGINE_ROOT}/editor/tools/web_diagnostics_pre.js"
        "--pre-js=${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/webgpu_device_bootstrap_pre.js"
        -sASYNCIFY -sASYNCIFY_STACK_SIZE=262144 -sALLOW_MEMORY_GROWTH=1
        -sGROWABLE_ARRAYBUFFERS=0
        "--preload-file=${ARP_EDITOR_ENGINE_ROOT}/editor/resources@/app/editor/resources"
        "--preload-file=${CMAKE_BINARY_DIR}/shaders@/shaders"
        "--preload-file=${ARP_EDITOR_ENGINE_ROOT}/3rd/JoltPhysics-5.6.0/Assets/Fonts/Roboto-Regular.ttf@/fonts/editor.ttf"
        "--preload-file=${ARP_EDITOR_WEB_MONO_FONT}@/fonts/code.ttf"
        "--preload-file=${ARP_EDITOR_WEB_CJK_FONT}@/fonts/cjk.ttf")
    set_property(TARGET arp_editor APPEND PROPERTY LINK_DEPENDS
        "${ARP_EDITOR_ENGINE_ROOT}/editor/tools/web_diagnostics_pre.js"
        "${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/webgpu_device_bootstrap_pre.js")
    set_target_properties(arp_editor PROPERTIES SUFFIX ".html")
    add_dependencies(arp_editor arp_compile_shaders)
else()
    target_compile_definitions(arp_editor PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}" ARP_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders")
    if(WIN32 AND EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
        target_include_directories(arp_editor PRIVATE "C:/Program Files/RenderDoc")
        target_compile_definitions(arp_editor PRIVATE ARP_RENDERDOC_APP_AVAILABLE=1)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor PRIVATE arp_editor_viewport_renderer arp_editor_shell arp_assets arp_platform arp_renderer arp_render_graph arp_rhi arp_rhi_semantics arp_gui arp_ui_runtime arp_resource arp_2d_resources arp_script_runtime arp_script_ir arp_script_frontend arp_script_interpreter arp_script_aot_tooling)
    else()
        target_link_libraries(arp_editor PRIVATE arp_editor_viewport_renderer arp_editor_shell arp_assets arp_platform arp_renderer arp_render_graph arp_rhi arp_rhi_semantics "$<LINK_GROUP:RESCAN,arp_gui,arp_ui_runtime,arp_resource,arp_2d_resources,arp_3d,arp_2d,arp_ui_render_resources,arp_sprite_resources>" arp_script_runtime arp_script_ir arp_script_frontend arp_script_interpreter arp_script_aot_tooling)
    endif()
    if(WIN32)
        enable_language(RC)
        set(ARP_EDITOR_ICON_FILE
            "${ARP_EDITOR_ENGINE_ROOT}/editor/resources/arp_editor.ico")
        set(ARP_EDITOR_ICON_RC "${CMAKE_CURRENT_BINARY_DIR}/arp_editor_icon.rc")
        set(ARP_EDITOR_ICON_CONTRACT_HEADER
            "${ARP_EDITOR_ENGINE_ROOT}/src/platform/windows/windows_application_icon.h")
        configure_file("${ARP_EDITOR_ENGINE_ROOT}/editor/resources/arp_editor.rc.in"
            "${ARP_EDITOR_ICON_RC}" @ONLY)
        set_source_files_properties("${ARP_EDITOR_ICON_RC}" PROPERTIES
            OBJECT_DEPENDS "${ARP_EDITOR_ICON_FILE};${ARP_EDITOR_ICON_CONTRACT_HEADER}")
        add_library(arp_editor_icon OBJECT "${ARP_EDITOR_ICON_RC}")
        target_sources(arp_editor PRIVATE $<TARGET_OBJECTS:arp_editor_icon>)
        add_executable(arp_platform_window_icon_tests
            "${ARP_EDITOR_ENGINE_ROOT}/tests/integration/platform_window_icon_tests.cpp"
            $<TARGET_OBJECTS:arp_editor_icon>)
        target_include_directories(arp_platform_window_icon_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/src")
        target_link_libraries(arp_platform_window_icon_tests PRIVATE arp_platform)
        target_compile_options(arp_platform_window_icon_tests PRIVATE -UNDEBUG)
        if(MINGW)
            target_link_options(arp_platform_window_icon_tests PRIVATE -static-libstdc++ -static-libgcc)
        endif()
        add_test(NAME arp_platform_window_icon_tests COMMAND arp_platform_window_icon_tests)
        set_tests_properties(arp_platform_window_icon_tests PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
        if(MINGW)
            target_link_options(arp_editor PRIVATE -static-libstdc++ -static-libgcc)
            # Full static Debug DWARF can exceed the Windows PE file limit.
            # PE compression is unsupported by this MinGW toolchain; keep the
            # source-level symbols in a separate, GDB-linked companion file.
            if(CMAKE_BUILD_TYPE STREQUAL "Debug")
                if(NOT CMAKE_OBJCOPY)
                    message(FATAL_ERROR "MinGW Debug Editor requires objcopy for split debug symbols")
                endif()
                add_custom_command(TARGET arp_editor POST_BUILD
                    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/../arp_editor.exe.debug"
                    COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor>.debug"
                    COMMAND "${CMAKE_OBJCOPY}" --strip-debug "$<TARGET_FILE:arp_editor>"
                    # MinGW objcopy can fail while replacing the PE in place.
                    COMMAND "${CMAKE_OBJCOPY}" "--add-gnu-debuglink=$<TARGET_FILE:arp_editor>.debug"
                        "$<TARGET_FILE:arp_editor>" "$<TARGET_FILE:arp_editor>.linked"
                    COMMAND "${CMAKE_COMMAND}" -E rename "$<TARGET_FILE:arp_editor>.linked" "$<TARGET_FILE:arp_editor>"
                    VERBATIM)
            endif()
        endif()
    endif()
    add_dependencies(arp_editor arp_compile_shaders)
    add_test(NAME arp_editor_hidden_smoke COMMAND arp_editor --smoke)
    foreach(_scenario IN ITEMS before move scale rotate undo redo world_axes local_axes local_move
            local_scale world_scale_rejected local_rotate world_rotate local_undo local_redo
            snap_before snap_move snap_negative snap_scale snap_rotate snap_undo snap_redo batch_move batch_undo batch_redo
            group_move group_rotate group_scale group_individual group_undo group_redo
            settings_open settings_draft settings_invalid settings_failed settings_applied settings_cancel
            input_tool input_text input_modal input_recovery)
        add_test(NAME arp_editor_transform_gesture_${_scenario}_hidden_smoke
            COMMAND arp_editor --smoke --transform-gesture-smoke ${_scenario})
        set_tests_properties(arp_editor_transform_gesture_${_scenario}_hidden_smoke
            PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endforeach()
    add_test(NAME arp_editor_after_hidden_smoke COMMAND arp_editor --smoke --after)
    add_test(NAME arp_editor_script_hidden_smoke
        COMMAND arp_editor --smoke --project-root ${ARP_EDITOR_ENGINE_ROOT}
                --open-script editor/resources/editor_sample.arp)
    if(WIN32 AND NOT EMSCRIPTEN)
        add_test(NAME arp_editor_viewport_pipeline_hidden_smoke
            COMMAND arp_editor --smoke --viewport-pipeline-smoke)
        set_tests_properties(arp_editor_viewport_pipeline_hidden_smoke PROPERTIES
            TIMEOUT 60 RUN_SERIAL TRUE)
        add_test(NAME arp_editor_terrain_resource_hidden_smoke
            COMMAND arp_editor --smoke --terrain-resource-smoke)
        set_tests_properties(arp_editor_terrain_resource_hidden_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
        add_test(NAME arp_editor_viewport_runtime_hidden_smoke
            COMMAND arp_editor --smoke --viewport-runtime-smoke
                    --project-root ${ARP_EDITOR_ENGINE_ROOT}/tests/fixtures/editor_tilemap_project)
        set_tests_properties(arp_editor_viewport_runtime_hidden_smoke PROPERTIES
            TIMEOUT 60 RUN_SERIAL TRUE)
        add_test(NAME arp_editor_viewport_shader_host_http_smoke
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/viewport_shader_host_http_smoke.py"
                "$<TARGET_FILE:arp_editor>" "${CMAKE_BINARY_DIR}/shaders" "${CMAKE_BINARY_DIR}/editor-viewport-shader-host")
        set_tests_properties(arp_editor_viewport_shader_host_http_smoke PROPERTIES
            TIMEOUT 180 RUN_SERIAL TRUE LABELS "editor;io;shader;http;smoke")
        add_test(NAME arp_editor_ui_source_host_http_smoke
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_source_host_http_smoke.py"
                "$<TARGET_FILE:arp_editor>" "${CMAKE_CURRENT_SOURCE_DIR}/resources"
                "${ARP_EDITOR_UI_FONT_ROOT}" "${CMAKE_BINARY_DIR}/shaders"
                "${CMAKE_BINARY_DIR}/editor-ui-source-host")
        set_tests_properties(arp_editor_ui_source_host_http_smoke PROPERTIES
            TIMEOUT 240 RUN_SERIAL TRUE LABELS "editor;ui;io;http;smoke")
    endif()
    set_tests_properties(arp_editor_hidden_smoke arp_editor_after_hidden_smoke
        arp_editor_script_hidden_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()


# Keep the standard editor beside the engine artifacts in this build tree.
if(TARGET arp_editor_scene_migrate)
    add_dependencies(arp_editor arp_editor_scene_migrate)
endif()
set_target_properties(arp_editor arp_editor_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")

if(NOT EMSCRIPTEN)
    foreach(scenario view_visible view_hidden view_shown view_locked view_unlocked view_ui_hidden view_ui_shown drag_hover drag_assigned drag_rejected drag_cancelled nav_valid nav_current nav_missing nav_unmapped nav_failed nav_retry focus_valid focus_current focus_missing focus_failed focus_retry normal failed retry ref_unassigned ref_missing ref_type ref_repaired res_unassigned res_missing res_type res_not_ready res_capacity res_repaired res_stale picker_first picker_last picker_repaired picker_invalid picker_objects picker_object_repaired selection_same selection_mixed selection_incompatible selection_ambiguous selection_failed selection_retry selection_single)
        add_test(NAME arp_editor_inspector_${scenario}_hidden_smoke COMMAND arp_editor --smoke --inspector-safety-smoke ${scenario})
        set_tests_properties(arp_editor_inspector_${scenario}_hidden_smoke PROPERTIES TIMEOUT 60)
    endforeach()
endif()

if(NOT EMSCRIPTEN)
    add_executable(arp_editor_reference_drag_tests tests/reference_drag_tests.cpp
        ingress/editor_platform_input_router.cpp validation/editor_reference_drag_smoke.cpp)
    target_compile_definitions(arp_editor_reference_drag_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_reference_drag_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_reference_drag_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_reference_drag_tests PRIVATE
            arp_editor_shell arp_platform arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_reference_drag_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>" arp_platform)
    endif()
    add_test(NAME arp_editor_reference_drag_tests COMMAND arp_editor_reference_drag_tests)
    add_test(NAME arp_editor_reference_drag_smoke COMMAND arp_editor_reference_drag_tests --smoke)
    set_tests_properties(arp_editor_reference_drag_tests arp_editor_reference_drag_smoke PROPERTIES TIMEOUT 120)
endif()

if(NOT EMSCRIPTEN)
    add_executable(arp_editor_object_view_state_tests tests/object_view_state_tests.cpp)
    target_compile_options(arp_editor_object_view_state_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_object_view_state_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_object_view_state_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_object_view_state_tests COMMAND arp_editor_object_view_state_tests)
    add_test(NAME arp_editor_object_view_state_smoke COMMAND arp_editor_object_view_state_tests --smoke)
    set_tests_properties(arp_editor_object_view_state_tests arp_editor_object_view_state_smoke PROPERTIES TIMEOUT 120)
    add_executable(arp_editor_object_view_command_tests tests/object_view_command_tests.cpp)
    target_compile_definitions(arp_editor_object_view_command_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_object_view_command_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_object_view_command_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_object_view_command_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_object_view_command_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_object_view_command_tests COMMAND arp_editor_object_view_command_tests)
    add_test(NAME arp_editor_object_view_command_smoke COMMAND arp_editor_object_view_command_tests --smoke)
    set_tests_properties(arp_editor_object_view_command_tests arp_editor_object_view_command_smoke PROPERTIES TIMEOUT 120)
    add_executable(arp_editor_object_view_ui_tests tests/object_view_ui_tests.cpp ingress/editor_platform_input_router.cpp)
    target_compile_definitions(arp_editor_object_view_ui_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_object_view_ui_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_object_view_ui_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_object_view_ui_tests PRIVATE
            arp_editor_shell arp_platform arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_object_view_ui_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>" arp_platform)
    endif()
    add_test(NAME arp_editor_object_view_ui_tests COMMAND arp_editor_object_view_ui_tests)
    add_test(NAME arp_editor_object_view_ui_smoke COMMAND arp_editor_object_view_ui_tests --smoke)
    set_tests_properties(arp_editor_object_view_ui_tests arp_editor_object_view_ui_smoke PROPERTIES TIMEOUT 120)
    add_executable(arp_editor_inspector_label_layout_tests
        tests/inspector_label_layout_tests.cpp validation/editor_inspector_label_smoke.cpp)
    target_compile_definitions(arp_editor_inspector_label_layout_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_inspector_label_layout_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_inspector_label_layout_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_inspector_label_layout_tests PRIVATE
            arp_editor_shell arp_ui_runtime arp_resource arp_script_host_plugin_runtime arp_3d arp_2d_resources)
    else()
        target_link_libraries(arp_editor_inspector_label_layout_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_inspector_label_layout_tests COMMAND arp_editor_inspector_label_layout_tests)
    add_test(NAME arp_editor_inspector_label_layout_smoke COMMAND arp_editor_inspector_label_layout_tests --smoke)
    set_tests_properties(arp_editor_inspector_label_layout_tests arp_editor_inspector_label_layout_smoke PROPERTIES TIMEOUT 120)
    foreach(scenario label_nested label_locked script_failed script_retry script_closed
        script_input_edited script_input_selected script_input_saved
        script_modal_open script_modal_failed script_modal_retry script_modal_closed
        modifier_control modifier_shift modifier_released
        scene_keys_tool scene_keys_text scene_keys_save
        scene_modal_open scene_modal_failed scene_modal_retry scene_modal_saved scene_modal_confirm)
        add_test(NAME arp_editor_inspector_${scenario}_hidden_smoke COMMAND arp_editor --smoke --inspector-safety-smoke ${scenario})
        set_tests_properties(arp_editor_inspector_${scenario}_hidden_smoke PROPERTIES TIMEOUT 60)
    endforeach()
endif()

add_executable(arp_editor_scene_script_binding_tests tests/scene_script_binding_tests.cpp)
target_compile_definitions(arp_editor_scene_script_binding_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_script_binding_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_script_binding_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_script_binding_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_script_binding_tests COMMAND arp_editor_scene_script_binding_tests)
add_test(NAME arp_editor_scene_script_binding_smoke COMMAND arp_editor_scene_script_binding_tests --smoke)
set_tests_properties(arp_editor_scene_script_binding_tests arp_editor_scene_script_binding_smoke PROPERTIES TIMEOUT 120)

add_test(NAME arp_editor_script_persistence_boundary_tests COMMAND arp_editor_scene_script_binding_tests --persistence-boundary)
add_test(NAME arp_editor_script_persistence_boundary_smoke COMMAND arp_editor_scene_script_binding_tests --persistence-smoke)
set_tests_properties(arp_editor_script_persistence_boundary_tests arp_editor_script_persistence_boundary_smoke PROPERTIES TIMEOUT 120)

add_executable(arp_editor_script_component_archive_tests tests/script_component_archive_tests.cpp)
target_compile_definitions(arp_editor_script_component_archive_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_script_component_archive_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_script_component_archive_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_script_component_archive_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_script_component_archive_tests COMMAND arp_editor_script_component_archive_tests)
add_test(NAME arp_editor_script_component_archive_smoke COMMAND arp_editor_script_component_archive_tests --smoke)
set_tests_properties(arp_editor_script_component_archive_tests arp_editor_script_component_archive_smoke PROPERTIES TIMEOUT 120)
add_test(NAME arp_editor_script_component_form_tests COMMAND arp_editor_script_component_archive_tests --form)
add_test(NAME arp_editor_script_component_form_smoke COMMAND arp_editor_script_component_archive_tests --form-smoke)
set_tests_properties(arp_editor_script_component_form_tests arp_editor_script_component_form_smoke PROPERTIES TIMEOUT 120)

add_executable(arp_editor_scene_script_codec_tests tests/scene_script_codec_tests.cpp)
if(EMSCRIPTEN)
    target_link_options(arp_editor_scene_script_codec_tests PRIVATE
        "-sSTACK_SIZE=1048576" "-sSTACK_OVERFLOW_CHECK=2"
        "-sINITIAL_MEMORY=134217728" "-sALLOW_MEMORY_GROWTH=0")
endif()
target_compile_definitions(arp_editor_scene_script_codec_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_script_codec_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_script_codec_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_script_codec_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_script_codec_tests COMMAND arp_editor_scene_script_codec_tests)
add_test(NAME arp_editor_scene_script_codec_smoke COMMAND arp_editor_scene_script_codec_tests --smoke)
set_tests_properties(arp_editor_scene_script_codec_tests arp_editor_scene_script_codec_smoke PROPERTIES TIMEOUT 120)
add_test(NAME arp_editor_scene_script_source_tests COMMAND arp_editor_scene_script_codec_tests --source)
add_test(NAME arp_editor_scene_script_source_smoke COMMAND arp_editor_scene_script_codec_tests --source-smoke)
set_tests_properties(arp_editor_scene_script_source_tests arp_editor_scene_script_source_smoke
    PROPERTIES TIMEOUT 180 LABELS "editor;io")
if(NOT EMSCRIPTEN)
    add_test(NAME arp_editor_scene_script_source_native_smoke COMMAND arp_editor_scene_script_codec_tests --source-native)
    add_test(NAME arp_editor_scene_script_source_http_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${ARP_EDITOR_ENGINE_ROOT}/editor/tests/scene_script_source_http_smoke.py"
            "$<TARGET_FILE:arp_editor_scene_script_codec_tests>")
    set_tests_properties(arp_editor_scene_script_source_native_smoke arp_editor_scene_script_source_http_smoke
        PROPERTIES TIMEOUT 180 LABELS "editor;io;smoke")
endif()

add_executable(arp_editor_scene_script_file_preparation_tests tests/scene_script_file_preparation_tests.cpp)
target_compile_definitions(arp_editor_scene_script_file_preparation_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_script_file_preparation_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_script_file_preparation_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_script_file_preparation_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_script_file_preparation_tests COMMAND arp_editor_scene_script_file_preparation_tests)
add_test(NAME arp_editor_scene_script_file_preparation_smoke COMMAND arp_editor_scene_script_file_preparation_tests --smoke)
set_tests_properties(arp_editor_scene_script_file_preparation_tests arp_editor_scene_script_file_preparation_smoke PROPERTIES TIMEOUT 120)

add_executable(arp_editor_scene_script_file_tests tests/scene_script_file_tests.cpp)
target_compile_definitions(arp_editor_scene_script_file_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_script_file_tests PRIVATE -UNDEBUG)
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_script_file_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_script_file_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_script_file_tests COMMAND arp_editor_scene_script_file_tests)
add_test(NAME arp_editor_scene_script_file_smoke COMMAND arp_editor_scene_script_file_tests --smoke)
set_tests_properties(arp_editor_scene_script_file_tests arp_editor_scene_script_file_smoke PROPERTIES TIMEOUT 120)

# Native Scene FileService migration keeps the real filesystem/worker contract.
if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_persistence_io_tests tests/scene_persistence_io_tests.cpp)
    target_compile_options(arp_editor_scene_persistence_io_tests PRIVATE -UNDEBUG)
    if(APPLE)
        target_link_libraries(arp_editor_scene_persistence_io_tests PRIVATE arp_editor_shell)
    else()
        target_link_libraries(arp_editor_scene_persistence_io_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_persistence_io_tests COMMAND arp_editor_scene_persistence_io_tests)
    add_test(NAME arp_editor_scene_persistence_io_smoke COMMAND arp_editor_scene_persistence_io_tests --smoke)
    set_tests_properties(arp_editor_scene_persistence_io_tests arp_editor_scene_persistence_io_smoke
        PROPERTIES TIMEOUT 120 LABELS "editor;io")
endif()

add_executable(arp_editor_scene_script_shell_tests tests/scene_script_shell_tests.cpp)
target_compile_definitions(arp_editor_scene_script_shell_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
target_compile_options(arp_editor_scene_script_shell_tests PRIVATE -UNDEBUG)
if(MINGW)
    target_compile_options(arp_editor_scene_script_shell_tests PRIVATE -Wa,-mbig-obj)
endif()
if(EMSCRIPTEN OR APPLE)
    target_link_libraries(arp_editor_scene_script_shell_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
else()
    target_link_libraries(arp_editor_scene_script_shell_tests PRIVATE
        "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
endif()
add_test(NAME arp_editor_scene_script_shell_tests COMMAND arp_editor_scene_script_shell_tests)
add_test(NAME arp_editor_scene_script_shell_smoke COMMAND arp_editor_scene_script_shell_tests --smoke)
set_tests_properties(arp_editor_scene_script_shell_tests arp_editor_scene_script_shell_smoke PROPERTIES TIMEOUT 240)

add_test(NAME arp_editor_scene_script_recovery_tests COMMAND arp_editor_scene_script_shell_tests --recovery)
add_test(NAME arp_editor_scene_script_recovery_smoke COMMAND arp_editor_scene_script_shell_tests --recovery-smoke)
set_tests_properties(arp_editor_scene_script_recovery_tests arp_editor_scene_script_recovery_smoke PROPERTIES TIMEOUT 240)

if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_script_presence_tests tests/scene_script_presence_tests.cpp)
    target_compile_definitions(arp_editor_scene_script_presence_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_script_presence_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_scene_script_presence_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_script_presence_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
    else()
        target_link_libraries(arp_editor_scene_script_presence_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_scene_script_presence_tests COMMAND arp_editor_scene_script_presence_tests)
    add_test(NAME arp_editor_scene_script_presence_smoke COMMAND arp_editor_scene_script_presence_tests --smoke)
    set_tests_properties(arp_editor_scene_script_presence_tests arp_editor_scene_script_presence_smoke PROPERTIES TIMEOUT 240)
    add_executable(arp_editor_script_inspector_tests tests/script_inspector_tests.cpp)
    target_compile_definitions(arp_editor_script_inspector_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_inspector_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_script_inspector_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_inspector_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
    else()
        target_link_libraries(arp_editor_script_inspector_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_inspector_tests COMMAND arp_editor_script_inspector_tests)
    add_test(NAME arp_editor_script_inspector_smoke COMMAND arp_editor_script_inspector_tests --smoke)
    set_tests_properties(arp_editor_script_inspector_tests arp_editor_script_inspector_smoke PROPERTIES TIMEOUT 240)
    add_executable(arp_editor_script_attachment_ui_tests tests/script_attachment_ui_tests.cpp)
    target_compile_definitions(arp_editor_script_attachment_ui_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_script_attachment_ui_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_script_attachment_ui_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_script_attachment_ui_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
    else()
        target_link_libraries(arp_editor_script_attachment_ui_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    add_test(NAME arp_editor_script_attachment_ui_tests COMMAND arp_editor_script_attachment_ui_tests)
    add_test(NAME arp_editor_script_attachment_ui_smoke COMMAND arp_editor_script_attachment_ui_tests --smoke)
    set_tests_properties(arp_editor_script_attachment_ui_tests arp_editor_script_attachment_ui_smoke PROPERTIES TIMEOUT 240)
    foreach(scenario IN ITEMS menu draft invalid applied failed retry)
        add_test(NAME arp_editor_script_attachment_${scenario}_hidden_smoke
            COMMAND arp_editor --smoke --inspector-safety-smoke attach_${scenario})
        set_tests_properties(arp_editor_script_attachment_${scenario}_hidden_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endforeach()
    foreach(scenario IN ITEMS draft applied reference invalid failed retry)
        add_test(NAME arp_editor_script_inspector_${scenario}_hidden_smoke
            COMMAND arp_editor --smoke --inspector-safety-smoke fields_${scenario})
        set_tests_properties(arp_editor_script_inspector_${scenario}_hidden_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endforeach()
    foreach(scenario IN ITEMS before removed undo redo)
        add_test(NAME arp_editor_script_presence_${scenario}_hidden_smoke
            COMMAND arp_editor --smoke --inspector-safety-smoke presence_${scenario})
        set_tests_properties(arp_editor_script_presence_${scenario}_hidden_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endforeach()
endif()


if(NOT EMSCRIPTEN)
    add_executable(arp_editor_scene_script_remote_tests tests/scene_script_remote_tests.cpp)
    target_include_directories(arp_editor_scene_script_remote_tests PRIVATE "${ARP_EDITOR_ENGINE_ROOT}/3rd/assimp-6.0.5/contrib/rapidjson/include")
    target_compile_definitions(arp_editor_scene_script_remote_tests PRIVATE ARP_SOURCE_DIR="${ARP_EDITOR_ENGINE_ROOT}")
    target_compile_options(arp_editor_scene_script_remote_tests PRIVATE -UNDEBUG)
    if(MINGW)
        target_compile_options(arp_editor_scene_script_remote_tests PRIVATE -Wa,-mbig-obj)
    endif()
    if(EMSCRIPTEN OR APPLE)
        target_link_libraries(arp_editor_scene_script_remote_tests PRIVATE arp_editor_shell arp_editor_script_authoring)
    else()
        target_link_libraries(arp_editor_scene_script_remote_tests PRIVATE
            "$<LINK_GROUP:RESCAN,arp_editor_project,arp_editor_shell,arp_editor_script_authoring,arp_script_components,arp_scene_script_reflection,arp_scene2d_script_reflection,arp_ui_runtime,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_2d_resources,arp_scene3d_assets,arp_scene_assets,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
    endif()
    target_compile_definitions(arp_editor_scene_script_remote_tests PRIVATE ARP_EDITOR_CLI_EXECUTABLE="$<TARGET_FILE:arp_editor_cli>")
    add_dependencies(arp_editor_scene_script_remote_tests arp_editor_cli)
    add_test(NAME arp_editor_scene_script_remote_tests COMMAND arp_editor_scene_script_remote_tests)
    add_test(NAME arp_editor_scene_script_remote_smoke COMMAND arp_editor_scene_script_remote_tests --smoke)
    set_tests_properties(arp_editor_scene_script_remote_tests arp_editor_scene_script_remote_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
endif()

if(TARGET arp_editor)
    add_dependencies(arp_editor arp_editor_environment_shader_artifacts)
    target_link_libraries(arp_editor PRIVATE arp_editor_cold_host_read)
endif()

include(tests/legacy_atlas_io_validation.cmake)

# Viewport fixtures explicitly consume the independent Null validator target.
foreach(arp_viewport_null_fixture IN ITEMS
    arp_editor_scene_viewport_contract_tests
    arp_editor_scene_viewport_pipeline_contract_tests
    arp_editor_scene_viewport_environment_tests
    arp_editor_viewport_shader_sources_tests)
    if(TARGET ${arp_viewport_null_fixture})
        target_link_libraries(${arp_viewport_null_fixture} PRIVATE arp_rhi_null)
    endif()
endforeach()
