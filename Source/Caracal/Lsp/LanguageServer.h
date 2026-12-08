#pragma once

#include <Caracal/API.h>
#include <Caracal/Lsp/CheckResult.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Caracal
{
    using CheckFunction = std::function<CheckResult(const std::filesystem::path& projectDirectory)>;

    class CARACAL_API LanguageServer
    {
    public:
        explicit LanguageServer(CheckFunction checkFunction);

        void handleMessage(std::string_view content);
        void runCheck();
        [[nodiscard]] std::vector<std::string> takeMessagesToSend();
        [[nodiscard]] std::vector<std::string> takeLogLines();
        [[nodiscard]] bool isCheckDue() const;

        // 0 if shutdown came before exit, otherwise 1
        [[nodiscard]] std::optional<int> exitCode() const;

    private:
        void publishCheckFailure(const CheckResult& checkResult);

        CheckFunction m_checkFunction;
        std::optional<std::filesystem::path> m_workspaceFolder;
        std::optional<std::string> m_lastEventUri;
        std::set<std::string> m_urisWithDiagnostics;
        std::vector<std::string> m_messagesToSend;
        std::vector<std::string> m_logLines;
        bool m_isCheckDue = false;
        bool m_shutdownReceived = false;
        std::optional<int> m_exitCode;
    };
}
