#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

CXX="${CXX:-clang++}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
BUILD_DIR="$ROOT_DIR/build/android"
OBJ_DIR="$BUILD_DIR/obj"
LIB_DIR="$BUILD_DIR/lib/arm64-v8a"
OUT_APK="$ROOT_DIR/build/XTEngine.apk"
FRAMEWORK_RES="/system/framework/framework-res.apk"
PREFIX_DIR="${PREFIX:-/data/data/com.termux/files/usr}"
LIBCXX_SHARED="$PREFIX_DIR/lib/libc++_shared.so"

for tool in "$CXX" aapt2 apksigner keytool python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "[ERROR] Missing required tool: $tool" >&2
        echo "        In Termux, run: pkg install -y clang aapt2 apksigner openjdk-21 python" >&2
        exit 1
    fi
done

if [[ ! -f "$FRAMEWORK_RES" ]]; then
    echo "[ERROR] Missing Android framework resources: $FRAMEWORK_RES" >&2
    exit 1
fi
if [[ ! -f "$LIBCXX_SHARED" ]]; then
    echo "[ERROR] Missing libc++_shared.so at: $LIBCXX_SHARED" >&2
    exit 1
fi

mkdir -p "$OBJ_DIR" "$LIB_DIR" "$BUILD_DIR/res_flat"

echo "=== [1/6] Compiling XTEngine C++20 native library (arm64-v8a, VK_KHR_android_surface) ==="

SRCS=(
    engine/rhi/core/format_info.cpp
    engine/rhi/core/caps_validator.cpp
    engine/rhi/core/command_context.cpp
    engine/rhi/core/descriptor_cache.cpp
    engine/rhi/core/resource_pool.cpp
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
    engine/rhi/platform/vulkan_wsi.cpp
    engine/rhi/platform/window_host.cpp
    engine/rhi/platform/android_window_host.cpp
    engine/rhi/platform/display_manager.cpp
    engine/rhi/platform/input_system.cpp
    engine/rhi/platform/text_clipboard.cpp
    engine/rhi/platform/power_present.cpp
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
    games/sunset_harbor/src/harbor_game_world.cpp
    games/sunset_harbor/src/harbor_game_update.cpp
    games/sunset_harbor/src/harbor_game_ui.cpp
    android/jni/android_main.cpp
)

ANDROID_CXXFLAGS=(
    -std=c++20 -fPIC -O2 -Wall -Wextra -Wno-missing-field-initializers
    -MMD -MP
    -DRHI_USE_ANDROID_NATIVE=1
    -I"$ROOT_DIR"
    -I"$ROOT_DIR/engine/third_party"
)

# Compile changed translation units in parallel (tracks all included .h headers via .d depfiles)
OBJS=()
TO_BUILD=()
for src in "${SRCS[@]}"; do
    OBJS+=("$OBJ_DIR/${src%.cpp}.o")
done

mapfile -t TO_BUILD < <(python3 - "$OBJ_DIR" "${SRCS[@]}" <<'PY'
import os, sys

obj_dir = sys.argv[1]
srcs = sys.argv[2:]

def needs_rebuild(src):
    obj = os.path.join(obj_dir, os.path.splitext(src)[0] + ".o")
    dep = os.path.join(obj_dir, os.path.splitext(src)[0] + ".d")
    if not os.path.isfile(obj) or not os.path.isfile(dep):
        return True
    obj_mtime = os.path.getmtime(obj)
    if os.path.getmtime(src) > obj_mtime:
        return True
    try:
        text = open(dep, "r", encoding="utf-8").read().replace("\\\n", " ")
        first_rule = text.splitlines()[0] if text.splitlines() else ""
        if ":" not in first_rule:
            return True
        deps = first_rule.split(":", 1)[1].split()
        for d in deps:
            if not os.path.exists(d) or os.path.getmtime(d) > obj_mtime:
                return True
    except OSError:
        return True
    return False

for s in srcs:
    if needs_rebuild(s):
        print(s)
PY
)

if [[ ${#TO_BUILD[@]} -gt 0 ]]; then
    echo "    Compiling ${#TO_BUILD[@]} C++ translation units with $JOBS workers..."
    printf '%s\n' "${TO_BUILD[@]}" | xargs -P "$JOBS" -I{} bash -c '
        src="$1"
        obj="'"$OBJ_DIR"'/${src%.cpp}.o"
        mkdir -p "$(dirname "$obj")"
        "'"$CXX"'" '"${ANDROID_CXXFLAGS[*]}"' -MF "${obj%.o}.d" -c "$src" -o "$obj"
    ' _ {}
else
    echo "    All object files up to date."
fi

echo "=== [2/6] Linking libxtengine_android.so & libharbor_gameplay.so (16KB ELF aligned) ==="
"$CXX" -shared -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 \
    "${OBJS[@]}" \
    -L/system/lib64 -landroid -llog -ldl -lm -pthread \
    -o "$LIB_DIR/libxtengine_android.so"

"$CXX" -std=c++20 -shared -fPIC -O2 -Wall -Wextra \
    -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 \
    -I"$ROOT_DIR" \
    games/sunset_harbor/modules/harbor_gameplay.cpp \
    -lm \
    -o "$LIB_DIR/libharbor_gameplay.so"

cp -f "$LIBCXX_SHARED" "$LIB_DIR/libc++_shared.so"

# Remove Termux-injected DT_RUNPATH/DT_RPATH from ELF64 .dynamic so Android linker uses pure app namespace
python3 - "$LIB_DIR/libxtengine_android.so" "$LIB_DIR/libharbor_gameplay.so" <<'PY'
import struct, sys

for path in sys.argv[1:]:
    with open(path, 'r+b') as f:
        data = bytearray(f.read())
        assert data[:4] == b'\x7fELF' and data[4] == 2, f'Not ELF64: {path}'
        e_phoff = struct.unpack_from('<Q', data, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from('<HH', data, 54)
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type = struct.unpack_from('<I', data, off)[0]
            if p_type == 2:  # PT_DYNAMIC
                p_offset = struct.unpack_from('<Q', data, off + 8)[0]
                p_filesz = struct.unpack_from('<Q', data, off + 32)[0]
                count = p_filesz // 16
                kept = []
                for j in range(count):
                    tag, val = struct.unpack_from('<QQ', data, p_offset + j * 16)
                    if tag == 0:
                        break
                    if tag not in (15, 29):  # strip DT_RPATH (15) and DT_RUNPATH (29)
                        kept.append((tag, val))
                while len(kept) < count:
                    kept.append((0, 0))
                for j, (tag, val) in enumerate(kept):
                    struct.pack_into('<QQ', data, p_offset + j * 16, tag, val)
                break
        f.seek(0)
        f.write(data)
PY

echo "=== [3/6] Compiling Android resources & Manifest with aapt2 ==="
aapt2 compile --dir android/res -o "$BUILD_DIR/res_flat/res.zip"
aapt2 link \
    -I "$FRAMEWORK_RES" \
    --manifest android/AndroidManifest.xml \
    --min-sdk-version 28 \
    --target-sdk-version 34 \
    -o "$BUILD_DIR/base.apk" \
    "$BUILD_DIR/res_flat/res.zip"

echo "=== [3.5/6] Cooking single-file assets/harbor.xtpak via xtcook (E15 zero-extraction) ==="
XTCOOK_BIN="$BUILD_DIR/xtcook_host"
"$CXX" -std=c++20 -O2 -Wall -Wextra -I"$ROOT_DIR" \
    tools/xtcook_main.cpp engine/assets/pak.cpp engine/core/vfs.cpp \
    -o "$XTCOOK_BIN"
HARBOR_PAK="$BUILD_DIR/harbor.xtpak"
"$XTCOOK_BIN" pack "$ROOT_DIR/games/sunset_harbor/content" "$HARBOR_PAK" --add "$ROOT_DIR/assets" assets
"$XTCOOK_BIN" verify "$HARBOR_PAK"

echo "=== [4/6] Assembling aligned APK (4B resources.arsc, 16KB .so, single harbor.xtpak) ==="
python3 - "$BUILD_DIR/base.apk" "$HARBOR_PAK" "$BUILD_DIR/lib" "$BUILD_DIR/unsigned_aligned.apk" <<'PY'
import os
import struct
import sys
import zipfile
import zlib

base_apk, harbor_pak, lib_root, out_apk = sys.argv[1:5]

def write_aligned_zip(out_path, entries):
    """Write a ZIP archive where STORED entries have exact byte alignment on file payload offset."""
    cd_records = []
    with open(out_path, 'wb') as f:
        for arcname, data, compress_type, align in entries:
            name_bytes = arcname.encode('utf-8')
            crc = zlib.crc32(data) & 0xFFFFFFFF
            uncomp_size = len(data)
            if compress_type == zipfile.ZIP_DEFLATED:
                comp = zlib.compressobj(6, zlib.DEFLATED, -zlib.MAX_WBITS)
                payload = comp.compress(data) + comp.flush()
                extra = b''
            else:
                payload = data
                # Compute exact local header padding so payload starts on an `align`-byte boundary
                cur_offset = f.tell()
                header_end = cur_offset + 30 + len(name_bytes)
                pad = (align - (header_end % align)) % align if align > 1 else 0
                extra = b'\x00' * pad

            comp_size = len(payload)
            local_off = f.tell()
            # Local File Header (30 bytes + name + extra)
            f.write(struct.pack(
                '<IHHHHHIIIHH',
                0x04034B50, 20, 0, compress_type, 0, 0,
                crc, comp_size, uncomp_size, len(name_bytes), len(extra)
            ))
            f.write(name_bytes)
            f.write(extra)
            f.write(payload)

            cd_records.append((
                name_bytes, compress_type, crc, comp_size, uncomp_size, local_off
            ))

        cd_offset = f.tell()
        for name_bytes, compress_type, crc, comp_size, uncomp_size, local_off in cd_records:
            f.write(struct.pack(
                '<IHHHHHHIIIHHHHHII',
                0x02014B50, 20, 20, 0, compress_type, 0, 0,
                crc, comp_size, uncomp_size, len(name_bytes), 0, 0, 0, 0, 0, local_off
            ))
            f.write(name_bytes)
        cd_size = f.tell() - cd_offset
        # End of Central Directory (22 bytes)
        f.write(struct.pack(
            '<IHHHHIIH',
            0x06054B50, 0, 0, len(cd_records), len(cd_records), cd_size, cd_offset, 0
        ))

entries = []
# 1. Entries from aapt2 base.apk (resources.arsc MUST be STORED + 4-byte aligned for Android 11+!)
with zipfile.ZipFile(base_apk, 'r') as zf:
    for info in zf.infolist():
        data = zf.read(info.filename)
        if info.filename == 'resources.arsc':
            entries.append((info.filename, data, zipfile.ZIP_STORED, 4))
        else:
            entries.append((info.filename, data, zipfile.ZIP_DEFLATED, 1))

# 2. Native shared libraries: STORED uncompressed + 16384-byte aligned (Android 15/16/17 ready!)
for root, _, files in sorted(os.walk(lib_root)):
    for fn in sorted(files):
        full = os.path.join(root, fn)
        rel = 'lib/' + os.path.relpath(full, lib_root).replace(os.sep, '/')
        with open(full, 'rb') as fp:
            entries.append((rel, fp.read(), zipfile.ZIP_STORED, 16384))

# 3. Single-file E15 .xtpak binary archive (STORED + 4-byte aligned for zero-extraction direct AAsset read)
with open(harbor_pak, 'rb') as fp:
    entries.append(('assets/harbor.xtpak', fp.read(), zipfile.ZIP_STORED, 4))

write_aligned_zip(out_apk, entries)
print(f'    Assembled {len(entries)} entries into {out_apk} ({os.path.getsize(out_apk) / 1024:.1f} KB)')
PY

echo "=== [5/6] Signing APK with apksigner (v1 + v2 + v3) ==="
KEYSTORE="$BUILD_DIR/debug.keystore"
if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v \
        -keystore "$KEYSTORE" \
        -storepass android \
        -keypass android \
        -alias androiddebugkey \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=XTEngine Debug,O=XTEngine,C=CN" >/dev/null 2>&1
fi

apksigner sign \
    --ks "$KEYSTORE" \
    --ks-pass pass:android \
    --key-pass pass:android \
    --ks-key-alias androiddebugkey \
    --v1-signing-enabled true \
    --v2-signing-enabled true \
    --v3-signing-enabled true \
    --out "$OUT_APK" \
    "$BUILD_DIR/unsigned_aligned.apk"

echo "=== [6/6] Verifying signed APK & ELF dependencies ==="
apksigner verify --verbose "$OUT_APK"
echo ""
echo "APK ready: $OUT_APK ($(du -h "$OUT_APK" | cut -f1))"
