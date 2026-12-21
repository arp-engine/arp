if(MINGW)
    target_sources(arp_platform PRIVATE src/platform/common/renderdoc_capture_scope.cpp)
    add_executable(arp_example_player examples/player/main.cpp examples/player/window2d.cpp)
    set_target_properties(arp_example_player PROPERTIES OUTPUT_NAME arp_player)
    target_include_directories(arp_example_player PRIVATE src 3rd/fkYAML/include)
    target_link_libraries(arp_example_player PRIVATE arp_scene_assets arp_scene arp_resource
        arp_script_components arp_script_editor_runtime arp_script_plugin_scene_static
        arp_script_host_plugin_runtime arp_core arp_2d arp_2d_renderer arp_2d_resources
        arp_input arp_ui_render_resources arp_sprite_resources arp_platform arp_rhi arp_rhi_semantics)
    if(EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
        set_property(SOURCE src/platform/common/renderdoc_capture_scope.cpp APPEND PROPERTY
            INCLUDE_DIRECTORIES "C:/Program Files/RenderDoc")
        set_property(SOURCE src/platform/common/renderdoc_capture_scope.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS ARP_RENDERDOC_APP_AVAILABLE=1)
    endif()
    target_link_options(arp_example_player PRIVATE -municode)
    arp_add_mingw_static_runtime(arp_example_player)
endif()

option(ARP_INSTALL_TARGET_GAME_SDK "Install an ArpGame target SDK without Windows authoring tools" OFF)
add_test(NAME arp_game_macos_abi_contract
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_sdk_darwin_contract.cmake")
if(ARP_INSTALL_TARGET_GAME_SDK)
    if(NOT (EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
        message(FATAL_ERROR "ARP-GAME-TARGET-SDK: expected Emscripten or macOS")
    endif()
elseif(NOT TARGET arp_example_player OR NOT TARGET arp_editor_cli)
    return()
endif()

set(_arp_game_platform_fields "")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    include("${CMAKE_CURRENT_LIST_DIR}/ArpGameDarwin.cmake")
    arp_game_check_darwin("${CMAKE_OSX_ARCHITECTURES}" "${CMAKE_OSX_DEPLOYMENT_TARGET}" _arp_game_error)
    if(_arp_game_error)
        message(FATAL_ERROR "${_arp_game_error}")
    endif()
    list(JOIN CMAKE_OSX_ARCHITECTURES "\",\"" _arp_game_archs)
    set(_arp_game_platform_fields
        "\"architectures\":[\"${_arp_game_archs}\"],\"deploymentTarget\":\"${CMAKE_OSX_DEPLOYMENT_TARGET}\",")
    install(FILES "${CMAKE_CURRENT_LIST_DIR}/ArpGameDarwin.cmake" DESTINATION lib/cmake/ArpGame
        COMPONENT GameDevelopment)
elseif(MINGW)
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH _arp_game_compiler_bin)
    find_file(_arp_game_pthread libwinpthread-1.dll PATHS "${_arp_game_compiler_bin}"
        NO_DEFAULT_PATH NO_CACHE REQUIRED)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_arp_game_pthread}")
    file(SHA256 "${_arp_game_pthread}" _arp_game_runtime_hash)
    cmake_path(GET _arp_game_pthread FILENAME _arp_game_runtime_name)
    set(_arp_game_platform_fields
        "\"runtimeSha256\":{\"${_arp_game_runtime_name}\":\"${_arp_game_runtime_hash}\"},")
endif()

add_library(arp_core_script_reflection STATIC $<TARGET_OBJECTS:arp_script_plugin_core_static>)
target_link_libraries(arp_core_script_reflection PUBLIC arp_core arp_script_runtime)
add_library(arp_game_sdk_api INTERFACE)
set_target_properties(arp_game_sdk_api PROPERTIES EXPORT_NAME Game)
target_compile_features(arp_game_sdk_api INTERFACE cxx_std_20)
# core/encoding/json_document.h exposes RapidJSON types to game projects.
target_include_directories(arp_game_sdk_api INTERFACE 3rd/assimp-6.0.5/contrib/rapidjson/include)
install(FILES 3rd/assimp-6.0.5/contrib/rapidjson/license.txt
    DESTINATION share/ArpGame/licenses/rapidjson COMPONENT GameDevelopment)
target_link_libraries(arp_game_sdk_api INTERFACE
    arp_scene_assets arp_scene arp_resource arp_2d arp_2d_renderer arp_2d_resources
    arp_3d arp_scene3d_assets arp_animation arp_renderer arp_render_graph arp_render_world_contracts
    arp_ui_runtime arp_ui_render_resources arp_gui arp_audio arp_input arp_physics arp_physics2d
    arp_network arp_platform arp_rhi_null arp_script_components arp_script_editor_runtime
    arp_core_script_reflection arp_scene_script_reflection arp_scene2d_script_reflection arp_script_host_plugin_runtime)
if(EMSCRIPTEN)
    target_compile_options(arp_game_sdk_api INTERFACE -matomics -mbulk-memory)
    if(ARP_WEB_EXCEPTION_HANDLING STREQUAL "wasm")
        target_compile_options(arp_game_sdk_api INTERFACE -fwasm-exceptions)
        target_link_options(arp_game_sdk_api INTERFACE -fwasm-exceptions)
    else()
        target_compile_options(arp_game_sdk_api INTERFACE -fexceptions)
        target_link_options(arp_game_sdk_api INTERFACE -fexceptions -sDISABLE_EXCEPTION_CATCHING=0)
    endif()
    install(FILES src/script/runtime/wasm_random_get.js DESTINATION share/ArpGame COMPONENT GameDevelopment)
elseif(APPLE)
    target_link_libraries(arp_game_sdk_api INTERFACE arp_rhi_metal)
endif()
arp_install_static_sdk(ArpGame GameDevelopment arp_game_sdk_api ArpGamePrivate::)

set(_arp_game_target "${CMAKE_CURRENT_BINARY_DIR}/ArpGame-sdk/target.json")
file(WRITE "${_arp_game_target}"
    "{\"contractVersion\":1,\"system\":\"${CMAKE_SYSTEM_NAME}\","
    "${_arp_game_platform_fields}"
    "\"compiler\":\"${CMAKE_CXX_COMPILER_ID}\",\"version\":\"${CMAKE_CXX_COMPILER_VERSION}\","
    "\"emscripten\":\"${EMSCRIPTEN_VERSION}\",\"webExceptions\":\"${ARP_WEB_EXCEPTION_HANDLING}\"}\n")
install(FILES "${_arp_game_target}" DESTINATION share/ArpGame COMPONENT GameDevelopment)
install(DIRECTORY skills/ DESTINATION skills COMPONENT GameDevelopment
    PATTERN "__pycache__" EXCLUDE PATTERN "tools/main.cpp" EXCLUDE PATTERN "bitmap_font_check.cpp" EXCLUDE)
if(ARP_INSTALL_TARGET_GAME_SDK)
    add_custom_target(arp_game_development DEPENDS ${ArpGame_SDK_TARGETS})
    set(_arp_game_consumer_args --target-sdk ${CMAKE_SYSTEM_NAME})
    if(EMSCRIPTEN)
        list(APPEND _arp_game_consumer_args --toolchain "${CMAKE_TOOLCHAIN_FILE}")
        install(FILES src/platform/web/game_device_pre.js DESTINATION share/ArpGame COMPONENT GameDevelopment)
        add_test(NAME arp_game_web_release_contract
            COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
                --web-release-contract "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-native-sdk/scripts/verify_skyrelay.cjs")
        set_tests_properties(arp_game_web_release_contract PROPERTIES TIMEOUT 45)
    endif()
    set(ARP_GAME_AUTHORING_KIT "" CACHE PATH "Installed host kit providing cooked Sky Relay assets")
    if(EMSCRIPTEN OR ARP_GAME_AUTHORING_KIT)
        if(NOT TARGET arp_compile_shaders)
            message(FATAL_ERROR "ARP-GAME-TARGET-SHADERS: build requires the offline Slang shader target")
        endif()
        add_dependencies(arp_game_development arp_compile_shaders)
        foreach(_suffix IN ITEMS slang spv metal wgsl reflection.yaml artifact-set.yaml)
            install(FILES "${CMAKE_CURRENT_BINARY_DIR}/shaders/scene_2d_sprites.${_suffix}"
                DESTINATION share/arp/shaders COMPONENT GameDevelopment)
        endforeach()
    endif()
    if(ARP_GAME_AUTHORING_KIT)
        foreach(_asset IN ITEMS music.arpaudio cue.arpaudio font.yaml font.atlas.yaml font.png
                NOTICE.txt Apache-2.0.txt)
            set(_source "${ARP_GAME_AUTHORING_KIT}/skills/arp-native-sdk/examples/project/${_asset}")
            if(NOT EXISTS "${_source}")
                message(FATAL_ERROR "ARP-GAME-TARGET-AUTHORING-ASSET: ${_asset}")
            endif()
            install(FILES "${_source}" DESTINATION skills/arp-native-sdk/examples/project
                COMPONENT GameDevelopment)
        endforeach()
        if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            list(APPEND _arp_game_consumer_args --macos-bundle)
        elseif(ARP_WEBGPU_BROWSER_EXECUTABLE AND ARP_WEB_EXCEPTION_HANDLING STREQUAL "wasm")
            list(APPEND _arp_game_consumer_args --browser "${ARP_WEBGPU_BROWSER_EXECUTABLE}")
        endif()
    endif()
    add_test(NAME arp_game_${CMAKE_SYSTEM_NAME}_sdk_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
            --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}"
            --ninja "${CMAKE_MAKE_PROGRAM}" ${_arp_game_consumer_args})
    set_tests_properties(arp_game_${CMAKE_SYSTEM_NAME}_sdk_smoke PROPERTIES TIMEOUT 420 RUN_SERIAL TRUE)
    return()
endif()

add_executable(arp_script_catalog skills/arp-gameplay/tools/script_catalog.cpp)
target_link_options(arp_script_catalog PRIVATE -municode)
add_executable(arp_check_mixed skills/arp-native-sdk/examples/project/mixed.cpp)
target_compile_definitions(arp_check_mixed PRIVATE ARP_CHECK_SCRIPT_SOURCE)
target_link_options(arp_check_mixed PRIVATE -municode)
add_executable(arp_gameplay_flow skills/arp-gameplay/examples/gameplay.cpp)
target_link_options(arp_gameplay_flow PRIVATE -municode)
add_test(NAME arp_gameplay_flow_contract COMMAND arp_gameplay_flow --check)
add_executable(arp_mesh_inspect skills/arp-3d/examples/inspect.cpp)
target_include_directories(arp_mesh_inspect PRIVATE skills/arp-animation/examples)
add_executable(arp_pbr_frame skills/arp-3d/examples/pbr3d.cpp)
target_include_directories(arp_pbr_frame PRIVATE skills/arp-animation/examples)
install(FILES skills/arp-animation/examples/character_limits.h
    DESTINATION skills/arp-3d/examples COMPONENT GameDevelopment)
install(FILES skills/arp-animation/scripts/author_rig.py
    DESTINATION skills/arp-3d/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-animation/scripts/author_rig.py
    DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
target_link_options(arp_pbr_frame PRIVATE -municode)
target_link_libraries(arp_pbr_frame PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_pbr_frame)
install(TARGETS arp_pbr_frame RUNTIME DESTINATION skills/arp-3d/tools COMPONENT GameDevelopment)
install(TARGETS arp_terrain_asset_tool RUNTIME DESTINATION skills/arp-3d/tools COMPONENT GameDevelopment)
install(TARGETS arp_terrain_asset_tool RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
install(FILES skills/arp-3d/scripts/author_terrain.py skills/arp-3d/scripts/author_material.py
    DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
install(FILES tests/tools/analyze_ui_text_renderdoc.py DESTINATION skills/arp-3d/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-3d/scripts/analyze_pbr.py DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-3d/examples/pbr3d.cpp skills/arp-3d/examples/scene_materials.h skills/arp-3d/examples/pbr_stage.h
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
add_executable(arp_sprite_frame skills/arp-rendering/examples/sprite2d.cpp)
add_executable(arp_lit_frame skills/arp-rendering/examples/lit3d.cpp)
set(_arp_shadow_scene "${CMAKE_CURRENT_BINARY_DIR}/game-development/shadow.glb")
add_custom_command(OUTPUT "${_arp_shadow_scene}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/game-development"
    COMMAND "${CMAKE_COMMAND}" -E rm -f "${_arp_shadow_scene}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-rendering/scripts/author_shadow.py"
        "${_arp_shadow_scene}" --height 0.5
    DEPENDS skills/arp-rendering/scripts/author_shadow.py VERBATIM)
target_sources(arp_lit_frame PRIVATE "${_arp_shadow_scene}")
install(FILES "${_arp_shadow_scene}" DESTINATION skills/arp-rendering/tools/assets COMPONENT GameDevelopment)
install(FILES "${_arp_shadow_scene}" DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
target_link_options(arp_lit_frame PRIVATE -municode)
target_link_libraries(arp_lit_frame PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_lit_frame)
install(TARGETS arp_lit_frame RUNTIME DESTINATION skills/arp-rendering/tools COMPONENT GameDevelopment)
install(FILES skills/arp-rendering/examples/lit3d.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-assets/examples/terrain-catalog/plant.glb
    DESTINATION skills/arp-rendering/tools/assets COMPONENT GameDevelopment)
target_link_options(arp_sprite_frame PRIVATE -municode)
target_link_libraries(arp_sprite_frame PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_sprite_frame)
install(TARGETS arp_sprite_frame RUNTIME DESTINATION skills/arp-rendering/tools COMPONENT GameDevelopment)
install(FILES tests/tools/analyze_ui_text_renderdoc.py skills/arp-rendering/scripts/analyze_sprite.py
    skills/arp-ui/scripts/analyze_menu.py skills/arp-ui/scripts/rasterize_ui_bitmap_font.py
    skills/arp-ui/scripts/cook_ui_bitmap_font.py skills/arp-assets/scripts/author_atlas.py
    DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
foreach(_arp_sprite_skill IN ITEMS arp-animation arp-vfx arp-performance)
    install(TARGETS arp_sprite_frame RUNTIME DESTINATION skills/${_arp_sprite_skill}/tools COMPONENT GameDevelopment)
    install(FILES skills/arp-rendering/examples/sprite2d.cpp skills/arp-rendering/examples/sprite_binding.h
        skills/arp-rendering/examples/sprite_assets.h
        DESTINATION skills/${_arp_sprite_skill}/examples COMPONENT GameDevelopment)
    install(FILES tests/tools/analyze_ui_text_renderdoc.py skills/arp-rendering/scripts/analyze_sprite.py
        DESTINATION skills/${_arp_sprite_skill}/scripts COMPONENT GameDevelopment)
    install(FILES skills/arp-run-debug-publish/examples/window2d/atlas.yaml
        skills/arp-run-debug-publish/examples/window2d/atlas.png
        DESTINATION skills/${_arp_sprite_skill}/tools/assets COMPONENT GameDevelopment)
endforeach()
foreach(destination IN ITEMS skills/arp-native-sdk/examples/project skills/arp-rendering/tools/assets
        skills/arp-animation/tools/assets skills/arp-vfx/tools/assets skills/arp-performance/tools/assets)
    install(FILES skills/arp-vfx/examples/spark.yaml DESTINATION "${destination}" COMPONENT GameDevelopment)
endforeach()
install(FILES tests/tools/analyze_ui_text_renderdoc.py
    DESTINATION skills/arp-rendering/scripts COMPONENT GameDevelopment)
install(FILES scripts/compile_shaders.py scripts/shader_bindings_codegen.py scripts/spirv_layout.py
    scripts/shader_file_inputs.py scripts/tool_file_inventory.py
    DESTINATION skills/arp-rendering/tools/compiler COMPONENT GameDevelopment)
install(TARGETS arp_tool_file_inventory RUNTIME DESTINATION skills/arp-rendering/tools COMPONENT GameDevelopment)
install(FILES skills/arp-rendering/examples/sprite2d.cpp skills/arp-rendering/examples/sprite_binding.h
    skills/arp-rendering/examples/sprite_assets.h
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-run-debug-publish/examples/window2d/atlas.yaml
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-rendering/tools/assets COMPONENT GameDevelopment)
add_executable(arp_skinned_sample skills/arp-animation/examples/skinned.cpp)
add_executable(arp_texture_cook skills/arp-resources/examples/texture_cook.cpp)
add_executable(arp_cooked_texture skills/arp-resources/examples/cooked.cpp)
target_link_options(arp_texture_cook PRIVATE -municode)
target_link_options(arp_cooked_texture PRIVATE -municode)
target_link_options(arp_skinned_sample PRIVATE -municode)
target_link_options(arp_mesh_inspect PRIVATE -municode)
add_executable(arp_physics_probe skills/arp-physics/examples/probe.cpp)
add_executable(arp_terrain_drop skills/arp-physics/examples/physics3d.cpp)
target_link_options(arp_terrain_drop PRIVATE -municode)
add_executable(arp_atlas_import skills/arp-assets/examples/sprite-atlas/import.cpp)
target_link_options(arp_atlas_import PRIVATE -municode)
foreach(tool IN ITEMS arp_script_catalog arp_mesh_inspect arp_physics_probe arp_atlas_import arp_skinned_sample
        arp_texture_cook arp_cooked_texture arp_gameplay_flow arp_terrain_drop arp_check_mixed)
    target_link_libraries(${tool} PRIVATE arp_game_sdk_api)
    arp_add_mingw_static_runtime(${tool})
endforeach()
install(TARGETS arp_script_catalog arp_gameplay_flow arp_check_mixed RUNTIME DESTINATION skills/arp-gameplay/tools COMPONENT GameDevelopment)
install(FILES skills/arp-native-sdk/examples/project/logic.arp skills/arp-native-sdk/examples/project/mixed.cpp
    DESTINATION skills/arp-gameplay/examples COMPONENT GameDevelopment)
install(FILES skills/arp-gameplay/examples/gameplay.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(TARGETS arp_mesh_inspect RUNTIME DESTINATION skills/arp-3d/tools COMPONENT GameDevelopment)
install(TARGETS arp_mesh_inspect RUNTIME DESTINATION skills/arp-animation/tools COMPONENT GameDevelopment)
install(TARGETS arp_mesh_inspect RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
foreach(_arp_pbr_slot RANGE 0 4)
    install(FILES "tests/fixtures/pbr_sampling/${_arp_pbr_slot}.png"
        DESTINATION skills/arp-animation/examples/pbr COMPONENT GameDevelopment)
    install(FILES "tests/fixtures/pbr_sampling/${_arp_pbr_slot}.png"
        DESTINATION skills/arp-3d/examples/pbr COMPONENT GameDevelopment)
    foreach(_skill IN ITEMS arp-3d arp-native-sdk)
        install(FILES "tests/fixtures/pbr_sampling/${_arp_pbr_slot}.png"
            DESTINATION skills/${_skill}/examples/swatch COMPONENT GameDevelopment)
    endforeach()
endforeach()
install(TARGETS arp_skinned_sample RUNTIME DESTINATION skills/arp-animation/tools COMPONENT GameDevelopment)
install(TARGETS arp_skinned_sample RUNTIME DESTINATION skills/arp-3d/tools COMPONENT GameDevelopment)
install(TARGETS arp_skinned_sample RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
install(FILES skills/arp-animation/examples/character_limits.h
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(TARGETS arp_texture_cook arp_cooked_texture arp_resource_cook
    RUNTIME DESTINATION skills/arp-resources/tools COMPONENT GameDevelopment)
install(TARGETS arp_texture_cook arp_cooked_texture arp_resource_cook
    RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
install(FILES skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-resources/examples COMPONENT GameDevelopment)
install(FILES skills/arp-resources/examples/cooked.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-animation/examples/skinned.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(TARGETS arp_atlas_import RUNTIME DESTINATION skills/arp-assets/tools COMPONENT GameDevelopment)
install(TARGETS arp_atlas_import RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
install(FILES skills/arp-assets/examples/sprite-atlas/beacon.png skills/arp-assets/examples/sprite-atlas/ship2.png
    DESTINATION skills/arp-native-sdk/examples/menu-icon COMPONENT GameDevelopment)
install(FILES skills/arp-run-debug-publish/examples/window2d/atlas.yaml
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-assets/examples/sprite-atlas COMPONENT GameDevelopment)
install(TARGETS arp_physics_probe arp_terrain_drop arp_terrain_asset_tool
    RUNTIME DESTINATION skills/arp-physics/tools COMPONENT GameDevelopment)
install(FILES skills/arp-3d/scripts/author_terrain.py
    DESTINATION skills/arp-physics/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-physics/examples/physics3d.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-assets/examples/terrain-catalog/plant.glb
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-3d/examples COMPONENT GameDevelopment)
install(FILES skills/arp-assets/examples/terrain-catalog/plant.glb
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-native-sdk/examples COMPONENT GameDevelopment)
install(FILES skills/arp-assets/examples/terrain-catalog/plant.glb
    skills/arp-run-debug-publish/examples/window2d/atlas.yaml
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)

add_executable(arp_player_script_scene_fixture examples/player/tests/script_scene_fixture.cpp)
target_include_directories(arp_player_script_scene_fixture PRIVATE . src)
target_link_libraries(arp_player_script_scene_fixture PRIVATE
    arp_script_plugin_scene_static
    "$<LINK_GROUP:RESCAN,arp_editor_project,arp_script_components,arp_script_editor_runtime,arp_script_host_plugin_runtime,arp_resource,arp_scene3d_assets,arp_scene_assets,arp_3d,arp_2d_resources,arp_2d,arp_ui_render_resources,arp_sprite_resources>")
target_link_options(arp_player_script_scene_fixture PRIVATE -municode)
arp_add_mingw_static_runtime(arp_player_script_scene_fixture)

add_executable(arp_room_sync skills/arp-network/examples/network.cpp)
target_link_libraries(arp_room_sync PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_room_sync)
add_test(NAME arp_network_room_contract COMMAND arp_room_sync --check)
install(TARGETS arp_room_sync RUNTIME DESTINATION skills/arp-network/tools COMPONENT GameDevelopment)
install(FILES skills/arp-network/examples/network.cpp skills/arp-network/scripts/match.py
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
add_executable(arp_audio_preview skills/arp-audio/tools/main.cpp)
target_link_libraries(arp_audio_preview PRIVATE arp_audio arp_resource)
add_executable(arp_audio_mix skills/arp-audio/examples/audio.cpp)
target_link_options(arp_audio_mix PRIVATE -municode)
target_link_libraries(arp_audio_mix PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_audio_mix)
set(_arp_music_dir "${CMAKE_CURRENT_BINARY_DIR}/game-development/audio")
add_custom_command(OUTPUT "${_arp_music_dir}/music.arpaudio" "${_arp_music_dir}/cue.arpaudio"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_arp_music_dir}"
    COMMAND "${CMAKE_COMMAND}" -E rm -f "${_arp_music_dir}/music.wav"
        "${_arp_music_dir}/music.arpaudio" "${_arp_music_dir}/cue.arpaudio"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-audio/scripts/author_music.py" "${_arp_music_dir}/music.wav"
    COMMAND arp_audio_preview wav "${_arp_music_dir}/music.wav" --cook "${_arp_music_dir}/music.arpaudio" --loop 24000 120000
    COMMAND arp_audio_preview wav "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-audio/examples/pulse.wav"
        --cook "${_arp_music_dir}/cue.arpaudio"
    DEPENDS arp_audio_preview skills/arp-audio/scripts/author_music.py skills/arp-audio/examples/pulse.wav
    VERBATIM)
add_custom_target(arp_game_audio_assets DEPENDS "${_arp_music_dir}/music.arpaudio" "${_arp_music_dir}/cue.arpaudio")
foreach(_sprite_package IN ITEMS arp-rendering arp-animation arp-vfx arp-performance)
    install(FILES "${_arp_music_dir}/cue.arpaudio"
        DESTINATION skills/${_sprite_package}/tools/assets COMPONENT GameDevelopment)
endforeach()
install(TARGETS arp_audio_mix RUNTIME DESTINATION skills/arp-audio/tools COMPONENT GameDevelopment)
install(TARGETS arp_audio_preview RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
install(FILES skills/arp-audio/scripts/author_music.py DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-audio/examples/audio.cpp DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-audio/tools/main.cpp DESTINATION skills/arp-native-sdk/examples/project
    RENAME cook_audio.cpp COMPONENT GameDevelopment)
foreach(destination IN ITEMS skills/arp-native-sdk/examples/project skills/arp-audio/tools/assets)
    install(FILES "${_arp_music_dir}/music.arpaudio" "${_arp_music_dir}/cue.arpaudio"
        DESTINATION "${destination}" COMPONENT GameDevelopment)
endforeach()
set(_arp_menu_font "${CMAKE_CURRENT_BINARY_DIR}/game-development/menu")
set(_arp_menu_sources "${CMAKE_CURRENT_SOURCE_DIR}/examples/build_a_queen/assets/native")
set(_arp_menu_files "${_arp_menu_font}/font.yaml" "${_arp_menu_font}/font.atlas.yaml" "${_arp_menu_font}/font.png")
add_custom_command(OUTPUT ${_arp_menu_files}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-ui/scripts/rasterize_ui_bitmap_font.py"
        --source "${_arp_menu_sources}/DroidSans.ttf" --output "${_arp_menu_font}" --token ui.menu --size 24
        --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee
    DEPENDS skills/arp-ui/scripts/rasterize_ui_bitmap_font.py skills/arp-ui/scripts/cook_ui_bitmap_font.py
        "${_arp_menu_sources}/DroidSans.ttf"
    VERBATIM)
add_custom_target(arp_game_menu_assets DEPENDS ${_arp_menu_files})
foreach(_sprite_package IN ITEMS arp-rendering arp-animation arp-vfx arp-performance)
    install(FILES ${_arp_menu_files} "${_arp_menu_sources}/NOTICE.txt" "${_arp_menu_sources}/Apache-2.0.txt"
        DESTINATION skills/${_sprite_package}/tools/assets COMPONENT GameDevelopment)
endforeach()
add_executable(arp_ui_menu skills/arp-ui/examples/ui.cpp)
target_link_options(arp_ui_menu PRIVATE -municode)
target_link_libraries(arp_ui_menu PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_ui_menu)
add_dependencies(arp_ui_menu arp_game_menu_assets)
install(TARGETS arp_ui_menu RUNTIME DESTINATION skills/arp-ui/tools COMPONENT GameDevelopment)
install(FILES skills/arp-ui/examples/ui.cpp DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
install(FILES skills/arp-native-sdk/examples/project/relay.atlas.yaml
    DESTINATION skills/arp-ui/tools/assets RENAME atlas.yaml COMPONENT GameDevelopment)
install(FILES skills/arp-native-sdk/examples/project/relay.png
    DESTINATION skills/arp-ui/tools/assets RENAME atlas.png COMPONENT GameDevelopment)
foreach(destination IN ITEMS skills/arp-native-sdk/examples/project skills/arp-ui/tools/assets)
    install(FILES skills/arp-ui/examples/menu.arpui ${_arp_menu_files}
        "${_arp_menu_sources}/NOTICE.txt" "${_arp_menu_sources}/Apache-2.0.txt"
        DESTINATION ${destination} COMPONENT GameDevelopment)
endforeach()
install(FILES tests/tools/analyze_ui_text_renderdoc.py DESTINATION skills/arp-ui/scripts COMPONENT GameDevelopment)
add_executable(arp_bitmap_font_check skills/arp-ui/tools/bitmap_font_check.cpp)
target_link_libraries(arp_bitmap_font_check PRIVATE arp_ui_render_resources arp_sprite_resources
    "$<LINK_GROUP:RESCAN,arp_resource,arp_script_host_plugin_runtime>")
target_link_options(arp_bitmap_font_check PRIVATE -municode)
arp_add_mingw_static_runtime(arp_bitmap_font_check)
install(TARGETS arp_bitmap_font_check arp_audio_mix
    RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
add_executable(arp_input_preview skills/arp-input/tools/main.cpp)
target_link_libraries(arp_input_preview PRIVATE arp_input)
add_executable(arp_input_controls skills/arp-input/examples/controls.cpp)
target_link_libraries(arp_input_controls PRIVATE arp_game_sdk_api)
arp_add_mingw_static_runtime(arp_input_controls)
install(TARGETS arp_input_controls RUNTIME DESTINATION skills/arp-input/tools COMPONENT GameDevelopment)
install(FILES skills/arp-input/scripts/verify_window.py DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
install(FILES skills/arp-input/examples/controls.cpp
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)
add_test(NAME arp_input_controls_contract COMMAND arp_input_controls --check)
add_test(NAME arp_input_devices_smoke COMMAND arp_input_controls --devices)
add_executable(arp_vfx_preview skills/arp-vfx/tools/main.cpp)
target_link_libraries(arp_vfx_preview PRIVATE arp_renderer arp_fkyaml_headers)
add_executable(arp_animation_preview skills/arp-animation/tools/main.cpp)
target_link_libraries(arp_animation_preview PRIVATE arp_animation arp_fkyaml_headers)
add_library(arp_example_tile_room STATIC examples/tile_room/tile_room.cpp)
target_include_directories(arp_example_tile_room PUBLIC examples 3rd/fkYAML/include)
target_link_libraries(arp_example_tile_room PUBLIC arp_2d_resources arp_2d)
target_sources(arp_example_player PRIVATE examples/tile_room/room_checkpoint.cpp)
target_link_libraries(arp_example_player PRIVATE arp_example_tile_room arp_example_startup_files)
add_executable(arp_level_check skills/arp-project-scene/tools/main.cpp)
target_link_libraries(arp_level_check PRIVATE arp_example_tile_room
    "$<LINK_GROUP:RESCAN,arp_resource,arp_script_host_plugin_runtime,arp_ui_render_resources,arp_sprite_resources>")
target_link_options(arp_level_check PRIVATE -municode)
arp_add_mingw_static_runtime(arp_level_check)
install(TARGETS arp_level_check RUNTIME DESTINATION skills/arp-project-scene/tools COMPONENT GameDevelopment)
install(TARGETS arp_level_check RUNTIME DESTINATION skills/arp-native-sdk/tools COMPONENT GameDevelopment)
foreach(_name IN ITEMS atlas.yaml png tileset.yaml tilemap.yaml)
    set(_target "${_name}")
    if(_name STREQUAL "png")
        set(_target atlas.png)
    elseif(_name STREQUAL "tilemap.yaml")
        set(_target map.yaml)
    endif()
    install(FILES "examples/survivors/assets/dungeon.${_name}"
        DESTINATION skills/arp-native-sdk/examples/dungeon RENAME "${_target}" COMPONENT GameDevelopment)
endforeach()
install(FILES skills/arp-run-debug-publish/examples/window2d/atlas.yaml
    skills/arp-run-debug-publish/examples/window2d/atlas.png
    DESTINATION skills/arp-project-scene/examples/tile-room COMPONENT GameDevelopment)
install(FILES examples/tile_room/tile_room.cpp examples/tile_room/tile_room.h
    skills/arp-project-scene/examples/tile-room/room.yaml
    skills/arp-project-scene/examples/tile-room/tileset.yaml
    skills/arp-project-scene/examples/tile-room/map.yaml
    DESTINATION skills/arp-native-sdk/examples/project COMPONENT GameDevelopment)

add_executable(arp_package_inspect skills/arp-resources/tools/main.cpp)
target_link_libraries(arp_package_inspect PRIVATE
    "$<LINK_GROUP:RESCAN,arp_resource,arp_script_host_plugin_runtime,arp_3d,arp_ui_render_resources,arp_sprite_resources>")

set(_arp_skill_api "${CMAKE_CURRENT_BINARY_DIR}/game-development/scene-api.json")
set(_arp_skill_inventory "${CMAKE_CURRENT_BINARY_DIR}/game-development/script-inventory.json")
set(_arp_skill_templates "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-native-sdk/examples/project")
set(_arp_api_inputs)
foreach(module IN ITEMS arp_core arp_scene arp_scene2d arp_scene3d arp_resources arp_network arp_editor_component_properties)
    list(APPEND _arp_api_inputs
        "${CMAKE_CURRENT_BINARY_DIR}/generated/reflection/${module}/${module}.reflection.json")
endforeach()
add_custom_command(OUTPUT "${_arp_skill_api}" "${_arp_skill_inventory}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-gameplay/scripts/api.py"
        build "${_arp_skill_api}" ${_arp_api_inputs} --registry $<TARGET_FILE:arp_script_catalog>
        --inventory "${_arp_skill_inventory}" --templates "${_arp_skill_templates}"
    DEPENDS skills/arp-gameplay/scripts/api.py ${_arp_api_inputs} arp_script_catalog
        "${_arp_skill_templates}/logic.arp" "${_arp_skill_templates}/setup.arp"
        "${_arp_skill_templates}/component.arp" "${_arp_skill_templates}/mixed2d.arp"
    VERBATIM)
add_custom_target(arp_game_development DEPENDS ${ArpGame_SDK_TARGETS} arp_mesh_inspect arp_physics_probe arp_terrain_drop arp_atlas_import arp_skinned_sample
    arp_texture_cook arp_cooked_texture arp_resource_cook arp_gameplay_flow arp_sprite_frame arp_check_mixed
    "${_arp_skill_api}" "${_arp_skill_inventory}" arp_level_check arp_editor arp_editor_cli arp_script_aotc
    arp_ui_control_events_example arp_platform_capabilities arp_network_http_server_loopback_smoke arp_http_server_example
    arp_example_player arp_player_script_scene_fixture arp_terrain_asset_tool arp_audio_preview arp_audio_mix
    arp_game_audio_assets arp_bitmap_font_check arp_ui_menu arp_room_sync
    arp_input_preview arp_input_controls arp_vfx_preview arp_animation_preview arp_package_inspect arp_survivors)
arp_add_mingw_static_runtime(arp_ui_control_events_example)
arp_add_mingw_static_runtime(arp_platform_capabilities)
install(TARGETS arp_editor arp_editor_cli arp_script_aotc
    RUNTIME DESTINATION bin COMPONENT GameDevelopment)
install(FILES skills/arp-run-debug-publish/scripts/check_release.cmake
    DESTINATION skills/arp-native-sdk/scripts COMPONENT GameDevelopment)
install(FILES "${_arp_game_pthread}" DESTINATION bin COMPONENT GameDevelopment)
install(FILES "${_arp_game_pthread}" DESTINATION skills/arp-rendering/tools COMPONENT GameDevelopment)
install(FILES "${_arp_game_pthread}" DESTINATION skills/arp-network/tools COMPONENT GameDevelopment)
install(FILES LICENSE DESTINATION . COMPONENT GameDevelopment)
install(FILES "${_arp_skill_api}" DESTINATION skills/arp-gameplay/references COMPONENT GameDevelopment)
install(FILES "${_arp_skill_inventory}" DESTINATION skills/arp-start/references COMPONENT GameDevelopment)
install(FILES skills/arp-native-sdk/references/public.json
    DESTINATION skills/arp-start/references RENAME native-inventory.json COMPONENT GameDevelopment)
foreach(pair IN ITEMS "audio:arp_audio_preview" "input:arp_input_preview"
        "vfx:arp_vfx_preview" "animation:arp_animation_preview" "resources:arp_package_inspect")
    string(REPLACE ":" ";" fields "${pair}")
    list(GET fields 0 skill)
    list(GET fields 1 tool)
    target_link_options(${tool} PRIVATE -municode)
    arp_add_mingw_static_runtime(${tool})
    install(TARGETS ${tool} RUNTIME DESTINATION "skills/arp-${skill}/tools" COMPONENT GameDevelopment)
endforeach()
install(TARGETS arp_terrain_asset_tool
    RUNTIME DESTINATION skills/arp-assets/tools COMPONENT GameDevelopment)
install(TARGETS arp_ui_control_events_example arp_bitmap_font_check
    RUNTIME DESTINATION skills/arp-ui/tools COMPONENT GameDevelopment)
install(FILES examples/build_a_queen/assets/native/DroidSans.ttf
    examples/build_a_queen/assets/native/NOTICE.txt examples/build_a_queen/assets/native/Apache-2.0.txt
    DESTINATION skills/arp-ui/examples/bitmap-font COMPONENT GameDevelopment)
install(TARGETS arp_platform_capabilities
    RUNTIME DESTINATION skills/arp-rendering/tools COMPONENT GameDevelopment)
install(TARGETS arp_network_http_server_loopback_smoke arp_http_server_example
    RUNTIME DESTINATION skills/arp-network/tools COMPONENT GameDevelopment)
install(FILES examples/network/http_server.cpp DESTINATION skills/arp-network/examples COMPONENT GameDevelopment)
install(FILES tests/tooling/network_http_server_example_smoke.py
    DESTINATION skills/arp-network/scripts RENAME http_routes.py COMPONENT GameDevelopment)
install(TARGETS arp_example_player arp_player_script_scene_fixture arp_audio_preview
    RUNTIME DESTINATION skills/arp-run-debug-publish/tools COMPONENT GameDevelopment)
install(FILES skills/arp-audio/examples/pulse.wav
    DESTINATION skills/arp-run-debug-publish/examples/pickup2d
    RENAME cue.wav COMPONENT GameDevelopment)
install(FILES examples/build_a_queen/assets/native/NOTICE.txt
    examples/build_a_queen/assets/native/Apache-2.0.txt
    DESTINATION skills/arp-run-debug-publish/examples/pickup2d/hud COMPONENT GameDevelopment)
install(FILES editor/resources/editor.arpui editor/resources/editor_atlas.png
    editor/resources/windows-ui.sources.yaml
    DESTINATION share/arp/editor COMPONENT GameDevelopment)

set(_arp_survivors_demo "skills/arp-run-debug-publish/examples/survivors/template")
install(TARGETS arp_survivors RUNTIME DESTINATION "${_arp_survivors_demo}" COMPONENT GameDevelopment)
install(DIRECTORY examples/survivors/assets DESTINATION "${_arp_survivors_demo}"
    COMPONENT GameDevelopment PATTERN "source" EXCLUDE)
install(FILES LICENSE DESTINATION "${_arp_survivors_demo}" COMPONENT GameDevelopment)
install(FILES tests/tools/analyze_survivors_renderdoc.py tests/tools/analyze_ui_text_renderdoc.py
    DESTINATION skills/arp-run-debug-publish/tools COMPONENT GameDevelopment)

# Validate original bindings and digests before publishing portable copies.
set(_arp_portable_dir "${CMAKE_CURRENT_BINARY_DIR}/game-development/shaders")
set(_arp_portable_outputs)
foreach(_arp_editor_shader IN ITEMS basic_forward basic_shadow_depth basic_shadow_lit fxaa scene_pbr scene_pbr_skinned display_transfer
    scene_2d_sprites gui_overlay editor_viewport_pbr editor_viewport_sprite
    editor_environment/editor_viewport_environment)
    cmake_path(GET _arp_editor_shader PARENT_PATH _arp_editor_shader_directory)
    set(_arp_set_files)
    set(_arp_set_inputs)
    foreach(_arp_editor_artifact IN ITEMS slang spv metal wgsl reflection.yaml artifact-set.yaml)
        list(APPEND _arp_set_files "${_arp_portable_dir}/${_arp_editor_shader}.${_arp_editor_artifact}")
        list(APPEND _arp_set_inputs "${CMAKE_BINARY_DIR}/shaders/${_arp_editor_shader}.${_arp_editor_artifact}")
    endforeach()
    add_custom_command(OUTPUT ${_arp_set_files}
        COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/skills/arp-rendering/scripts/shader.py"
            package "${CMAKE_BINARY_DIR}/shaders/${_arp_editor_shader}.artifact-set.yaml"
            "${_arp_portable_dir}/${_arp_editor_shader_directory}"
        DEPENDS skills/arp-rendering/scripts/shader.py ${_arp_set_inputs} VERBATIM)
    list(APPEND _arp_portable_outputs ${_arp_set_files})
    install(FILES ${_arp_set_files} DESTINATION "share/arp/shaders/${_arp_editor_shader_directory}" COMPONENT GameDevelopment)
    if(_arp_editor_shader MATCHES "^basic_(forward|shadow_depth|shadow_lit)$" OR _arp_editor_shader STREQUAL "fxaa")
        install(FILES ${_arp_set_files} DESTINATION skills/arp-rendering/tools/shaders COMPONENT GameDevelopment)
    elseif(_arp_editor_shader MATCHES "^(scene_pbr|scene_pbr_skinned|display_transfer)$")
        install(FILES ${_arp_set_files} DESTINATION skills/arp-3d/tools/shaders COMPONENT GameDevelopment)
        if(NOT _arp_editor_shader STREQUAL "display_transfer")
            foreach(_skill IN ITEMS arp-native-sdk arp-animation)
                install(FILES ${_arp_set_files} DESTINATION skills/${_skill}/tools/shaders COMPONENT GameDevelopment)
            endforeach()
        endif()
    elseif(_arp_editor_shader STREQUAL "gui_overlay")
        install(FILES ${_arp_set_files} DESTINATION skills/arp-ui/tools/shaders COMPONENT GameDevelopment)
    elseif(_arp_editor_shader STREQUAL "scene_2d_sprites")
        foreach(destination IN ITEMS skills/arp-rendering/tools/shaders skills/arp-animation/tools/shaders skills/arp-vfx/tools/shaders
                skills/arp-performance/tools/shaders skills/arp-run-debug-publish/examples/window2d/shaders "${_arp_survivors_demo}/shaders")
            install(FILES ${_arp_set_files} DESTINATION "${destination}" COMPONENT GameDevelopment)
        endforeach()
    endif()
endforeach()
add_custom_target(arp_game_shader_sets DEPENDS ${_arp_portable_outputs})
add_dependencies(arp_game_shader_sets arp_compile_shaders arp_editor_environment_shader_artifacts)
add_dependencies(arp_game_development arp_game_shader_sets arp_tool_file_inventory arp_lit_frame arp_pbr_frame)

add_test(NAME arp_survivors_development_kit_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --survivors)
set_tests_properties(arp_survivors_development_kit_smoke PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
add_test(NAME arp_survivors_profile_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --survivors --profile)
set_tests_properties(arp_survivors_profile_smoke PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS "performance")
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_test(NAME arp_survivors_release_stress
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
            --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --survivors --stress)
    set_tests_properties(arp_survivors_release_stress PROPERTIES TIMEOUT 660 RUN_SERIAL TRUE LABELS "performance")
endif()
add_test(NAME arp_pickup_development_kit_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --pickup)
set_tests_properties(arp_pickup_development_kit_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)

add_test(NAME arp_game_development_skill_contract
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --skills "${CMAKE_CURRENT_SOURCE_DIR}/skills")
add_test(NAME arp_native_game_sdk_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}"
        --compiler "${CMAKE_CXX_COMPILER}" --ninja "${CMAKE_MAKE_PROGRAM}")
set_tests_properties(arp_native_game_sdk_smoke PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)
foreach(_arp_game IN ITEMS skyrelay dock3d direct3d pbr3d skinned lit3d ui sprite2d audio network cooked gameplay controls tilemap component levels levelpack mixed2d)
    add_test(NAME arp_${_arp_game}_development_kit_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
            --cmake "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --game "${_arp_game}"
            --compiler "${CMAKE_CXX_COMPILER}" --ninja "${CMAKE_MAKE_PROGRAM}")
    set_tests_properties(arp_${_arp_game}_development_kit_smoke PROPERTIES TIMEOUT 420 RUN_SERIAL TRUE)
endforeach()
set_tests_properties(arp_ui_development_kit_smoke PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME arp_game_diagnostics_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --diagnostics
        --compiler "${CMAKE_CXX_COMPILER}" --ninja "${CMAKE_MAKE_PROGRAM}")
set_tests_properties(arp_game_diagnostics_smoke PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE)
cmake_path(GET SLANGC_EXECUTABLE PARENT_PATH _arp_sdk_bin)
cmake_path(GET _arp_sdk_bin PARENT_PATH _arp_shader_sdk)
add_test(NAME arp_project_shader_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --shader-sdk "${_arp_shader_sdk}")
set_tests_properties(arp_project_shader_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
foreach(_arp_runtime_domain IN ITEMS assets animation vfx audio ui network 3d physics performance)
    add_test(NAME arp_${_arp_runtime_domain}_skill_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
            --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}"
            --runtime-skill "${_arp_runtime_domain}" --nm "${CMAKE_NM}")
    set_tests_properties(arp_${_arp_runtime_domain}_skill_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
endforeach()
add_test(NAME arp_tile_room_development_kit_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}" --room)
set_tests_properties(arp_tile_room_development_kit_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
add_test(NAME arp_game_development_install_smoke
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/game_development_skills.py"
        --cmake "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}")
# Aggregate watchdog for serial installation, standalone tools, two authoring
# sessions, Play/Stop and script export. Each subprocess has its own deadline.
set_tests_properties(arp_game_development_install_smoke PROPERTIES TIMEOUT 480 RUN_SERIAL TRUE)
