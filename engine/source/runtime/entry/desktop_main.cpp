#include "runtime/app_entry.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace engine::runtime {

namespace {

std::filesystem::path ResolveExecutableDir(const char* argv0) {
    std::error_code ec;
#if defined(__linux__) || defined(__ANDROID__)
    const auto procExe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !procExe.empty() && procExe.has_parent_path()) {
        return procExe.parent_path();
    }
    ec.clear();
#endif
    if (argv0 && argv0[0] != '\0') {
        const auto absExe = std::filesystem::weakly_canonical(std::filesystem::path(argv0), ec);
        if (!ec && absExe.has_parent_path()) {
            return absExe.parent_path();
        }
    }
    return std::filesystem::current_path(ec);
}

bool FileExists(const std::filesystem::path& path) {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec) && !ec;
}

bool DirExists(const std::filesystem::path& path) {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_directory(path, ec) && !ec;
}

void PrintDesktopUsage(const GameEntryHooks& hooks) {
    const std::string& binName =
        hooks.descriptor.id.empty() ? std::string("xtengine_game") : hooks.descriptor.id;
    std::cout << "Usage: " << binName
              << " [--width W] [--height H] [--frames N] [--play|--edit]"
                 " [--script <so>] [--no-script] [--no-editor] [--no-ui]"
                 " [--pak <archive.xtpak>] [--content <dir>]\n";
    if (!hooks.cliHelpFooter.empty()) {
        std::cout << hooks.cliHelpFooter;
        if (hooks.cliHelpFooter.back() != '\n') {
            std::cout << '\n';
        }
    }
}

}  // namespace

int RunDesktopGameEntry(int argc, char** argv) {
    GameEntryHooks hooks = CreateGameEntry();
    if (!hooks.createApp) {
        std::cerr << "[XTEngine] CreateGameEntry() did not provide a createApp factory.\n";
        return 1;
    }

    const GameDescriptor& desc = hooks.descriptor;
    const std::filesystem::path exeDir = ResolveExecutableDir((argc > 0 && argv) ? argv[0] : "");

    EngineAppConfig cfg{};
    cfg.title = desc.title.empty() ? std::string("XTEngine") : desc.title;
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.headlessMaxFrames = 10u;
    cfg.dynamicEntityCapacity = 256u;
    cfg.enableEditor = true;
    cfg.startInPlayMode = true;
    cfg.assetsMountRoot = "engine/assets";
    cfg.gameContentRoot = desc.defaultContentRoot;

    // Detect standalone packaged bundle layout (e.g. dist/<game>/linux/<game>/):
    // if <pakFileName> sits beside the executable, auto-mount it and store user:// alongside it.
    bool standaloneBundle = false;
    if (!desc.pakFileName.empty()) {
        const std::filesystem::path exePak = exeDir / desc.pakFileName;
        if (FileExists(exePak)) {
            cfg.autoMountPakPath = exePak.string();
            standaloneBundle = true;
        }
    }
    if (standaloneBundle) {
        cfg.assetsMountRoot = exeDir.string();
        cfg.gameContentRoot = exeDir.string();
        const std::filesystem::path userDir = exeDir / "user";
        std::error_code ec;
        std::filesystem::create_directories(userDir, ec);
        cfg.userMountRoot = userDir.string();
    } else if (!cfg.gameContentRoot.empty() && !DirExists(cfg.gameContentRoot)) {
        const std::filesystem::path exeContent = exeDir / "content";
        if (DirExists(exeContent)) {
            cfg.gameContentRoot = exeContent.string();
        }
    }

    // Locate gameplay hot-reload module: prefer same directory as executable, then repo build/.
    if (!desc.gameplayModuleName.empty()) {
        const std::filesystem::path exeMod = exeDir / desc.gameplayModuleName;
        const std::filesystem::path buildMod = std::filesystem::path("build") / desc.gameplayModuleName;
        if (FileExists(exeMod)) {
            cfg.gameplayModulePath = exeMod.string();
        } else if (FileExists(buildMod)) {
            cfg.gameplayModulePath = buildMod.string();
        } else {
            cfg.gameplayModulePath = buildMod.string();
        }
    }

    if (hooks.configureApp) {
        hooks.configureApp(cfg);
    }

    std::unique_ptr<EngineApp> app = hooks.createApp();
    if (!app) {
        std::cerr << "[XTEngine] Failed to instantiate game EngineApp.\n";
        return 1;
    }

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
        } else if (arg == "--play") {
            cfg.startInPlayMode = true;
        } else if (arg == "--script" && i + 1 < argc) {
            cfg.gameplayModulePath = argv[++i];
        } else if (arg == "--no-script") {
            cfg.gameplayModulePath.clear();
        } else if (arg == "--pak" && i + 1 < argc) {
            cfg.autoMountPakPath = argv[++i];
        } else if (arg == "--content" && i + 1 < argc) {
            cfg.gameContentRoot = argv[++i];
        } else if (arg == "--user-dir" && i + 1 < argc) {
            cfg.userMountRoot = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            PrintDesktopUsage(hooks);
            return 0;
        } else if (hooks.handleCliArg && hooks.handleCliArg(*app, cfg, i, argc, argv)) {
            continue;
        }
    }

    if (hooks.onAfterConfigure) {
        hooks.onAfterConfigure(*app, cfg);
    }

    return app->Run(cfg);
}

}  // namespace engine::runtime

int main(int argc, char** argv) { return engine::runtime::RunDesktopGameEntry(argc, argv); }
