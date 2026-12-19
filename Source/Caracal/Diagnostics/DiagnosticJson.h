#pragma once

#include <Caracal/API.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticLevel.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Text/SourceLocation.h>
#include <Caracal/Text/SourceText.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Caracal
{
    // line and character are 0 based
    // character counts UTF-16 code units, not bytes
    struct CARACAL_API LspPosition
    {
        i32 line = 0;
        i32 character = 0;
    };

    struct CARACAL_API LspRange
    {
        LspPosition start;
        LspPosition end;
    };

    struct CARACAL_API FileError
    {
        std::filesystem::path path;
        std::string code;
        std::string message;
        DiagnosticLevel level = DiagnosticLevel::Error;
    };

    // ignores BOM at the start
    [[nodiscard]] CARACAL_API LspPosition lspPositionAt(SourceText& source, i32 offset);
    [[nodiscard]] CARACAL_API LspRange lspRangeOf(SourceText& source, const SourceLocation& location);

    [[nodiscard]] CARACAL_API std::string formatDiagnosticsJson(
        const CompilationContext& compilationContext,
        const DiagnosticsBag& diagnostics,
        const std::vector<std::string>& errorLines,
        const std::vector<std::string>& warningLines,
        const std::vector<FileError>& fileErrors,
        const std::optional<std::filesystem::path>& projectFilePath,
        const std::filesystem::path& baseDirectory = {});
}
