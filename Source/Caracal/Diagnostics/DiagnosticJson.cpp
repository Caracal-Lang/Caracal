#include <Caracal/Diagnostics/DiagnosticJson.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <system_error>

namespace Caracal
{
    struct DiagnosticJsonFile
    {
        SourceText* source = nullptr;
        nlohmann::ordered_json diagnostics = nlohmann::ordered_json::array();
    };

    static bool IsContinuationByte(u8 byte)
    {
        return (byte & 0xC0) == 0x80;
    }

    static i32 StartOfCodePointBefore(const std::string& text, i32 offset)
    {
        auto index = offset - 1;
        while (index > 0 && IsContinuationByte(static_cast<u8>(text[index])))
        {
            index--;
        }

        return index;
    }

    static int LspSeverity(DiagnosticLevel level)
    {
        switch (level)
        {
            case DiagnosticLevel::Error:
            {
                return 1;
            }
            case DiagnosticLevel::Warning:
            {
                return 2;
            }
            case DiagnosticLevel::Unknown:
            default:
            {
                return 3;
            }
        }
    }

    static nlohmann::ordered_json PositionJson(const LspPosition& position)
    {
        return { { "line", position.line }, { "character", position.character } };
    }

    static nlohmann::ordered_json RangeJson(const LspRange& range)
    {
        return { { "start", PositionJson(range.start) }, { "end", PositionJson(range.end) } };
    }

    static std::string JsonPath(const std::filesystem::path& path, const std::filesystem::path& baseDirectory)
    {
        if (baseDirectory.empty() || !path.is_absolute())
            return path.generic_string();

        std::error_code errorCode;
        const auto relativePath = std::filesystem::relative(path, baseDirectory, errorCode);
        if (errorCode || relativePath.empty())
            return path.generic_string();

        return relativePath.generic_string();
    }

    static std::string DiagnosticMessage(const Diagnostic& diagnostic)
    {
        auto message = diagnostic.message();
        for (const auto& label : diagnostic.labels())
        {
            if (label.isPrimary && !label.text.empty())
                message += "\n" + label.text;
        }

        const auto& fix = diagnostic.fix();
        if (fix.has_value() && !fix->empty())
            message += "\nFix: " + fix.value();

        return message;
    }

    static void AddRelatedInformation(
        nlohmann::ordered_json& relatedInformation,
        const Diagnostic::Label& label,
        const SourceTextSharedPtr& diagnosticSource,
        const std::filesystem::path& baseDirectory)
    {
        auto source = label.source;
        if (!source)
            source = diagnosticSource;

        if (!source || source->filePath.empty())
            return;

        relatedInformation.push_back({
            { "location", {
                { "path", JsonPath(source->filePath, baseDirectory) },
                { "range", RangeJson(lspRangeOf(*source, label.location)) },
            } },
            { "message", label.text },
        });
    }

    static nlohmann::ordered_json RelatedInformationJson(const Diagnostic& diagnostic, const std::filesystem::path& baseDirectory)
    {
        auto relatedInformation = nlohmann::ordered_json::array();
        for (const auto& label : diagnostic.labels())
        {
            if (!label.isPrimary)
                AddRelatedInformation(relatedInformation, label, diagnostic.source(), baseDirectory);
        }

        for (const auto& related : diagnostic.related())
        {
            for (const auto& label : related.labels)
            {
                AddRelatedInformation(relatedInformation, label, diagnostic.source(), baseDirectory);
            }
        }

        return relatedInformation;
    }

    static nlohmann::ordered_json FileErrorJson(const FileError& fileError)
    {
        const LspPosition start{};
        return {
            { "range", { { "start", PositionJson(start) }, { "end", PositionJson(start) } } },
            { "severity", LspSeverity(fileError.level) },
            { "code", fileError.code },
            { "source", "caracal" },
            { "message", fileError.message },
            { "relatedInformation", nlohmann::ordered_json::array() },
        };
    }

    static DiagnosticJsonFile& FindOrAddFile(std::vector<DiagnosticJsonFile>& files, SourceText* source)
    {
        for (auto& file : files)
        {
            if (file.source == source)
                return file;
        }

        files.push_back({ .source = source });
        return files.back();
    }

    static nlohmann::ordered_json& FindOrAddFileJson(nlohmann::ordered_json& filesJson, const std::string& path)
    {
        for (auto& fileJson : filesJson)
        {
            if (fileJson["path"] == path)
                return fileJson;
        }

        filesJson.push_back({ { "path", path }, { "diagnostics", nlohmann::ordered_json::array() } });
        return filesJson.back();
    }

    LspPosition lspPositionAt(SourceText& source, i32 offset)
    {
        const auto textSize = static_cast<i32>(source.text.size());
        const auto clampedOffset = std::clamp(offset, 0, textSize);

        const auto& starts = source.lineStarts();
        const auto lineAfter = std::upper_bound(starts.begin(), starts.end(), clampedOffset);
        const auto line = static_cast<i32>(lineAfter - starts.begin()) - 1;

        auto countStart = starts[line];
        if (line == 0 && source.startsWithByteOrderMark())
        {
            countStart = std::min(SourceText::ByteOrderMarkSize, clampedOffset);
        }

        i32 character = 0;
        for (auto index = countStart; index < clampedOffset; index++)
        {
            const auto byte = static_cast<u8>(source.text[index]);
            if (IsContinuationByte(byte))
                continue;

            character++;

            // the leading byte of a 4 byte code point, which is 2 UTF-16 code units
            if (byte >= 0xF0)
                character++;
        }

        return { .line = line, .character = character };
    }

    LspRange lspRangeOf(SourceText& source, const SourceLocation& location)
    {
        if (location.startIndex < 0 || location.endIndex < location.startIndex)
            return {};

        const auto textSize = static_cast<i32>(source.text.size());
        auto startIndex = std::min(location.startIndex, textSize);
        const auto endIndex = std::min(location.endIndex, textSize);

        if (startIndex == endIndex && startIndex > 0)
        {
            startIndex = StartOfCodePointBefore(source.text, startIndex);
        }

        return { .start = lspPositionAt(source, startIndex), .end = lspPositionAt(source, endIndex) };
    }

    std::string formatDiagnosticsJson(
        const CompilationContext& compilationContext,
        const DiagnosticsBag& diagnostics,
        const std::vector<std::string>& errorLines,
        const std::vector<std::string>& warningLines,
        const std::vector<FileError>& fileErrors,
        const std::optional<std::filesystem::path>& projectFilePath,
        const std::filesystem::path& baseDirectory)
    {
        std::vector<DiagnosticJsonFile> files;
        for (const auto& unit : compilationContext.units())
        {
            if (unit.origin == UnitOrigin::User)
                FindOrAddFile(files, unit.source.get());
        }

        auto allErrorLines = errorLines;
        auto allFileErrors = fileErrors;
        auto warningsJson = nlohmann::ordered_json::array();
        for (const auto& line : warningLines)
        {
            warningsJson.push_back(line);
        }

        for (const auto& diagnostic : diagnostics.diagnostics())
        {
            const auto& source = diagnostic.source();
            if (!source || source->filePath.empty())
            {
                if (projectFilePath.has_value())
                {
                    allFileErrors.push_back({
                        .path = projectFilePath.value(),
                        .code = std::string(diagnostic.code()),
                        .message = DiagnosticMessage(diagnostic),
                        .level = diagnostic.level(),
                    });
                    continue;
                }

                auto line = std::string(diagnostic.code()) + " " + diagnostic.message();
                if (diagnostic.level() == DiagnosticLevel::Error)
                {
                    allErrorLines.push_back(std::move(line));
                }
                else
                {
                    warningsJson.push_back(std::move(line));
                }

                continue;
            }

            auto& file = FindOrAddFile(files, source.get());
            file.diagnostics.push_back({
                { "range", RangeJson(lspRangeOf(*source, diagnostic.location())) },
                { "severity", LspSeverity(diagnostic.level()) },
                { "code", std::string(diagnostic.code()) },
                { "source", "caracal" },
                { "message", DiagnosticMessage(diagnostic) },
                { "relatedInformation", RelatedInformationJson(diagnostic, baseDirectory) },
            });
        }

        auto filesJson = nlohmann::ordered_json::array();
        for (auto& file : files)
        {
            filesJson.push_back({
                { "path", JsonPath(file.source->filePath, baseDirectory) },
                { "diagnostics", std::move(file.diagnostics) },
            });
        }

        for (const auto& fileError : allFileErrors)
        {
            auto& fileJson = FindOrAddFileJson(filesJson, JsonPath(fileError.path, baseDirectory));
            fileJson["diagnostics"].push_back(FileErrorJson(fileError));
        }

        nlohmann::ordered_json errorJson = nullptr;
        if (!allErrorLines.empty())
        {
            std::string errorText;
            for (const auto& line : allErrorLines)
            {
                if (!errorText.empty())
                    errorText += "\n";

                errorText += line;
            }

            errorJson = errorText;
        }

        const nlohmann::ordered_json diagnosticsJson = {
            { "files", std::move(filesJson) },
            { "error", std::move(errorJson) },
            { "warnings", std::move(warningsJson) },
        };
        return diagnosticsJson.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace) + "\n";
    }
}
