#pragma once

#include <Caracal/API.h>
#include <Caracal/Lsp/CheckResult.h>

#include <filesystem>

namespace Caracal
{
    [[nodiscard]] CARACAL_API CheckResult checkInChildProcess(
        const std::filesystem::path& executablePath,
        const std::filesystem::path& projectDirectory,
        const std::filesystem::path& outputFilePath);
}
