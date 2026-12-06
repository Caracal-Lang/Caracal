#pragma once

#include <Caracal/API.h>
#include <filesystem>
#include <string>

namespace Caracal
{
    [[nodiscard]] CARACAL_API std::string checkInChildProcess(
        const std::filesystem::path& executablePath,
        const std::filesystem::path& projectDirectory,
        const std::filesystem::path& outputFilePath);
}
