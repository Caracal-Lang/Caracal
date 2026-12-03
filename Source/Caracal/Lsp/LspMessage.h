#pragma once

#include <Caracal/API.h>
#include <string>
#include <string_view>

namespace Caracal
{
    enum class LspReadStatus
    {
        Message,
        NeedMoreBytes,
        Error,
    };

    struct CARACAL_API LspReadResult
    {
        LspReadStatus status = LspReadStatus::NeedMoreBytes;
        std::string content;
        std::string error;
    };

    // https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#headerPart
    class CARACAL_API LspMessageReader
    {
    public:
        void append(std::string_view bytes);
        [[nodiscard]] LspReadResult next();

    private:
        std::string m_buffer;
    };

    [[nodiscard]] CARACAL_API std::string formatLspMessage(std::string_view content);
}
