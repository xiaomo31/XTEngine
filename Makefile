CXX ?= g++
GAME ?= sunset_harbor
CXXFLAGS ?= -std=c++20 -Wall -Wextra -Wno-missing-field-initializers -O2 -pthread -I. -Iengine/third_party
LDFLAGS ?= -ldl -pthread

ifeq ($(USE_GLFW),1)
CXXFLAGS += -DRHI_USE_GLFW=1
LDFLAGS += -lglfw
else ifeq ($(USE_SDL2),1)
CXXFLAGS += -DRHI_USE_SDL2=1
LDFLAGS += -lSDL2
else
CXXFLAGS += -DRHI_FORCE_HEADLESS=1
endif

CORE_SRCS := \
	engine/rhi/core/format_info.cpp \
	engine/rhi/core/caps_validator.cpp \
	engine/rhi/core/command_context.cpp \
	engine/rhi/core/descriptor_cache.cpp \
	engine/rhi/core/resource_pool.cpp \
	engine/rhi/backends/device_factory.cpp

NULL_SRCS := \
	engine/rhi/backends/null/null_device.cpp \
	engine/rhi/backends/null/null_queue.cpp \
	engine/rhi/backends/null/null_command_list.cpp \
	engine/rhi/backends/null/null_transfer.cpp \
	engine/rhi/backends/null/null_pipeline.cpp \
	engine/rhi/backends/null/null_bindless_transient.cpp \
	engine/rhi/backends/null/null_raytracing.cpp \
	engine/rhi/backends/null/null_swapchain.cpp

VULKAN_SRCS := \
	engine/rhi/backends/vulkan/vk_loader.cpp \
	engine/rhi/backends/vulkan/vk_convert.cpp \
	engine/rhi/backends/vulkan/vk_device.cpp \
	engine/rhi/backends/vulkan/vk_pipeline.cpp \
	engine/rhi/backends/vulkan/vk_bindless_rt.cpp \
	engine/rhi/backends/vulkan/vk_queue_cmd.cpp \
	engine/rhi/backends/vulkan/vk_swapchain.cpp

PLATFORM_SRCS := \
	engine/rhi/platform/vulkan_wsi.cpp \
	engine/rhi/platform/window_host.cpp \
	engine/rhi/platform/android_window_host.cpp \
	engine/rhi/platform/display_manager.cpp \
	engine/rhi/platform/input_system.cpp \
	engine/rhi/platform/text_clipboard.cpp \
	engine/rhi/platform/power_present.cpp

RENDERER_SRCS := \
	engine/renderer/minimal_renderer.cpp \
	engine/renderer/scene_renderer.cpp \
	engine/renderer/scene_preset.cpp \
	engine/renderer/ui/debug_ui.cpp \
	engine/renderer/assets/meshlet_builder.cpp \
	engine/renderer/assets/gltf_loader.cpp \
	engine/renderer/assets/hdr_loader.cpp \
	engine/renderer/assets/ktx2_loader.cpp \
	engine/renderer/graph/gpu_profiler.cpp \
	engine/renderer/graph/render_graph.cpp \
	engine/renderer/passes/gpu_driven_culler.cpp \
	engine/renderer/passes/hiz_pyramid_pass.cpp \
	engine/renderer/passes/gtao_pass.cpp \
	engine/renderer/passes/csm_shadow_pass.cpp \
	engine/renderer/passes/local_shadow_pass.cpp \
	engine/renderer/passes/clustered_light_pass.cpp \
	engine/renderer/passes/ssr_pass.cpp \
	engine/renderer/passes/ibl_baker.cpp \
	engine/renderer/passes/atmosphere_pass.cpp \
	engine/renderer/passes/ocean_pass.cpp \
	engine/renderer/passes/particle_pass.cpp \
	engine/renderer/passes/terrain_foliage_pass.cpp \
	engine/renderer/passes/water_wake_pass.cpp \
	engine/renderer/passes/eco_prop_pass.cpp \
	engine/renderer/passes/decal_pass.cpp \
	engine/renderer/passes/skybox_pass.cpp \
	engine/renderer/passes/skinning_pass.cpp \
	engine/renderer/passes/velocity_pass.cpp \
	engine/renderer/passes/visbuffer_pass.cpp \
	engine/renderer/passes/volumetric_fog_pass.cpp \
	engine/renderer/passes/gi_pass.cpp \
	engine/renderer/passes/restir_di_pass.cpp \
	engine/renderer/passes/cinematic_post_pass.cpp \
	engine/renderer/passes/post_process_pass.cpp \
	engine/renderer/passes/meshlet_pass.cpp \
	engine/renderer/passes/debug_hud_pass.cpp \
	engine/renderer/scene/fps_camera.cpp \
	engine/renderer/scene/gltf_animator.cpp

ENGINE_SRCS := \
	engine/core/job_system.cpp \
	engine/core/vfs.cpp \
	engine/core/reflect.cpp \
	engine/assets/file_watcher.cpp \
	engine/assets/asset_manager.cpp \
	engine/assets/prefab.cpp \
	engine/assets/pak.cpp \
	engine/ecs/world.cpp \
	engine/ecs/render_scene_bridge.cpp \
	engine/physics/dynamic_bvh.cpp \
	engine/physics/ocean_height_field.cpp \
	engine/physics/narrow_phase.cpp \
	engine/physics/joints.cpp \
	engine/physics/cloth_solver.cpp \
	engine/physics/physics_world.cpp \
	engine/animation/pose.cpp \
	engine/animation/blend_tree.cpp \
	engine/animation/ik_solver.cpp \
	engine/animation/procedural_humanoid.cpp \
	engine/animation/animation_system.cpp \
	engine/audio/wav_codec.cpp \
	engine/audio/audio_mixer.cpp \
	engine/audio/audio_engine.cpp \
	engine/audio/backends/null_audio_backend.cpp \
	engine/audio/backends/aaudio_backend.cpp \
	engine/audio/backends/alsa_backend.cpp \
	engine/script/hot_reload_manager.cpp \
	engine/script/xtscript_vm.cpp \
	engine/gameplay/quest_system.cpp \
	engine/gameplay/dialogue_system.cpp \
	engine/vfx/particle_system.cpp \
	engine/terrain/terrain_system.cpp \
	engine/ai/nav_world.cpp \
	engine/ai/behavior_tree.cpp \
	engine/ai/boids_system.cpp \
	engine/ai/ai_system.cpp \
	engine/ui/ttf_sdf_font.cpp \
	engine/ui/flex_ui.cpp \
	engine/editor/undo_stack.cpp \
	engine/editor/gizmo_3d.cpp \
	engine/editor/editor_context.cpp \
	engine/streaming/world_partition.cpp \
	engine/streaming/save_game.cpp \
	engine/net/udp_transport.cpp \
	engine/net/loopback_transport.cpp \
	engine/net/reliability.cpp \
	engine/net/replication.cpp \
	engine/runtime/mobile_polish.cpp \
	engine/runtime/engine_app.cpp

LIB_SRCS := $(CORE_SRCS) $(NULL_SRCS) $(VULKAN_SRCS) $(PLATFORM_SRCS) $(RENDERER_SRCS)
LIB_OBJS := $(patsubst %.cpp,build/%.o,$(LIB_SRCS))
ENGINE_OBJS := $(patsubst %.cpp,build/%.o,$(ENGINE_SRCS))
LIB_DEPS := $(LIB_OBJS:.o=.d) $(ENGINE_OBJS:.o=.d)

TEST_BINS := \
	build/test_m1_core_device \
	build/test_m2_m3_barriers_transfer \
	build/test_m4_m7_pipeline_query_lost \
	build/test_m8_m9_bindless_transient_rt \
	build/test_vulkan_backend \
	build/test_graphics_architecture \
	build/test_window_platform \
	build/test_scene_renderer \
	build/test_asset_pipeline \
	build/test_hiz_occlusion_culling \
	build/test_lighting_postprocess \
	build/test_m10_photoreal_quality \
	build/test_m11_profiler_debug_views \
	build/test_m12_ssr_csm_clustered \
	build/test_m13_animation_skinning \
	build/test_m14_volumetric_motion_vectors \
	build/test_m15_gi_clearcoat_transmission \
	build/test_m16_cinematic_postprocess \
	build/test_m17_hybrid_rt_reflections_local_shadows \
	build/test_m18_interactive_debug_ui \
	build/test_m19_svgf_advanced_materials \
	build/test_m20_ktx2_lod_stress \
	build/test_m21_visibility_buffer \
	build/test_m22_atmosphere_clouds \
	build/test_m23_fft_ocean \
	build/test_e1_engine_core_ecs \
	build/test_e1_render_scene_bridge \
	build/test_e2_async_asset_streaming \
	build/test_e3_editor_gizmo_pie \
	build/test_e4_physics_buoyancy \
	build/test_e5_animation_fsm_ik \
	build/test_e6_spatial_audio \
	build/test_e7_reflect_hotreload \
	build/test_e8_playable_demo \
	build/test_e9_gpu_particles \
	build/test_e10_terrain_foliage \
	build/test_e11_navmesh_ai_boids \
	build/test_e12_sdf_ui_prefab \
	build/test_e13_mobile_polish \
	build/test_e14_wake_ecology_decals \
	build/test_e15_pak_streaming_savegame \
	build/test_e16_xtscript_quest_dialogue \
	build/test_e17_joints_xpbd_cloth \
	build/test_e18_restir_lan_replication

.PHONY: all shaders android-apk package package-android package-linux test ci clean distclean

all: $(TEST_BINS) build/libharbor_gameplay.so build/xtcook build/window_app build/sunset_harbor

shaders:
	python3 scripts/compile_shaders.py

android-apk: package-android

package-android:
	bash scripts/package_android.sh --game $(GAME)

package-linux:
	USE_GLFW=$(USE_GLFW) USE_SDL2=$(USE_SDL2) bash scripts/package_linux.sh --game $(GAME)

package:
	USE_GLFW=$(USE_GLFW) USE_SDL2=$(USE_SDL2) bash scripts/package.sh --game $(GAME) --platform all

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

build/librhi.a: $(LIB_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

build/libxtengine.a: $(ENGINE_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

build/libharbor_gameplay.so: games/sunset_harbor/modules/harbor_gameplay.cpp engine/script/gameplay_abi.h
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -shared -fPIC -Wall -Wextra -O2 -I. $< -o $@

build/test_e7_reflect_hotreload: tests/test_e7_reflect_hotreload.cpp build/libxtengine.a build/librhi.a build/libharbor_gameplay.so
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DXTENGINE_CXX="\"$(CXX)\"" $< build/libxtengine.a build/librhi.a $(LDFLAGS) -o $@

build/test_e8_playable_demo: tests/test_e8_playable_demo.cpp build/libxtengine.a build/librhi.a build/libharbor_gameplay.so
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< build/libxtengine.a build/librhi.a $(LDFLAGS) -o $@

build/test_e15_pak_streaming_savegame: tests/test_e15_pak_streaming_savegame.cpp build/libxtengine.a build/librhi.a build/xtcook
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< build/libxtengine.a build/librhi.a $(LDFLAGS) -o $@

build/xtcook: tools/xtcook_main.cpp build/engine/assets/pak.o build/engine/core/vfs.o
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ $(LDFLAGS) -o $@

build/test_e%: tests/test_e%.cpp build/libxtengine.a build/librhi.a
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< build/libxtengine.a build/librhi.a $(LDFLAGS) -o $@

build/test_%: tests/test_%.cpp build/librhi.a
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< build/librhi.a $(LDFLAGS) -o $@

build/window_app: examples/window_app/main.cpp build/librhi.a
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< build/librhi.a $(LDFLAGS) -o $@

SUNSET_HARBOR_SRCS := \
	games/sunset_harbor/src/harbor_game_world.cpp \
	games/sunset_harbor/src/harbor_game_update.cpp \
	games/sunset_harbor/src/harbor_game_ui.cpp \
	games/sunset_harbor/src/game_entry.cpp \
	engine/runtime/entry/desktop_main.cpp
SUNSET_HARBOR_OBJS := $(patsubst %.cpp,build/%.o,$(SUNSET_HARBOR_SRCS))

build/sunset_harbor: $(SUNSET_HARBOR_OBJS) build/libxtengine.a build/librhi.a build/libharbor_gameplay.so
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SUNSET_HARBOR_OBJS) build/libxtengine.a build/librhi.a $(LDFLAGS) -o $@

-include $(LIB_DEPS) $(SUNSET_HARBOR_OBJS:.o=.d)

test: all ci
	@for bin in $(TEST_BINS); do \
		echo "=== Running $$bin ==="; \
		./$$bin || exit 1; \
	done
	@echo "=== Running build/window_app ==="
	./build/window_app
	@echo "=== Running build/sunset_harbor ==="
	./build/sunset_harbor --frames 6
	@echo "ALL XTENGINE RHI, RENDERER, ECS & GAME TESTS PASSED!"

ci:
	python3 scripts/ci_check.py
	python3 scripts/compile_shaders.py --check

clean:
	rm -rf build

distclean:
	rm -rf build dist
