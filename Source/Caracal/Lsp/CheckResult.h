#pragma once

#include <chrono>
#include <string>

namespace Caracal
{
    inline constexpr std::chrono::seconds CheckTimeout{ 10 };

    enum class CheckStatus
    {
        Checked,
        Crashed,
        TimedOut,
    };

    struct CheckResult
    {
        CheckStatus status = CheckStatus::Checked;
        std::string json;
        int exitCode = 0;
        std::chrono::milliseconds duration{};
    };
}
