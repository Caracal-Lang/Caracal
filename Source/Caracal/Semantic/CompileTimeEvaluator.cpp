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
                const auto isTrue = tokenKindOf(unit, expressionNode) == TokenKind::TrueKeyword;
                return CompileTimeValue{ isTrue };
            }
            case NodeKind::NameExpression:
            {
                return evaluateName(unit, expressionNode);
            }
            case NodeKind::GroupingExpression:
            {
                return evaluate(unit, NodeLayout::groupedExpression(expressionNode));
            }
            case NodeKind::UnaryExpression:
            {
                return evaluateUnary(unit, expressionNode);
            }
            case NodeKind::BinaryExpression:
            {
                return evaluateBinary(unit, expressionNode);
            }
            default:
            {
                reportFormNotSupported(unit, expressionNode);
                return std::nullopt;
            }
        }
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateUnary(const CompilationUnit& unit, u32 unaryNode)
    {
        if (tokenKindOf(unit, unaryNode) != TokenKind::Bang)
        {
            reportFormNotSupported(unit, unaryNode);
            return std::nullopt;
        }

        const auto operand = evaluate(unit, NodeLayout::unaryOperand(unaryNode));
        if (!operand)
        {
            return std::nullopt;
        }

        return CompileTimeValue{ !operand->value };
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateBinary(const CompilationUnit& unit, u32 binaryNode)
    {
        const auto operatorKind = tokenKindOf(unit, binaryNode);
        if (operatorKind != TokenKind::AndKeyword && operatorKind != TokenKind::OrKeyword)
        {
            reportFormNotSupported(unit, binaryNode);
            return std::nullopt;
        }

        const auto binaryLayout = NodeLayout::binary(unit.nodeBuffer, binaryNode);
        const auto left = evaluate(unit, binaryLayout.left);
        const auto right = evaluate(unit, binaryLayout.right);
        if (!left || !right)
        {
            return std::nullopt;
        }

        if (operatorKind == TokenKind::AndKeyword)
        {
            return CompileTimeValue{ left->value && right->value };
        }

        return CompileTimeValue{ left->value || right->value };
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

    TokenKind CompileTimeEvaluator::tokenKindOf(const CompilationUnit& unit, u32 node) const
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        return tokens.getToken(static_cast<i32>(unit.nodeBuffer.mainToken(node))).kind;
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
