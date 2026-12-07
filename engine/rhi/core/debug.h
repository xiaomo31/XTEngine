#pragma once

#include "engine/rhi/core/types.h"

namespace rhi {

enum class Severity : uint32_t { Info, Warning, Error };

struct Diagnostic {
    Severity severity = Severity::Info;
    const char* category = "";
    std::string message;
};

class DebugLayer {
public:
    virtual ~DebugLayer() = default;

    virtual bool IsValidationEnabled() const = 0;
    virtual void ReportMessage(Severity severity, const char* category, const char* message) = 0;
    virtual std::span<const Diagnostic> GetRecentDiagnostics() const = 0;
    virtual void ClearDiagnostics() = 0;
};

}  // namespace rhi
