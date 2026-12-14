#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

#include "examples/engine_demo/harbor_demo_app.h"

using namespace engine::runtime;
using xtengine_demo::XTEngineE1Demo;

int main(int argc, char** argv) {
    EngineAppConfig cfg{};
    cfg.title = "XTEngine E15 — Sunset Harbor Open-World Showcase";
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.headlessMaxFrames = 10u;
    cfg.dynamicEntityCapacity = 256u;
    cfg.enableEditor = true;
    cfg.startInPlayMode = true;
    cfg.gameplayModulePath = "build/libharbor_gameplay.so";

    XTEngineE1Demo demo;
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
            demo.playerControlCam = false;
        } else if (arg == "--script" && i + 1 < argc) {
            cfg.gameplayModulePath = argv[++i];
        } else if (arg == "--no-script") {
            cfg.gameplayModulePath.clear();
        } else if (arg == "--play") {
            cfg.startInPlayMode = true;
        } else if (arg == "--orbit") {
            demo.orbitCamera = true;
            demo.startOrbitRequested = true;
            demo.playerControlCam = false;
        } else if (arg == "--no-orbit") {
            demo.orbitCamera = false;
        } else if (arg == "--load-scene" && i + 1 < argc) {
            demo.initialLoadScenePath = argv[++i];
        } else if (arg == "--save-scene" && i + 1 < argc) {
            demo.dumpScenePath = argv[++i];
        } else if (arg == "--pak" && i + 1 < argc) {
            cfg.autoMountPakPath = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: engine_demo [--width W] [--height H] [--frames N] [--play|--edit] "
                         "[--orbit] [--script <so>] [--no-script] [--no-editor] [--no-ui] "
                         "[--pak <archive.xtpak>] [--load-scene <path>] [--save-scene <path>]\n"
                         "Play Controls: WASD+Shift+Space=Walk/Jump/Swim, E=Board/Sail Boat, "
                         "T=Day-Night Cycle, N=Weather Preset, B=Drop Crate, R=Wave Mask, "
                         "M=Mute Audio, H=Hot-Reload .so, P=Toggle 3D Scene Editor (PIE), "
                         "C=3rd/Free Cam, O=Orbit, Tab=UI, Esc=Quit\n";
            return 0;
        }
    }

    return demo.Run(cfg);
}
