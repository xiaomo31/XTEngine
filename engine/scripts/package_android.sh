#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

GAME="${GAME:-sunset_harbor}"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --game)
            GAME="$2"
            shift 2
            ;;
        --help|-h)
            echo "Usage: $0 [--game <game_id>]"
            echo "Builds a signed arm64-v8a Android APK into dist/<game>/android/."
            exit 0
            ;;
        *)
            echo "[ERROR] Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

PLATFORM_DIR="$ROOT_DIR/games/$GAME/platforms/android"
CONFIG_FILE="$PLATFORM_DIR/config.sh"
if [[ ! -f "$CONFIG_FILE" ]]; then
    echo "[ERROR] Missing Android platform config: $CONFIG_FILE" >&2
    exit 1
fi
# shellcheck source=/dev/null
source "$CONFIG_FILE"

MANIFEST_FILE="$PLATFORM_DIR/AndroidManifest.xml"
RES_DIR="$PLATFORM_DIR/res"
if [[ ! -f "$MANIFEST_FILE" || ! -d "$RES_DIR" ]]; then
    echo "[ERROR] Missing AndroidManifest.xml or res/ under: $PLATFORM_DIR" >&2
    exit 1
fi

CXX="${CXX:-clang++}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
BUILD_DIR="$ROOT_DIR/build/android/$GAME"
OBJ_DIR="$ROOT_DIR/build/android/obj"
LIB_DIR="$BUILD_DIR/lib/arm64-v8a"
DIST_DIR="$ROOT_DIR/dist/$GAME/android"
OUT_APK="$DIST_DIR/${GAME_APK_NAME:-XTEngine.apk}"
NATIVE_LIB_NAME="${GAME_NATIVE_LIB_NAME:-libxtengine_android.so}"
PAK_NAME="${GAME_PAK_NAME:-game.xtpak}"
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

mkdir -p "$OBJ_DIR" "$LIB_DIR" "$BUILD_DIR/res_flat" "$DIST_DIR"

echo "=== [1/6] Compiling XTEngine + $GAME C++20 native library (arm64-v8a, VK_KHR_android_surface) ==="

ENGINE_SRCS=(
    engine/source/rhi/core/format_info.cpp
    engine/source/rhi/core/caps_validator.cpp
    engine/source/rhi/core/command_context.cpp
    engine/source/rhi/core/descriptor_cache.cpp
    engine/source/rhi/core/resource_pool.cpp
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
    engine/source/rhi/platform/vulkan_wsi.cpp
    engine/source/rhi/platform/window_host.cpp
    engine/source/rhi/platform/android_window_host.cpp
    engine/source/rhi/platform/display_manager.cpp
    engine/source/rhi/platform/input_system.cpp
    engine/source/rhi/platform/text_clipboard.cpp
    engine/source/rhi/platform/power_present.cpp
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
    engine/source/runtime/entry/android_main.cpp
)

SRCS=("${ENGINE_SRCS[@]}" "${GAME_SRCS[@]}")

ANDROID_CXXFLAGS=(
    -std=c++20 -fPIC -O2 -Wall -Wextra -Wno-missing-field-initializers
    -MMD -MP
    -DRHI_USE_ANDROID_NATIVE=1
    -I"$ROOT_DIR"
    -I"$ROOT_DIR/engine/source"
    -I"$ROOT_DIR/engine/source/third_party"
)

OBJS=()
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

echo "=== [2/6] Linking $NATIVE_LIB_NAME & gameplay module (16KB ELF aligned) ==="
"$CXX" -shared -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 \
    "${OBJS[@]}" \
    -L/system/lib64 -landroid -llog -ldl -lm -pthread \
    -o "$LIB_DIR/$NATIVE_LIB_NAME"

STRIP_TARGETS=("$LIB_DIR/$NATIVE_LIB_NAME")
if [[ -n "${GAME_MODULE_SRC:-}" && -n "${GAME_MODULE_SO:-}" ]]; then
    "$CXX" -std=c++20 -shared -fPIC -O2 -Wall -Wextra \
        -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 \
        -I"$ROOT_DIR" -I"$ROOT_DIR/engine/source" \
        "$GAME_MODULE_SRC" \
        -lm \
        -o "$LIB_DIR/$GAME_MODULE_SO"
    STRIP_TARGETS+=("$LIB_DIR/$GAME_MODULE_SO")
fi

cp -f "$LIBCXX_SHARED" "$LIB_DIR/libc++_shared.so"

# Remove Termux-injected DT_RUNPATH/DT_RPATH from ELF64 .dynamic so Android linker uses pure app namespace
python3 - "${STRIP_TARGETS[@]}" <<'PY'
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
aapt2 compile --dir "$RES_DIR" -o "$BUILD_DIR/res_flat/res.zip"
aapt2 link \
    -I "$FRAMEWORK_RES" \
    --manifest "$MANIFEST_FILE" \
    --min-sdk-version 28 \
    --target-sdk-version 34 \
    -o "$BUILD_DIR/base.apk" \
    "$BUILD_DIR/res_flat/res.zip"

echo "=== [3.5/6] Cooking single-file assets/$PAK_NAME via xtcook (E15 zero-extraction) ==="
XTCOOK_BIN="$BUILD_DIR/xtcook_host"
"$CXX" -std=c++20 -O2 -Wall -Wextra -I"$ROOT_DIR" -I"$ROOT_DIR/engine/source" \
    engine/tools/xtcook_main.cpp engine/source/assets/pak.cpp engine/source/core/vfs.cpp \
    -o "$XTCOOK_BIN"
GAME_PAK="$BUILD_DIR/$PAK_NAME"
"$XTCOOK_BIN" pack "$ROOT_DIR/$GAME_CONTENT_DIR" "$GAME_PAK" --add "$ROOT_DIR/engine/assets" ""
"$XTCOOK_BIN" verify "$GAME_PAK"

echo "=== [4/6] Assembling aligned APK (4B resources.arsc, 16KB .so, single $PAK_NAME) ==="
python3 - "$BUILD_DIR/base.apk" "$GAME_PAK" "$PAK_NAME" "$BUILD_DIR/lib" "$BUILD_DIR/unsigned_aligned.apk" <<'PY'
import os
import struct
import sys
import zipfile
import zlib

base_apk, game_pak, pak_name, lib_root, out_apk = sys.argv[1:6]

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
                cur_offset = f.tell()
                header_end = cur_offset + 30 + len(name_bytes)
                pad = (align - (header_end % align)) % align if align > 1 else 0
                extra = b'\x00' * pad

            comp_size = len(payload)
            local_off = f.tell()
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
        f.write(struct.pack(
            '<IHHHHIIH',
            0x06054B50, 0, 0, len(cd_records), len(cd_records), cd_size, cd_offset, 0
        ))

entries = []
with zipfile.ZipFile(base_apk, 'r') as zf:
    for info in zf.infolist():
        data = zf.read(info.filename)
        if info.filename == 'resources.arsc':
            entries.append((info.filename, data, zipfile.ZIP_STORED, 4))
        else:
            entries.append((info.filename, data, zipfile.ZIP_DEFLATED, 1))

for root, _, files in sorted(os.walk(lib_root)):
    for fn in sorted(files):
        full = os.path.join(root, fn)
        rel = 'lib/' + os.path.relpath(full, lib_root).replace(os.sep, '/')
        with open(full, 'rb') as fp:
            entries.append((rel, fp.read(), zipfile.ZIP_STORED, 16384))

with open(game_pak, 'rb') as fp:
    entries.append((f'assets/{pak_name}', fp.read(), zipfile.ZIP_STORED, 4))

write_aligned_zip(out_apk, entries)
print(f'    Assembled {len(entries)} entries into {out_apk} ({os.path.getsize(out_apk) / 1024:.1f} KB)')
PY

echo "=== [5/6] Signing APK with apksigner (v1 + v2 + v3) ==="
KEYSTORE="$ROOT_DIR/build/android/debug.keystore"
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

echo "=== [6/6] Verifying signed APK & writing SHA256SUMS ==="
apksigner verify --verbose "$OUT_APK"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_APK")" > SHA256SUMS.txt)
echo ""
echo "Android package ready: $OUT_APK ($(du -h "$OUT_APK" | cut -f1))"
