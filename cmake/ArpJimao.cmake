if(TARGET arp_core)
    add_library(arp_jimao_native_audio STATIC examples/jimao/native/source_audio_synthesis.cpp)
    target_link_libraries(arp_jimao_native_audio PUBLIC arp_core)
    target_compile_features(arp_jimao_native_audio PUBLIC cxx_std_20)
    target_compile_options(arp_jimao_native_audio PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_audio_tests examples/jimao/tests/native_audio_tests.cpp)
    target_link_libraries(arp_jimao_native_audio_tests PRIVATE arp_jimao_native_audio)
    target_compile_options(arp_jimao_native_audio_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_audio_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_audio_tests PROPERTIES SUFFIX ".html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_audio_tests)
        add_test(NAME arp_jimao_native_audio_unit COMMAND arp_jimao_native_audio_tests --unit)
        add_test(NAME arp_jimao_native_audio_hidden_smoke COMMAND arp_jimao_native_audio_tests --smoke)
    endif()
    add_library(arp_jimao_native_canvas STATIC examples/jimao/native/source_canvas.cpp
        examples/jimao/native/source_road_marks.cpp examples/jimao/native/source_label.cpp
        examples/jimao/native/source_raster.cpp examples/jimao/native/source_decals.cpp)
    target_link_libraries(arp_jimao_native_canvas PUBLIC arp_core)
    target_compile_options(arp_jimao_native_canvas PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_canvas_tests examples/jimao/tests/native_canvas_tests.cpp)
    target_link_libraries(arp_jimao_native_canvas_tests PRIVATE arp_jimao_native_canvas)
    target_compile_options(arp_jimao_native_canvas_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_canvas_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_canvas_tests PROPERTIES SUFFIX ".html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_canvas_tests)
        add_test(NAME arp_jimao_native_canvas_unit COMMAND arp_jimao_native_canvas_tests --unit)
        add_test(NAME arp_jimao_native_canvas_hidden_smoke COMMAND arp_jimao_native_canvas_tests --smoke)
    endif()
    add_library(arp_jimao_native_ground STATIC examples/jimao/native/source_ground.cpp)
    target_link_libraries(arp_jimao_native_ground PUBLIC arp_core)
    target_compile_options(arp_jimao_native_ground PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_ground_tests examples/jimao/tests/native_ground_tests.cpp)
    target_link_libraries(arp_jimao_native_ground_tests PRIVATE arp_jimao_native_ground)
    target_compile_options(arp_jimao_native_ground_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_ground_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_ground_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_native_ground_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_ground_tests)
        add_test(NAME arp_jimao_native_ground_unit COMMAND arp_jimao_native_ground_tests --unit)
        add_test(NAME arp_jimao_native_ground_hidden_smoke COMMAND arp_jimao_native_ground_tests --smoke)
    endif()
    add_test(NAME arp_jimao_material_catalog_contract COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/material_catalog_tests.py")
    add_library(arp_jimao_native_environment STATIC examples/jimao/native/source_environment.cpp)
    target_link_libraries(arp_jimao_native_environment PUBLIC arp_core)
    target_compile_options(arp_jimao_native_environment PRIVATE -ffp-contract=off)
    add_library(arp_jimao_native_scene STATIC examples/jimao/native/source_scene.cpp)
    target_link_libraries(arp_jimao_native_scene PUBLIC arp_jimao_native_environment)
    add_executable(arp_jimao_native_environment_tests examples/jimao/tests/native_environment_tests.cpp)
    target_link_libraries(arp_jimao_native_environment_tests PRIVATE arp_jimao_native_environment)
    target_compile_options(arp_jimao_native_environment_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_environment_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_environment_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_native_environment_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_environment_tests)
        add_test(NAME arp_jimao_native_environment_unit COMMAND arp_jimao_native_environment_tests --unit)
        add_test(NAME arp_jimao_native_environment_hidden_smoke COMMAND arp_jimao_native_environment_tests --smoke)
    endif()
    add_library(arp_jimao_native_materials STATIC examples/jimao/native/source_materials.cpp)
    target_link_libraries(arp_jimao_native_materials PUBLIC arp_core)
    target_compile_features(arp_jimao_native_materials PUBLIC cxx_std_20)
    target_compile_options(arp_jimao_native_materials PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_materials_tests examples/jimao/tests/native_materials_tests.cpp)
    target_link_libraries(arp_jimao_native_materials_tests PRIVATE arp_jimao_native_materials)
    target_compile_options(arp_jimao_native_materials_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_materials_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_materials_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_native_materials_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_materials_tests)
        add_test(NAME arp_jimao_native_materials_unit COMMAND arp_jimao_native_materials_tests --unit)
        add_test(NAME arp_jimao_native_materials_hidden_smoke COMMAND arp_jimao_native_materials_tests --smoke)
    endif()
    add_library(arp_jimao_native_geometry STATIC examples/jimao/native/source_geometry.cpp
        examples/jimao/native/source_shape.cpp examples/jimao/native/source_geometry_recipe.cpp
        examples/jimao/native/source_model_geometry.cpp examples/jimao/native/source_glove.cpp
        examples/jimao/native/source_weapon_geometry.cpp)
    target_link_libraries(arp_jimao_native_geometry PUBLIC arp_core arp_fkyaml_headers arp_assets_polygon)
    target_compile_features(arp_jimao_native_geometry PUBLIC cxx_std_20)
    target_compile_options(arp_jimao_native_geometry PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_geometry_tests examples/jimao/tests/native_geometry_tests.cpp)
    target_link_libraries(arp_jimao_native_geometry_tests PRIVATE arp_jimao_native_geometry)
    target_compile_options(arp_jimao_native_geometry_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_geometry_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_geometry_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_native_geometry_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_geometry_tests)
        add_test(NAME arp_jimao_native_geometry_unit COMMAND arp_jimao_native_geometry_tests --unit)
        add_test(NAME arp_jimao_native_geometry_hidden_smoke COMMAND arp_jimao_native_geometry_tests --smoke)
    endif()
endif()

if(TARGET arp_physics)
    add_library(arp_jimao_native_physics STATIC examples/jimao/native/engine_physics.cpp
        examples/jimao/native/player_locomotion.cpp examples/jimao/native/source_player.cpp
        examples/jimao/native/source_weapon.cpp examples/jimao/native/source_combat.cpp
        examples/jimao/native/source_mission.cpp examples/jimao/native/source_relay.cpp
        examples/jimao/native/source_navigation.cpp examples/jimao/native/source_input.cpp)
    target_link_libraries(arp_jimao_native_physics PUBLIC arp_physics)
    target_compile_features(arp_jimao_native_physics PUBLIC cxx_std_20)
    add_executable(arp_jimao_native_input_tests examples/jimao/tests/native_input_tests.cpp)
    target_link_libraries(arp_jimao_native_input_tests PRIVATE arp_jimao_native_physics)
    target_compile_options(arp_jimao_native_input_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_input_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_input_tests PROPERTIES SUFFIX ".html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_input_tests)
        add_test(NAME arp_jimao_native_input_unit COMMAND arp_jimao_native_input_tests --unit)
        add_test(NAME arp_jimao_native_input_hidden_smoke COMMAND arp_jimao_native_input_tests --smoke)
    endif()
    add_test(NAME arp_jimao_native_runtime_contract COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_runtime_contract.py")
    add_library(arp_jimao_native_props STATIC examples/jimao/native/source_props.cpp)
    target_link_libraries(arp_jimao_native_props PUBLIC arp_jimao_native_geometry arp_jimao_native_physics)
    target_compile_options(arp_jimao_native_props PRIVATE -ffp-contract=off)
    target_sources(arp_jimao_native_scene PRIVATE examples/jimao/native/source_scene_builder.cpp
        examples/jimao/native/source_frame.cpp examples/jimao/native/source_reflection.cpp
        examples/jimao/native/source_level.cpp examples/jimao/native/source_rig.cpp
        examples/jimao/native/source_view_model.cpp examples/jimao/native/source_enemies.cpp
        examples/jimao/native/source_gull.cpp examples/jimao/native/source_hound.cpp
        examples/jimao/native/source_backdrop_geometry.cpp examples/jimao/native/source_backdrop.cpp
        examples/jimao/native/source_skyline.cpp examples/jimao/native/source_boat.cpp)
    target_sources(arp_jimao_native_scene PRIVATE examples/jimao/native/source_effect_stream.cpp
        examples/jimao/native/source_effect_atlas.cpp examples/jimao/native/source_particles.cpp
        examples/jimao/native/source_weather.cpp examples/jimao/native/source_debris.cpp
        examples/jimao/native/source_impact_atlas.cpp examples/jimao/native/source_impact_decals.cpp
        examples/jimao/native/source_effects.cpp examples/jimao/native/source_effect_impacts.cpp
        examples/jimao/native/source_effect_explosion.cpp examples/jimao/native/source_effect_emitters.cpp)
    target_link_libraries(arp_jimao_native_scene PUBLIC arp_jimao_native_props arp_jimao_native_materials arp_jimao_native_ground arp_jimao_native_canvas)
    target_link_libraries(arp_jimao_native_scene PUBLIC arp_fkyaml_headers)
    target_compile_options(arp_jimao_native_scene PRIVATE -ffp-contract=off)
    add_executable(arp_jimao_native_reflection_tests examples/jimao/tests/native_reflection_tests.cpp)
    target_link_libraries(arp_jimao_native_reflection_tests PRIVATE arp_jimao_native_scene)
    target_compile_options(arp_jimao_native_reflection_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_reflection_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_reflection_tests PROPERTIES SUFFIX ".html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_reflection_tests)
        add_test(NAME arp_jimao_native_reflection_unit COMMAND arp_jimao_native_reflection_tests --unit)
        add_test(NAME arp_jimao_native_reflection_hidden_smoke COMMAND arp_jimao_native_reflection_tests --smoke)
    endif()
    add_executable(arp_jimao_native_scene_tests examples/jimao/tests/native_scene_tests.cpp)
    target_link_libraries(arp_jimao_native_scene_tests PRIVATE arp_jimao_native_scene arp_jimao_native_canvas)
    target_compile_options(arp_jimao_native_scene_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_scene_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_scene_tests PROPERTIES SUFFIX ".html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_scene_tests)
        add_test(NAME arp_jimao_native_scene_unit COMMAND arp_jimao_native_scene_tests --unit)
        add_test(NAME arp_jimao_native_scene_hidden_smoke COMMAND arp_jimao_native_scene_tests --smoke)
    endif()
    add_executable(arp_jimao_native_props_tests examples/jimao/tests/native_props_tests.cpp)
    target_link_libraries(arp_jimao_native_props_tests PRIVATE arp_jimao_native_props)
    target_compile_options(arp_jimao_native_props_tests PRIVATE -UNDEBUG -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_native_props_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
        set_target_properties(arp_jimao_native_props_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_native_props_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_native_props_tests)
        add_test(NAME arp_jimao_native_props_unit COMMAND arp_jimao_native_props_tests --unit)
        add_test(NAME arp_jimao_native_props_hidden_smoke COMMAND arp_jimao_native_props_tests --smoke)
    endif()
    add_executable(arp_jimao_engine_physics_tests examples/jimao/tests/engine_physics_tests.cpp)
    target_link_libraries(arp_jimao_engine_physics_tests PRIVATE arp_jimao_native_physics)
    target_compile_options(arp_jimao_engine_physics_tests PRIVATE -UNDEBUG)
    if(EMSCRIPTEN)
        target_link_options(arp_jimao_engine_physics_tests PRIVATE -sEXIT_RUNTIME=1 -sASSERTIONS=1
            -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1
            "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/physics_smoke_shell.html")
        set_target_properties(arp_jimao_engine_physics_tests PROPERTIES SUFFIX ".html")
        set_property(TARGET arp_jimao_engine_physics_tests APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/physics_smoke_shell.html")
    else()
        arp_add_mingw_static_runtime(arp_jimao_engine_physics_tests)
        add_test(NAME arp_jimao_engine_physics_unit COMMAND arp_jimao_engine_physics_tests --unit)
        add_test(NAME arp_jimao_engine_physics_hidden_smoke COMMAND arp_jimao_engine_physics_tests --smoke)
    endif()
endif()

if(EMSCRIPTEN AND ARP_WEB_EXCEPTION_HANDLING STREQUAL "wasm" AND TARGET arp_rhi_webgpu)
    set(jimao_shaders "${CMAKE_CURRENT_BINARY_DIR}/jimao-shaders")
    set(jimao_publications)
    foreach(module jimao_world jimao_sky jimao_shadow jimao_generate jimao_generate_post jimao_source jimao_source_sky jimao_source_effect jimao_source_depth_copy jimao_source_post jimao_environment jimao_reflection)
        set(publication "${jimao_shaders}/${module}.artifact-set.yaml")
        add_custom_command(OUTPUT "${publication}"
            COMMAND "${Python3_EXECUTABLE}" -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py"
                ${ARP_SHADER_TOOL_INPUT_ARGS} --slangc "${SLANGC_EXECUTABLE}"
                --module "${module}" --out-dir "${jimao_shaders}"
            DEPENDS "shaders/examples/${module}.slang" scripts/compile_shaders.py ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES}
            VERBATIM)
        list(APPEND jimao_publications "${publication}")
    endforeach()
    add_custom_target(arp_jimao_shaders DEPENDS ${jimao_publications})
    if(TARGET arp_shader_tests)
        add_dependencies(arp_shader_tests arp_jimao_shaders)
        target_compile_definitions(arp_shader_tests PRIVATE ARP_JIMAO_SHADER_DIR="${jimao_shaders}")
    endif()
    add_test(NAME arp_jimao_shader_contract COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/shader_contract.py" "${jimao_shaders}")

    foreach(jimao_target arp_jimao arp_jimao_smoke)
    add_executable(${jimao_target} examples/jimao/main.cpp examples/jimao/game.cpp examples/jimao/renderer.cpp)
    add_dependencies(${jimao_target} arp_jimao_shaders)
    target_link_libraries(${jimao_target} PRIVATE arp_platform arp_fkyaml_headers)
    target_compile_options(${jimao_target} PRIVATE --use-port=emdawnwebgpu)
    target_link_options(${jimao_target} PRIVATE -g0 -sJSPI -sEXIT_RUNTIME=0 -sASSERTIONS=1
        -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=268435456 -sALLOW_MEMORY_GROWTH=1
        "--preload-file=${jimao_shaders}@/artifacts"
        "--preload-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/assets@/assets"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js"
        "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/index.html")
    set_target_properties(${jimao_target} PROPERTIES SUFFIX ".html")
    set_property(TARGET ${jimao_target} APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/index.html" ${jimao_publications}
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/assets/level.yaml")
        if(jimao_target STREQUAL "arp_jimao_smoke")
            target_compile_definitions(${jimao_target} PRIVATE ARP_JIMAO_TEST_HOOKS=1)
            set_target_properties(${jimao_target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
        endif()
    endforeach()

    # Independent native renderer contract fixture; no historical provider.
    add_executable(arp_jimao_native_render_fixture examples/jimao/tests/native_render_main.cpp
        examples/jimao/source_renderer.cpp)
    add_dependencies(arp_jimao_native_render_fixture arp_jimao_shaders)
    target_link_libraries(arp_jimao_native_render_fixture PRIVATE arp_platform arp_jimao_native_scene arp_jimao_native_canvas)
    target_compile_options(arp_jimao_native_render_fixture PRIVATE --use-port=emdawnwebgpu)
    target_link_options(arp_jimao_native_render_fixture PRIVATE -g0 -sJSPI -sEXIT_RUNTIME=0 -sASSERTIONS=1
        -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=268435456 -sALLOW_MEMORY_GROWTH=1
        "--preload-file=${jimao_shaders}@/artifacts"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js"
        "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_render_shell.html")
    set_target_properties(arp_jimao_native_render_fixture PROPERTIES SUFFIX ".html")
    set_property(TARGET arp_jimao_native_render_fixture APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/tests/native_render_shell.html" ${jimao_publications})

    add_executable(arp_jimao_source examples/jimao/source_main.cpp examples/jimao/source_renderer.cpp
        examples/jimao/native/source_game.cpp examples/jimao/native/source_browser_ui.cpp
        examples/jimao/native/source_browser_input.cpp examples/jimao/native/source_audio.cpp
        examples/jimao/native/source_audio_device.cpp)
    add_dependencies(arp_jimao_source arp_jimao_shaders)
    target_link_libraries(arp_jimao_source PRIVATE arp_platform arp_jimao_native_scene arp_jimao_native_canvas arp_jimao_native_audio)
    target_compile_options(arp_jimao_source PRIVATE --use-port=emdawnwebgpu)
    target_link_options(arp_jimao_source PRIVATE -g2 -sJSPI -sEXIT_RUNTIME=0 -sASSERTIONS=1
        -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=536870912 -sALLOW_MEMORY_GROWTH=1
        "-sEXPORTED_FUNCTIONS=['_main','_malloc','_free']"
        "--preload-file=${jimao_shaders}@/artifacts"
        "--preload-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/assets@/assets"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js"
        "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/native-shell.html")
    set_target_properties(arp_jimao_source PROPERTIES SUFFIX ".html")
    set_property(TARGET arp_jimao_source APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/native-shell.html" ${jimao_publications})
    file(GLOB jimao_native_catalogs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/assets/*")
    set_property(TARGET arp_jimao_source APPEND PROPERTY LINK_DEPENDS ${jimao_native_catalogs})
    add_executable(arp_jimao_native_game_smoke examples/jimao/source_main.cpp examples/jimao/source_renderer.cpp
        examples/jimao/native/source_game.cpp examples/jimao/native/source_browser_ui.cpp
        examples/jimao/native/source_browser_input.cpp examples/jimao/native/source_audio.cpp
        examples/jimao/native/source_audio_device.cpp)
    add_dependencies(arp_jimao_native_game_smoke arp_jimao_shaders)
    target_link_libraries(arp_jimao_native_game_smoke PRIVATE arp_platform arp_jimao_native_scene arp_jimao_native_canvas arp_jimao_native_audio)
    target_compile_options(arp_jimao_native_game_smoke PRIVATE --use-port=emdawnwebgpu)
    target_link_options(arp_jimao_native_game_smoke PRIVATE -g2 -sJSPI -sEXIT_RUNTIME=0 -sASSERTIONS=1
        -sSTACK_SIZE=2097152 -sINITIAL_MEMORY=536870912 -sALLOW_MEMORY_GROWTH=1
        "-sEXPORTED_FUNCTIONS=['_main','_malloc','_free']"
        "--preload-file=${jimao_shaders}@/artifacts"
        "--preload-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/assets@/assets"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_storage_format_probe.js"
        "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/webgpu_device_bootstrap_pre.js"
        "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/native-shell.html")
    set_target_properties(arp_jimao_native_game_smoke PROPERTIES SUFFIX ".html")
    set_property(TARGET arp_jimao_native_game_smoke APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/jimao/web/native-shell.html" ${jimao_publications})
    set_property(TARGET arp_jimao_native_game_smoke APPEND PROPERTY LINK_DEPENDS ${jimao_native_catalogs})
    target_compile_definitions(arp_jimao_native_game_smoke PRIVATE ARP_JIMAO_TEST_HOOKS=1)
    set_target_properties(arp_jimao_native_game_smoke PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()
