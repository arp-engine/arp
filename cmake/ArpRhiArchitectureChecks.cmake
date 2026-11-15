# Export configured targets, including dependencies installed by deferred setup.
# Tests inspect the real target graph rather than inferring links from directories.
function(arp_collect_architecture_targets directory output)
    get_property(collected DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(child IN LISTS children)
        arp_collect_architecture_targets("${child}" nested)
        list(APPEND collected ${nested})
    endforeach()
    set(${output} "${collected}" PARENT_SCOPE)
endfunction()

function(arp_export_rhi_architecture_targets)
    arp_collect_architecture_targets("${CMAKE_SOURCE_DIR}" targets)
    set(graph "")
    foreach(target IN LISTS targets)
        get_target_property(kind ${target} TYPE)
        if(NOT kind STREQUAL "UTILITY")
            string(APPEND graph
                "${target}\t${kind}\t$<TARGET_PROPERTY:${target},LINK_LIBRARIES>;$<TARGET_PROPERTY:${target},INTERFACE_LINK_LIBRARIES>\t$<TARGET_PROPERTY:${target},SOURCES>\n")
        endif()
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/rhi-architecture-targets-$<CONFIG>.txt"
        CONTENT "${graph}")
endfunction()

cmake_language(DEFER CALL arp_export_rhi_architecture_targets)
add_test(NAME arp_rhi_build_dependency_tests
    COMMAND "${Python3_EXECUTABLE}" -X utf8
        "${CMAKE_CURRENT_LIST_DIR}/../tests/tooling/rhi_build_dependency_tests.py"
        --graph "${CMAKE_BINARY_DIR}/rhi-architecture-targets-$<CONFIG>.txt")
