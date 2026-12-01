#include <Caracal/Semantic/EnumNumbering.h>

#include <limits>
#include <type_traits>
#include <variant>

namespace Caracal
{
    std::optional<i64> enumIntegerOf(const FoldValue& value) noexcept
    {
        return std::visit([](const auto number) -> std::optional<i64>
            {
                using Number = std::decay_t<decltype(number)>;
                if constexpr (std::is_same_v<Number, u64>)
                {
                    if (number > static_cast<u64>(std::numeric_limits<i64>::max()))
                    {
                        return std::nullopt;
                    }

                    return static_cast<i64>(number);
                }
                else if constexpr (std::is_integral_v<Number> && !std::is_same_v<Number, bool>)
                {
                    return static_cast<i64>(number);
                }
                else
                {
                    return std::nullopt;
                }
            }, value);
    }

    std::optional<i64> addEnumStep(std::optional<i64> number, i64 step) noexcept
    {
        if (!number
            || (step > 0 && *number > std::numeric_limits<i64>::max() - step)
            || (step < 0 && *number < std::numeric_limits<i64>::min() - step))
        {
            return std::nullopt;
        }

        return *number + step;
    }

    i32 enumValueBits(bool isSigned, i32 bits) noexcept
    {
        if (isSigned)
        {
            return bits - 1;
        }

        return bits;
    }

    bool enumNumberFits(bool isSigned, i32 bits, i64 number) noexcept
    {
        if (bits >= 64)
        {
            return isSigned || number >= 0;
        }

        const auto top = (i64{ 1 } << enumValueBits(isSigned, bits)) - 1;
        if (isSigned)
        {
            return number >= -top - 1 && number <= top;
        }

        return number >= 0 && number <= top;
    }
}
