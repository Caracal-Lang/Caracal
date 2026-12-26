#include "NumberLiteralParsing.h"

#include <Caracal/Syntax/NodeLayout.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <type_traits>
#include <variant>

namespace Caracal
{
    static NumberLiteralValue IntegerLiteralValue(u64 value, const BuiltinTypeDescription& description)
    {
        if (description.isSigned)
        {
            if (description.bits <= 8)
            {
                return NumberLiteralValue{ static_cast<i8>(value) };
            }
            if (description.bits <= 16)
            {
                return NumberLiteralValue{ static_cast<i16>(value) };
            }
            if (description.bits <= 32)
            {
                return NumberLiteralValue{ static_cast<i32>(value) };
            }
            return NumberLiteralValue{ static_cast<i64>(value) };
        }

        if (description.bits <= 8)
        {
            return NumberLiteralValue{ static_cast<u8>(value) };
        }
        if (description.bits <= 16)
        {
            return NumberLiteralValue{ static_cast<u16>(value) };
        }
        if (description.bits <= 32)
        {
            return NumberLiteralValue{ static_cast<u32>(value) };
        }
        return NumberLiteralValue{ static_cast<u64>(value) };
    }

    std::optional<i32> tryParseI32Literal(std::string_view lexeme)
    {
        i32 value = 0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{} || result.ptr != end)
        {
            return std::nullopt;
        }

        return value;
    }

    std::optional<i32> tryParseNegatedI32Literal(std::string_view lexeme)
    {
        std::int64_t magnitude = 0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, magnitude);
        if (result.ec != std::errc{} || result.ptr != end)
        {
            return std::nullopt;
        }

        const auto negated = -magnitude;
        if (negated < static_cast<std::int64_t>(std::numeric_limits<i32>::min())
            || negated > static_cast<std::int64_t>(std::numeric_limits<i32>::max()))
        {
            return std::nullopt;
        }

        return static_cast<i32>(negated);
    }

    std::optional<u8> tryParseU8Literal(std::string_view lexeme)
    {
        u32 value = 0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{} || result.ptr != end || value > std::numeric_limits<u8>::max())
        {
            return std::nullopt;
        }

        return static_cast<u8>(value);
    }

    std::optional<f64> tryParseF64Literal(std::string_view lexeme)
    {
        f64 value = 0.0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
        {
            return std::nullopt;
        }

        return value;
    }

    std::optional<f32> tryParseF32Literal(std::string_view lexeme)
    {
        f32 value = 0.0f;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
        {
            return std::nullopt;
        }

        return value;
    }

    std::optional<UntypedNumberLiteral> tryGetUntypedNumberLiteral(const NodeBuffer& buffer, const TokenBuffer& tokens, u32 expressionNode)
    {
        auto literal = UntypedNumberLiteral{ NodeLayout::stripGroupings(buffer, expressionNode), false };
        if (buffer.kind(literal.node) == NodeKind::UnaryExpression
            && tokens.getToken(static_cast<i32>(buffer.mainToken(literal.node))).kind == TokenKind::Minus)
        {
            literal.node = NodeLayout::stripGroupings(buffer, NodeLayout::unaryOperand(literal.node));
            literal.isNegated = true;
        }

        if (buffer.kind(literal.node) != NodeKind::NumberLiteral || NodeLayout::optionalChild(buffer, literal.node).hasChild)
        {
            return std::nullopt;
        }

        return literal;
    }

    bool numberLiteralFitsType(std::string_view lexeme, bool isNegated, const BuiltinTypeDescription& description)
    {
        const auto isFloatingLiteral = lexeme.find('.') != std::string_view::npos;
        if (description.kind == BuiltinTypeKind::Float)
        {
            if (!isFloatingLiteral)
            {
                return false;
            }
            if (description.bits == 32)
            {
                return tryParseF32Literal(lexeme).has_value();
            }
            return tryParseF64Literal(lexeme).has_value();
        }

        if (description.kind != BuiltinTypeKind::Int || isFloatingLiteral || (isNegated && !description.isSigned))
        {
            return false;
        }

        if (isNegated && description.bits == 32)
        {
            return tryParseNegatedI32Literal(lexeme).has_value();
        }
        return tryParseIntegerLiteral(lexeme, description).has_value();
    }

    std::optional<NumberLiteralValue> tryParseNumberLiteralValue(std::string_view lexeme, Type type, const SemanticContext& module)
    {
        const auto* description = module.tryGetBuiltinTypeDescription(type);
        if (description == nullptr)
        {
            return std::nullopt;
        }

        if (description->kind == BuiltinTypeKind::Float)
        {
            if (description->bits == 32)
            {
                const auto value = tryParseF32Literal(lexeme);
                if (!value.has_value())
                {
                    return std::nullopt;
                }

                return NumberLiteralValue{ value.value() };
            }

            const auto value = tryParseF64Literal(lexeme);
            if (!value.has_value())
            {
                return std::nullopt;
            }

            return NumberLiteralValue{ value.value() };
        }

        if (description->kind != BuiltinTypeKind::Int)
        {
            return std::nullopt;
        }

        return tryParseIntegerLiteral(lexeme, *description);
    }

    std::optional<NumberLiteralValue> tryParseIntegerLiteral(std::string_view lexeme, const BuiltinTypeDescription& description)
    {
        u64 magnitude = 0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, magnitude);
        if (result.ec != std::errc{} || result.ptr != end)
        {
            return std::nullopt;
        }

        auto maxValue = u64{ 0 };
        if (description.isSigned)
        {
            maxValue = (u64{ 1 } << (description.bits - 1)) - 1;
        }
        else if (description.bits == 64)
        {
            maxValue = std::numeric_limits<u64>::max();
        }
        else
        {
            maxValue = (u64{ 1 } << description.bits) - 1;
        }

        if (magnitude > maxValue)
        {
            return std::nullopt;
        }

        return IntegerLiteralValue(magnitude, description);
    }

    std::optional<NumberLiteralValue> tryParseNegatedIntegerLiteral(std::string_view lexeme, const BuiltinTypeDescription& description)
    {
        u64 magnitude = 0;
        const auto* begin = lexeme.data();
        const auto* end = begin + lexeme.size();
        const auto result = std::from_chars(begin, end, magnitude);
        if (result.ec != std::errc{} || result.ptr != end)
        {
            return std::nullopt;
        }

        auto lowestMagnitude = u64{ 0 };
        if (description.isSigned)
        {
            lowestMagnitude = u64{ 1 } << (description.bits - 1);
        }

        if (magnitude > lowestMagnitude)
        {
            return std::nullopt;
        }

        return IntegerLiteralValue(u64{ 0 } - magnitude, description);
    }

    FoldValue foldValueOf(const NumberLiteralValue& value) noexcept
    {
        return std::visit([](const auto number) { return FoldValue{ number }; }, value);
    }

    std::optional<FoldValue> tryParseNumberFoldValue(std::string_view lexeme, const FoldValue& type)
    {
        return std::visit(
            [lexeme](const auto alternative) -> std::optional<FoldValue>
            {
                using Alternative = std::decay_t<decltype(alternative)>;
                if constexpr (std::is_integral_v<Alternative> && !std::is_same_v<Alternative, bool>)
                {
                    const auto description = BuiltinTypeDescription{ BuiltinTypeKind::Int, static_cast<i32>(sizeof(Alternative) * 8), std::is_signed_v<Alternative> };
                    const auto parsed = tryParseIntegerLiteral(lexeme, description);
                    if (!parsed)
                    {
                        return std::nullopt;
                    }

                    return foldValueOf(*parsed);
                }
                else if constexpr (std::is_same_v<Alternative, f32>)
                {
                    const auto parsed = tryParseF32Literal(lexeme);
                    if (!parsed)
                    {
                        return std::nullopt;
                    }

                    return FoldValue{ *parsed };
                }
                else if constexpr (std::is_same_v<Alternative, f64>)
                {
                    const auto parsed = tryParseF64Literal(lexeme);
                    if (!parsed)
                    {
                        return std::nullopt;
                    }

                    return FoldValue{ *parsed };
                }
                else
                {
                    return std::nullopt;
                }
            },
            type);
    }
}
