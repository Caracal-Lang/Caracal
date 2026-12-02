#include <CaraTest.h>
#include <Caracal/Compilation/ProjectCheck.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Compiler.h>
#include <Caracal/Diagnostics/DiagnosticJson.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/IR/Module.h>
#include <Caracal/Project/ProjectLoader.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    constexpr std::chrono::year_month_day BuildDay{ std::chrono::year(2026), std::chrono::month(12), std::chrono::day(1) };

    std::filesystem::path CheckDataDirectory()
    {
        const auto currentDirectory = std::filesystem::path(__FILE__).parent_path();
        return std::filesystem::absolute(currentDirectory / "../../TestData/Check").lexically_normal();
    }

    std::optional<Caracal::BuildCommand> CaseBuildCommand(const std::filesystem::path& caseDirectory)
    {
        const auto projectFilePath = caseDirectory / "caracal.json";
        if (!std::filesystem::exists(projectFilePath))
            return Caracal::createFileBuildCommand(caseDirectory / "main.cara", BuildDay);

        const auto projectResult = Caracal::loadProject(projectFilePath);
        CaraTest::areEqual(std::string{}, projectResult.error);
        if (!projectResult.project.has_value())
            return std::nullopt;

        return Caracal::createProjectBuildCommand(projectResult.project.value());
    }

    void CheckTests(
        const std::string& caseName,
        const std::filesystem::path& caseDirectory,
        const std::filesystem::path& expectedFilePath)
    {
        if (!std::filesystem::exists(expectedFilePath))
            CaraTest::skip();

        const auto buildCommand = CaseBuildCommand(caseDirectory);
        if (!buildCommand.has_value())
            CaraTest::fail();

        Caracal::CompilationContext compilationContext{ buildCommand->typeCheckerOptions };
        Caracal::DiagnosticsBag diagnostics;
        Caracal::Module irModule{};
        const auto checkResult = Caracal::checkProject(buildCommand.value(), compilationContext, diagnostics, irModule);

        const auto diagnosticsJson = Caracal::formatDiagnosticsJson(compilationContext, diagnostics, checkResult.messages, caseDirectory);
        CaraTest::equalsFile(expectedFilePath, diagnosticsJson);
    }

    using CheckTestData = std::tuple<std::string, std::filesystem::path, std::filesystem::path>;
    std::vector<CheckTestData> CheckTests_Data()
    {
        std::vector<CheckTestData> data{};
        const auto checkDataDirectory = CheckDataDirectory();
        if (!std::filesystem::exists(checkDataDirectory))
            return data;

        for (const auto& entry : std::filesystem::directory_iterator(checkDataDirectory))
        {
            if (!entry.is_directory())
                continue;

            data.push_back(std::make_tuple(
                entry.path().filename().string(),
                entry.path(),
                entry.path() / "expected.json"));
        }

        return data;
    }
}

static auto tests =
{
    CaraTest::addTest("CheckTests", CheckTests, CheckTests_Data),
};
