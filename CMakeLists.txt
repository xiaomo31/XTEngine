cmake_minimum_required(VERSION 3.16)
project(XTEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rhi_core STATIC
    engine/rhi/core/format_info.cpp
    engine/rhi/core/caps_validator.cpp
    engine/rhi/core/command_context.cpp
    engine/rhi/core/descriptor_cache.cpp
    engine/rhi/core/resource_pool.cpp
)
target_include_directories(rhi_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(rhi_backends STATIC
    engine/rhi/backends/device_factory.cpp
    engine/rhi/backends/null/null_device.cpp
    engine/rhi/backends/null/null_queue.cpp
    engine/rhi/backends/null/null_command_list.cpp
    engine/rhi/backends/null/null_transfer.cpp
    engine/rhi/backends/null/null_pipeline.cpp
    engine/rhi/backends/null/null_bindless_transient.cpp
    engine/rhi/backends/null/null_raytracing.cpp
    engine/rhi/backends/null/null_swapchain.cpp
    engine/rhi/backends/vulkan/vk_loader.cpp
    engine/rhi/backends/vulkan/vk_convert.cpp
    engine/rhi/backends/vulkan/vk_device.cpp
    engine/rhi/backends/vulkan/vk_pipeline.cpp
    engine/rhi/backends/vulkan/vk_bindless_rt.cpp
    engine/rhi/backends/vulkan/vk_queue_cmd.cpp
    engine/rhi/backends/vulkan/vk_swapchain.cpp
)
target_include_directories(rhi_backends PRIVATE engine/third_party)
target_link_libraries(rhi_backends PUBLIC rhi_core)
find_package(Threads REQUIRED)
target_link_libraries(rhi_backends PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

add_library(rhi_platform STATIC
    engine/rhi/platform/vulkan_wsi.cpp
    engine/rhi/platform/window_host.cpp
    engine/rhi/platform/android_window_host.cpp
    engine/rhi/platform/display_manager.cpp
    engine/rhi/platform/input_system.cpp
    engine/rhi/platform/text_clipboard.cpp
    engine/rhi/platform/power_present.cpp
)
target_include_directories(rhi_platform PRIVATE engine/third_party)
target_link_libraries(rhi_platform PUBLIC rhi_core ${CMAKE_DL_LIBS})

# 自动探测桌面 GLFW 或 SDL2 窗口库（均未安装时自动回退 Headless）
find_package(glfw3 QUIET)
if(glfw3_FOUND)
    target_compile_definitions(rhi_platform PRIVATE RHI_USE_GLFW=1)
    target_link_libraries(rhi_platform PUBLIC glfw)
else()
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        target_compile_definitions(rhi_platform PRIVATE RHI_USE_SDL2=1)
        target_link_libraries(rhi_platform PUBLIC SDL2::SDL2)
    endif()
endif()

add_library(minimal_renderer STATIC
    engine/renderer/minimal_renderer.cpp
    engine/renderer/scene_renderer.cpp
    engine/renderer/scene_preset.cpp
    engine/renderer/ui/debug_ui.cpp
    engine/renderer/assets/meshlet_builder.cpp
    engine/renderer/assets/gltf_loader.cpp
    engine/renderer/assets/hdr_loader.cpp
    engine/renderer/assets/ktx2_loader.cpp
    engine/renderer/graph/gpu_profiler.cpp
    engine/renderer/graph/render_graph.cpp
    engine/renderer/passes/gpu_driven_culler.cpp
    engine/renderer/passes/hiz_pyramid_pass.cpp
    engine/renderer/passes/gtao_pass.cpp
    engine/renderer/passes/csm_shadow_pass.cpp
    engine/renderer/passes/local_shadow_pass.cpp
    engine/renderer/passes/clustered_light_pass.cpp
    engine/renderer/passes/ssr_pass.cpp
    engine/renderer/passes/ibl_baker.cpp
    engine/renderer/passes/atmosphere_pass.cpp
    engine/renderer/passes/ocean_pass.cpp
    engine/renderer/passes/particle_pass.cpp
    engine/renderer/passes/terrain_foliage_pass.cpp
    engine/renderer/passes/water_wake_pass.cpp
    engine/renderer/passes/eco_prop_pass.cpp
    engine/renderer/passes/decal_pass.cpp
    engine/renderer/passes/skybox_pass.cpp
    engine/renderer/passes/skinning_pass.cpp
    engine/renderer/passes/velocity_pass.cpp
    engine/renderer/passes/visbuffer_pass.cpp
    engine/renderer/passes/volumetric_fog_pass.cpp
    engine/renderer/passes/gi_pass.cpp
    engine/renderer/passes/restir_di_pass.cpp
    engine/renderer/passes/cinematic_post_pass.cpp
    engine/renderer/passes/post_process_pass.cpp
    engine/renderer/passes/meshlet_pass.cpp
    engine/renderer/passes/debug_hud_pass.cpp
    engine/renderer/scene/fps_camera.cpp
    engine/renderer/scene/gltf_animator.cpp
)
target_link_libraries(minimal_renderer PUBLIC rhi_core Threads::Threads)

add_library(xtengine STATIC
    engine/core/job_system.cpp
    engine/core/vfs.cpp
    engine/core/reflect.cpp
    engine/assets/file_watcher.cpp
    engine/assets/asset_manager.cpp
    engine/assets/prefab.cpp
    engine/assets/pak.cpp
    engine/ecs/world.cpp
    engine/ecs/render_scene_bridge.cpp
    engine/physics/dynamic_bvh.cpp
    engine/physics/ocean_height_field.cpp
    engine/physics/narrow_phase.cpp
    engine/physics/joints.cpp
    engine/physics/cloth_solver.cpp
    engine/physics/physics_world.cpp
    engine/animation/pose.cpp
    engine/animation/blend_tree.cpp
    engine/animation/ik_solver.cpp
    engine/animation/procedural_humanoid.cpp
    engine/animation/animation_system.cpp
    engine/audio/wav_codec.cpp
    engine/audio/audio_mixer.cpp
    engine/audio/audio_engine.cpp
    engine/audio/backends/null_audio_backend.cpp
    engine/audio/backends/aaudio_backend.cpp
    engine/audio/backends/alsa_backend.cpp
    engine/script/hot_reload_manager.cpp
    engine/script/xtscript_vm.cpp
    engine/gameplay/quest_system.cpp
    engine/gameplay/dialogue_system.cpp
    engine/vfx/particle_system.cpp
    engine/terrain/terrain_system.cpp
    engine/ai/nav_world.cpp
    engine/ai/behavior_tree.cpp
    engine/ai/boids_system.cpp
    engine/ai/ai_system.cpp
    engine/ui/ttf_sdf_font.cpp
    engine/ui/flex_ui.cpp
    engine/editor/undo_stack.cpp
    engine/editor/gizmo_3d.cpp
    engine/editor/editor_context.cpp
    engine/streaming/world_partition.cpp
    engine/streaming/save_game.cpp
    engine/net/udp_transport.cpp
    engine/net/loopback_transport.cpp
    engine/net/reliability.cpp
    engine/net/replication.cpp
    engine/runtime/mobile_polish.cpp
    engine/runtime/engine_app.cpp
)
target_link_libraries(xtengine PUBLIC minimal_renderer rhi_platform rhi_backends Threads::Threads)

add_library(harbor_gameplay SHARED games/sunset_harbor/modules/harbor_gameplay.cpp)
target_include_directories(harbor_gameplay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(harbor_gameplay PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(window_app examples/window_app/main.cpp)
target_link_libraries(window_app PRIVATE rhi_backends rhi_platform minimal_renderer)

add_executable(sunset_harbor
    games/sunset_harbor/src/harbor_game_world.cpp
    games/sunset_harbor/src/harbor_game_update.cpp
    games/sunset_harbor/src/harbor_game_ui.cpp
    games/sunset_harbor/src/game_entry.cpp
    engine/runtime/entry/desktop_main.cpp
)
target_link_libraries(sunset_harbor PRIVATE xtengine)

add_executable(xtcook tools/xtcook_main.cpp engine/assets/pak.cpp engine/core/vfs.cpp)
target_include_directories(xtcook PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

enable_testing()
foreach(test_name
    test_m1_core_device
    test_m2_m3_barriers_transfer
    test_m4_m7_pipeline_query_lost
    test_m8_m9_bindless_transient_rt
    test_graphics_architecture
    test_scene_renderer
    test_asset_pipeline
    test_hiz_occlusion_culling
    test_lighting_postprocess
    test_m10_photoreal_quality
    test_m11_profiler_debug_views
    test_m12_ssr_csm_clustered
    test_m13_animation_skinning
    test_m14_volumetric_motion_vectors
    test_m15_gi_clearcoat_transmission
    test_m16_cinematic_postprocess
    test_m17_hybrid_rt_reflections_local_shadows
    test_m19_svgf_advanced_materials
    test_m20_ktx2_lod_stress
    test_m21_visibility_buffer
    test_m22_atmosphere_clouds
    test_m23_fft_ocean)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE rhi_backends minimal_renderer)
    add_test(NAME ${test_name} COMMAND ${test_name} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()

foreach(plat_test_name
    test_vulkan_backend
    test_window_platform
    test_m18_interactive_debug_ui)
    add_executable(${plat_test_name} tests/${plat_test_name}.cpp)
    target_link_libraries(${plat_test_name} PRIVATE rhi_backends rhi_platform minimal_renderer)
    add_test(NAME ${plat_test_name} COMMAND ${plat_test_name} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()

foreach(eng_test_name
    test_e1_engine_core_ecs
    test_e1_render_scene_bridge
    test_e2_async_asset_streaming
    test_e3_editor_gizmo_pie
    test_e4_physics_buoyancy
    test_e5_animation_fsm_ik
    test_e6_spatial_audio
    test_e7_reflect_hotreload
    test_e8_playable_demo
    test_e9_gpu_particles
    test_e10_terrain_foliage
    test_e11_navmesh_ai_boids
    test_e12_sdf_ui_prefab
    test_e13_mobile_polish
    test_e14_wake_ecology_decals
    test_e15_pak_streaming_savegame
    test_e16_xtscript_quest_dialogue
    test_e17_joints_xpbd_cloth
    test_e18_restir_lan_replication)
    add_executable(${eng_test_name} tests/${eng_test_name}.cpp)
    target_link_libraries(${eng_test_name} PRIVATE xtengine)
    add_test(NAME ${eng_test_name} COMMAND ${eng_test_name} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()
target_compile_definitions(test_e7_reflect_hotreload PRIVATE XTENGINE_CXX="${CMAKE_CXX_COMPILER}")
add_dependencies(test_e7_reflect_hotreload harbor_gameplay)
add_dependencies(test_e8_playable_demo harbor_gameplay)
add_dependencies(test_e15_pak_streaming_savegame xtcook)
add_dependencies(sunset_harbor harbor_gameplay)
