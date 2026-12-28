#pragma once

#include <Caracal/API.h>
#include <Caracal/Defines.h>
#include <Caracal/Semantic/BuiltinTypeDescription.h>

#include <array>
#include <optional>
#include <string_view>
#include <variant>

namespace Caracal
{
    using FoldValue = std::variant<bool, u8, u16, u32, u64, i8, i16, i32, i64, float, f64>;
    inline constexpr std::array<std::string_view, 11> FoldValueTypeNames{ "bool", "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "f32", "f64" };
    static_assert(FoldValueTypeNames.size() == std::variant_size_v<FoldValue>);

    enum class FoldResultKind
    {
        Value,
        Overflow,
        DivideByZero,
        NotFoldable,
    };

    struct FoldResult
    {
        FoldResultKind kind;
        FoldValue value;
    };

    using BinaryFoldFunction = FoldResult (*)(const FoldValue& lhs, const FoldValue& rhs);
    using UnaryFoldFunction = FoldResult (*)(const FoldValue& value);

    [[nodiscard]] CARACAL_API std::string_view foldValueTypeName(const FoldValue& value) noexcept;
    [[nodiscard]] CARACAL_API bool isIntegerFoldValue(const FoldValue& value) noexcept;
    [[nodiscard]] CARACAL_API bool isFloatFoldValue(const FoldValue& value) noexcept;
    [[nodiscard]] CARACAL_API bool isIntegerZero(const FoldValue& value) noexcept;
    [[nodiscard]] CARACAL_API std::optional<FoldValue> zeroOfNumberType(std::string_view typeName);
    [[nodiscard]] CARACAL_API FoldValue convertFoldValue(const FoldValue& value, const BuiltinTypeDescription& target) noexcept;
    [[nodiscard]] CARACAL_API FoldValue foldFloatToInteger(const FoldValue& value, const BuiltinTypeDescription& target) noexcept;

    [[nodiscard]] CARACAL_API FoldResult foldAddition(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldSubtraction(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldMultiplication(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldFloatDivision(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldIntegerDivision(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldRemainder(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldEqual(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldNotEqual(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldLessThan(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldLessOrEqual(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldGreaterThan(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldGreaterOrEqual(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldLogicalAnd(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldLogicalOr(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldValueNegation(const FoldValue& value);
    [[nodiscard]] CARACAL_API FoldResult foldLogicalNegation(const FoldValue& value);
    [[nodiscard]] CARACAL_API FoldResult foldBitAnd(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldBitOr(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldBitXor(const FoldValue& lhs, const FoldValue& rhs);
    [[nodiscard]] CARACAL_API FoldResult foldBitNot(const FoldValue& value);
    [[nodiscard]] CARACAL_API FoldResult foldShiftLeft(const FoldValue& value, const FoldValue& amount);
    [[nodiscard]] CARACAL_API FoldResult foldShiftRight(const FoldValue& value, const FoldValue& amount);
}
