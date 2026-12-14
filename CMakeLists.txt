cmake_minimum_required(VERSION 3.16)
project(XTEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rhi_core STATIC
    engine/source/rhi/core/format_info.cpp
    engine/source/rhi/core/caps_validator.cpp
    engine/source/rhi/core/command_context.cpp
    engine/source/rhi/core/descriptor_cache.cpp
    engine/source/rhi/core/resource_pool.cpp
)
target_include_directories(rhi_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engine/source)

add_library(rhi_backends STATIC
    engine/source/rhi/backends/device_factory.cpp
    engine/source/rhi/backends/null/null_device.cpp
    engine/source/rhi/backends/null/null_queue.cpp
    engine/source/rhi/backends/null/null_command_list.cpp
    engine/source/rhi/backends/null/null_transfer.cpp
    engine/source/rhi/backends/null/null_pipeline.cpp
    engine/source/rhi/backends/null/null_bindless_transient.cpp
    engine/source/rhi/backends/null/null_raytracing.cpp
    engine/source/rhi/backends/null/null_swapchain.cpp
    engine/source/rhi/backends/vulkan/vk_loader.cpp
    engine/source/rhi/backends/vulkan/vk_convert.cpp
    engine/source/rhi/backends/vulkan/vk_device.cpp
    engine/source/rhi/backends/vulkan/vk_pipeline.cpp
    engine/source/rhi/backends/vulkan/vk_bindless_rt.cpp
    engine/source/rhi/backends/vulkan/vk_queue_cmd.cpp
    engine/source/rhi/backends/vulkan/vk_swapchain.cpp
)
target_include_directories(rhi_backends PRIVATE engine/source/third_party)
target_link_libraries(rhi_backends PUBLIC rhi_core)
find_package(Threads REQUIRED)
target_link_libraries(rhi_backends PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

add_library(rhi_platform STATIC
    engine/source/rhi/platform/vulkan_wsi.cpp
    engine/source/rhi/platform/window_host.cpp
    engine/source/rhi/platform/android_window_host.cpp
    engine/source/rhi/platform/display_manager.cpp
    engine/source/rhi/platform/input_system.cpp
    engine/source/rhi/platform/text_clipboard.cpp
    engine/source/rhi/platform/power_present.cpp
)
target_include_directories(rhi_platform PRIVATE engine/source/third_party)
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
    engine/source/renderer/minimal_renderer.cpp
    engine/source/renderer/scene_renderer.cpp
    engine/source/renderer/scene_preset.cpp
    engine/source/renderer/ui/debug_ui.cpp
    engine/source/renderer/assets/meshlet_builder.cpp
    engine/source/renderer/assets/gltf_loader.cpp
    engine/source/renderer/assets/hdr_loader.cpp
    engine/source/renderer/assets/ktx2_loader.cpp
    engine/source/renderer/graph/gpu_profiler.cpp
    engine/source/renderer/graph/render_graph.cpp
    engine/source/renderer/passes/gpu_driven_culler.cpp
    engine/source/renderer/passes/hiz_pyramid_pass.cpp
    engine/source/renderer/passes/gtao_pass.cpp
    engine/source/renderer/passes/csm_shadow_pass.cpp
    engine/source/renderer/passes/local_shadow_pass.cpp
    engine/source/renderer/passes/clustered_light_pass.cpp
    engine/source/renderer/passes/ssr_pass.cpp
    engine/source/renderer/passes/ibl_baker.cpp
    engine/source/renderer/passes/atmosphere_pass.cpp
    engine/source/renderer/passes/ocean_pass.cpp
    engine/source/renderer/passes/particle_pass.cpp
    engine/source/renderer/passes/terrain_foliage_pass.cpp
    engine/source/renderer/passes/water_wake_pass.cpp
    engine/source/renderer/passes/eco_prop_pass.cpp
    engine/source/renderer/passes/decal_pass.cpp
    engine/source/renderer/passes/skybox_pass.cpp
    engine/source/renderer/passes/skinning_pass.cpp
    engine/source/renderer/passes/velocity_pass.cpp
    engine/source/renderer/passes/visbuffer_pass.cpp
    engine/source/renderer/passes/volumetric_fog_pass.cpp
    engine/source/renderer/passes/gi_pass.cpp
    engine/source/renderer/passes/restir_di_pass.cpp
    engine/source/renderer/passes/cinematic_post_pass.cpp
    engine/source/renderer/passes/post_process_pass.cpp
    engine/source/renderer/passes/meshlet_pass.cpp
    engine/source/renderer/passes/debug_hud_pass.cpp
    engine/source/renderer/scene/fps_camera.cpp
    engine/source/renderer/scene/gltf_animator.cpp
)
target_link_libraries(minimal_renderer PUBLIC rhi_core Threads::Threads)

add_library(xtengine STATIC
    engine/source/core/job_system.cpp
    engine/source/core/vfs.cpp
    engine/source/core/reflect.cpp
    engine/source/assets/file_watcher.cpp
    engine/source/assets/asset_manager.cpp
    engine/source/assets/prefab.cpp
    engine/source/assets/pak.cpp
    engine/source/ecs/world.cpp
    engine/source/ecs/render_scene_bridge.cpp
    engine/source/physics/dynamic_bvh.cpp
    engine/source/physics/ocean_height_field.cpp
    engine/source/physics/narrow_phase.cpp
    engine/source/physics/joints.cpp
    engine/source/physics/cloth_solver.cpp
    engine/source/physics/physics_world.cpp
    engine/source/animation/pose.cpp
    engine/source/animation/blend_tree.cpp
    engine/source/animation/ik_solver.cpp
    engine/source/animation/procedural_humanoid.cpp
    engine/source/animation/animation_system.cpp
    engine/source/audio/wav_codec.cpp
    engine/source/audio/audio_mixer.cpp
    engine/source/audio/audio_engine.cpp
    engine/source/audio/backends/null_audio_backend.cpp
    engine/source/audio/backends/aaudio_backend.cpp
    engine/source/audio/backends/alsa_backend.cpp
    engine/source/script/hot_reload_manager.cpp
    engine/source/script/xtscript_vm.cpp
    engine/source/gameplay/quest_system.cpp
    engine/source/gameplay/dialogue_system.cpp
    engine/source/vfx/particle_system.cpp
    engine/source/terrain/terrain_system.cpp
    engine/source/ai/nav_world.cpp
    engine/source/ai/behavior_tree.cpp
    engine/source/ai/boids_system.cpp
    engine/source/ai/ai_system.cpp
    engine/source/ui/ttf_sdf_font.cpp
    engine/source/ui/flex_ui.cpp
    engine/source/editor/undo_stack.cpp
    engine/source/editor/gizmo_3d.cpp
    engine/source/editor/editor_context.cpp
    engine/source/streaming/world_partition.cpp
    engine/source/streaming/save_game.cpp
    engine/source/net/udp_transport.cpp
    engine/source/net/loopback_transport.cpp
    engine/source/net/reliability.cpp
    engine/source/net/replication.cpp
    engine/source/runtime/mobile_polish.cpp
    engine/source/runtime/engine_app.cpp
)
target_link_libraries(xtengine PUBLIC minimal_renderer rhi_platform rhi_backends Threads::Threads)

add_library(harbor_gameplay SHARED games/sunset_harbor/modules/harbor_gameplay.cpp)
target_include_directories(harbor_gameplay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engine/source)
set_target_properties(harbor_gameplay PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(sunset_harbor
    games/sunset_harbor/src/harbor_game_world.cpp
    games/sunset_harbor/src/harbor_game_update.cpp
    games/sunset_harbor/src/harbor_game_ui.cpp
    games/sunset_harbor/src/game_entry.cpp
    engine/source/runtime/entry/desktop_main.cpp
)
target_link_libraries(sunset_harbor PRIVATE xtengine)

add_executable(xtcook engine/tools/xtcook_main.cpp engine/source/assets/pak.cpp engine/source/core/vfs.cpp)
target_include_directories(xtcook PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/engine/source)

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
    add_executable(${test_name} engine/tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE rhi_backends minimal_renderer)
    add_test(NAME ${test_name} COMMAND ${test_name} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()

foreach(plat_test_name
    test_vulkan_backend
    test_window_platform
    test_m18_interactive_debug_ui)
    add_executable(${plat_test_name} engine/tests/${plat_test_name}.cpp)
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
    add_executable(${eng_test_name} engine/tests/${eng_test_name}.cpp)
    target_link_libraries(${eng_test_name} PRIVATE xtengine)
    add_test(NAME ${eng_test_name} COMMAND ${eng_test_name} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()
target_compile_definitions(test_e7_reflect_hotreload PRIVATE XTENGINE_CXX="${CMAKE_CXX_COMPILER}")
add_dependencies(test_e7_reflect_hotreload harbor_gameplay)
add_dependencies(test_e8_playable_demo harbor_gameplay)
add_dependencies(test_e15_pak_streaming_savegame xtcook)
add_dependencies(sunset_harbor harbor_gameplay)
