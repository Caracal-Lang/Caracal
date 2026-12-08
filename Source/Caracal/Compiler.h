#pragma once

#include <Caracal/API.h>
#include <Caracal/Compilation/BuildCommand.h>
#include <Caracal/Compilation/OptimizationLevel.h>
#include <Caracal/Compilation/PrintOptions.h>
#include <Caracal/Diagnostics/DiagnosticOptions.h>
#include <Caracal/IR/Module.h>
#include <Caracal/Project/Project.h>
#include <Caracal/Project/ProjectModes.h>
#include <Caracal/Semantic/SemanticContext.h>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace Caracal
{
    enum class CheckOutputFormat
    {
        Text,
        Json,
    };

    struct CARACAL_API CheckRequest
    {
        std::filesystem::path workingDirectory;
        std::optional<std::filesystem::path> path;
        std::optional<std::filesystem::path> overlaysPath;
        std::optional<std::string> modeName;
        std::chrono::year_month_day buildDate{};
        CheckOutputFormat format = CheckOutputFormat::Text;
        DiagnosticOptions diagnosticOptions;
        std::filesystem::path baseDirectory;
    };

    struct CARACAL_API CheckOutput
    {
        bool hasErrors = false;
        std::string text;
    };

    [[nodiscard]] CARACAL_API std::filesystem::path compilerExecutablePath();
    [[nodiscard]] CARACAL_API std::filesystem::path compilerDirectory();

    [[nodiscard]] CARACAL_API BuildCommandResult createFileBuildCommand(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDate,
        const DiagnosticOptions& diagnosticOptions = {},
        const PrintOptions& printOptions = {});

    CARACAL_API int compileFile(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDate,
        const DiagnosticOptions& diagnosticOptions = {},
        const PrintOptions& printOptions = {});

    [[nodiscard]] CARACAL_API BuildCommandResult createProjectBuildCommand(
        const Project& project,
        std::optional<std::string_view> modeName = std::nullopt,
        const DiagnosticOptions& diagnosticOptions = {},
        bool shouldRunAfterBuild = false,
        const TestSelection& testSelection = {});

    CARACAL_API int buildProject(
        const Project& project,
        std::optional<std::string_view> modeName = std::nullopt,
        const DiagnosticOptions& diagnosticOptions = {});

    CARACAL_API int runProject(
        const Project& project,
        std::optional<std::string_view> modeName = std::nullopt,
        const DiagnosticOptions& diagnosticOptions = {});

    CARACAL_API int testProject(
        const Project& project,
        const TestSelection& testSelection = {},
        const DiagnosticOptions& diagnosticOptions = {});

    [[nodiscard]] CARACAL_API CheckOutput checkPath(const CheckRequest& request);

    CARACAL_API std::pair<bool, std::string> generateLLVMIRFromModule(
        Module& irModule,
        std::string targetTriple,
        OptimizationLevel optimizationLevel = OptimizationLevel::None,
        bool debugInfo = false);
};
