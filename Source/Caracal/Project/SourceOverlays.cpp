#include <Caracal/Project/SourceOverlays.h>
#include <Caracal/Text/File.h>

#include <nlohmann/json.hpp>

#include <utility>

namespace Caracal
{
    static bool IsStringField(const nlohmann::json& object, const char* name)
    {
        return object.contains(name) && object[name].is_string();
    }

    static SourceOverlaysResult FailedSourceOverlays(std::string error)
    {
        SourceOverlaysResult result{};
        result.error = std::move(error);
        return result;
    }

    SourceOverlaysResult readSourceOverlays(
        const std::filesystem::path& overlaysPath,
        const std::filesystem::path& baseDirectory)
    {
        const auto overlaysPathText = overlaysPath.string();
        const auto content = File::readText(overlaysPath);
        if (!content.has_value())
            return FailedSourceOverlays("Cannot read the overlays file " + overlaysPathText);

        const auto json = nlohmann::json::parse(content.value(), nullptr, false);
        if (!json.is_object() || !json.contains("files") || !json["files"].is_array())
            return FailedSourceOverlays("The overlays file " + overlaysPathText + " has no \"files\" list");

        SourceOverlaysResult result{};
        for (const auto& file : json["files"])
        {
            if (!file.is_object() || !IsStringField(file, "path") || !IsStringField(file, "text"))
                return FailedSourceOverlays("The overlays file " + overlaysPathText + " has a file with no \"path\" or no \"text\" string");

            const auto path = baseDirectory / File::pathFromUtf8(file["path"].get<std::string>());
            result.overlays.push_back({ path.lexically_normal(), file["text"].get<std::string>() });
        }

        return result;
    }

    bool writeSourceOverlays(
        const std::filesystem::path& overlaysPath,
        const std::vector<SourceOverlay>& overlays)
    {
        auto files = nlohmann::json::array();
        for (const auto& overlay : overlays)
        {
            files.push_back({ { "path", File::utf8FromPath(overlay.path) }, { "text", overlay.text } });
        }

        const nlohmann::json json = { { "files", std::move(files) } };
        return File::writeText(overlaysPath, json.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    }
}
