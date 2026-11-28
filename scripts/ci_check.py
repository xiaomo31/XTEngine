#!/usr/bin/env python3
"""
T-01 / C-01 / C-02 / C-19 CI 契约扫描脚本：
检查 renderer/ 与 include/rhi/core/ 中是否出现禁止的原生类型、受控泄漏接口或帧内 WaitIdle。
"""
import os
import re
import sys

BANNED_PATTERNS = [
    (r"\bVk[A-Z]\w*", "Vulkan native type"),
    (r"\bID3D12\w*", "D3D12 native type"),
    (r"\bMTL[A-Z]\w*", "Metal native type"),
    (r"\bGetNativeHandle\b", "Controlled leak GetNativeHandle"),
    (r"\bQueryExtension\b", "Controlled leak QueryExtension"),
    (r"\bWrapNativeTexture\b", "Controlled leak WrapNativeTexture"),
    (r"#include\s*<vulkan", "Vulkan header include"),
    (r"#include\s*<d3d12", "D3D12 header include"),
    (r"#include\s*<Metal", "Metal header include"),
]

RENDERER_EXTRA_BANNED = [
    (r"\bWaitIdle\b", "WaitIdle forbidden in renderer general code (C-19)"),
]


def scan_dir(root_dir, patterns):
    violations = []
    if not os.path.isdir(root_dir):
        return violations
    for dirpath, _, filenames in os.walk(root_dir):
        for fname in filenames:
            if not fname.endswith((".h", ".hpp", ".cpp", ".cc")):
                continue
            fpath = os.path.join(dirpath, fname)
            with open(fpath, "r", encoding="utf-8") as f:
                for lineno, line in enumerate(f, start=1):
                    # 忽略纯注释行
                    stripped = line.strip()
                    if stripped.startswith("//") or stripped.startswith("*"):
                        continue
                    for pat, desc in patterns:
                        if re.search(pat, line):
                            violations.append(f"{fpath}:{lineno}: [{desc}] {stripped}")
    return violations


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    violations = []
    violations.extend(scan_dir(os.path.join(repo_root, "rhi", "core"), BANNED_PATTERNS))
    violations.extend(
        scan_dir(os.path.join(repo_root, "renderer"), BANNED_PATTERNS + RENDERER_EXTRA_BANNED)
    )

    if violations:
        print("CI CONTRACT CHECK FAILED (T-01):")
        for v in violations:
            print("  " + v)
        return 1
    print("CI CONTRACT CHECK PASSED (T-01): 0 native leaks, 0 WaitIdle violations.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
