#!/usr/bin/env bash
set -euo pipefail

# Backward-compatible entry point forwarding to the multi-game Android packager.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec bash "$SCRIPT_DIR/package_android.sh" "$@"
