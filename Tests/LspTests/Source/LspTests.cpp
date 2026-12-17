#include <CaraTest.h>
#include <Caracal/Compiler.h>
#include <Caracal/Lsp/ChildProcessCheck.h>
#include <Caracal/Lsp/FileUri.h>
#include <Caracal/Lsp/LanguageServer.h>
#include <Caracal/Project/SourceOverlays.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    static constexpr std::chrono::year_month_day BuildDate{
        std::chrono::year(2026),
        std::chrono::month(12),
        std::chrono::day(1),
    };
    
    static std::filesystem::path TestDataDirectory(const std::string& name)
    {
        const auto currentDirectory = std::filesystem::path(__FILE__).parent_path();
        return std::filesystem::absolute(currentDirectory / "../../TestData" / name).lexically_normal();
    }
    
    using CaseTestData = std::tuple<std::string, std::filesystem::path, std::filesystem::path>;
    static std::vector<CaseTestData> CaseData(
        const std::filesystem::path& dataDirectory,
        const std::string& expectedFileName)
    {
        std::vector<CaseTestData> data{};
        if (!std::filesystem::exists(dataDirectory))
            return data;

        for (const auto& entry : std::filesystem::directory_iterator(dataDirectory))
        {
            if (!entry.is_directory())
                continue;

            data.push_back(std::make_tuple(
                entry.path().filename().string(),
                entry.path(),
                entry.path() / expectedFileName));
        }

        return data;
    }

    static std::optional<std::filesystem::path> CasePath(const std::filesystem::path& caseDirectory)
    {
        if (std::filesystem::exists(caseDirectory / "caracal.json"))
            return std::nullopt;

        return std::filesystem::path("main.cara");
    }

    static std::optional<std::filesystem::path> CaseOverlaysPath(const std::filesystem::path& caseDirectory)
    {
        const auto overlaysPath = caseDirectory / "overlays.json";
        if (!std::filesystem::exists(overlaysPath))
            return std::nullopt;

        return overlaysPath;
    }

    static Caracal::CheckOutput CheckCase(const std::filesystem::path& caseDirectory)
    {
        return Caracal::checkPath({
            .workingDirectory = caseDirectory,
            .path = CasePath(caseDirectory),
            .overlaysPath = CaseOverlaysPath(caseDirectory),
            .buildDate = BuildDate,
            .format = Caracal::CheckOutputFormat::Json,
            .baseDirectory = caseDirectory,
        });
    }

    static void CheckTests(
        const std::string& caseName,
        const std::filesystem::path& caseDirectory,
        const std::filesystem::path& expectedFilePath)
    {
        if (!std::filesystem::exists(expectedFilePath))
            CaraTest::skip();

        CaraTest::equalsFile(expectedFilePath, CheckCase(caseDirectory).text);
    }

    static std::vector<CaseTestData> CheckTests_Data()
    {
        return CaseData(TestDataDirectory("Check"), "expected.json");
    }

    static void CheckHasErrorsOnlyWithAnError()
    {
        const auto checkDataDirectory = TestDataDirectory("Check");
        CaraTest::isFalse(CheckCase(checkDataDirectory / "noErrors").hasErrors);
        CaraTest::isTrue(CheckCase(checkDataDirectory / "typeErrorInMain").hasErrors);
        CaraTest::isTrue(CheckCase(checkDataDirectory / "projectLoadError").hasErrors);
    }

    static std::filesystem::path TestsDirectory()
    {
        return std::filesystem::temp_directory_path() / "CaracalLspTests";
    }

    static std::string CheckInProcess(
        const std::filesystem::path& checkPath,
        const std::vector<Caracal::SourceOverlay>& overlays)
    {
        const auto overlaysPath = TestsDirectory() / "overlays.json";
        std::filesystem::create_directories(overlaysPath.parent_path());
        CaraTest::isTrue(Caracal::writeSourceOverlays(overlaysPath, overlays));

        return Caracal::checkPath({
            .workingDirectory = TestsDirectory(),
            .path = checkPath,
            .overlaysPath = overlaysPath,
            .buildDate = BuildDate,
            .format = Caracal::CheckOutputFormat::Json,
        }).text;
    }

    static void ReplaceAll(std::string& text, std::string_view from, std::string_view to)
    {
        if (from.empty())
            return;

        size_t position = 0;
        while ((position = text.find(from, position)) != std::string::npos)
        {
            text.replace(position, from.size(), to);
            position += to.size();
        }
    }

    static std::filesystem::path CopyProject(const std::filesystem::path& caseDirectory)
    {
        const auto copyDirectory = TestsDirectory() / caseDirectory.filename();
        std::filesystem::remove_all(copyDirectory);
        std::filesystem::create_directories(copyDirectory);

        const auto projectDirectory = caseDirectory / "project";
        if (std::filesystem::exists(projectDirectory))
        {
            std::filesystem::copy(projectDirectory, copyDirectory, std::filesystem::copy_options::recursive);
        }

        return copyDirectory;
    }

    static void WriteTestFile(const nlohmann::json& testLine, const std::filesystem::path& projectDirectory)
    {
        std::ofstream file(projectDirectory / testLine.value("path", ""), std::ios::binary);
        file << testLine.value("text", "");
    }

    static void HandleTestLine(
        const nlohmann::json& testLine,
        const std::filesystem::path& projectDirectory,
        std::optional<Caracal::CheckResult>& nextCheckResult)
    {
        const auto test = testLine.value("test", "");
        if (test == "write")
        {
            WriteTestFile(testLine, projectDirectory);
        }
        else if (test == "nextCheckCrashes")
        {
            nextCheckResult = Caracal::CheckResult{
                .status = Caracal::CheckStatus::Crashed,
                .exitCode = testLine.value("exitCode", 0),
            };
        }
        else if (test == "nextCheckTimesOut")
        {
            nextCheckResult = Caracal::CheckResult{ .status = Caracal::CheckStatus::TimedOut };
        }
        else
        {
            CaraTest::fail();
        }
    }

    // each line of client.jsonl is 1 message or 1 test line
    // ${root} is the URI of the copy of project/
    // the test line pause moves the time past the pause after a change
    // the test line sendDuringNextCheck sends its message while the next check runs
    // the test line writeDuringNextCheck writes its file while the next check runs
    // each message to send is 1 line of the output
    // after exit, the last line is a test line with the exit code
    static std::string RunLspCase(const std::filesystem::path& caseDirectory)
    {
        const auto projectDirectory = CopyProject(caseDirectory);
        const auto rootUri = Caracal::fileUriFromPath(projectDirectory);
        std::optional<Caracal::CheckResult> nextCheckResult;
        auto check = [&nextCheckResult](
            const std::filesystem::path& checkPath,
            const std::vector<Caracal::SourceOverlay>& overlays) -> Caracal::CheckResult
        {
            if (nextCheckResult.has_value())
                return std::exchange(nextCheckResult, std::nullopt).value();

            return Caracal::CheckResult{ .json = CheckInProcess(checkPath, overlays) };
        };
        Caracal::LanguageServer server(check);
        std::chrono::milliseconds now{ 0 };
        std::vector<std::string> messagesDuringNextCheck;
        std::vector<nlohmann::json> writesDuringNextCheck;
        std::string output;

        std::ifstream clientFile(caseDirectory / "client.jsonl", std::ios::binary);
        std::string line;
        while (std::getline(clientFile, line))
        {
            if (line.empty())
                continue;

            ReplaceAll(line, "${root}", rootUri);
            const auto testLine = nlohmann::json::parse(line, nullptr, false);
            if (testLine.is_object() && testLine.value("test", "") == "pause")
            {
                now += Caracal::CheckPause;
            }
            else if (testLine.is_object() && testLine.value("test", "") == "sendDuringNextCheck")
            {
                messagesDuringNextCheck.push_back(testLine["message"].dump());
            }
            else if (testLine.is_object() && testLine.value("test", "") == "writeDuringNextCheck")
            {
                writesDuringNextCheck.push_back(testLine);
            }
            else if (testLine.is_object() && testLine.contains("test"))
            {
                HandleTestLine(testLine, projectDirectory, nextCheckResult);
            }
            else
            {
                server.handleMessage(line, now);
            }

            while (server.isCheckDue(now))
            {
                server.runCheck();
                for (const auto& write : std::exchange(writesDuringNextCheck, {}))
                {
                    WriteTestFile(write, projectDirectory);
                }

                for (const auto& message : std::exchange(messagesDuringNextCheck, {}))
                {
                    server.handleMessage(message, now);
                }

                server.publishCheckResult();
            }

            for (const auto& message : server.takeMessagesToSend())
            {
                output += message + "\n";
            }
        }

        const auto exitCode = server.exitCode();
        if (exitCode.has_value())
        {
            output += "{\"test\":\"exit\",\"code\":" + std::to_string(exitCode.value()) + "}\n";
        }

        ReplaceAll(output, rootUri, "${root}");
        return output;
    }

    static void LspCaseTests(
        const std::string& caseName,
        const std::filesystem::path& caseDirectory,
        const std::filesystem::path& expectedFilePath)
    {
        if (!std::filesystem::exists(expectedFilePath))
            CaraTest::skip();

        CaraTest::equalsFile(expectedFilePath, RunLspCase(caseDirectory));
    }

    static std::vector<CaseTestData> LspCaseTests_Data()
    {
        return CaseData(TestDataDirectory("Lsp"), "server.jsonl");
    }

    static void CheckInChildProcessMatchesTheCheckInProcess()
    {
        const auto executablePath = Caracal::compilerDirectory() / "Caracal.exe";
        if (!std::filesystem::exists(executablePath))
            CaraTest::skip();

        const auto projectDirectory = TestDataDirectory("Check") / "parseErrorGatesTypeErrors";
        std::filesystem::create_directories(TestsDirectory());

        const auto result = Caracal::checkInChildProcess(executablePath, projectDirectory, {}, TestsDirectory());
        CaraTest::isTrue(result.status == Caracal::CheckStatus::Checked);
        CaraTest::areEqual(CheckInProcess(projectDirectory, {}), CaraTest::normalizeNewlines(result.json));
    }
}

static auto tests =
{
    CaraTest::addTest("CheckTests", CheckTests, CheckTests_Data),
    CaraTest::addTest("CheckHasErrorsOnlyWithAnError", CheckHasErrorsOnlyWithAnError),
    CaraTest::addTest("LspCaseTests", LspCaseTests, LspCaseTests_Data),
    CaraTest::addTest("CheckInChildProcessMatchesTheCheckInProcess", CheckInChildProcessMatchesTheCheckInProcess),
};
