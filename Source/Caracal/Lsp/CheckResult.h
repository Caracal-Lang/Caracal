#pragma once

#include <string>

namespace Caracal
{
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
    };
}
