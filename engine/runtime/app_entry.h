#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/runtime/engine_app.h"

namespace engine::runtime {

// Game metadata used by platform-specific engine entrypoints (Linux desktop, Android
// NativeActivity, etc.) without introducing any reverse dependency from engine/ to games/.
struct GameDescriptor {
    std::string id = "xtengine_game";
    std::string title = "XTEngine";
    std::string androidTitle;
    std::string pakFileName = "game.xtpak";
    std::string gameplayModuleName;
    std::string defaultContentRoot;
    std::vector<std::string> fallbackAssetDirs = {"env", "models", "prefabs"};
};

// Factory and lifecycle hooks provided by a game target (e.g. games/<name>/src/game_entry.cpp).
struct GameEntryHooks {
    GameDescriptor descriptor;
    std::function<std::unique_ptr<EngineApp>()> createApp;
    // Optional game-specific defaults applied to EngineAppConfig across all platforms.
    std::function<void(EngineAppConfig&)> configureApp;
    // Optional desktop CLI flag parser for game-specific options. Return true if consumed
    // (the handler may advance `index` to consume argument values).
    std::function<bool(EngineApp&, EngineAppConfig&, int& index, int argc, char** argv)>
        handleCliArg;
    // Optional post-configuration hook invoked after CLI parsing (or Android config setup).
    std::function<void(EngineApp&, const EngineAppConfig&)> onAfterConfigure;
    // Optional extra usage lines appended to --help output on desktop.
    std::string cliHelpFooter;
};

// Implemented once per game binary / Android native library.
// Engine entrypoints (engine/runtime/entry/{desktop,android}_main.cpp) call this factory
// so games never write platform main() or ANativeActivity_onCreate boilerplate.
GameEntryHooks CreateGameEntry();

// Shared desktop runner called by engine/runtime/entry/desktop_main.cpp.
int RunDesktopGameEntry(int argc, char** argv);

}  // namespace engine::runtime
