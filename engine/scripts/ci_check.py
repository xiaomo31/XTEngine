#!/usr/bin/env python3
"""
T-01 / C-01 / C-02 / C-19 / ENG-C-01 CI 契约扫描脚本：
检查统一收口至 engine/source/ 后的四层单向依赖约束、零原生图形/窗口类型泄漏、
零受控泄漏接口滥用以及零帧内 WaitIdle：
  Layer 1: engine/source/rhi/ (core, backends, platform)
  Layer 2: engine/source/renderer/
  Layer 3: engine/source/{core,ecs,assets,physics,animation,audio,script,vfx,terrain,ai,ui,editor,streaming,gameplay,net,runtime}/
"""
import os
import re
import sys

NATIVE_BANNED_PATTERNS = [
    (r"\bVk[A-Z]\w*", "Vulkan native type"),
    (r"\bID3D12\w*", "D3D12 native type"),
    (r"\bMTL[A-Z]\w*", "Metal native type"),
    (r'#include\s*["<](?:(?:engine/source/|engine/)?third_party/)?vulkan', "Vulkan header include"),
    (r"#include\s*<d3d12", "D3D12 header include"),
    (r"#include\s*<Metal", "Metal header include"),
]

CONTROLLED_LEAK_PATTERNS = [
    (r"\bGetNativeHandle\b", "Controlled leak GetNativeHandle"),
    (r"\bQueryExtension\b", "Controlled leak QueryExtension"),
    (r"\bWrapNativeTexture\b", "Controlled leak WrapNativeTexture"),
]

WAITIDLE_BANNED_PATTERNS = [
    (r"\bWaitIdle\b", "WaitIdle forbidden in renderer/engine general code (C-19 / ENG-C-01)"),
]

WINDOW_BANNED_PATTERNS = [
    (r"\bGLFW\w*", "GLFW native window type forbidden in engine runtime (ENG-C-01)"),
    (r"\bSDL_\w*", "SDL native window type forbidden in engine runtime (ENG-C-01)"),
    (r"#include\s*<GLFW/", "GLFW header include forbidden in engine runtime (ENG-C-01)"),
    (r"#include\s*<SDL", "SDL header include forbidden in engine runtime (ENG-C-01)"),
]

UPPER_ENGINE_SUBDIRS = (
    "core",
    "ecs",
    "assets",
    "physics",
    "animation",
    "audio",
    "script",
    "vfx",
    "terrain",
    "ai",
    "ui",
    "editor",
    "streaming",
    "gameplay",
    "net",
    "runtime",
)

UPPER_ENGINE_INCLUDE_RE = (
    r'#include\s*["<](?:engine/(?:source/)?)?(?:' + "|".join(UPPER_ENGINE_SUBDIRS) + r")/"
)

RHI_REVERSE_DEP_PATTERNS = [
    (r'#include\s*["<](?:engine/(?:source/)?)?renderer/',
     "Reverse dependency from rhi to renderer forbidden"),
    (UPPER_ENGINE_INCLUDE_RE, "Reverse dependency from rhi to upper engine runtime forbidden (ENG-C-01)"),
]

RENDERER_REVERSE_DEP_PATTERNS = [
    (r'#include\s*["<](?:engine/(?:source/)?)?rhi/(?:backends|platform)/',
     "renderer must depend only on rhi/core, not backends/platform"),
    (UPPER_ENGINE_INCLUDE_RE, "Reverse dependency from renderer to upper engine runtime forbidden (ENG-C-01)"),
]

UPPER_ENGINE_BACKEND_LEAK_PATTERNS = [
    (r'#include\s*["<](?:engine/(?:source/)?)?rhi/backends/',
     "Upper engine runtime must depend only on rhi/core & rhi/platform, not concrete RHI backends"),
]

GAME_LAYER_REVERSE_DEP_PATTERNS = [
    (r'#include\s*["<]games/', "Reverse dependency from engine/ to games/ forbidden (ENG-C-01)"),
    (r'#include\s*["<]examples/', "Reverse dependency from engine/ to examples/ forbidden (ENG-C-01)"),
]

POSIX_SOCKET_HEADER_LEAK_PATTERNS = [
    (r"#include\s*<sys/socket\.h>", "POSIX socket header must stay isolated inside engine/source/net/udp_transport.cpp"),
    (r"#include\s*<netinet/", "POSIX netinet header must stay isolated inside engine/source/net/udp_transport.cpp"),
    (r"#include\s*<arpa/inet\.h>", "POSIX arpa/inet header must stay isolated inside engine/source/net/udp_transport.cpp"),
]

ANDROID_NATIVE_HEADER_LEAK_PATTERNS = [
    (r"#include\s*<android/", "Android NDK header must stay isolated inside engine/source/runtime/entry/android_main.cpp"),
]


def scan_dir(root_dir, patterns, exclude_for_patterns=None):
    violations = []
    if not os.path.isdir(root_dir):
        return violations
    exclude_for_patterns = exclude_for_patterns or {}
    for dirpath, _, filenames in os.walk(root_dir):
        for fname in filenames:
            if not fname.endswith((".h", ".hpp", ".cpp", ".cc")):
                continue
            fpath = os.path.join(dirpath, fname)
            rel_path = os.path.relpath(fpath, root_dir).replace(os.sep, "/")
            with open(fpath, "r", encoding="utf-8") as f:
                for lineno, line in enumerate(f, start=1):
                    stripped = line.strip()
                    if stripped.startswith("//") or stripped.startswith("*"):
                        continue
                    for pat, desc in patterns:
                        if rel_path in exclude_for_patterns.get(pat, set()):
                            continue
                        if re.search(pat, line):
                            violations.append(f"{fpath}:{lineno}: [{desc}] {stripped}")
    return violations


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    engine_source = os.path.join(repo_root, "engine", "source")
    violations = []

    # 1. engine/source/rhi/core: 零原生图形类型、禁止受控泄漏滥用（除 device.h 虚接口声明）
    core_excludes = {pat: {"device.h"} for pat, _ in CONTROLLED_LEAK_PATTERNS}
    violations.extend(
        scan_dir(
            os.path.join(engine_source, "rhi", "core"),
            NATIVE_BANNED_PATTERNS + CONTROLLED_LEAK_PATTERNS,
            exclude_for_patterns=core_excludes,
        )
    )

    # 2. engine/source/rhi: 严禁反向依赖 renderer、上层 engine 或 games/examples (ENG-C-01)
    violations.extend(
        scan_dir(
            os.path.join(engine_source, "rhi"),
            RHI_REVERSE_DEP_PATTERNS + GAME_LAYER_REVERSE_DEP_PATTERNS,
        )
    )

    # 3. engine/source/renderer: 零原生类型、零受控泄漏、零 WaitIdle、仅依赖 rhi/core
    violations.extend(
        scan_dir(
            os.path.join(engine_source, "renderer"),
            NATIVE_BANNED_PATTERNS
            + CONTROLLED_LEAK_PATTERNS
            + WAITIDLE_BANNED_PATTERNS
            + RENDERER_REVERSE_DEP_PATTERNS
            + GAME_LAYER_REVERSE_DEP_PATTERNS,
        )
    )

    # 4. 上层 engine 运行时子模块: 零原生图形/窗口类型、零受控泄漏、零 WaitIdle、禁止直连 RHI 后端或 games/
    for sub in UPPER_ENGINE_SUBDIRS:
        sub_excludes = {}
        if sub == "net":
            for pat, _ in POSIX_SOCKET_HEADER_LEAK_PATTERNS:
                sub_excludes[pat] = {"udp_transport.cpp"}
        elif sub == "runtime":
            for pat, _ in ANDROID_NATIVE_HEADER_LEAK_PATTERNS:
                sub_excludes[pat] = {"entry/android_main.cpp"}
        violations.extend(
            scan_dir(
                os.path.join(engine_source, sub),
                NATIVE_BANNED_PATTERNS
                + WINDOW_BANNED_PATTERNS
                + CONTROLLED_LEAK_PATTERNS
                + WAITIDLE_BANNED_PATTERNS
                + UPPER_ENGINE_BACKEND_LEAK_PATTERNS
                + POSIX_SOCKET_HEADER_LEAK_PATTERNS
                + ANDROID_NATIVE_HEADER_LEAK_PATTERNS
                + GAME_LAYER_REVERSE_DEP_PATTERNS,
                exclude_for_patterns=sub_excludes,
            )
        )

    if violations:
        print("CI CONTRACT CHECK FAILED (T-01 / ENG-C-01):")
        for v in violations:
            print("  " + v)
        return 1
    print("CI CONTRACT CHECK PASSED (T-01 / ENG-C-01): 0 native leaks, 0 reverse deps, 0 WaitIdle violations.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
