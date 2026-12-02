#pragma once

#include <Caracal/API.h>
#include <Caracal/Defines.h>
#include <Caracal/Optimization/OperatorFolding.h>

#include <optional>

namespace Caracal
{
    [[nodiscard]] CARACAL_API std::optional<i64> enumIntegerOf(const FoldValue& value) noexcept;
    [[nodiscard]] CARACAL_API std::optional<i64> addEnumStep(std::optional<i64> number, i64 step) noexcept;
    // the bits of a value without the sign
    [[nodiscard]] CARACAL_API i32 enumValueBits(bool isSigned, i32 bits) noexcept;
    [[nodiscard]] CARACAL_API bool enumNumberFits(bool isSigned, i32 bits, i64 number) noexcept;
}
