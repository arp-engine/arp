include_guard(GLOBAL)

# CPU contracts shared by the full engine and isolated browser products. These
# targets never link authoring scenes, components, UI trees or a GPU backend.
function(arp_add_render_world_contracts)
    set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src")
    add_library(arp_render_spatial STATIC
        "${root}/3d/dynamic_aabb_tree.cpp"
        "${root}/3d/bvh.cpp")
    target_include_directories(arp_render_spatial PUBLIC "${root}")
    target_link_libraries(arp_render_spatial PUBLIC arp_core)

    add_library(arp_cloud_value_contracts STATIC "${root}/3d/cloud_types.cpp")
    target_include_directories(arp_cloud_value_contracts PUBLIC "${root}")
    target_link_libraries(arp_cloud_value_contracts PUBLIC arp_core)
    target_compile_definitions(arp_cloud_value_contracts PUBLIC ARP_STATIC_LINK=1)

    add_library(arp_fog_value_contracts STATIC "${root}/3d/fog_types.cpp")
    target_include_directories(arp_fog_value_contracts PUBLIC "${root}")
    target_link_libraries(arp_fog_value_contracts PUBLIC arp_core)
    target_compile_definitions(arp_fog_value_contracts PUBLIC ARP_STATIC_LINK=1)

    add_library(arp_render_world_contracts STATIC "${root}/renderer/scene/render_scene.cpp")
    target_include_directories(arp_render_world_contracts PUBLIC "${root}")
    target_link_libraries(arp_render_world_contracts PUBLIC arp_core arp_render_spatial arp_cloud_value_contracts arp_fog_value_contracts)
    target_compile_features(arp_render_world_contracts PUBLIC cxx_std_17)

    add_library(arp_sprite_render_contracts INTERFACE)
    target_include_directories(arp_sprite_render_contracts INTERFACE "${root}")
    target_link_libraries(arp_sprite_render_contracts INTERFACE arp_core)

    # renderer/world owns the header-only receive/playback runtime as well as
    # the render-scene contracts. There is no separate presentation module.
endfunction()
