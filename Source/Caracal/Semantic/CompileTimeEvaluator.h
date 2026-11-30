#pragma once

#include <Caracal/API.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Syntax/TokenKind.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Caracal
{
    struct CompileTimeValue
    {
        bool value;
    };

    class CARACAL_API CompileTimeEvaluator
    {
    public:
        CompileTimeEvaluator(
            const CompilationContext& compilationContext,
            const std::vector<std::vector<u32>>& tokenNameIds,
            DiagnosticsBag& diagnostics);
        CARACAL_DELETE_COPY_DELETE_MOVE(CompileTimeEvaluator)

        void addDeclaration(const CompilationUnit& unit, u32 statementIndex);
        void addStaticIfDeclaration(const CompilationUnit& unit, u32 statementIndex);
        void addPreludeDeclaration(u32 nameId);

        [[nodiscard]] std::optional<CompileTimeValue> evaluate(const CompilationUnit& unit, u32 expressionNode);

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
        };

        struct Constant
        {
            const CompilationUnit* unit;
            u32 declarationIndex;
            ConstantState state;
            std::optional<CompileTimeValue> value;
        };

        void addConstant(const CompilationUnit& unit, u32 declarationIndex);
        void addNonConstant(const CompilationUnit& unit, u32 nameNode, NonConstantKind kind);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateName(const CompilationUnit& unit, u32 nameNode);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateUnary(const CompilationUnit& unit, u32 unaryNode);
        [[nodiscard]] std::optional<CompileTimeValue> evaluateBinary(const CompilationUnit& unit, u32 binaryNode);
        [[nodiscard]] bool isBoolTypeName(const CompilationUnit& unit, u32 typeNode) const;
        [[nodiscard]] TokenKind tokenKindOf(const CompilationUnit& unit, u32 node) const;
        [[nodiscard]] u32 nameIdOf(const CompilationUnit& unit, u32 node) const noexcept;
        void reportFormNotSupported(const CompilationUnit& unit, u32 expressionNode);
        void reportNonConstant(const CompilationUnit& unit, u32 nameNode, u32 nameId);
        void reportCycle(const CompilationUnit& unit, u32 nameNode, const Constant& readConstant);
        [[nodiscard]] std::string_view constantName(const Constant& constant) const;

        const CompilationContext& m_compilationContext;
        const std::vector<std::vector<u32>>& m_tokenNameIds;
        DiagnosticsBag& m_diagnostics;
        std::unordered_map<u32, Constant> m_constantsByNameId;
        std::unordered_map<u32, NonConstantKind> m_nonConstantsByNameId;
        std::vector<const Constant*> m_constantsInProgress;
    };
}
