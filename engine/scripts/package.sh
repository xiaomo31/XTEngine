#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
GAME="${GAME:-sunset_harbor}"
PLATFORM="all"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --game)
            GAME="$2"
            shift 2
            ;;
        --platform)
            PLATFORM="$2"
            shift 2
            ;;
        --help|-h)
            echo "Usage: $0 [--game <game_id>] [--platform all|linux|android]"
            echo "Packages game distributions into dist/<game>/<platform>/."
            exit 0
            ;;
        *)
            echo "[ERROR] Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

case "$PLATFORM" in
    linux)
        bash "$ROOT_DIR/engine/scripts/package_linux.sh" --game "$GAME"
        ;;
    android)
        bash "$ROOT_DIR/engine/scripts/package_android.sh" --game "$GAME"
        ;;
    all)
        bash "$ROOT_DIR/engine/scripts/package_linux.sh" --game "$GAME"
        bash "$ROOT_DIR/engine/scripts/package_android.sh" --game "$GAME"
        ;;
    *)
        echo "[ERROR] Unsupported platform '$PLATFORM' (expected: all, linux, android)" >&2
        exit 1
        ;;
esac

echo ""
echo "=== Packaged artifacts under dist/$GAME/ ==="
find "$ROOT_DIR/dist/$GAME" -maxdepth 3 -type f | sort | while read -r f; do
    printf "  %-64s %s\n" "${f#"$ROOT_DIR/"}" "$(du -h "$f" | cut -f1)"
done
