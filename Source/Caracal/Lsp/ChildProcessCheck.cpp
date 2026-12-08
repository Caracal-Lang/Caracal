#include <Caracal/Lsp/ChildProcessCheck.h>
#include <Caracal/Text/File.h>

#include <llvm/Support/Program.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Caracal
{
    static CheckResult RunCheckCommand(
        const std::vector<std::string>& command,
        const std::filesystem::path& outputFilePath,
        std::chrono::seconds timeout)
    {
        std::error_code errorCode;
        std::filesystem::remove(outputFilePath, errorCode);

        const auto output = File::utf8FromPath(outputFilePath);
        const std::vector<llvm::StringRef> arguments(command.begin(), command.end());
        const std::optional<llvm::StringRef> redirects[] = {
            llvm::StringRef(),
            llvm::StringRef(output),
            llvm::StringRef(),
        };
        const auto start = std::chrono::steady_clock::now();
        const auto secondsToWait = static_cast<unsigned>(timeout.count());
        const auto exitCode = llvm::sys::ExecuteAndWait(command.front(), arguments, std::nullopt, redirects, secondsToWait);
        const auto elapsed = std::chrono::steady_clock::now() - start;

        std::ifstream file(outputFilePath, std::ios::binary);
        auto json = std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());

        CheckResult result;
        result.duration = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed);
        if ((exitCode == 0 || exitCode == 1) && nlohmann::json::accept(json))
        {
            result.status = CheckStatus::Checked;
            result.json = std::move(json);
        }
        
        // ExecuteAndWait returns -2 for a timeout or a crash
        else if (elapsed >= timeout)
        {
            result.status = CheckStatus::TimedOut;
        }
        else
        {
            result.status = CheckStatus::Crashed;
            result.exitCode = exitCode;
        }

        return result;
    }

    CheckResult checkInChildProcess(
        const std::filesystem::path& executablePath,
        const std::filesystem::path& projectDirectory,
        const std::vector<SourceOverlay>& overlays,
        const std::filesystem::path& sessionDirectory)
    {
        const auto overlaysFilePath = sessionDirectory / "overlays.json";
        if (!writeSourceOverlays(overlaysFilePath, overlays))
        {
            std::error_code errorCode;
            std::filesystem::remove(overlaysFilePath, errorCode);
        }

        const std::vector<std::string> command = {
            File::utf8FromPath(executablePath),
            "check",
            File::utf8FromPath(projectDirectory),
            "-json",
            "-overlays",
            File::utf8FromPath(overlaysFilePath),
        };
        return RunCheckCommand(command, sessionDirectory / "check.json", CheckTimeout);
    }
}
