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

    using CheckFunction = std::function<CheckResult(const std::filesystem::path& checkPath, const std::vector<SourceOverlay>& overlays)>;

    struct CARACAL_API OpenDocument
    {
        int version = 0;
        std::string text;
        std::optional<std::filesystem::path> checkPath;
    };

    struct CARACAL_API PendingCheck
    {
        std::chrono::milliseconds time{};
        std::string eventUri;
    };

    struct CARACAL_API CompletedCheck
    {
        std::filesystem::path checkPath;
        std::string eventUri;
        std::map<std::string, int> versions;
        CheckResult result;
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
        [[nodiscard]] std::optional<std::chrono::milliseconds> nextCheckTime() const;

        // 0 if shutdown came before exit, otherwise 1
        [[nodiscard]] std::optional<int> exitCode() const;

    private:
        void publishCheckFailure(const CompletedCheck& check);
        void scheduleCheck(const std::optional<std::filesystem::path>& checkPath, const std::string& eventUri, std::chrono::milliseconds time);
        void handleChangedFiles(const std::vector<std::string>& uris, std::chrono::milliseconds now);
        void updateCheckPaths(const std::string& eventUri, std::chrono::milliseconds now);
        void clearCheckPath(const std::filesystem::path& checkPath);
        [[nodiscard]] std::optional<std::filesystem::path> documentCheckPath(const std::string& uri) const;
        [[nodiscard]] std::vector<SourceOverlay> openDocumentOverlays() const;
        [[nodiscard]] std::map<std::string, int> openDocumentVersions(const std::filesystem::path& checkPath) const;

        CheckFunction m_checkFunction;
        std::map<std::string, OpenDocument> m_openDocuments;
        std::map<std::filesystem::path, PendingCheck> m_pendingChecks;
        std::optional<CompletedCheck> m_completedCheck;
        std::map<std::filesystem::path, std::set<std::string>> m_urisWithDiagnostics;
        std::vector<std::string> m_messagesToSend;
        std::vector<std::string> m_logLines;
        bool m_shutdownReceived = false;
        std::optional<int> m_exitCode;
    };
}
