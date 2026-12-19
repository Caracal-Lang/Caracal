#pragma once

#include <Caracal/API.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace Caracal
{
    [[nodiscard]] CARACAL_API std::string fileUriFromPath(const std::filesystem::path& path);
    [[nodiscard]] CARACAL_API std::optional<std::filesystem::path> pathFromFileUri(std::string_view uri);
}
