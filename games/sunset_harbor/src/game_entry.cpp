#include <memory>
#include <string>

#include "engine/runtime/app_entry.h"
#include "games/sunset_harbor/src/harbor_game.h"

namespace engine::runtime {

GameEntryHooks CreateGameEntry() {
    GameEntryHooks hooks{};
    hooks.descriptor.id = "sunset_harbor";
    hooks.descriptor.title = "XTEngine — Sunset Harbor";
    hooks.descriptor.androidTitle = "XTEngine E18 — Sunset Harbor (Android Native)";
    hooks.descriptor.pakFileName = "harbor.xtpak";
    hooks.descriptor.gameplayModuleName = "libharbor_gameplay.so";
    hooks.descriptor.defaultContentRoot = "games/sunset_harbor/content";
    hooks.descriptor.fallbackAssetDirs = {"env", "models", "prefabs"};

    hooks.createApp = []() -> std::unique_ptr<EngineApp> {
        return std::make_unique<sunset_harbor::HarborGame>();
    };

    hooks.configureApp = [](EngineAppConfig& cfg) {
        cfg.dynamicEntityCapacity = 256u;
        cfg.enableEditor = true;
        cfg.startInPlayMode = true;
        cfg.enablePhysics = true;
        cfg.enableOceanBuoyancyReadback = true;
        cfg.enableAudio = true;
    };

    hooks.handleCliArg = [](EngineApp& app, EngineAppConfig&, int& i, int argc,
                            char** argv) -> bool {
        auto& game = static_cast<sunset_harbor::HarborGame&>(app);
        const std::string arg = argv[i];
        if (arg == "--orbit") {
            game.orbitCamera = true;
            game.startOrbitRequested = true;
            game.playerControlCam = false;
            return true;
        }
        if (arg == "--no-orbit") {
            game.orbitCamera = false;
            return true;
        }
        if (arg == "--load-scene" && i + 1 < argc) {
            game.initialLoadScenePath = argv[++i];
            return true;
        }
        if (arg == "--save-scene" && i + 1 < argc) {
            game.dumpScenePath = argv[++i];
            return true;
        }
        return false;
    };

    hooks.onAfterConfigure = [](EngineApp& app, const EngineAppConfig& cfg) {
        auto& game = static_cast<sunset_harbor::HarborGame&>(app);
        if (!cfg.startInPlayMode) {
            game.playerControlCam = false;
        }
    };

    hooks.cliHelpFooter =
        "Game Flags: [--orbit|--no-orbit] [--load-scene <path>] [--save-scene <path>]\n"
        "Play Controls: WASD+Shift+Space=Walk/Jump/Swim, E=Board/Sail Boat, "
        "T=Day-Night Cycle, N=Weather Preset, B=Drop Crate, R=Wave Mask, "
        "M=Mute Audio, H=Hot-Reload .so, P=Toggle 3D Scene Editor (PIE), "
        "C=3rd/Free Cam, O=Orbit, Tab=UI, Esc=Quit\n";

    return hooks;
}

}  // namespace engine::runtime
