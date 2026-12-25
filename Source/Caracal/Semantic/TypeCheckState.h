#pragma once

#include <Caracal/Defines.h>

namespace Caracal
{
    enum class TypeCheckState : u8
    {
        NotChecked,
        InProgress,
        Checked
    };
}
