#pragma once

#include <Caracal/Optimization/OperatorFolding.h>
#include <Caracal/Semantic/SemanticContext.h>
#include <Caracal/Syntax/NodeBuffer.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <optional>
#include <string_view>
#include <variant>

namespace Caracal
{
    using NumberLiteralValue = std::variant<u8, u16, u32, u64, i8, i16, i32, i64, f32, f64>;

    struct UntypedNumberLiteral
    {
        u32 node = 0;
        bool isNegated = false;
    };

    [[nodiscard]] CARACAL_API std::optional<UntypedNumberLiteral> tryGetUntypedNumberLiteral(const NodeBuffer& buffer, const TokenBuffer& tokens, u32 expressionNode);
    [[nodiscard]] CARACAL_API bool numberLiteralFitsType(std::string_view lexeme, bool isNegated, const BuiltinTypeDescription& description);
    [[nodiscard]] CARACAL_API std::optional<i32> tryParseI32Literal(std::string_view lexeme);
    [[nodiscard]] CARACAL_API std::optional<i32> tryParseNegatedI32Literal(std::string_view lexeme);
    [[nodiscard]] CARACAL_API std::optional<u8> tryParseU8Literal(std::string_view lexeme);
    [[nodiscard]] CARACAL_API std::optional<f64> tryParseF64Literal(std::string_view lexeme);
    [[nodiscard]] CARACAL_API std::optional<f32> tryParseF32Literal(std::string_view lexeme);
    [[nodiscard]] CARACAL_API std::optional<NumberLiteralValue> tryParseNumberLiteralValue(std::string_view lexeme, Type type, const SemanticContext& module);
    [[nodiscard]] CARACAL_API std::optional<NumberLiteralValue> tryParseIntegerLiteral(std::string_view lexeme, const BuiltinTypeDescription& description);
    [[nodiscard]] CARACAL_API std::optional<NumberLiteralValue> tryParseNegatedIntegerLiteral(std::string_view lexeme, const BuiltinTypeDescription& description);
    [[nodiscard]] CARACAL_API FoldValue foldValueOf(const NumberLiteralValue& value) noexcept;
    [[nodiscard]] CARACAL_API std::optional<FoldValue> tryParseNumberFoldValue(std::string_view lexeme, const FoldValue& type);
}
