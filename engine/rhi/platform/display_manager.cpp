#include "engine/rhi/platform/display_manager.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

namespace rhi::platform {
namespace {

struct StoredDisplay {
    std::string name;
    DisplayInfo info{};
    std::vector<DisplayModeInfo> modes;
};

class DisplayManagerImpl final : public DisplayManager {
public:
    DisplayManagerImpl() {
        // 默认构建主显示器（1080p @ 60Hz/59.94Hz/144Hz）与高分 HDR 副屏（1440p @ 200% DPI）
        StoredDisplay primary{};
        primary.name = "Primary Display (sRGB)";
        primary.info.displayIndex = 0;
        primary.info.name = primary.name.c_str();
        primary.info.desktopX = 0;
        primary.info.desktopY = 0;
        primary.info.currentWidth = 1920;
        primary.info.currentHeight = 1080;
        primary.info.currentRefreshRateMhz = 60000;
        primary.info.dpiScale = 1.0f;
        primary.info.hdrSupported = false;
        primary.info.isPrimary = true;
        primary.modes = {
            {1920, 1080, 59940, ColorSpace::SrgbNonLinear},
            {1920, 1080, 60000, ColorSpace::SrgbNonLinear},
            {1920, 1080, 144000, ColorSpace::SrgbNonLinear},
            {1280, 720, 60000, ColorSpace::SrgbNonLinear},
        };
        displays_.push_back(std::move(primary));

        StoredDisplay secondary{};
        secondary.name = "External HDR Display (HiDPI)";
        secondary.info.displayIndex = 1;
        secondary.info.name = secondary.name.c_str();
        secondary.info.desktopX = 1920;
        secondary.info.desktopY = 0;
        secondary.info.currentWidth = 2560;
        secondary.info.currentHeight = 1440;
        secondary.info.currentRefreshRateMhz = 120000;
        secondary.info.dpiScale = 2.0f;
        secondary.info.hdrSupported = true;
        secondary.info.isPrimary = false;
        secondary.modes = {
            {2560, 1440, 60000, ColorSpace::SrgbNonLinear},
            {2560, 1440, 120000, ColorSpace::Hdr10St2084},
            {2560, 1440, 120000, ColorSpace::ExtendedSrgbLinear},
            {3840, 2160, 59940, ColorSpace::Hdr10St2084},
        };
        displays_.push_back(std::move(secondary));
        RefreshNamePointers();
    }

    Result EnumerateDisplays(std::span<DisplayInfo> out, uint32_t* outCount) const override {
        if (!outCount) {
            return Result::Failure(ErrorCode::InvalidArgument, "EnumerateDisplays outCount is null");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        *outCount = static_cast<uint32_t>(displays_.size());
        if (out.empty()) {
            return Result::Success();
        }
        const size_t n = std::min(out.size(), displays_.size());
        for (size_t i = 0; i < n; ++i) {
            out[i] = displays_[i].info;
        }
        return Result::Success();
    }

    Result EnumerateDisplayModes(uint32_t displayIndex, std::span<DisplayModeInfo> out,
                                 uint32_t* outCount) const override {
        if (!outCount) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "EnumerateDisplayModes outCount is null");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const StoredDisplay* found = FindByIndexLocked(displayIndex);
        if (!found) {
            *outCount = 0;
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid displayIndex");
        }
        *outCount = static_cast<uint32_t>(found->modes.size());
        if (out.empty()) {
            return Result::Success();
        }
        const size_t n = std::min(out.size(), found->modes.size());
        for (size_t i = 0; i < n; ++i) {
            out[i] = found->modes[i];
        }
        return Result::Success();
    }

    Result SetExclusiveDisplayMode(WindowHost& window, const DisplayModeInfo& mode) override {
        if (window.GetWindowMode() != WindowMode::ExclusiveFullscreen &&
            window.GetBackend() != WindowBackend::NativeDrmKms) {
            return Result::Failure(
                ErrorCode::Unsupported,
                "SetExclusiveDisplayMode requires ExclusiveFullscreen or NativeDrmKms");
        }
        if (mode.width == 0 || mode.height == 0 || mode.refreshRateMhz == 0) {
            return Result::Failure(ErrorCode::InvalidArgument, "Invalid DisplayModeInfo");
        }

        std::lock_guard<std::mutex> lock(mutex_);
        StoredDisplay* disp = FindByIndexMutLocked(window.GetDisplayIndex());
        if (!disp) {
            return Result::Failure(ErrorCode::InvalidArgument, "Window displayIndex disconnected");
        }
        if (mode.colorSpace != ColorSpace::SrgbNonLinear && !disp->info.hdrSupported) {
            return Result::Failure(ErrorCode::Unsupported, "Target display does not support HDR");
        }

        disp->info.currentWidth = mode.width;
        disp->info.currentHeight = mode.height;
        disp->info.currentRefreshRateMhz = mode.refreshRateMhz;
        window.SetHdrActiveState(mode.colorSpace != ColorSpace::SrgbNonLinear);
        window.SimulateResize(mode.width, mode.height);
        return Result::Success();
    }

    void SimulateDisplayDisconnect(uint32_t displayIndex, WindowHost* activeWindow) override {
        bool fallbackNeeded = false;
        float primaryDpi = 1.0f;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (displayIndex == 0) return;  // 保留主屏
            auto it = std::remove_if(displays_.begin(), displays_.end(),
                                     [&](const StoredDisplay& d) {
                                         return d.info.displayIndex == displayIndex;
                                     });
            if (it != displays_.end()) {
                displays_.erase(it, displays_.end());
                RefreshNamePointers();
            }
            if (!displays_.empty()) {
                primaryDpi = displays_[0].info.dpiScale;
            }
            if (activeWindow && activeWindow->GetDisplayIndex() == displayIndex) {
                fallbackNeeded = true;
            }
        }
        if (fallbackNeeded && activeWindow) {
            (void)activeWindow->SetWindowMode(WindowMode::Windowed, 0);
            activeWindow->SimulateDpiScale(primaryDpi);
            activeWindow->SetHdrActiveState(false);
        }
    }

private:
    void RefreshNamePointers() {
        for (auto& d : displays_) {
            d.info.name = d.name.c_str();
        }
    }

    const StoredDisplay* FindByIndexLocked(uint32_t idx) const {
        for (const auto& d : displays_) {
            if (d.info.displayIndex == idx) return &d;
        }
        return nullptr;
    }

    StoredDisplay* FindByIndexMutLocked(uint32_t idx) {
        for (auto& d : displays_) {
            if (d.info.displayIndex == idx) return &d;
        }
        return nullptr;
    }

    mutable std::mutex mutex_;
    std::vector<StoredDisplay> displays_;
};

}  // namespace

Result CreateDisplayManager(std::unique_ptr<DisplayManager>& out) {
    out = std::make_unique<DisplayManagerImpl>();
    return Result::Success();
}

}  // namespace rhi::platform
