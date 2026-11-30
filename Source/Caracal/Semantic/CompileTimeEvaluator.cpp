#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <string>

namespace Caracal
{
    CompileTimeEvaluator::CompileTimeEvaluator(
        const CompilationContext& compilationContext,
        const std::vector<std::vector<u32>>& tokenNameIds,
        DiagnosticsBag& diagnostics)
        : m_compilationContext{ compilationContext }
        , m_tokenNameIds{ tokenNameIds }
        , m_diagnostics{ diagnostics }
    {
    }

    void CompileTimeEvaluator::addConstant(const CompilationUnit& unit, u32 declarationIndex)
    {
        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, declarationIndex);
        if (unit.nodeBuffer.kind(declarationLayout.left) != NodeKind::NameExpression)
        {
            return;
        }

        const auto constant = Constant{ &unit, declarationIndex, ConstantState::NotEvaluated, std::nullopt };
        m_constantsByNameId.try_emplace(nameIdOf(unit, declarationLayout.left), constant);
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluate(const CompilationUnit& unit, u32 expressionNode)
    {
        switch (unit.nodeBuffer.kind(expressionNode))
        {
            case NodeKind::BoolLiteral:
            {
                const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
                const auto tokenIndex = static_cast<i32>(unit.nodeBuffer.mainToken(expressionNode));
                const auto isTrue = tokens.getToken(tokenIndex).kind == TokenKind::TrueKeyword;
                return CompileTimeValue{ isTrue };
            }
            case NodeKind::NameExpression:
            {
                return evaluateName(unit, expressionNode);
            }
            default:
            {
                reportFormNotSupported(unit, expressionNode);
                return std::nullopt;
            }
        }
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateName(const CompilationUnit& unit, u32 nameNode)
    {
        const auto entry = m_constantsByNameId.find(nameIdOf(unit, nameNode));
        if (entry == m_constantsByNameId.end() || unit.nodeBuffer.subtreeSize(nameNode) > 1)
        {
            reportFormNotSupported(unit, nameNode);
            return std::nullopt;
        }

        auto& constant = entry->second;
        switch (constant.state)
        {
            case ConstantState::Evaluated:
            {
                return constant.value;
            }
            case ConstantState::InProgress:
            {
                reportCycle(unit, nameNode, constant);
                return std::nullopt;
            }
            case ConstantState::NotEvaluated:
            {
                break;
            }
        }

        constant.state = ConstantState::InProgress;
        m_constantsInProgress.push_back(&constant);
        const auto declarationLayout = NodeLayout::declaration(constant.unit->nodeBuffer, constant.declarationIndex);
        const auto value = evaluate(*constant.unit, declarationLayout.right);
        m_constantsInProgress.pop_back();
        constant.state = ConstantState::Evaluated;
        constant.value = value;
        return value;
    }

    void CompileTimeEvaluator::reportCycle(const CompilationUnit& unit, u32 nameNode, const Constant& readConstant)
    {
        auto cycleNames = std::vector<std::string>{};
        auto inCycle = false;
        for (const auto* constant : m_constantsInProgress)
        {
            inCycle = inCycle || constant == &readConstant;
            if (inCycle)
            {
                cycleNames.push_back(std::string(constantName(*constant)));
            }
        }

        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        m_diagnostics.addConstantUsesItselfError(
            unit.source,
            NodeSpans::expressionLocation(unit.nodeBuffer, tokens, nameNode),
            cycleNames);
    }

    std::string_view CompileTimeEvaluator::constantName(const Constant& constant) const
    {
        const auto& buffer = constant.unit->nodeBuffer;
        const auto nameNode = NodeLayout::declaration(buffer, constant.declarationIndex).left;
        return m_compilationContext.getLexeme(constant.unit->fileId, buffer.mainToken(nameNode));
    }

    u32 CompileTimeEvaluator::nameIdOf(const CompilationUnit& unit, u32 node) const noexcept
    {
        return m_tokenNameIds[unit.fileId][unit.nodeBuffer.mainToken(node)];
    }

    void CompileTimeEvaluator::reportFormNotSupported(const CompilationUnit& unit, u32 expressionNode)
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        m_diagnostics.addStaticConditionFormNotSupportedError(
            unit.source,
            NodeSpans::expressionLocation(unit.nodeBuffer, tokens, expressionNode));
    }
}
