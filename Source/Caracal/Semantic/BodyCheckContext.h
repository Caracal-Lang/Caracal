#pragma once

#include <Caracal/Defines.h>
#include <Caracal/Semantic/Type.h>
#include <Caracal/Syntax/NodeIndex.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Caracal
{
    enum class DeclarationContext : u8
    {
        None,
        GlobalConstant,
        DefaultValue,
        EnumValue,
        FieldInitializer
    };

    struct SpecializationNodeTypes
    {
        u16 fileId{ 0 };
        u32 firstIndex{ 0 };
        std::vector<Type> types;
    };

    struct BodyCheckContext
    {
        // locals of frames with a lower index are not visible
        u32 firstScopeIndex = 1;
        Type currentType = Type::Undefined();
        Type currentReturnType = Type::Void();
        std::string currentFunctionName;
        std::vector<std::pair<std::string_view, Type>> typeArguments;
        SpecializationNodeTypes specializationNodeTypes;
        std::vector<NodeIndex> unresolvedOverloadCalls;
        std::optional<size_t> checkedPendingIndex;
        u32 suspendedEmissionDepth = 0;
        DeclarationContext declarationContext = DeclarationContext::None;
        bool isDeclarationCheck = false;
        bool leadingDotRootPending = false;
        bool sawUnfoldedIntrinsicCall = false;
        bool runsBeforeMain = false;
    };
}
