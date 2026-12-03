#pragma once

#include <Caracal/API.h>
#include <Caracal/Compilation/OptimizationLevel.h>
#include <Caracal/Compilation/PrintOptions.h>
#include <Caracal/Diagnostics/DiagnosticOptions.h>
#include <Caracal/Project/Project.h>
#include <Caracal/Semantic/TypeCheckerOptions.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Caracal
{
    struct CARACAL_API BuildCommand
    {
        std::vector<std::filesystem::path> sourceFiles;
        std::vector<ProjectConstant> projectConstants;
        std::filesystem::path projectConstantsPath;
        std::filesystem::path preludeDirectory;
        std::vector<std::filesystem::path> libraryDirectories;
        std::vector<std::filesystem::path> testedLibraryDirectories;
        TypeCheckerOptions typeCheckerOptions;
        OptimizationLevel optimizationLevel = OptimizationLevel::None;
        bool debugInfo = false;
        bool runsTests = false;
        DiagnosticOptions diagnosticOptions;
        PrintOptions printOptions;
        std::filesystem::path objectFilePath;
        std::filesystem::path executablePath;
        bool shouldRunAfterBuild = false;
    };

    struct CARACAL_API BuildCommandResult
    {
        std::optional<BuildCommand> buildCommand;
        std::string error;
        std::vector<std::string> warnings;
    };
}
