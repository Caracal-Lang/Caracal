#include <CaraTest.h>
#include <Caracal/Compiler.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    constexpr std::chrono::year_month_day BuildDate{ std::chrono::year(2026), std::chrono::month(12), std::chrono::day(1) };

    std::filesystem::path CheckDataDirectory()
    {
        const auto currentDirectory = std::filesystem::path(__FILE__).parent_path();
        return std::filesystem::absolute(currentDirectory / "../../TestData/Check").lexically_normal();
    }

    std::optional<std::filesystem::path> CasePath(const std::filesystem::path& caseDirectory)
    {
        if (std::filesystem::exists(caseDirectory / "caracal.json"))
            return std::nullopt;

        return std::filesystem::path("main.cara");
    }

    Caracal::CheckOutput CheckCase(const std::filesystem::path& caseDirectory)
    {
        return Caracal::checkPath({
            .workingDirectory = caseDirectory,
            .path = CasePath(caseDirectory),
            .buildDate = BuildDate,
            .format = Caracal::CheckOutputFormat::Json,
            .baseDirectory = caseDirectory,
        });
    }

    void CheckTests(
        const std::string& caseName,
        const std::filesystem::path& caseDirectory,
        const std::filesystem::path& expectedFilePath)
    {
        if (!std::filesystem::exists(expectedFilePath))
            CaraTest::skip();

        CaraTest::equalsFile(expectedFilePath, CheckCase(caseDirectory).text);
    }

    void CheckHasErrorsOnlyWithAnError()
    {
        CaraTest::isFalse(CheckCase(CheckDataDirectory() / "noErrors").hasErrors);
        CaraTest::isTrue(CheckCase(CheckDataDirectory() / "typeErrorInMain").hasErrors);
        CaraTest::isTrue(CheckCase(CheckDataDirectory() / "projectLoadError").hasErrors);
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
    CaraTest::addTest("CheckHasErrorsOnlyWithAnError", CheckHasErrorsOnlyWithAnError),
};
