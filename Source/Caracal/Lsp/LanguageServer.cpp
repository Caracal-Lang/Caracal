#include <Caracal/Lsp/LanguageServer.h>
#include <Caracal/Lsp/FileUri.h>

#include <nlohmann/json.hpp>

#include <utility>

namespace Caracal
{
    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#errorCodes
    static constexpr int ParseError = -32700;
    static constexpr int MethodNotFound = -32601;

    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#textDocumentSyncKind
    static constexpr int TextDocumentSyncNone = 0;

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

        const auto checkJson = m_checkFunction(m_workspaceFolder.value());
        const auto result = nlohmann::ordered_json::parse(checkJson, nullptr, false);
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

    bool LanguageServer::isCheckDue() const
    {
        return m_isCheckDue;
    }

    std::optional<int> LanguageServer::exitCode() const
    {
        return m_exitCode;
    }
}
