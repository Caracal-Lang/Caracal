#include <CaraTest.h>
#include <Caracal/Compiler.h>
#include <Caracal/Lsp/LanguageServer.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    constexpr std::chrono::year_month_day BuildDate{ std::chrono::year(2026), std::chrono::month(12), std::chrono::day(1) };
    
    std::filesystem::path TestDataDirectory(const std::string& name)
    {
        const auto currentDirectory = std::filesystem::path(__FILE__).parent_path();
        return std::filesystem::absolute(currentDirectory / "../../TestData" / name).lexically_normal();
    }
    
    using CaseTestData = std::tuple<std::string, std::filesystem::path, std::filesystem::path>;
    std::vector<CaseTestData> CaseData(const std::filesystem::path& dataDirectory, const std::string& expectedFileName)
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

    std::vector<CaseTestData> CheckTests_Data()
    {
        return CaseData(TestDataDirectory("Check"), "expected.json");
    }

    void CheckHasErrorsOnlyWithAnError()
    {
        const auto checkDataDirectory = TestDataDirectory("Check");
        CaraTest::isFalse(CheckCase(checkDataDirectory / "noErrors").hasErrors);
        CaraTest::isTrue(CheckCase(checkDataDirectory / "typeErrorInMain").hasErrors);
        CaraTest::isTrue(CheckCase(checkDataDirectory / "projectLoadError").hasErrors);
    }

    // each line of client.jsonl is 1 message
    // each message to send is 1 line of the output
    // after exit, the last line is a test line with the exit code
    std::string RunLspCase(const std::filesystem::path& caseDirectory)
    {
        Caracal::LanguageServer server;
        std::string output;

        std::ifstream clientFile(caseDirectory / "client.jsonl", std::ios::binary);
        std::string line;
        while (std::getline(clientFile, line))
        {
            if (line.empty())
                continue;

            server.handleMessage(line);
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

        return output;
    }

    void LspCaseTests(
        const std::string& caseName,
        const std::filesystem::path& caseDirectory,
        const std::filesystem::path& expectedFilePath)
    {
        if (!std::filesystem::exists(expectedFilePath))
            CaraTest::skip();

        CaraTest::equalsFile(expectedFilePath, RunLspCase(caseDirectory));
    }

    std::vector<CaseTestData> LspCaseTests_Data()
    {
        return CaseData(TestDataDirectory("Lsp"), "server.jsonl");
    }

    bool IsCheckDueAfter(const std::string& message)
    {
        Caracal::LanguageServer server;
        server.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}})");
        server.handleMessage(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
        CaraTest::isFalse(server.isCheckDue());

        server.handleMessage(message);
        return server.isCheckDue();
    }

    void OpenAndSaveMarkACheckAsDue()
    {
        CaraTest::isTrue(IsCheckDueAfter(
            R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":)"
            R"({"uri":"file:///c%3A/project/main.cara","languageId":"caracal","version":1,"text":""}}})"));
        CaraTest::isTrue(IsCheckDueAfter(
            R"({"jsonrpc":"2.0","method":"textDocument/didSave","params":{"textDocument":)"
            R"({"uri":"file:///c%3A/project/main.cara"}}})"));
    }
}

static auto tests =
{
    CaraTest::addTest("CheckTests", CheckTests, CheckTests_Data),
    CaraTest::addTest("CheckHasErrorsOnlyWithAnError", CheckHasErrorsOnlyWithAnError),
    CaraTest::addTest("LspCaseTests", LspCaseTests, LspCaseTests_Data),
    CaraTest::addTest("OpenAndSaveMarkACheckAsDue", OpenAndSaveMarkACheckAsDue),
};
