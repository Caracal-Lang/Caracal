#pragma once

#include <Caracal/API.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Optimization/OperatorFolding.h>
#include <Caracal/Semantic/TokenNameIds.h>
#include <Caracal/Syntax/TokenKind.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Caracal
{
    using EnumBaseValue = std::variant<FoldValue, std::string>;

    struct CompileTimeEnumValue
    {
        std::string_view enumName;
        std::string_view baseTypeName;
        EnumBaseValue baseValue;
    };

    struct CompileTimeValue
    {
        std::variant<FoldValue, std::string, CompileTimeEnumValue> value;

        [[nodiscard]] const FoldValue* foldValue() const noexcept
        {
            return std::get_if<FoldValue>(&value);
        }

        [[nodiscard]] const std::string* text() const noexcept
        {
            return std::get_if<std::string>(&value);
        }

        [[nodiscard]] const CompileTimeEnumValue* enumValue() const noexcept
        {
            return std::get_if<CompileTimeEnumValue>(&value);
        }

        [[nodiscard]] std::string_view typeName() const noexcept
        {
            if (const auto* folded = foldValue())
            {
                return foldValueTypeName(*folded);
            }

            if (const auto* enumeration = enumValue())
            {
                return enumeration->enumName;
            }

            return "string";
        }

        [[nodiscard]] bool isBool() const noexcept
        {
            const auto* folded = foldValue();
            return folded != nullptr && std::holds_alternative<bool>(*folded);
        }

        [[nodiscard]] bool isFloat() const noexcept
        {
            const auto* folded = foldValue();
            return folded != nullptr && isFloatFoldValue(*folded);
        }

        [[nodiscard]] bool isNumber() const noexcept
        {
            const auto* folded = foldValue();
            return folded != nullptr && (isIntegerFoldValue(*folded) || isFloatFoldValue(*folded));
        }
    };

    class CARACAL_API CompileTimeEvaluator
    {
    public:
        CompileTimeEvaluator(
            const CompilationContext& compilationContext,
            const TokenNameIds& tokenNameIds,
            DiagnosticsBag& diagnostics);
        CARACAL_DELETE_COPY_DELETE_MOVE(CompileTimeEvaluator)

        void addDeclaration(const CompilationUnit& unit, u32 statementIndex);
        void addPreludeDeclaration(u32 nameId);

        [[nodiscard]] std::optional<CompileTimeValue> evaluate(const CompilationUnit& unit, u32 expressionNode);
        [[nodiscard]] std::optional<bool> evaluateCondition(const CompilationUnit& unit, u32 conditionNode);

    private:
        enum class ConstantState
        {
            NotEvaluated,
            InProgress,
            Evaluated,
        };

        enum class NonConstantKind
        {
            Declaration,
            ConstantInStaticIf,
            InitConstant,
            EnumInStaticIf,
        };

        struct Constant
        {
            const CompilationUnit* unit;
            u32 declarationIndex;
            ConstantState state;
            std::optional<CompileTimeValue> value;
        };

        struct EnumFieldValue
        {
            u32 nameId;
            std::optional<EnumBaseValue> value;
        };

        struct EnumDeclaration
        {
            const CompilationUnit* unit;
            u32 declarationIndex;
            ConstantState state;
            std::string_view baseTypeName;
            std::vector<EnumFieldValue> fields;
        };

        struct EnumNumbering
        {
            bool isFlag;
            i64 step;
        };

        void addBranchDeclarations(const CompilationUnit& unit, u32 staticIfIndex);
        void addStaticIfDeclaration(const CompilationUnit& unit, u32 statementIndex);
        void addConstant(const CompilationUnit& unit, u32 declarationIndex);
        void addNonConstant(const CompilationUnit& unit, u32 nameNode, NonConstantKind kind);
        void addEnum(const CompilationUnit& unit, u32 enumIndex);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateExpression(const CompilationUnit& unit, u32 expressionNode, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateNumber(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateNegatedIntegerLiteral(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::optional<FoldValue> numberTypeOf(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType) const;
        [[nodiscard]] static std::optional<FoldValue> literalTypeBesideOperand(const std::optional<CompileTimeValue>& otherOperand, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateName(const CompilationUnit& unit, u32 nameNode);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateUnary(const CompilationUnit& unit, u32 unaryNode, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateBinary(const CompilationUnit& unit, u32 binaryNode, const std::optional<FoldValue>& literalType);
        [[nodiscard]] std::string_view numberMethodNameOf(const CompilationUnit& unit, u32 memberAccessNode) const;
        [[nodiscard]] std::optional<CompileTimeValue> evaluateConversionCall(const CompilationUnit& unit, u32 memberAccessNode);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateIntegerDivisionCall(const CompilationUnit& unit, u32 memberAccessNode);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateEnumField(const CompilationUnit& unit, u32 memberAccessNode);
        void evaluateEnum(EnumDeclaration& enumDeclaration);
        [[nodiscard]] std::optional<EnumNumbering> enumNumberingOf(const CompilationUnit& unit, u32 enumIndex) const;
        [[nodiscard]] std::optional<std::string_view> explicitTypeName(const CompilationUnit& unit, u32 typeNode) const;
        [[nodiscard]] bool isInsideConstantValue() const noexcept;
        [[nodiscard]] TokenKind tokenKindOf(const CompilationUnit& unit, u32 node) const;
        [[nodiscard]] SourceLocation locationOf(const CompilationUnit& unit, u32 node) const;
        [[nodiscard]] SourceLocation expressionSourceLocationOf(const CompilationUnit& unit, u32 node) const;
        void reportFormNotSupported(const CompilationUnit& unit, u32 expressionNode);
        void reportNonConstant(const CompilationUnit& unit, u32 nameNode, u32 nameId);
        void reportCycle(const CompilationUnit& unit, u32 nameNode, const Constant& readConstant);
        void reportNotAnEnum(const CompilationUnit& unit, u32 memberAccessNode, u32 nameNode, u32 nameId);
        [[nodiscard]] std::string_view constantName(const Constant& constant) const;

        const CompilationContext& m_compilationContext;
        const TokenNameIds& m_tokenNameIds;
        DiagnosticsBag& m_diagnostics;
        std::unordered_map<u32, Constant> m_constantsByNameId;
        std::unordered_map<u32, NonConstantKind> m_nonConstantsByNameId;
        std::vector<const Constant*> m_constantsInProgress;
        std::unordered_map<u32, EnumDeclaration> m_enumsByNameId;
        bool m_isInsideEnumValue = false;
    };
}
