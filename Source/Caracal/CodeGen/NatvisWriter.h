#pragma once

#include <Caracal/API.h>
#include <Caracal/IR/Module.h>

#include <string>

namespace Caracal
{
    // strings, arrays and slices use Debugger/Caracal.natvis
    [[nodiscard]] CARACAL_API std::string WriteStructNatvis(const Module& module);
}
