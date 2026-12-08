#pragma once

#include <Caracal/API.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <optional>

namespace Caracal::File
{
    CARACAL_API std::optional<std::string> readText(const std::filesystem::path& filePath);
    CARACAL_API bool writeText(const std::filesystem::path& filePath, std::string_view content);
    [[nodiscard]] CARACAL_API std::filesystem::path pathFromUtf8(std::string_view text);
    [[nodiscard]] CARACAL_API std::string utf8FromPath(const std::filesystem::path& path);
}
