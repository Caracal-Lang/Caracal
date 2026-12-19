#include <Caracal/Lsp/LanguageServer.h>
#include <Caracal/Lsp/FileUri.h>
#include <Caracal/Project/ProjectLoader.h>
#include <Caracal/Text/File.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <utility>

namespace Caracal
{
    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#errorCodes
    static constexpr int ParseError = -32700;
    static constexpr int MethodNotFound = -32601;

    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#textDocumentSyncKind
    static constexpr int TextDocumentSyncFull = 1;

    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#diagnosticSeverity
    static constexpr int DiagnosticSeverityError = 1;
    static constexpr int DiagnosticSeverityWarning = 2;

    static std::string MessageText(const nlohmann::ordered_json& message)
    {
        return message.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
    }

    static std::string ResultMessage(const nlohmann::ordered_json& id, nlohmann::ordered_json result)
    {
        return MessageText({ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } });
    }

    static std::string ErrorMessage(const nlohmann::ordered_json& id, int code, const std::string& text)
    {
        return MessageText({
            { "jsonrpc", "2.0" },
            { "id", id },
            { "error", { { "code", code }, { "message", text } } },
        });
    }

    static std::string PublishDiagnosticsMessage(const std::string& uri, const nlohmann::ordered_json& diagnostics)
    {
        return MessageText({
            { "jsonrpc", "2.0" },
            { "method", "textDocument/publishDiagnostics" },
            { "params", { { "uri", uri }, { "diagnostics", diagnostics } } },
        });
    }

    static void ChangeRelatedPathsToUris(nlohmann::ordered_json& diagnostics, const std::filesystem::path& directory)
    {
        for (auto& diagnostic : diagnostics)
        {
            if (!diagnostic.is_object() || !diagnostic.contains("relatedInformation") || !diagnostic["relatedInformation"].is_array())
                continue;

            for (auto& information : diagnostic["relatedInformation"])
            {
                if (!information.is_object() || !information.contains("location"))
                    continue;

                const auto& location = information["location"];
                if (!location.is_object() || !location.contains("path") || !location["path"].is_string())
                    continue;

                const auto path = directory / File::pathFromUtf8(location["path"].get<std::string>());
                information["location"] = {
                    { "uri", fileUriFromPath(path) },
                    { "range", location.value("range", nlohmann::ordered_json::object()) },
                };
            }
        }
    }

    static bool IsCaraFile(const std::filesystem::path& path)
    {
        return path.extension() == ".cara";
    }

    static std::optional<std::filesystem::path> CheckPathOfFile(const std::filesystem::path& filePath)
    {
        auto projectDirectory = findProjectDirectoryForFile(filePath);
        if (projectDirectory.has_value())
            return projectDirectory;

        if (IsCaraFile(filePath))
            return filePath;

        return std::nullopt;
    }

    static std::optional<std::filesystem::path> FindCheckPath(const std::string& uri)
    {
        const auto filePath = pathFromFileUri(uri);
        if (!filePath.has_value())
            return std::nullopt;

        return CheckPathOfFile(filePath.value());
    }

    static bool IsCurrentCheckPath(const std::filesystem::path& checkPath)
    {
        auto filePath = checkPath;
        if (!IsCaraFile(checkPath))
            filePath = checkPath / "caracal.json";

        return CheckPathOfFile(filePath) == checkPath;
    }

    static bool IsProjectFileUri(const std::string& uri)
    {
        const auto filePath = pathFromFileUri(uri);
        return filePath.has_value() && filePath->filename() == "caracal.json";
    }

    static std::vector<std::string> ChangedFileUris(const nlohmann::ordered_json& message)
    {
        std::vector<std::string> uris{};
        const auto params = message.find("params");
        if (params == message.end() || !params->is_object())
            return uris;

        const auto changes = params->find("changes");
        if (changes == params->end() || !changes->is_array())
            return uris;

        for (const auto& change : *changes)
        {
            if (change.is_object() && change.contains("uri") && change["uri"].is_string())
            {
                uris.push_back(change["uri"].get<std::string>());
            }
        }

        return uris;
    }

    static std::filesystem::path DirectoryOfCheckPath(const std::filesystem::path& checkPath)
    {
        if (IsCaraFile(checkPath))
            return checkPath.parent_path();

        return checkPath;
    }

    static const nlohmann::ordered_json* TextDocument(const nlohmann::ordered_json& message)
    {
        const auto params = message.find("params");
        if (params == message.end() || !params->is_object())
            return nullptr;

        const auto document = params->find("textDocument");
        if (document == params->end() || !document->is_object())
            return nullptr;

        return &*document;
    }

    static std::optional<std::string> DocumentUri(const nlohmann::ordered_json& message)
    {
        const auto document = TextDocument(message);
        if (document == nullptr)
            return std::nullopt;

        const auto uri = document->find("uri");
        if (uri == document->end() || !uri->is_string())
            return std::nullopt;

        return uri->get<std::string>();
    }

    static std::optional<OpenDocument> OpenedDocument(const nlohmann::ordered_json& message)
    {
        const auto document = TextDocument(message);
        if (document == nullptr)
            return std::nullopt;

        const auto version = document->find("version");
        const auto text = document->find("text");
        if (version == document->end() || !version->is_number_integer() || text == document->end() || !text->is_string())
            return std::nullopt;

        return OpenDocument{ .version = version->get<int>(), .text = text->get<std::string>() };
    }

    static std::optional<OpenDocument> ChangedDocument(const nlohmann::ordered_json& message)
    {
        const auto document = TextDocument(message);
        if (document == nullptr)
            return std::nullopt;

        const auto version = document->find("version");
        if (version == document->end() || !version->is_number_integer())
            return std::nullopt;

        const auto& params = message["params"];
        const auto changes = params.find("contentChanges");
        if (changes == params.end() || !changes->is_array() || changes->empty())
            return std::nullopt;

        const auto& change = changes->back();
        if (!change.is_object() || !change.contains("text") || !change["text"].is_string())
            return std::nullopt;

        return OpenDocument{ .version = version->get<int>(), .text = change["text"].get<std::string>() };
    }

    static nlohmann::ordered_json FirstLineDiagnostic(const std::string& code, const std::string& message)
    {
        const nlohmann::ordered_json position = { { "line", 0 }, { "character", 0 } };
        return {
            { "range", { { "start", position }, { "end", position } } },
            { "severity", DiagnosticSeverityError },
            { "code", code },
            { "source", "caracal" },
            { "message", message },
        };
    }

    static nlohmann::ordered_json CheckFailureDiagnostic(const CheckResult& checkResult)
    {
        if (checkResult.status == CheckStatus::TimedOut)
        {
            const auto message = std::format("The check of this project took more than {} seconds and was stopped.", CheckTimeout.count());
            return FirstLineDiagnostic("timeout", message);
        }

        const auto message = std::format(
            "The compiler stopped with an internal error while it checked this project (exit code 0x{:08X}). "
            "Save your files and report the code that caused it.",
            static_cast<uint32_t>(checkResult.exitCode));
        return FirstLineDiagnostic("internal", message);
    }

    static std::string CountText(size_t count, std::string_view word)
    {
        auto text = std::to_string(count) + " " + std::string(word);
        if (count != 1)
        {
            text += "s";
        }

        return text;
    }

    static std::string CheckLogText(const nlohmann::ordered_json& files, std::chrono::milliseconds duration)
    {
        size_t errorCount = 0;
        size_t warningCount = 0;
        for (const auto& file : files)
        {
            const auto diagnostics = file.find("diagnostics");
            if (diagnostics == file.end() || !diagnostics->is_array())
                continue;

            for (const auto& diagnostic : *diagnostics)
            {
                if (!diagnostic.is_object())
                    continue;

                const auto severity = diagnostic.value("severity", 0);
                if (severity == DiagnosticSeverityError)
                {
                    errorCount++;
                }
                else if (severity == DiagnosticSeverityWarning)
                {
                    warningCount++;
                }
            }
        }

        return std::format(
            "{}, {} in {}, {} ms",
            CountText(errorCount, "error"),
            CountText(warningCount, "warning"),
            CountText(files.size(), "file"),
            duration.count());
    }

    static std::string CheckFailureLogText(const CheckResult& checkResult)
    {
        if (checkResult.status == CheckStatus::TimedOut)
            return std::format("the check took more than {} seconds and was stopped", CheckTimeout.count());

        return std::format(
            "the compiler stopped with exit code 0x{:08X}",
            static_cast<uint32_t>(checkResult.exitCode));
    }

    static std::string NativePathText(std::filesystem::path path)
    {
        return File::utf8FromPath(path.make_preferred());
    }

    static nlohmann::ordered_json InitializeResult()
    {
        const nlohmann::ordered_json textDocumentSync = {
            { "openClose", true },
            { "change", TextDocumentSyncFull },
            { "save", true },
        };
        return { { "capabilities", { { "textDocumentSync", textDocumentSync } } } };
    }

    LanguageServer::LanguageServer(CheckFunction checkFunction)
        : m_checkFunction(std::move(checkFunction))
    {
    }

    void LanguageServer::runCheck()
    {
        const auto nextCheck = std::ranges::min_element(m_pendingChecks, {}, [](const auto& entry) { return entry.second.time; });
        if (nextCheck == m_pendingChecks.end())
            return;

        auto checkPath = nextCheck->first;
        auto eventUri = nextCheck->second.eventUri;
        m_pendingChecks.erase(nextCheck);

        auto versions = openDocumentVersions(checkPath);
        auto result = m_checkFunction(checkPath, openDocumentOverlays());
        m_completedCheck = CompletedCheck{
            .checkPath = std::move(checkPath),
            .eventUri = std::move(eventUri),
            .versions = std::move(versions),
            .result = std::move(result),
        };
    }

    void LanguageServer::publishCheckResult()
    {
        if (!m_completedCheck.has_value())
            return;

        const auto check = std::exchange(m_completedCheck, std::nullopt).value();
        const auto& checkResult = check.result;
        const auto logPrefix = "check " + NativePathText(check.checkPath) + ": ";
        if (openDocumentVersions(check.checkPath) != check.versions)
        {
            m_logLines.push_back(logPrefix + "the server skips the result because the text changed during the check");
            return;
        }

        if (checkResult.status != CheckStatus::Checked)
        {
            m_logLines.push_back(logPrefix + CheckFailureLogText(checkResult));
            publishCheckFailure(check);
            return;
        }

        auto result = nlohmann::ordered_json::parse(checkResult.json, nullptr, false);
        if (!result.is_object() || !result.contains("files") || !result["files"].is_array())
            return;

        std::set<std::string> publishedUris;
        std::set<std::string> urisWithDiagnostics;
        for (auto& file : result["files"])
        {
            if (!file.is_object() || !file.contains("path") || !file["path"].is_string())
                continue;

            const auto diagnostics = file.find("diagnostics");
            if (diagnostics == file.end() || !diagnostics->is_array())
                continue;

            const auto directory = DirectoryOfCheckPath(check.checkPath);
            const auto path = directory / File::pathFromUtf8(file["path"].get<std::string>());
            const auto uri = fileUriFromPath(path);
            ChangeRelatedPathsToUris(*diagnostics, directory);
            m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, *diagnostics));
            publishedUris.insert(uri);
            if (!diagnostics->empty())
            {
                urisWithDiagnostics.insert(uri);
            }
        }

        auto& previousUris = m_urisWithDiagnostics[check.checkPath];
        for (const auto& uri : previousUris)
        {
            if (!publishedUris.contains(uri))
            {
                m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, nlohmann::ordered_json::array()));
            }
        }

        previousUris = std::move(urisWithDiagnostics);
        m_logLines.push_back(logPrefix + CheckLogText(result["files"], checkResult.duration));
    }

    void LanguageServer::publishCheckFailure(const CompletedCheck& check)
    {
        const auto& uri = check.eventUri;
        const auto diagnostics = nlohmann::ordered_json::array({ CheckFailureDiagnostic(check.result) });
        m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, diagnostics));

        auto& previousUris = m_urisWithDiagnostics[check.checkPath];
        for (const auto& otherUri : previousUris)
        {
            if (otherUri != uri)
            {
                m_messagesToSend.push_back(PublishDiagnosticsMessage(otherUri, nlohmann::ordered_json::array()));
            }
        }

        previousUris = { uri };
    }

    void LanguageServer::scheduleCheck(
        const std::optional<std::filesystem::path>& checkPath,
        const std::string& eventUri,
        std::chrono::milliseconds time)
    {
        if (checkPath.has_value())
        {
            m_pendingChecks[checkPath.value()] = { .time = time, .eventUri = eventUri };
        }
    }

    void LanguageServer::handleChangedFiles(const std::vector<std::string>& uris, std::chrono::milliseconds now)
    {
        for (const auto& uri : uris)
        {
            if (IsProjectFileUri(uri))
                updateCheckPaths(uri, now);

            // didSave triggers check for open files
            if (m_openDocuments.contains(uri))
                continue;

            const auto checkPath = documentCheckPath(uri);
            if (checkPath.has_value() && IsCaraFile(checkPath.value()) && !m_urisWithDiagnostics.contains(checkPath.value()))
                continue;

            scheduleCheck(checkPath, uri, now);
        }
    }

    void LanguageServer::updateCheckPaths(const std::string& eventUri, std::chrono::milliseconds now)
    {
        std::set<std::filesystem::path> checkPaths{};
        if (m_completedCheck.has_value())
        {
            const auto& checkPath = m_completedCheck->checkPath;
            m_logLines.push_back("check " + NativePathText(checkPath) + ": the server skips the result because a caracal.json changed during the check");
            checkPaths.insert(checkPath);
            m_completedCheck.reset();
        }

        for (auto& [uri, document] : m_openDocuments)
        {
            if (document.checkPath.has_value())
                checkPaths.insert(document.checkPath.value());

            document.checkPath = FindCheckPath(uri);
            if (document.checkPath.has_value())
                checkPaths.insert(document.checkPath.value());
        }

        for (const auto& [checkPath, uris] : m_urisWithDiagnostics)
        {
            checkPaths.insert(checkPath);
        }

        for (const auto& [checkPath, pendingCheck] : m_pendingChecks)
        {
            checkPaths.insert(checkPath);
        }

        for (const auto& checkPath : checkPaths)
        {
            if (IsCurrentCheckPath(checkPath))
            {
                scheduleCheck(checkPath, eventUri, now);
            }
            else
            {
                clearCheckPath(checkPath);
            }
        }
    }

    void LanguageServer::clearCheckPath(const std::filesystem::path& checkPath)
    {
        m_pendingChecks.erase(checkPath);
        const auto uris = m_urisWithDiagnostics.find(checkPath);
        if (uris == m_urisWithDiagnostics.end())
            return;

        for (const auto& uri : uris->second)
        {
            m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, nlohmann::ordered_json::array()));
        }

        m_urisWithDiagnostics.erase(uris);
    }

    std::optional<std::filesystem::path> LanguageServer::documentCheckPath(const std::string& uri) const
    {
        const auto document = m_openDocuments.find(uri);
        if (document != m_openDocuments.end())
            return document->second.checkPath;

        return FindCheckPath(uri);
    }

    std::map<std::string, int> LanguageServer::openDocumentVersions(const std::filesystem::path& checkPath) const
    {
        std::map<std::string, int> versions{};
        for (const auto& [uri, document] : m_openDocuments)
        {
            if (document.checkPath == checkPath)
            {
                versions[uri] = document.version;
            }
        }

        return versions;
    }

    std::vector<SourceOverlay> LanguageServer::openDocumentOverlays() const
    {
        std::vector<SourceOverlay> overlays{};
        for (const auto& [uri, document] : m_openDocuments)
        {
            const auto path = pathFromFileUri(uri);
            if (path.has_value())
            {
                overlays.push_back({ path.value(), document.text });
            }
        }

        return overlays;
    }

    void LanguageServer::handleMessage(std::string_view content, std::chrono::milliseconds now)
    {
        const auto message = nlohmann::ordered_json::parse(content, nullptr, false);
        if (message.is_discarded() || !message.is_object())
        {
            m_messagesToSend.push_back(ErrorMessage(nullptr, ParseError, "The message is not valid JSON"));
            return;
        }

        // a message with no method is a response
        // the server ignores responses
        const auto methodIterator = message.find("method");
        if (methodIterator == message.end() || !methodIterator->is_string())
            return;

        const auto method = methodIterator->get<std::string>();
        const auto idIterator = message.find("id");
        if (idIterator != message.end())
        {
            if (method == "initialize")
            {
                m_messagesToSend.push_back(ResultMessage(*idIterator, InitializeResult()));
            }
            else if (method == "shutdown")
            {
                m_shutdownReceived = true;
                m_messagesToSend.push_back(ResultMessage(*idIterator, nullptr));
            }
            else
            {
                const auto text = "The method " + method + " is not supported";
                m_messagesToSend.push_back(ErrorMessage(*idIterator, MethodNotFound, text));
            }

            return;
        }

        if (method == "exit")
        {
            if (m_shutdownReceived)
            {
                m_exitCode = 0;
            }
            else
            {
                m_exitCode = 1;
            }
        }
        else if (method == "textDocument/didOpen" || method == "textDocument/didSave")
        {
            const auto uri = DocumentUri(message);
            if (!uri.has_value())
                return;

            if (method == "textDocument/didOpen")
            {
                auto document = OpenedDocument(message);
                if (document.has_value())
                {
                    document->checkPath = FindCheckPath(uri.value());
                    m_openDocuments[uri.value()] = std::move(document.value());
                }
            }

            scheduleCheck(documentCheckPath(uri.value()), uri.value(), now);
        }
        else if (method == "textDocument/didChange")
        {
            const auto uri = DocumentUri(message);
            auto document = ChangedDocument(message);
            if (uri.has_value() && document.has_value())
            {
                const auto checkPath = documentCheckPath(uri.value());
                document->checkPath = checkPath;
                m_openDocuments[uri.value()] = std::move(document.value());
                scheduleCheck(checkPath, uri.value(), now + CheckPause);
            }
        }
        else if (method == "textDocument/didClose")
        {
            const auto uri = DocumentUri(message);
            if (!uri.has_value())
                return;

            const auto checkPath = documentCheckPath(uri.value());
            m_openDocuments.erase(uri.value());
            scheduleCheck(checkPath, uri.value(), now);
        }
        else if (method == "workspace/didChangeWatchedFiles")
        {
            handleChangedFiles(ChangedFileUris(message), now);
        }
    }

    std::vector<std::string> LanguageServer::takeMessagesToSend()
    {
        return std::exchange(m_messagesToSend, {});
    }

    std::vector<std::string> LanguageServer::takeLogLines()
    {
        return std::exchange(m_logLines, {});
    }

    bool LanguageServer::isCheckDue(std::chrono::milliseconds now) const
    {
        const auto time = nextCheckTime();
        return time.has_value() && now >= time.value();
    }

    std::optional<std::chrono::milliseconds> LanguageServer::nextCheckTime() const
    {
        std::optional<std::chrono::milliseconds> earliestTime{};
        for (const auto& [checkPath, pendingCheck] : m_pendingChecks)
        {
            if (!earliestTime.has_value() || pendingCheck.time < earliestTime.value())
            {
                earliestTime = pendingCheck.time;
            }
        }

        return earliestTime;
    }

    std::optional<int> LanguageServer::exitCode() const
    {
        return m_exitCode;
    }
}
