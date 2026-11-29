# CPU socket/emitter sampling shares the existing animation semantics.
# This contract deliberately has no renderer/GPU dependency.
add_executable(arp_sparse_animation_sampling_tests tests/contract/sparse_animation_sampling_tests.cpp)
target_link_libraries(arp_sparse_animation_sampling_tests PRIVATE arp_animation)
if(MINGW)
    target_link_options(arp_sparse_animation_sampling_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_sparse_animation_sampling_contract COMMAND arp_sparse_animation_sampling_tests)
set_tests_properties(arp_sparse_animation_sampling_contract PROPERTIES TIMEOUT 30 LABELS "animation;contract")

# A renderer-owned original-key representation; animation supplies the CPU
# semantic oracle. This is separate from scene/component animation adapters.
add_library(arp_gpu_animation src/renderer/animation/gpu_animation_clip.cpp
    src/renderer/animation/gpu_animation_surface.cpp)
target_include_directories(arp_gpu_animation PUBLIC src)
target_link_libraries(arp_gpu_animation PUBLIC arp_animation)

add_executable(arp_gpu_animation_surface_tests tests/contract/gpu_animation_surface_tests.cpp)
target_link_libraries(arp_gpu_animation_surface_tests PRIVATE arp_gpu_animation)
if(MINGW)
    target_link_options(arp_gpu_animation_surface_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_gpu_animation_surface_contract COMMAND arp_gpu_animation_surface_tests)
set_tests_properties(arp_gpu_animation_surface_contract PROPERTIES TIMEOUT 30 LABELS "animation;contract")

# RHI admission is separate from the owned original-key data contract. The
# pair retains exact original inputs/layouts and publishes atomically.
add_library(arp_gpu_animation_pipelines src/renderer/animation/gpu_animation_pipelines.cpp)
target_link_libraries(arp_gpu_animation_pipelines PUBLIC arp_gpu_animation arp_rhi arp_shader)
add_executable(arp_gpu_animation_clip_tests tests/contract/gpu_animation_clip_tests.cpp)
target_include_directories(arp_gpu_animation_clip_tests PRIVATE .)
target_link_libraries(arp_gpu_animation_clip_tests PRIVATE arp_gpu_animation)
if(MINGW)
    target_link_options(arp_gpu_animation_clip_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME arp_gpu_animation_clip_contract COMMAND arp_gpu_animation_clip_tests)
set_tests_properties(arp_gpu_animation_clip_contract PROPERTIES TIMEOUT 30 LABELS "render-world;animation;contract")

if(SLANGC_EXECUTABLE AND Python3_EXECUTABLE)
    set(_gpu_animation_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/gpu-animation-shaders")
    set(_gpu_animation_outputs)
    foreach(extension slang spv metal wgsl reflection.yaml artifact-set.yaml)
        list(APPEND _gpu_animation_outputs "${_gpu_animation_shader_dir}/gpu_animation_pose.${extension}")
    endforeach()
    add_custom_command(OUTPUT ${_gpu_animation_outputs}
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py" ${ARP_SHADER_TOOL_INPUT_ARGS}
            --module gpu_animation_pose --slangc "${SLANGC_EXECUTABLE}"
            --out-dir "${_gpu_animation_shader_dir}"
        DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES}
            shaders/renderer/gpu_animation_pose.slang shaders/renderer/animation_local.slang shaders/renderer/animation_tracks.slang scripts/compile_shaders.py
            scripts/shader_bindings_codegen.py
        VERBATIM)
    add_custom_target(arp_gpu_animation_shader DEPENDS ${_gpu_animation_outputs})
    # Public original-pipeline inputs consume one retained entry publication.
    # Separate directories prevent the two entries from replacing each other's
    # identically named source/SPIR-V/MSL/WGSL payloads.
    set(_gpu_animation_entry_outputs)
    foreach(_gpu_animation_entry sampleLocalMain buildPaletteMain)
        set(_gpu_animation_entry_dir "${_gpu_animation_shader_dir}/${_gpu_animation_entry}")
        set(_gpu_animation_publication "${_gpu_animation_entry_dir}/gpu_animation_pose.${_gpu_animation_entry}.entry.yaml")
        set(_gpu_animation_entry_payloads)
        foreach(extension slang spv metal wgsl reflection.yaml artifact-set.yaml)
            list(APPEND _gpu_animation_entry_payloads "${_gpu_animation_entry_dir}/gpu_animation_pose.${extension}")
        endforeach()
        add_custom_command(OUTPUT "${_gpu_animation_publication}"
            BYPRODUCTS ${_gpu_animation_entry_payloads}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py" ${ARP_SHADER_TOOL_INPUT_ARGS}
                --module gpu_animation_pose --single-entry "${_gpu_animation_entry}"
                --slangc "${SLANGC_EXECUTABLE}" --out-dir "${_gpu_animation_entry_dir}"
            DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES}
                shaders/renderer/gpu_animation_pose.slang shaders/renderer/animation_local.slang shaders/renderer/animation_tracks.slang scripts/compile_shaders.py
                scripts/shader_bindings_codegen.py "${SLANGC_EXECUTABLE}"
            VERBATIM)
        list(APPEND _gpu_animation_entry_outputs "${_gpu_animation_publication}")
    endforeach()
    set(_gpu_animation_surface_dir "${_gpu_animation_shader_dir}/writeSurfacePaletteMain")
    set(_gpu_animation_surface_publication "${_gpu_animation_surface_dir}/gpu_animation_surface.writeSurfacePaletteMain.entry.yaml")
    set(_gpu_animation_surface_payloads)
    foreach(extension slang spv metal wgsl reflection.yaml artifact-set.yaml)
        list(APPEND _gpu_animation_surface_payloads "${_gpu_animation_surface_dir}/gpu_animation_surface.${extension}")
    endforeach()
    add_custom_command(OUTPUT "${_gpu_animation_surface_publication}"
        BYPRODUCTS ${_gpu_animation_surface_payloads}
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_shaders.py" ${ARP_SHADER_TOOL_INPUT_ARGS}
            --module gpu_animation_surface --single-entry writeSurfacePaletteMain
            --slangc "${SLANGC_EXECUTABLE}" --out-dir "${_gpu_animation_surface_dir}"
        DEPENDS ${ARP_SHADER_TOOL_INPUT_DEPENDENCIES}
            shaders/renderer/gpu_animation_surface.slang scripts/compile_shaders.py
            scripts/shader_bindings_codegen.py "${SLANGC_EXECUTABLE}"
        VERBATIM)
    list(APPEND _gpu_animation_entry_outputs "${_gpu_animation_surface_publication}")
    add_custom_target(arp_gpu_animation_entries DEPENDS ${_gpu_animation_entry_outputs})
    add_dependencies(arp_gpu_animation_shader arp_gpu_animation_entries)
    add_executable(arp_gpu_animation_pipeline_tests tests/contract/gpu_animation_pipeline_tests.cpp)
    target_include_directories(arp_gpu_animation_pipeline_tests PRIVATE .)
    target_link_libraries(arp_gpu_animation_pipeline_tests PRIVATE arp_gpu_animation_pipelines arp_rhi_null)
    if(MINGW)
        target_link_options(arp_gpu_animation_pipeline_tests PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    add_dependencies(arp_gpu_animation_pipeline_tests arp_gpu_animation_entries)
    set(_gpu_animation_entry_arguments
        "${_gpu_animation_shader_dir}/sampleLocalMain/gpu_animation_pose.sampleLocalMain.entry.yaml"
        "${_gpu_animation_shader_dir}/buildPaletteMain/gpu_animation_pose.buildPaletteMain.entry.yaml")
    add_test(NAME arp_gpu_animation_pipeline_contract COMMAND arp_gpu_animation_pipeline_tests ${_gpu_animation_entry_arguments})
    set_tests_properties(arp_gpu_animation_pipeline_contract PROPERTIES TIMEOUT 30 LABELS "animation;contract;ownership")
    if(TARGET arp_single_entry_shader_artifact_tests)
        # The existing harness gives the destructive ownership tests a private
        # publication copy; it never removes these retained build artifacts.
        add_test(NAME arp_gpu_animation_entry_contract
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/single_entry_shader_artifact_test.py"
                --executable $<TARGET_FILE:arp_single_entry_shader_artifact_tests>
                --publication "${_gpu_animation_shader_dir}/sampleLocalMain/gpu_animation_pose.sampleLocalMain.entry.yaml"
                --publication "${_gpu_animation_shader_dir}/buildPaletteMain/gpu_animation_pose.buildPaletteMain.entry.yaml")
        set_tests_properties(arp_gpu_animation_entry_contract PROPERTIES TIMEOUT 180 LABELS "animation;shader-contract;ownership")
    endif()
    add_test(NAME arp_gpu_animation_shader_contract
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/gpu_animation_shader_tests.py"
            --directory "${_gpu_animation_shader_dir}" --surface-directory "${_gpu_animation_surface_dir}")
    set_tests_properties(arp_gpu_animation_shader_contract PROPERTIES TIMEOUT 30 LABELS "animation;shader-contract")
    if(TARGET arp_rhi_vulkan AND NOT APPLE AND NOT EMSCRIPTEN)
        target_compile_definitions(arp_gpu_animation_pipeline_tests PRIVATE ARP_GPU_ANIMATION_VULKAN_PIPELINE_TEST=1)
        if(MSVC)
            target_compile_options(arp_gpu_animation_pipeline_tests PRIVATE /UNDEBUG)
        else()
            target_compile_options(arp_gpu_animation_pipeline_tests PRIVATE -UNDEBUG)
        endif()
        target_link_libraries(arp_gpu_animation_pipeline_tests PRIVATE arp_rhi_vulkan)
        add_test(NAME arp_gpu_animation_pipeline_vulkan COMMAND arp_gpu_animation_pipeline_tests ${_gpu_animation_entry_arguments} --vulkan)
        set_tests_properties(arp_gpu_animation_pipeline_vulkan PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE LABELS "animation;vulkan;smoke")
        add_executable(arp_gpu_animation_pose_vulkan_tests tests/integration/gpu_animation_pose_vulkan_tests.cpp)
        target_include_directories(arp_gpu_animation_pose_vulkan_tests PRIVATE .)
        target_link_libraries(arp_gpu_animation_pose_vulkan_tests PRIVATE arp_gpu_animation arp_rhi_vulkan)
        if(MINGW)
            target_link_options(arp_gpu_animation_pose_vulkan_tests PRIVATE -static-libstdc++ -static-libgcc)
        endif()
        if(WIN32 AND EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
            target_include_directories(arp_gpu_animation_pose_vulkan_tests PRIVATE "C:/Program Files/RenderDoc")
            target_compile_definitions(arp_gpu_animation_pose_vulkan_tests PRIVATE ARP_RENDERDOC_APP_AVAILABLE=1)
        endif()
        add_dependencies(arp_gpu_animation_pose_vulkan_tests arp_gpu_animation_shader)
        add_test(NAME arp_gpu_animation_pose_vulkan COMMAND arp_gpu_animation_pose_vulkan_tests
            "${_gpu_animation_shader_dir}/gpu_animation_pose.spv")
        set_tests_properties(arp_gpu_animation_pose_vulkan PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE LABELS "animation;vulkan;smoke")
        add_test(NAME arp_gpu_animation_entries_vulkan COMMAND arp_gpu_animation_pose_vulkan_tests
            "${_gpu_animation_shader_dir}/sampleLocalMain/gpu_animation_pose.spv"
            "${_gpu_animation_shader_dir}/buildPaletteMain/gpu_animation_pose.spv")
        set_tests_properties(arp_gpu_animation_entries_vulkan PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE LABELS "animation;vulkan;smoke")
    endif()
endif()

# Original public command graph composition. No native executor in renderer.
add_library(arp_gpu_animation_graph src/renderer/animation/gpu_animation_graph.cpp)
target_link_libraries(arp_gpu_animation_graph PUBLIC arp_gpu_animation_pipelines arp_render_graph)

# Reusable production display evaluation, consumed by IMBA's actor pipeline.
add_library(arp_gpu_local_skinning src/renderer/animation/gpu_local_skinning.cpp)
target_link_libraries(arp_gpu_local_skinning PUBLIC arp_gpu_animation arp_render_graph arp_renderer)
if(TARGET arp_rhi_vulkan AND TARGET arp_gpu_animation_entries AND NOT APPLE AND NOT EMSCRIPTEN)
    add_executable(arp_gpu_animation_graph_vulkan_tests tests/integration/gpu_animation_graph_vulkan_tests.cpp)
    target_include_directories(arp_gpu_animation_graph_vulkan_tests PRIVATE .)
    target_link_libraries(arp_gpu_animation_graph_vulkan_tests PRIVATE arp_gpu_animation_graph arp_rhi_vulkan)
    if(MINGW)
        target_link_options(arp_gpu_animation_graph_vulkan_tests PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    if(MSVC)
        target_compile_options(arp_gpu_animation_graph_vulkan_tests PRIVATE /UNDEBUG)
    else()
        target_compile_options(arp_gpu_animation_graph_vulkan_tests PRIVATE -UNDEBUG)
    endif()
    if(WIN32 AND EXISTS "C:/Program Files/RenderDoc/renderdoc_app.h")
        target_include_directories(arp_gpu_animation_graph_vulkan_tests PRIVATE "C:/Program Files/RenderDoc")
        target_compile_definitions(arp_gpu_animation_graph_vulkan_tests PRIVATE ARP_RENDERDOC_APP_AVAILABLE=1)
    endif()
    add_dependencies(arp_gpu_animation_graph_vulkan_tests arp_gpu_animation_entries)
    add_test(NAME arp_gpu_animation_graph_vulkan COMMAND arp_gpu_animation_graph_vulkan_tests ${_gpu_animation_entry_arguments} "${_gpu_animation_surface_publication}")
    set_tests_properties(arp_gpu_animation_graph_vulkan PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE LABELS "animation;vulkan;smoke;ownership")
endif()
