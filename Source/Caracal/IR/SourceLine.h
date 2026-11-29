#pragma once

#include <Caracal/Defines.h>

namespace Caracal
{
    struct SourceLine
    {
        static constexpr i32 NoDebugLocation = 0;

        u16 fileId = 0;
        i32 line = -1;
    };
}
