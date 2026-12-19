#pragma once

#include <Caracal/API.h>
#include <Caracal/Lsp/LanguageServer.h>
#include <chrono>
#include <cstddef>
#include <functional>
#include <string_view>

namespace Caracal
{
    // returns the number of bytes read, 0 at the end of the input
    using ReadFunction = std::function<size_t(char* buffer, size_t size)>;
    using WriteFunction = std::function<void(std::string_view bytes)>;
    using LogFunction = std::function<void(std::string_view line)>;
    using ClockFunction = std::function<std::chrono::milliseconds()>;

    [[nodiscard]] CARACAL_API int runLanguageServer(
        ReadFunction read,
        const WriteFunction& write,
        const LogFunction& log,
        const ClockFunction& clock,
        CheckFunction checkFunction);
}
