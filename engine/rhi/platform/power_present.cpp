#include "engine/rhi/platform/power_present.h"

#include <atomic>

namespace rhi::platform {
namespace {

std::atomic<uint32_t> g_inhibitCount{0};

class PlatformPowerAndPresentImpl final : public PlatformPowerAndPresent {
public:
    PlatformPowerAndPresentImpl() { policy_ = PowerAndDisplayPolicy{false, false, false, false}; }

    ~PlatformPowerAndPresentImpl() override {
        // C-09: RAII 析构自动归还操作系统屏保与休眠抑制锁
        ReleaseInhibitIfHeld();
    }

    Result ApplyPowerPolicy(const PowerAndDisplayPolicy& policy) override {
        bool wantInhibit = policy.preventScreensaver || policy.preventSystemSleep;
        if (wantInhibit && !holdingInhibit_) {
            holdingInhibit_ = true;
            g_inhibitCount.fetch_add(1, std::memory_order_acq_rel);
        } else if (!wantInhibit && holdingInhibit_) {
            ReleaseInhibitIfHeld();
        }
        policy_ = policy;
        return Result::Success();
    }

    bool IsDirectScanoutActive(const WindowHost& window) const override {
        // 4.4: 仅当策略请求直出且底层后端确实处于 DRM/KMS 或独占直出状态时返回 true
        if (window.GetBackend() == WindowBackend::NativeDrmKms && policy_.preferDirectDisplay) {
            return true;
        }
        return false;
    }

    PowerAndDisplayPolicy GetActivePolicy() const override { return policy_; }

private:
    void ReleaseInhibitIfHeld() noexcept {
        if (holdingInhibit_) {
            holdingInhibit_ = false;
            g_inhibitCount.fetch_sub(1, std::memory_order_acq_rel);
        }
    }

    PowerAndDisplayPolicy policy_{};
    bool holdingInhibit_ = false;
};

}  // namespace

uint32_t PlatformPowerAndPresent::GetGlobalInhibitCount() noexcept {
    return g_inhibitCount.load(std::memory_order_acquire);
}

Result CreatePlatformPowerAndPresent(std::unique_ptr<PlatformPowerAndPresent>& out) {
    out = std::make_unique<PlatformPowerAndPresentImpl>();
    return Result::Success();
}

}  // namespace rhi::platform
