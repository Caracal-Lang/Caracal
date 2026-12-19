#pragma once

#include <Caracal/API.h>
#include <filesystem>
#include <string>
#include <vector>

namespace Caracal
{
    struct CARACAL_API SourceOverlay
    {
        std::filesystem::path path;
        std::string text;
    };

    struct CARACAL_API SourceOverlaysResult
    {
        std::vector<SourceOverlay> overlays;
        std::string error;
    };

    [[nodiscard]] CARACAL_API SourceOverlaysResult readSourceOverlays(
        const std::filesystem::path& overlaysPath,
        const std::filesystem::path& baseDirectory);

    [[nodiscard]] CARACAL_API bool writeSourceOverlays(
        const std::filesystem::path& overlaysPath,
        const std::vector<SourceOverlay>& overlays);
}
