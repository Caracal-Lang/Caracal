#pragma once

#include <Caracal/API.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Caracal
{
    class CARACAL_API LanguageServer
    {
    public:
        void handleMessage(std::string_view content);
        [[nodiscard]] std::vector<std::string> takeMessagesToSend();
        [[nodiscard]] bool isCheckDue() const;

        // 0 if shutdown came before exit, otherwise 1
        [[nodiscard]] std::optional<int> exitCode() const;

    private:
        std::vector<std::string> m_messagesToSend;
        bool m_isCheckDue = false;
        bool m_shutdownReceived = false;
        std::optional<int> m_exitCode;
    };
}
