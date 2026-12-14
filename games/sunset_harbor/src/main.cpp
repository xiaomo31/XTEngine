#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

#include "games/sunset_harbor/src/harbor_game.h"

using namespace engine::runtime;
using sunset_harbor::HarborGame;

int main(int argc, char** argv) {
    EngineAppConfig cfg{};
    cfg.title = "XTEngine — Sunset Harbor";
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.headlessMaxFrames = 10u;
    cfg.dynamicEntityCapacity = 256u;
    cfg.enableEditor = true;
    cfg.startInPlayMode = true;
    cfg.assetsMountRoot = ".";
    cfg.gameContentRoot = "games/sunset_harbor/content";
    cfg.gameplayModulePath = "build/libharbor_gameplay.so";

    HarborGame game;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--width" && i + 1 < argc) {
            cfg.width = static_cast<uint32_t>(std::max(128, std::atoi(argv[++i])));
        } else if (arg == "--height" && i + 1 < argc) {
            cfg.height = static_cast<uint32_t>(std::max(128, std::atoi(argv[++i])));
        } else if (arg == "--frames" && i + 1 < argc) {
            cfg.maxFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--no-ui") {
            cfg.showUiByDefault = false;
        } else if (arg == "--no-editor") {
            cfg.enableEditor = false;
        } else if (arg == "--edit") {
            cfg.startInPlayMode = false;
            game.playerControlCam = false;
        } else if (arg == "--script" && i + 1 < argc) {
            cfg.gameplayModulePath = argv[++i];
        } else if (arg == "--no-script") {
            cfg.gameplayModulePath.clear();
        } else if (arg == "--play") {
            cfg.startInPlayMode = true;
        } else if (arg == "--orbit") {
            game.orbitCamera = true;
            game.startOrbitRequested = true;
            game.playerControlCam = false;
        } else if (arg == "--no-orbit") {
            game.orbitCamera = false;
        } else if (arg == "--load-scene" && i + 1 < argc) {
            game.initialLoadScenePath = argv[++i];
        } else if (arg == "--save-scene" && i + 1 < argc) {
            game.dumpScenePath = argv[++i];
        } else if (arg == "--pak" && i + 1 < argc) {
            cfg.autoMountPakPath = argv[++i];
        } else if (arg == "--content" && i + 1 < argc) {
            cfg.gameContentRoot = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout
                << "Usage: sunset_harbor [--width W] [--height H] [--frames N] [--play|--edit] "
                   "[--orbit] [--script <so>] [--no-script] [--no-editor] [--no-ui] "
                   "[--pak <archive.xtpak>] [--content <dir>] [--load-scene <path>] "
                   "[--save-scene <path>]\n"
                   "Play Controls: WASD+Shift+Space=Walk/Jump/Swim, E=Board/Sail Boat, "
                   "T=Day-Night Cycle, N=Weather Preset, B=Drop Crate, R=Wave Mask, "
                   "M=Mute Audio, H=Hot-Reload .so, P=Toggle 3D Scene Editor (PIE), "
                   "C=3rd/Free Cam, O=Orbit, Tab=UI, Esc=Quit\n";
            return 0;
        }
    }

    return game.Run(cfg);
}
