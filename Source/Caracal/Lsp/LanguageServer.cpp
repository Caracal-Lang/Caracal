#include <Caracal/Lsp/LanguageServer.h>
#include <Caracal/Lsp/FileUri.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <format>
#include <utility>

namespace Caracal
{
    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#errorCodes
    static constexpr int ParseError = -32700;
    static constexpr int MethodNotFound = -32601;

    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#textDocumentSyncKind
    static constexpr int TextDocumentSyncNone = 0;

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

    static std::optional<std::filesystem::path> WorkspaceFolder(const nlohmann::ordered_json& params)
    {
        if (!params.is_object())
            return std::nullopt;

        const auto folders = params.find("workspaceFolders");
        if (folders != params.end() && folders->is_array() && !folders->empty())
        {
            const auto& folder = folders->front();
            if (folder.is_object() && folder.contains("uri") && folder["uri"].is_string())
                return pathFromFileUri(folder["uri"].get<std::string>());
        }

        const auto rootUri = params.find("rootUri");
        if (rootUri != params.end() && rootUri->is_string())
            return pathFromFileUri(rootUri->get<std::string>());

        return std::nullopt;
    }

    static std::optional<std::string> DocumentUri(const nlohmann::ordered_json& message)
    {
        const auto params = message.find("params");
        if (params == message.end() || !params->is_object())
            return std::nullopt;

        const auto document = params->find("textDocument");
        if (document == params->end() || !document->is_object())
            return std::nullopt;

        const auto uri = document->find("uri");
        if (uri == document->end() || !uri->is_string())
            return std::nullopt;

        return uri->get<std::string>();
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

    static std::string FolderText(std::filesystem::path folder)
    {
        const auto text = folder.make_preferred().u8string();
        return std::string(text.begin(), text.end());
    }

    static std::filesystem::path PathFromUtf8(const std::string& text)
    {
        return std::filesystem::path(std::u8string(text.begin(), text.end()));
    }

    static nlohmann::ordered_json InitializeResult()
    {
        const nlohmann::ordered_json textDocumentSync = {
            { "openClose", true },
            { "change", TextDocumentSyncNone },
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
        m_isCheckDue = false;
        if (!m_workspaceFolder.has_value())
            return;

        const auto checkResult = m_checkFunction(m_workspaceFolder.value());
        const auto logPrefix = "check " + FolderText(m_workspaceFolder.value()) + ": ";
        if (checkResult.status != CheckStatus::Checked)
        {
            m_logLines.push_back(logPrefix + CheckFailureLogText(checkResult));
            publishCheckFailure(checkResult);
            return;
        }

        const auto result = nlohmann::ordered_json::parse(checkResult.json, nullptr, false);
        if (!result.is_object() || !result.contains("files") || !result["files"].is_array())
            return;

        std::set<std::string> publishedUris;
        std::set<std::string> urisWithDiagnostics;
        for (const auto& file : result["files"])
        {
            if (!file.is_object() || !file.contains("path") || !file["path"].is_string())
                continue;

            const auto diagnostics = file.find("diagnostics");
            if (diagnostics == file.end() || !diagnostics->is_array())
                continue;

            const auto path = m_workspaceFolder.value() / PathFromUtf8(file["path"].get<std::string>());
            const auto uri = fileUriFromPath(path);
            m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, *diagnostics));
            publishedUris.insert(uri);
            if (!diagnostics->empty())
            {
                urisWithDiagnostics.insert(uri);
            }
        }

        for (const auto& uri : m_urisWithDiagnostics)
        {
            if (!publishedUris.contains(uri))
            {
                m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, nlohmann::ordered_json::array()));
            }
        }

        m_urisWithDiagnostics = std::move(urisWithDiagnostics);
        m_logLines.push_back(logPrefix + CheckLogText(result["files"], checkResult.duration));
    }

    void LanguageServer::publishCheckFailure(const CheckResult& checkResult)
    {
        if (!m_lastEventUri.has_value())
            return;

        const auto& uri = m_lastEventUri.value();
        const auto diagnostics = nlohmann::ordered_json::array({ CheckFailureDiagnostic(checkResult) });
        m_messagesToSend.push_back(PublishDiagnosticsMessage(uri, diagnostics));
        for (const auto& otherUri : m_urisWithDiagnostics)
        {
            if (otherUri != uri)
            {
                m_messagesToSend.push_back(PublishDiagnosticsMessage(otherUri, nlohmann::ordered_json::array()));
            }
        }

        m_urisWithDiagnostics = { uri };
    }

    void LanguageServer::handleMessage(std::string_view content)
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
                m_workspaceFolder = WorkspaceFolder(message.value("params", nlohmann::ordered_json()));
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
            if (uri.has_value())
            {
                m_lastEventUri = uri;
            }

            if (m_workspaceFolder.has_value())
            {
                m_isCheckDue = true;
            }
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

    bool LanguageServer::isCheckDue() const
    {
        return m_isCheckDue;
    }

    std::optional<int> LanguageServer::exitCode() const
    {
        return m_exitCode;
    }
}
