#include <CaraTest.h>
#include <Caracal/Lsp/LanguageServerLoop.h>
#include <Caracal/Lsp/LspMessage.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    static constexpr std::string_view Initialize =
        R"({"jsonrpc":"2.0","id":1,"method":"initialize",)"
        R"("params":{"capabilities":{},"rootUri":"file:///c%3A/project"}})";
    static constexpr std::string_view InitializeReply =
        R"({"jsonrpc":"2.0","id":1,"result":{"capabilities":)"
        R"({"textDocumentSync":{"openClose":true,"change":1,"save":true}}}})";
    static constexpr std::string_view DidOpen =
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":)"
        R"({"uri":"file:///c%3A/project/main.cara","languageId":"caracal","version":1,"text":""}}})";
    static constexpr std::string_view Shutdown = R"({"jsonrpc":"2.0","id":2,"method":"shutdown"})";
    static constexpr std::string_view ShutdownReply = R"({"jsonrpc":"2.0","id":2,"result":null})";
    static constexpr std::string_view Exit = R"({"jsonrpc":"2.0","method":"exit"})";

    struct LoopRun
    {
        std::string output;
        std::string log;
        int exitCode = 0;
    };

    static Caracal::CheckResult NoCheck(const std::filesystem::path&, const std::vector<Caracal::SourceOverlay>&)
    {
        return {};
    }

    static std::chrono::milliseconds StartTime()
    {
        return std::chrono::milliseconds(0);
    }

    static LoopRun RunLoop(std::string input, size_t readSize, Caracal::CheckFunction checkFunction)
    {
        auto remaining = std::make_shared<std::string>(std::move(input));
        auto read = [remaining, readSize](char* buffer, size_t size) -> size_t
        {
            const auto count = std::min({ readSize, size, remaining->size() });
            std::copy_n(remaining->data(), count, buffer);
            remaining->erase(0, count);
            return count;
        };

        LoopRun run;
        auto write = [&run](std::string_view bytes) { run.output += bytes; };
        auto log = [&run](std::string_view line) { run.log += std::string(line) + "\n"; };
        run.exitCode = Caracal::runLanguageServer(std::move(read), write, log, StartTime, std::move(checkFunction));
        return run;
    }

    static std::string LogOfOpenedFile(const Caracal::CheckResult& checkResult)
    {
        auto check = [checkResult](const std::filesystem::path&, const std::vector<Caracal::SourceOverlay>&) { return checkResult; };
        const auto input = Caracal::formatLspMessage(Initialize) + Caracal::formatLspMessage(DidOpen);
        return RunLoop(input, 4096, check).log;
    }

    static void MessagesSplitOverManyReadsAreAnswered()
    {
        const auto input =
            Caracal::formatLspMessage(Initialize)
            + Caracal::formatLspMessage(Shutdown)
            + Caracal::formatLspMessage(Exit);
        const auto run = RunLoop(input, 5, NoCheck);

        const auto expectedOutput = Caracal::formatLspMessage(InitializeReply) + Caracal::formatLspMessage(ShutdownReply);
        CaraTest::areEqual(expectedOutput, run.output);
        CaraTest::areEqual(0, run.exitCode);
    }

    static void OpenedFileIsCheckedAndPublished()
    {
        std::string checkedPath;
        auto check = [&checkedPath](const std::filesystem::path& checkPath, const std::vector<Caracal::SourceOverlay>&)
        {
            checkedPath = checkPath.generic_string();
            return Caracal::CheckResult{
                .json = R"({"files":[{"path":"main.cara","diagnostics":[]}],"error":null,"warnings":[]})",
            };
        };

        const auto input = Caracal::formatLspMessage(Initialize) + Caracal::formatLspMessage(DidOpen);
        const auto run = RunLoop(input, 4096, check);

        const auto publish =
            R"({"jsonrpc":"2.0","method":"textDocument/publishDiagnostics",)"
            R"("params":{"uri":"file:///c%3A/project/main.cara","diagnostics":[]}})";
        const auto expectedOutput = Caracal::formatLspMessage(InitializeReply) + Caracal::formatLspMessage(publish);
        CaraTest::areEqual(expectedOutput, run.output);
        CaraTest::areEqual("c:/project/main.cara", checkedPath);
    }

    static void CheckIsLoggedWithTheCountsAndTheDuration()
    {
        const auto log = LogOfOpenedFile({
            .json =
                R"({"files":[{"path":"a.cara","diagnostics":[{"severity":1},{"severity":2}]},)"
                R"({"path":"b.cara","diagnostics":[{"severity":1}]},{"path":"c.cara","diagnostics":[]}],)"
                R"("error":null,"warnings":[]})",
            .duration = std::chrono::milliseconds(21),
        });
        const auto nativePath = std::filesystem::path("c:/project/main.cara").make_preferred().string();
        CaraTest::areEqual("check " + nativePath + ": 2 errors, 1 warning in 3 files, 21 ms\n", log);
    }

    static void InputThatEndsBeforeExitStopsTheServerWithExitCodeOne()
    {
        const auto run = RunLoop(Caracal::formatLspMessage(Initialize), 4096, NoCheck);
        CaraTest::areEqual(Caracal::formatLspMessage(InitializeReply), run.output);
        CaraTest::areEqual(1, run.exitCode);
    }

    static void BrokenHeaderStopsTheServerWithExitCodeOne()
    {
        const auto run = RunLoop("Content-Type: text\r\n\r\n{}", 4096, NoCheck);
        CaraTest::areEqual("", run.output);
        CaraTest::areEqual(1, run.exitCode);
    }
}

static auto tests =
{
    CaraTest::addTest("MessagesSplitOverManyReadsAreAnswered", MessagesSplitOverManyReadsAreAnswered),
    CaraTest::addTest("OpenedFileIsCheckedAndPublished", OpenedFileIsCheckedAndPublished),
    CaraTest::addTest("CheckIsLoggedWithTheCountsAndTheDuration", CheckIsLoggedWithTheCountsAndTheDuration),
    CaraTest::addTest("InputThatEndsBeforeExitStopsTheServerWithExitCodeOne", InputThatEndsBeforeExitStopsTheServerWithExitCodeOne),
    CaraTest::addTest("BrokenHeaderStopsTheServerWithExitCodeOne", BrokenHeaderStopsTheServerWithExitCodeOne),
};
