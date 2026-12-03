#include <Caracal/Lsp/LanguageServer.h>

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

    static nlohmann::ordered_json InitializeResult()
    {
        const nlohmann::ordered_json textDocumentSync = {
            { "openClose", true },
            { "change", TextDocumentSyncNone },
            { "save", true },
        };
        return { { "capabilities", { { "textDocumentSync", textDocumentSync } } } };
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
            m_isCheckDue = true;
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
