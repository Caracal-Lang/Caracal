#pragma once

#include <Caracal/API.h>
#include <Caracal/Lsp/CheckResult.h>
#include <Caracal/Project/SourceOverlays.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Caracal
{
    inline constexpr std::chrono::milliseconds CheckPause{ 150 };

    using CheckFunction = std::function<CheckResult(const std::filesystem::path& projectDirectory, const std::vector<SourceOverlay>& overlays)>;

    struct CARACAL_API OpenDocument
    {
        int version = 0;
        std::string text;
    };

    class CARACAL_API LanguageServer
    {
    public:
        explicit LanguageServer(CheckFunction checkFunction);

        void handleMessage(std::string_view content, std::chrono::milliseconds now);
        void runCheck();
        void publishCheckResult();
        [[nodiscard]] std::vector<std::string> takeMessagesToSend();
        [[nodiscard]] std::vector<std::string> takeLogLines();
        [[nodiscard]] bool isCheckDue(std::chrono::milliseconds now) const;
        [[nodiscard]] std::optional<std::chrono::milliseconds> checkTime() const;

        // 0 if shutdown came before exit, otherwise 1
        [[nodiscard]] std::optional<int> exitCode() const;

    private:
        void publishCheckFailure(const CheckResult& checkResult);
        void scheduleCheck(std::chrono::milliseconds time);
        [[nodiscard]] std::vector<SourceOverlay> openDocumentOverlays() const;
        [[nodiscard]] std::map<std::string, int> openDocumentVersions() const;

        CheckFunction m_checkFunction;
        std::optional<std::filesystem::path> m_workspaceFolder;
        std::optional<std::string> m_lastEventUri;
        std::map<std::string, OpenDocument> m_openDocuments;
        std::set<std::string> m_urisWithDiagnostics;
        std::vector<std::string> m_messagesToSend;
        std::vector<std::string> m_logLines;
        std::optional<std::chrono::milliseconds> m_checkTime;
        std::optional<CheckResult> m_checkResult;
        std::map<std::string, int> m_checkedVersions;
        bool m_shutdownReceived = false;
        std::optional<int> m_exitCode;
    };
}
