#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/assets/file_watcher.h"
#include "engine/core/vfs.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::audio {
class AudioEngine;
}
namespace engine::vfx {
class ParticleSystem;
}
namespace engine::gameplay {
class QuestSystem;
class DialogueSystem;
}
namespace renderer::ui {
class DebugUiContext;
}

namespace engine::script {

struct XtValue;
class XtScriptVm;

using XtArray = std::vector<XtValue>;
using XtMap = std::unordered_map<std::string, XtValue>;
using XtNativeFn = std::function<bool(XtScriptVm& vm, const std::vector<XtValue>& args,
                                      XtValue& outResult, std::string& outErr)>;

struct XtClosure;

enum class XtValueType : uint8_t {
    Nil = 0,
    Bool = 1,
    Number = 2,
    String = 3,
    Array = 4,
    Map = 5,
    Closure = 6,
    NativeFn = 7,
};

struct XtValue {
    XtValueType type = XtValueType::Nil;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::shared_ptr<XtArray> arrayVal;
    std::shared_ptr<XtMap> mapVal;
    std::shared_ptr<XtClosure> closureVal;
    XtNativeFn nativeFn;

    static XtValue Nil() { return {}; }
    static XtValue Bool(bool b) {
        XtValue v;
        v.type = XtValueType::Bool;
        v.boolVal = b;
        return v;
    }
    static XtValue Number(double n) {
        XtValue v;
        v.type = XtValueType::Number;
        v.numVal = n;
        return v;
    }
    static XtValue String(std::string s) {
        XtValue v;
        v.type = XtValueType::String;
        v.strVal = std::move(s);
        return v;
    }
    static XtValue Array(XtArray arr = {}) {
        XtValue v;
        v.type = XtValueType::Array;
        v.arrayVal = std::make_shared<XtArray>(std::move(arr));
        return v;
    }
    static XtValue Map(XtMap mp = {}) {
        XtValue v;
        v.type = XtValueType::Map;
        v.mapVal = std::make_shared<XtMap>(std::move(mp));
        return v;
    }
    static XtValue Native(XtNativeFn fn) {
        XtValue v;
        v.type = XtValueType::NativeFn;
        v.nativeFn = std::move(fn);
        return v;
    }

    bool IsTruthy() const noexcept {
        switch (type) {
            case XtValueType::Nil: return false;
            case XtValueType::Bool: return boolVal;
            case XtValueType::Number: return numVal != 0.0;
            case XtValueType::String: return !strVal.empty();
            default: return true;
        }
    }
    bool Equals(const XtValue& o) const noexcept;
    std::string ToString() const;
};

struct XtScriptHostContext {
    ecs::World* world = nullptr;
    const Vfs* vfs = nullptr;
    audio::AudioEngine* audio = nullptr;
    vfx::ParticleSystem* particles = nullptr;
    gameplay::QuestSystem* quests = nullptr;
    gameplay::DialogueSystem* dialogue = nullptr;
    renderer::ui::DebugUiContext* debugUi = nullptr;
};

struct XtScriptCallStats {
    uint32_t instructionsExecuted = 0u;
    bool hitInstructionQuota = false;
    std::string errorMessage;
    std::vector<std::string> stackTrace;
};

struct XtScriptVmStats {
    uint32_t loadedModules = 0u;
    uint64_t totalCalls = 0u;
    uint64_t totalInstructions = 0u;
    uint64_t totalQuotaTrips = 0u;
    uint64_t totalHotReloads = 0u;
    double lastCallMs = 0.0;
};

// E16 (ENG-C-18): Zero-dependency C++20 embedded scripting language & bytecode sandbox VM.
// Pipeline: Lexer -> Recursive-Descent Parser -> Bytecode Compiler -> Stack VM with closures,
// strict instruction quota sandboxing, deterministic line-numbered stack traces, ReflectionRegistry
// auto-bound ECS properties, and < 2ms zero-compile VFS/FileWatcher hot-reload across desktop & Android.
class XtScriptVm {
public:
    static constexpr uint32_t kDefaultMaxInstructions = 50000u;

    XtScriptVm();
    ~XtScriptVm();

    XtScriptVm(const XtScriptVm&) = delete;
    XtScriptVm& operator=(const XtScriptVm&) = delete;

    // Registers built-in host namespaces: math, ecs (ReflectionRegistry), audio, vfx, quest, ui, log
    void RegisterStandardBindings();

    // Sets active host subsystem pointers for native bindings during CallHook/CallFunction
    void SetHostContext(const XtScriptHostContext& ctx) noexcept { hostCtx_ = ctx; }
    const XtScriptHostContext& GetHostContext() const noexcept { return hostCtx_; }

    // Registers a custom global variable/map/native function visible to all modules
    void SetBuiltinGlobal(std::string name, XtValue value);

    // Compiles XTScript source to bytecode and runs top-level initialization into moduleName.
    // On compile/runtime error, existing module (if any) is preserved untouched.
    bool CompileAndLoad(std::string_view moduleName, std::string_view source,
                        std::string* outErr = nullptr,
                        uint32_t initMaxInstructions = kDefaultMaxInstructions);

    // Loads and compiles a .xts script from VFS (works identically from loose files or .xtpak!)
    bool LoadFromVfs(const Vfs& vfs, std::string_view moduleName, std::string_view vfsPath,
                     std::string* outErr = nullptr, bool watchForHotReload = true);

    // ENG-C-18: Transactional zero-compile hot-reload from VFS (< 2ms).
    // Preserves non-function module globals & live ECS/Quest state; rolls back cleanly on error.
    bool HotReloadFromVfs(const Vfs& vfs, std::string_view moduleName, std::string_view vfsPath,
                          std::string* outErr = nullptr, bool preserveGlobals = true);

    // Hot-reload convenience overload matching docs signature (moduleName derived from vfsPath stem)
    bool HotReloadFromVfs(const Vfs& vfs, std::string_view vfsPath, std::string* outErr = nullptr);

    // Polls FileWatcher and automatically hot-reloads any modified watched .xts files
    uint32_t PollHotReloads(float dtSeconds, const Vfs& vfs, bool forcePoll = false);

    // Calls a module function with arbitrary XtValue arguments under strict instruction quota
    bool CallFunction(std::string_view moduleName, std::string_view fnName,
                      const std::vector<XtValue>& args, XtValue* outReturn = nullptr,
                      uint32_t maxInstructions = kDefaultMaxInstructions,
                      XtScriptCallStats* outStats = nullptr);

    // Convenience gameplay hook: fn(selfEntityIdPacked, dtSeconds) with host World bound
    bool CallHook(std::string_view moduleName, std::string_view fnName, ecs::World& world,
                  ecs::EntityId self, float dt,
                  uint32_t maxInstructions = kDefaultMaxInstructions,
                  XtScriptCallStats* outStats = nullptr);

    bool HasModule(std::string_view moduleName) const;
    bool HasFunction(std::string_view moduleName, std::string_view fnName) const;
    bool GetModuleGlobal(std::string_view moduleName, std::string_view name,
                         XtValue& outValue) const;
    bool SetModuleGlobal(std::string_view moduleName, std::string_view name, XtValue value);
    bool UnloadModule(std::string_view moduleName);
    void ClearModules();

    const std::string& GetLastError() const noexcept { return lastError_; }
    const std::vector<std::string>& GetLastStackTrace() const noexcept { return lastStackTrace_; }
    const XtScriptVmStats& GetStats() const noexcept { return stats_; }
    const std::vector<std::string>& GetPrintLog() const noexcept { return printLog_; }
    void ClearPrintLog() { printLog_.clear(); }
    void AppendPrintLog(std::string line);

private:
    struct CompiledModule;
    struct VmScratch;

    bool CompileSourceToModule(std::string_view moduleName, std::string_view source,
                               std::shared_ptr<CompiledModule>& outMod, std::string& outErr);
    bool ExecuteClosure(CompiledModule& mod, const std::shared_ptr<XtClosure>& closure,
                        const std::vector<XtValue>& args, XtValue& outReturn,
                        uint32_t maxInstructions, XtScriptCallStats& stats);

    XtScriptHostContext hostCtx_{};
    std::unordered_map<std::string, XtValue> builtins_;
    std::unordered_map<std::string, std::shared_ptr<CompiledModule>> modules_;
    std::unordered_map<std::string, std::string> watchedModuleVfsPaths_;
    std::vector<std::string> pendingHotReloadModules_;
    assets::FileWatcher fileWatcher_{0.25f};
    std::unique_ptr<VmScratch> scratch_;
    std::vector<std::string> printLog_;
    std::string lastError_;
    std::vector<std::string> lastStackTrace_;
    XtScriptVmStats stats_{};
};

}  // namespace engine::script
