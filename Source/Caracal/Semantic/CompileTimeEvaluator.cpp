#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/TokenBuffer.h>

namespace Caracal
{
    CompileTimeEvaluator::CompileTimeEvaluator(const CompilationContext& compilationContext, DiagnosticsBag& diagnostics)
        : m_compilationContext{ compilationContext }
        , m_diagnostics{ diagnostics }
    {
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluate(const CompilationUnit& unit, u32 expressionNode)
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        switch (unit.nodeBuffer.kind(expressionNode))
        {
            case NodeKind::BoolLiteral:
            {
                const auto tokenIndex = static_cast<i32>(unit.nodeBuffer.mainToken(expressionNode));
                const auto isTrue = tokens.getToken(tokenIndex).kind == TokenKind::TrueKeyword;
                return CompileTimeValue{ isTrue };
            }
            default:
            {
                m_diagnostics.addStaticConditionFormNotSupportedError(
                    unit.source,
                    NodeSpans::expressionLocation(unit.nodeBuffer, tokens, expressionNode));
                return std::nullopt;
            }
        }
    }
}
