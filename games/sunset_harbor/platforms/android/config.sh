# Sunset Harbor — Android (arm64-v8a) platform packaging configuration
GAME_ID="sunset_harbor"
GAME_DISPLAY_NAME="XTEngine Harbor"
GAME_VERSION="1.0.0"
GAME_APK_NAME="XTEngine.apk"
GAME_NATIVE_LIB_NAME="libxtengine_android.so"
GAME_PAK_NAME="harbor.xtpak"
GAME_CONTENT_DIR="games/sunset_harbor/content"
GAME_SRCS=(
    games/sunset_harbor/src/harbor_game_world.cpp
    games/sunset_harbor/src/harbor_game_update.cpp
    games/sunset_harbor/src/harbor_game_ui.cpp
    games/sunset_harbor/src/game_entry.cpp
)
GAME_MODULE_SRC="games/sunset_harbor/modules/harbor_gameplay.cpp"
GAME_MODULE_SO="libharbor_gameplay.so"
