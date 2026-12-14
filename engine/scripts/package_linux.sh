#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

GAME="${GAME:-sunset_harbor}"
ARCH="${ARCH:-$(uname -m)}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --game)
            GAME="$2"
            shift 2
            ;;
        --arch)
            ARCH="$2"
            shift 2
            ;;
        --help|-h)
            echo "Usage: $0 [--game <game_id>] [--arch <arch>]"
            echo "Builds a standalone Linux green bundle + .tar.gz into dist/<game>/linux/."
            exit 0
            ;;
        *)
            echo "[ERROR] Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

PLATFORM_DIR="$ROOT_DIR/games/$GAME/platforms/linux"
CONFIG_FILE="$PLATFORM_DIR/config.sh"
if [[ ! -f "$CONFIG_FILE" ]]; then
    echo "[ERROR] Missing Linux platform config: $CONFIG_FILE" >&2
    exit 1
fi
# shellcheck source=/dev/null
source "$CONFIG_FILE"

BIN_NAME="${GAME_BIN_NAME:-$GAME}"
PAK_NAME="${GAME_PAK_NAME:-game.xtpak}"
DIST_DIR="$ROOT_DIR/dist/$GAME/linux"
BUNDLE_DIR="$DIST_DIR/$BIN_NAME"
ARCHIVE_NAME="${BIN_NAME}-linux-${ARCH}.tar.gz"
ARCHIVE_PATH="$DIST_DIR/$ARCHIVE_NAME"

MAKE_ARGS=("-j$JOBS")
if [[ -n "${USE_GLFW:-}" ]]; then
    MAKE_ARGS+=("USE_GLFW=$USE_GLFW")
fi
if [[ -n "${USE_SDL2:-}" ]]; then
    MAKE_ARGS+=("USE_SDL2=$USE_SDL2")
fi
if [[ -n "${CXX:-}" ]]; then
    MAKE_ARGS+=("CXX=$CXX")
fi

TARGETS=("build/xtcook" "${GAME_MAKE_TARGET:-build/$BIN_NAME}")
if [[ -n "${GAME_MODULE_TARGET:-}" ]]; then
    TARGETS+=("$GAME_MODULE_TARGET")
fi

echo "=== [1/4] Building Linux targets (${TARGETS[*]}) ==="
make "${MAKE_ARGS[@]}" "${TARGETS[@]}"

echo "=== [2/4] Cooking single-file $PAK_NAME via xtcook ==="
mkdir -p "$BUNDLE_DIR" "$DIST_DIR"
PAK_OUT="$BUNDLE_DIR/$PAK_NAME"
"$ROOT_DIR/build/xtcook" pack "$ROOT_DIR/$GAME_CONTENT_DIR" "$PAK_OUT" --add "$ROOT_DIR/engine/assets" ""
"$ROOT_DIR/build/xtcook" verify "$PAK_OUT"

echo "=== [3/4] Assembling standalone Linux bundle at $BUNDLE_DIR ==="
cp -f "$ROOT_DIR/${GAME_MAKE_TARGET:-build/$BIN_NAME}" "$BUNDLE_DIR/$BIN_NAME"
chmod +x "$BUNDLE_DIR/$BIN_NAME"

if [[ -n "${GAME_MODULE_SO:-}" && -n "${GAME_MODULE_TARGET:-}" ]]; then
    cp -f "$ROOT_DIR/$GAME_MODULE_TARGET" "$BUNDLE_DIR/$GAME_MODULE_SO"
fi

if [[ -f "$PLATFORM_DIR/run.sh" ]]; then
    cp -f "$PLATFORM_DIR/run.sh" "$BUNDLE_DIR/run.sh"
    chmod +x "$BUNDLE_DIR/run.sh"
fi

if [[ -n "${GAME_DESKTOP_FILE:-}" && -f "$PLATFORM_DIR/$GAME_DESKTOP_FILE" ]]; then
    cp -f "$PLATFORM_DIR/$GAME_DESKTOP_FILE" "$BUNDLE_DIR/$GAME_DESKTOP_FILE"
fi

echo "=== [4/4] Creating distributable archive & SHA256SUMS ==="
tar -C "$DIST_DIR" -czf "$ARCHIVE_PATH" "$BIN_NAME"
(cd "$DIST_DIR" && sha256sum "$ARCHIVE_NAME" > SHA256SUMS.txt)

echo ""
echo "Linux bundle ready:  $BUNDLE_DIR"
echo "Linux archive ready: $ARCHIVE_PATH ($(du -h "$ARCHIVE_PATH" | cut -f1))"
