#pragma once

#include <Caracal/API.h>
#include <Caracal/Lsp/CheckResult.h>
#include <Caracal/Project/SourceOverlays.h>

#include <filesystem>
#include <vector>

namespace Caracal
{
    [[nodiscard]] CARACAL_API CheckResult checkInChildProcess(
        const std::filesystem::path& executablePath,
        const std::filesystem::path& projectDirectory,
        const std::vector<SourceOverlay>& overlays,
        const std::filesystem::path& sessionDirectory);
}
