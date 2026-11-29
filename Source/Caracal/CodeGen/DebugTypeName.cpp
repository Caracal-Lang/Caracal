#include <Caracal/CodeGen/DebugTypeName.h>

#include <span>
#include <string_view>

namespace Caracal
{
    // const slice<i32> for a const [i32] argument
    static std::string ArgumentName(const Module& module, Type type)
    {
        auto name = DebugTypeName(module, type);
        const auto* arrayType = module.tryGetArrayType(type);
        if (!name.empty() && type.kind() == TypeKind::Slice && arrayType != nullptr && arrayType->isImmutableSlice)
        {
            return "const " + name;
        }

        return name;
    }

    static std::string TemplateName(const Module& module, std::string_view templateName, std::span<const Type> typeArguments)
    {
        std::string result{ templateName };
        result += "<";
        for (size_t index = 0; index < typeArguments.size(); ++index)
        {
            const auto argumentName = ArgumentName(module, typeArguments[index]);
            if (argumentName.empty())
            {
                return {};
            }

            if (index > 0)
            {
                result += ",";
            }

            result += argumentName;
        }

        return result + ">";
    }

    std::string DebugTypeName(const Module& module, Type type)
    {
        if (type.kind() == TypeKind::Slice || type.kind() == TypeKind::DynamicArray)
        {
            const auto* arrayType = module.tryGetArrayType(type);
            if (arrayType == nullptr)
            {
                return {};
            }

            std::string_view templateName = "slice";
            if (type.kind() == TypeKind::DynamicArray)
            {
                templateName = "dyn_array";
            }

            return TemplateName(module, templateName, std::span<const Type>{ &arrayType->elementType, 1 });
        }

        if (const auto* specialization = module.tryGetSpecialization(type); specialization != nullptr)
        {
            return TemplateName(module, specialization->templateName, specialization->typeArguments);
        }

        const auto* name = module.tryGetTypeName(type);
        if (name == nullptr)
        {
            return {};
        }

        return *name;
    }
}
