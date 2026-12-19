#pragma once

#include <Caracal/API.h>
#include <Caracal/Compilation/BuildCommand.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/IR/Module.h>
#include <Caracal/Project/SourceOverlays.h>
#include <string>
#include <vector>

namespace Caracal
{
    struct CARACAL_API ProjectCheckResult
    {
        bool succeeded = false;
        std::vector<std::string> errors;
        std::vector<std::string> warnings;
    };

    [[nodiscard]] CARACAL_API ProjectCheckResult checkProject(
        const BuildCommand& buildCommand,
        const std::vector<SourceOverlay>& overlays,
        CompilationContext& compilationContext,
        DiagnosticsBag& diagnostics,
        Module& irModule);
}
