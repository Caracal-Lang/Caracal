#pragma once

#include <Caracal/Semantic/Type.h>

#include <string>
#include <vector>

namespace Caracal
{
    struct SpecializationDescription
    {
        std::string templateName;
        std::vector<Type> typeArguments;
    };
}
