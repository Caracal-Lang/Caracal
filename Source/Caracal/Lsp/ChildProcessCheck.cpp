#include <Caracal/Lsp/ChildProcessCheck.h>

#include <llvm/Support/Program.h>

#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

namespace Caracal
{
    static std::string Utf8Path(const std::filesystem::path& path)
    {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    std::string checkInChildProcess(
        const std::filesystem::path& executablePath,
        const std::filesystem::path& projectDirectory,
        const std::filesystem::path& outputFilePath)
    {
        std::error_code errorCode;
        std::filesystem::remove(outputFilePath, errorCode);

        const auto program = Utf8Path(executablePath);
        const auto project = Utf8Path(projectDirectory);
        const auto output = Utf8Path(outputFilePath);
        const llvm::StringRef arguments[] = { program, "check", project, "-json" };

        const std::optional<llvm::StringRef> redirects[] = {
            llvm::StringRef(),
            llvm::StringRef(output),
            llvm::StringRef(),
        };
        llvm::sys::ExecuteAndWait(program, arguments, std::nullopt, redirects);

        std::ifstream file(outputFilePath, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
}
