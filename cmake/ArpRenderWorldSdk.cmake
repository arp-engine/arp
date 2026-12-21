include_guard(GLOBAL)

option(ARP_INSTALL_RENDER_WORLD_SDK "Install the static render-world SDK and its runtime dependency closure" OFF)

# One dependency walk and ABI gate for both relocatable static packages.
function(arp_install_static_sdk package component api namespace)
    set(_arp_sdk_pending ${api})
    set(_arp_sdk_targets)
    while(_arp_sdk_pending)
        list(POP_FRONT _arp_sdk_pending _arp_sdk_target)
        if(NOT TARGET "${_arp_sdk_target}")
            message(FATAL_ERROR "ARP-SDK-MISSING-TARGET: ${_arp_sdk_target}")
        endif()
        get_target_property(_arp_sdk_alias "${_arp_sdk_target}" ALIASED_TARGET)
        if(_arp_sdk_alias)
            set(_arp_sdk_target "${_arp_sdk_alias}")
        endif()
        if(_arp_sdk_target IN_LIST _arp_sdk_targets)
            continue()
        endif()
        get_target_property(_arp_sdk_imported "${_arp_sdk_target}" IMPORTED)
        if(_arp_sdk_imported)
            message(FATAL_ERROR "ARP-SDK-EXTERNAL-PACKAGE-REQUIRED: ${_arp_sdk_target}")
        endif()
        get_target_property(_arp_sdk_type "${_arp_sdk_target}" TYPE)
        # Script object targets are already archived by their direct static consumers.
        # Export only their transitive usage requirements to installed game projects.
        if(NOT _arp_sdk_type MATCHES "^(STATIC|INTERFACE)_LIBRARY$"
                AND NOT (package STREQUAL "ArpGame" AND _arp_sdk_type STREQUAL "OBJECT_LIBRARY"))
            message(FATAL_ERROR "ARP-SDK-UNSUPPORTED-TARGET-TYPE: ${_arp_sdk_target} ${_arp_sdk_type}")
        endif()
        list(APPEND _arp_sdk_targets "${_arp_sdk_target}")
        get_target_property(_arp_sdk_links "${_arp_sdk_target}" INTERFACE_LINK_LIBRARIES)
        foreach(_arp_sdk_link IN LISTS _arp_sdk_links)
            if(_arp_sdk_link MATCHES "^\\$<LINK_ONLY:([^<>]+)>$")
                set(_arp_sdk_link "${CMAKE_MATCH_1}")
            elseif(_arp_sdk_link MATCHES "\\$<")
                message(FATAL_ERROR "ARP-SDK-UNSUPPORTED-LINK-EXPRESSION: ${_arp_sdk_link}")
            endif()
            if(TARGET "${_arp_sdk_link}")
                list(APPEND _arp_sdk_pending "${_arp_sdk_link}")
            elseif(IS_ABSOLUTE "${_arp_sdk_link}")
                message(FATAL_ERROR "ARP-SDK-NONRELOCATABLE-LINK: ${_arp_sdk_link}")
            endif()
        endforeach()
    endwhile()

    # A custom target depending on an INTERFACE library alone need not build its archives.
    set(${package}_SDK_TARGETS "${_arp_sdk_targets}" PARENT_SCOPE)

    # Retain every build usage requirement. Installed includes receive owned,
    # relocatable directories, including generated dependency configuration headers.
    # No source/build directory is allowed into the installed export.
    foreach(_arp_sdk_target IN LISTS _arp_sdk_targets)
        get_target_property(_arp_sdk_includes "${_arp_sdk_target}" INTERFACE_INCLUDE_DIRECTORIES)
        set(_arp_sdk_relocated)
        set(_arp_sdk_index 0)
        foreach(_arp_sdk_include IN LISTS _arp_sdk_includes)
            if(_arp_sdk_include MATCHES "-NOTFOUND$")
                continue()
            elseif(_arp_sdk_include MATCHES "^\\$<INSTALL_INTERFACE:.*>$")
                continue()
            elseif(_arp_sdk_include MATCHES "^\\$<BUILD_INTERFACE:([^<>]+)>$")
                set(_arp_sdk_include "${CMAKE_MATCH_1}")
            elseif(_arp_sdk_include MATCHES "\\$<")
                message(FATAL_ERROR "ARP-SDK-UNSUPPORTED-INCLUDE-EXPRESSION: ${_arp_sdk_include}")
            endif()
            cmake_path(ABSOLUTE_PATH _arp_sdk_include NORMALIZE OUTPUT_VARIABLE _arp_sdk_include)
            if(NOT IS_DIRECTORY "${_arp_sdk_include}")
                message(FATAL_ERROR "ARP-SDK-MISSING-INCLUDE-DIRECTORY: ${_arp_sdk_include}")
            endif()
            if(_arp_sdk_include STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}/src")
                set(_arp_sdk_destination include)
            else()
                set(_arp_sdk_destination "include/arp-sdk-deps/${_arp_sdk_target}/${_arp_sdk_index}")
            endif()
            list(APPEND _arp_sdk_relocated
                "$<BUILD_INTERFACE:${_arp_sdk_include}>"
                "$<INSTALL_INTERFACE:${_arp_sdk_destination}>")
            get_property(_arp_sdk_installed GLOBAL PROPERTY ARP_SDK_${package}_INSTALLED_INCLUDE_DIRECTORIES)
            if(NOT _arp_sdk_destination IN_LIST _arp_sdk_installed)
                install(DIRECTORY "${_arp_sdk_include}/" DESTINATION "${_arp_sdk_destination}"
                    COMPONENT ${component} FILES_MATCHING
                    PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.hh" PATTERN "*.hxx"
                    PATTERN "*.inl" PATTERN "*.inc" PATTERN ".git" EXCLUDE)
                set_property(GLOBAL APPEND PROPERTY ARP_SDK_${package}_INSTALLED_INCLUDE_DIRECTORIES "${_arp_sdk_destination}")
            endif()
            math(EXPR _arp_sdk_index "${_arp_sdk_index} + 1")
        endforeach()
        set_target_properties("${_arp_sdk_target}" PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_arp_sdk_relocated}")
    endforeach()

    include(CMakePackageConfigHelpers)
    set(_arp_sdk_config_dir "${CMAKE_CURRENT_BINARY_DIR}/${package}-sdk")
    file(MAKE_DIRECTORY "${_arp_sdk_config_dir}")
    configure_package_config_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ArpRenderWorldConfig.cmake.in"
        "${_arp_sdk_config_dir}/${package}Config.cmake"
        INSTALL_DESTINATION lib/cmake/${package})
    write_basic_package_version_file("${_arp_sdk_config_dir}/${package}ConfigVersion.cmake"
        VERSION 1.0.0 COMPATIBILITY SameMajorVersion)
    install(TARGETS ${_arp_sdk_targets} EXPORT ${package}Targets
        ARCHIVE DESTINATION lib COMPONENT ${component}
        INCLUDES DESTINATION include)
    install(EXPORT ${package}Targets NAMESPACE ${namespace} DESTINATION lib/cmake/${package}
        COMPONENT ${component})
    install(FILES "${_arp_sdk_config_dir}/${package}Config.cmake"
        "${_arp_sdk_config_dir}/${package}ConfigVersion.cmake"
        DESTINATION lib/cmake/${package} COMPONENT ${component})
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
        DESTINATION share/${package} COMPONENT ${component})
    # Preserve dependency notices alongside the owned headers/archives. Select the
    # actual configured source directories, not a guessed system package layout.
    foreach(_arp_sdk_dependency IN ITEMS mimalloc-static assimp zlibstatic Jolt freetype)
        if(TARGET "${_arp_sdk_dependency}")
            get_target_property(_arp_sdk_dependency_source "${_arp_sdk_dependency}" SOURCE_DIR)
            if(_arp_sdk_dependency STREQUAL "Jolt" OR _arp_sdk_dependency STREQUAL "assimp")
                cmake_path(GET _arp_sdk_dependency_source PARENT_PATH _arp_sdk_dependency_source)
            endif()
            file(GLOB _arp_sdk_notices "${_arp_sdk_dependency_source}/LICENSE*"
                "${_arp_sdk_dependency_source}/COPYING*")
            if(_arp_sdk_notices)
                install(FILES ${_arp_sdk_notices}
                    DESTINATION "share/${package}/licenses/${_arp_sdk_dependency}"
                    COMPONENT ${component})
            endif()
            if(_arp_sdk_dependency STREQUAL "freetype")
                install(FILES "${_arp_sdk_dependency_source}/docs/FTL.TXT"
                    "${_arp_sdk_dependency_source}/docs/GPLv2.TXT"
                    DESTINATION share/${package}/licenses/freetype COMPONENT ${component})
            endif()
        endif()
    endforeach()
endfunction()

if(NOT ARP_INSTALL_RENDER_WORLD_SDK)
    return()
endif()

# Install the actual CMake dependency graph, including private static-library
# dependencies. Do not infer archive order or copy a game's linker response file.
set(_arp_sdk_roots arp_render_world_contracts arp_renderer arp_render_graph
    arp_scene arp_3d arp_2d arp_2d_renderer arp_ui_runtime arp_gui arp_platform arp_rhi_null
    arp_script_host_plugin_runtime)
add_library(arp_render_world_sdk_api INTERFACE)
set_target_properties(arp_render_world_sdk_api PROPERTIES EXPORT_NAME RenderWorld)
target_link_libraries(arp_render_world_sdk_api INTERFACE ${_arp_sdk_roots})
arp_install_static_sdk(ArpRenderWorld RenderWorldSDK arp_render_world_sdk_api ARP::)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/render-world-sdk.md" DESTINATION share/ArpRenderWorld COMPONENT RenderWorldSDK)
add_custom_target(arp_render_world_sdk DEPENDS ${ArpRenderWorld_SDK_TARGETS})

if(MINGW AND CMAKE_GENERATOR STREQUAL "Ninja")
    add_test(NAME arp_render_world_binary_sdk_smoke
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooling/render_world_binary_sdk_smoke.py"
            --build-dir "${CMAKE_BINARY_DIR}"
            --install-build-dir "${CMAKE_CURRENT_BINARY_DIR}"
            --compiler "${CMAKE_CXX_COMPILER}" --cmake "${CMAKE_COMMAND}"
            --ninja "${CMAKE_MAKE_PROGRAM}" --nm "${CMAKE_NM}")
    set_tests_properties(arp_render_world_binary_sdk_smoke PROPERTIES TIMEOUT 1800
        LABELS "render-world;installed-sdk;ownership;contract")
endif()

