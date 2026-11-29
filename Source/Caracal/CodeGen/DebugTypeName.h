#pragma once

#include <Caracal/IR/Module.h>
#include <Caracal/Semantic/Type.h>

#include <string>

namespace Caracal
{
    // debugger type names for PDB and Natvis
    [[nodiscard]] std::string DebugTypeName(const Module& module, Type type);
}
