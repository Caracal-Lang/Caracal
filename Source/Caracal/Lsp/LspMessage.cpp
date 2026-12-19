#include <Caracal/Lsp/LspMessage.h>

#include <charconv>
#include <optional>

namespace Caracal
{
    static constexpr std::string_view HeaderEnd = "\r\n\r\n";
    static constexpr std::string_view LineEnd = "\r\n";
    static constexpr std::string_view ContentLengthName = "Content-Length:";

    static std::optional<std::string_view> ContentLengthValue(std::string_view header)
    {
        size_t lineStart = 0;
        while (lineStart < header.size())
        {
            auto lineEnd = header.find(LineEnd, lineStart);
            if (lineEnd == std::string_view::npos)
            {
                lineEnd = header.size();
            }

            auto line = header.substr(lineStart, lineEnd - lineStart);
            lineStart = lineEnd + LineEnd.size();
            if (!line.starts_with(ContentLengthName))
                continue;

            line.remove_prefix(ContentLengthName.size());
            while (!line.empty() && line.front() == ' ')
            {
                line.remove_prefix(1);
            }

            return line;
        }

        return std::nullopt;
    }

    static std::optional<size_t> ParseContentLength(std::string_view value)
    {
        size_t length = 0;
        const auto valueEnd = value.data() + value.size();
        const auto [end, errorCode] = std::from_chars(value.data(), valueEnd, length);
        if (value.empty() || errorCode != std::errc() || end != valueEnd)
            return std::nullopt;

        return length;
    }

    static LspReadResult ReadError(std::string error)
    {
        return { .status = LspReadStatus::Error, .error = std::move(error) };
    }

    void LspMessageReader::append(std::string_view bytes)
    {
        m_buffer += bytes;
    }

    // after an error, each call of next returns the same error
    LspReadResult LspMessageReader::next()
    {
        const auto headerEnd = m_buffer.find(HeaderEnd);
        if (headerEnd == std::string::npos)
            return {};

        const auto header = std::string_view(m_buffer).substr(0, headerEnd);
        const auto value = ContentLengthValue(header);
        if (!value.has_value())
            return ReadError("The LSP message header has no Content-Length");

        const auto contentLength = ParseContentLength(value.value());
        if (!contentLength.has_value())
        {
            const auto quotedValue = "\"" + std::string(value.value()) + "\"";
            return ReadError("The Content-Length " + quotedValue + " of the LSP message header is not a number");
        }

        const auto contentStart = headerEnd + HeaderEnd.size();
        if (m_buffer.size() - contentStart < contentLength.value())
            return {};

        LspReadResult result{
            .status = LspReadStatus::Message,
            .content = m_buffer.substr(contentStart, contentLength.value()),
        };
        m_buffer.erase(0, contentStart + contentLength.value());
        return result;
    }

    std::string formatLspMessage(std::string_view content)
    {
        auto message = std::string(ContentLengthName) + " " + std::to_string(content.size()) + std::string(HeaderEnd);
        message += content;
        return message;
    }
}
