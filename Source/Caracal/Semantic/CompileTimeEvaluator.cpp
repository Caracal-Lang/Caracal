#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Syntax/BinaryOperatorKind.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <string>
#include <variant>

namespace Caracal
{
    [[nodiscard]] static BinaryFoldFunction BinaryFoldOf(BinaryOperatorKind operatorKind) noexcept
    {
        switch (operatorKind)
        {
            case BinaryOperatorKind::LogicalAnd:
            {
                return &foldLogicalAnd;
            }
            case BinaryOperatorKind::LogicalOr:
            {
                return &foldLogicalOr;
            }
            case BinaryOperatorKind::Equal:
            {
                return &foldEqual;
            }
            case BinaryOperatorKind::NotEqual:
            {
                return &foldNotEqual;
            }
            case BinaryOperatorKind::LessThan:
            {
                return &foldLessThan;
            }
            case BinaryOperatorKind::LessOrEqual:
            {
                return &foldLessOrEqual;
            }
            case BinaryOperatorKind::GreaterThan:
            {
                return &foldGreaterThan;
            }
            case BinaryOperatorKind::GreaterOrEqual:
            {
                return &foldGreaterOrEqual;
            }
            default:
            {
                return nullptr;
            }
        }
    }

    CompileTimeEvaluator::CompileTimeEvaluator(
        const CompilationContext& compilationContext,
        const TokenNameIds& tokenNameIds,
        DiagnosticsBag& diagnostics)
        : m_compilationContext{ compilationContext }
        , m_tokenNameIds{ tokenNameIds }
        , m_diagnostics{ diagnostics }
    {
    }

    void CompileTimeEvaluator::addDeclaration(const CompilationUnit& unit, u32 statementIndex)
    {
        switch (unit.nodeBuffer.kind(statementIndex))
        {
            case NodeKind::ConstantDeclaration:
            {
                addConstant(unit, statementIndex);
                break;
            }
            case NodeKind::InitConstantDeclaration:
            {
                const auto nameNode = NodeLayout::initConstant(unit.nodeBuffer, statementIndex).left;
                addNonConstant(unit, nameNode, NonConstantKind::InitConstant);
                break;
            }
            case NodeKind::FunctionDefinitionStatement:
            case NodeKind::TypeDefinitionStatement:
            case NodeKind::EnumDefinitionStatement:
            {
                addNonConstant(unit, statementIndex, NonConstantKind::Declaration);
                break;
            }
            default:
            {
                break;
            }
        }
    }

    void CompileTimeEvaluator::addStaticIfDeclaration(const CompilationUnit& unit, u32 statementIndex)
    {
        switch (unit.nodeBuffer.kind(statementIndex))
        {
            case NodeKind::ConstantDeclaration:
            {
                const auto nameNode = NodeLayout::declaration(unit.nodeBuffer, statementIndex).left;
                addNonConstant(unit, nameNode, NonConstantKind::ConstantInStaticIf);
                break;
            }
            case NodeKind::InitConstantDeclaration:
            {
                const auto nameNode = NodeLayout::initConstant(unit.nodeBuffer, statementIndex).left;
                addNonConstant(unit, nameNode, NonConstantKind::ConstantInStaticIf);
                break;
            }
            case NodeKind::FunctionDefinitionStatement:
            case NodeKind::TypeDefinitionStatement:
            case NodeKind::EnumDefinitionStatement:
            {
                addNonConstant(unit, statementIndex, NonConstantKind::Declaration);
                break;
            }
            default:
            {
                break;
            }
        }
    }

    void CompileTimeEvaluator::addPreludeDeclaration(u32 nameId)
    {
        m_nonConstantsByNameId.try_emplace(nameId, NonConstantKind::Declaration);
    }

    void CompileTimeEvaluator::addNonConstant(const CompilationUnit& unit, u32 nameNode, NonConstantKind kind)
    {
        m_nonConstantsByNameId.try_emplace(m_tokenNameIds.nameIdOf(unit, nameNode), kind);
    }

    void CompileTimeEvaluator::addConstant(const CompilationUnit& unit, u32 declarationIndex)
    {
        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, declarationIndex);
        if (unit.nodeBuffer.kind(declarationLayout.left) != NodeKind::NameExpression)
        {
            return;
        }

        const auto constant = Constant{ &unit, declarationIndex, ConstantState::NotEvaluated, std::nullopt };
        m_constantsByNameId.try_emplace(m_tokenNameIds.nameIdOf(unit, declarationLayout.left), constant);
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluate(const CompilationUnit& unit, u32 expressionNode)
    {
        return evaluateExpression(unit, expressionNode, std::nullopt);
    }

    std::optional<bool> CompileTimeEvaluator::evaluateCondition(const CompilationUnit& unit, u32 conditionNode)
    {
        const auto condition = evaluate(unit, conditionNode);
        if (!condition)
        {
            return std::nullopt;
        }

        if (!std::holds_alternative<bool>(condition->value))
        {
            m_diagnostics.addNonBoolIfConditionError(
                unit.source,
                locationOf(unit, conditionNode),
                std::string(foldValueTypeName(condition->value)));
            return std::nullopt;
        }

        return std::get<bool>(condition->value);
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateExpression(const CompilationUnit& unit, u32 expressionNode, const std::optional<FoldValue>& literalType)
    {
        switch (unit.nodeBuffer.kind(expressionNode))
        {
            case NodeKind::BoolLiteral:
            {
                const auto isTrue = tokenKindOf(unit, expressionNode) == TokenKind::TrueKeyword;
                return CompileTimeValue{ FoldValue{ isTrue } };
            }
            case NodeKind::NumberLiteral:
            {
                return evaluateNumber(unit, expressionNode, literalType);
            }
            case NodeKind::NameExpression:
            {
                return evaluateName(unit, expressionNode);
            }
            case NodeKind::GroupingExpression:
            {
                return evaluateExpression(unit, NodeLayout::groupedExpression(expressionNode), literalType);
            }
            case NodeKind::UnaryExpression:
            {
                return evaluateUnary(unit, expressionNode);
            }
            case NodeKind::BinaryExpression:
            {
                return evaluateBinary(unit, expressionNode, literalType);
            }
            default:
            {
                reportFormNotSupported(unit, expressionNode);
                return std::nullopt;
            }
        }
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateNumber(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType)
    {
        const auto tokenIndex = unit.nodeBuffer.mainToken(numberNode);
        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, tokenIndex);
        auto type = FoldValue{ i32{ 0 } };
        const auto suffix = NodeLayout::optionalChild(unit.nodeBuffer, numberNode);
        if (suffix.hasChild)
        {
            const auto suffixName = explicitTypeName(unit, suffix.child);
            auto suffixType = std::optional<FoldValue>{};
            if (suffixName)
            {
                suffixType = zeroIntegerOfType(*suffixName);
            }

            if (!suffixType)
            {
                reportFormNotSupported(unit, numberNode);
                return std::nullopt;
            }

            type = *suffixType;
        }
        else if (lexeme.find('.') != std::string_view::npos)
        {
            reportFormNotSupported(unit, numberNode);
            return std::nullopt;
        }
        else if (literalType && isIntegerFoldValue(*literalType))
        {
            type = *literalType;
        }

        const auto value = tryParseIntegerFoldValue(lexeme, type);
        if (!value)
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addNumberLiteralOutOfRangeError(
                    unit.source,
                    m_compilationContext.sourceLocation(unit.fileId, tokenIndex),
                    std::string(lexeme),
                    std::string(foldValueTypeName(type)));
            }

            return std::nullopt;
        }

        return CompileTimeValue{ *value };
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

        if (!std::holds_alternative<bool>(operand->value))
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addUnaryOperandTypeMismatchError(
                    unit.source,
                    NodeSpans::expressionSourceLocation(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), unaryNode),
                    "!",
                    std::string(foldValueTypeName(operand->value)),
                    "a 'bool' operand");
            }

            return std::nullopt;
        }

        return CompileTimeValue{ FoldValue{ !std::get<bool>(operand->value) } };
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateBinary(const CompilationUnit& unit, u32 binaryNode, const std::optional<FoldValue>& literalType)
    {
        const auto operatorKind = ConvertToBinaryOperator(tokenKindOf(unit, binaryNode));
        const auto fold = BinaryFoldOf(operatorKind);
        if (fold == nullptr)
        {
            reportFormNotSupported(unit, binaryNode);
            return std::nullopt;
        }

        const auto binaryLayout = NodeLayout::binary(unit.nodeBuffer, binaryNode);
        const auto left = evaluateExpression(unit, binaryLayout.left, literalType);
        const auto right = evaluateExpression(unit, binaryLayout.right, literalType);

        if (!left || !right)
        {
            return std::nullopt;
        }

        const auto operatorToken = unit.nodeBuffer.mainToken(binaryNode);
        const auto operatorName = std::string(m_compilationContext.getLexeme(unit.fileId, operatorToken));
        const auto& operatorLocation = m_compilationContext.sourceLocation(unit.fileId, operatorToken);
        if (left->value.index() != right->value.index())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addComparisonOperandTypeMismatchError(
                    unit.source,
                    operatorLocation,
                    operatorName,
                    std::string(foldValueTypeName(left->value)),
                    std::string(foldValueTypeName(right->value)));
            }

            return std::nullopt;
        }

        const auto isLogical = operatorKind == BinaryOperatorKind::LogicalAnd || operatorKind == BinaryOperatorKind::LogicalOr;
        const auto isEquality = operatorKind == BinaryOperatorKind::Equal || operatorKind == BinaryOperatorKind::NotEqual;
        const auto isOrdering = !isLogical && !isEquality;
        auto expectedOperands = std::string_view{};
        if (isLogical && !std::holds_alternative<bool>(left->value))
        {
            expectedOperands = "'bool' operands";
        }
        else if (isOrdering && !isIntegerFoldValue(left->value))
        {
            expectedOperands = "numeric operands";
        }

        if (!expectedOperands.empty())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addBinaryOperandTypeMismatchError(
                    unit.source,
                    operatorLocation,
                    operatorName,
                    std::string(foldValueTypeName(left->value)),
                    std::string(expectedOperands));
            }

            return std::nullopt;
        }

        const auto result = fold(left->value, right->value);
        if (result.kind != FoldResultKind::Value)
        {
            reportFormNotSupported(unit, binaryNode);
            return std::nullopt;
        }

        return CompileTimeValue{ result.value };
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateName(const CompilationUnit& unit, u32 nameNode)
    {
        if (unit.nodeBuffer.subtreeSize(nameNode) > 1)
        {
            reportFormNotSupported(unit, nameNode);
            return std::nullopt;
        }

        const auto nameId = m_tokenNameIds.nameIdOf(unit, nameNode);
        const auto entry = m_constantsByNameId.find(nameId);
        if (entry == m_constantsByNameId.end())
        {
            reportNonConstant(unit, nameNode, nameId);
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
        auto typeName = std::optional<std::string_view>{};
        auto literalType = std::optional<FoldValue>{};
        if (declarationLayout.hasExplicitType)
        {
            typeName = explicitTypeName(*constant.unit, declarationLayout.explicitType);
            if (typeName)
            {
                literalType = zeroIntegerOfType(*typeName);
            }
        }

        auto value = evaluateExpression(*constant.unit, declarationLayout.right, literalType);
        if (value && declarationLayout.hasExplicitType && typeName != foldValueTypeName(value->value))
        {
            value = std::nullopt;
        }

        m_constantsInProgress.pop_back();
        constant.state = ConstantState::Evaluated;
        constant.value = value;
        return value;
    }

    void CompileTimeEvaluator::reportNonConstant(const CompilationUnit& unit, u32 nameNode, u32 nameId)
    {
        const auto location = locationOf(unit, nameNode);
        const auto name = std::string(m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(nameNode)));
        const auto entry = m_nonConstantsByNameId.find(nameId);
        if (entry == m_nonConstantsByNameId.end())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addUnknownNameError(unit.source, location, name);
            }

            return;
        }

        switch (entry->second)
        {
            case NonConstantKind::Declaration:
            {
                m_diagnostics.addStaticConditionUsesNonConstantError(unit.source, location, name);
                break;
            }
            case NonConstantKind::ConstantInStaticIf:
            {
                m_diagnostics.addStaticConditionUsesConstantInStaticIfError(unit.source, location, name);
                break;
            }
            case NonConstantKind::InitConstant:
            {
                m_diagnostics.addStaticConditionUsesInitConstantError(unit.source, location, name);
                break;
            }
        }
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

        m_diagnostics.addConstantUsesItselfError(unit.source, locationOf(unit, nameNode), cycleNames);
    }

    std::string_view CompileTimeEvaluator::constantName(const Constant& constant) const
    {
        const auto& buffer = constant.unit->nodeBuffer;
        const auto nameNode = NodeLayout::declaration(buffer, constant.declarationIndex).left;
        return m_compilationContext.getLexeme(constant.unit->fileId, buffer.mainToken(nameNode));
    }

    std::optional<std::string_view> CompileTimeEvaluator::explicitTypeName(const CompilationUnit& unit, u32 typeNode) const
    {
        if (unit.nodeBuffer.kind(typeNode) != NodeKind::TypeNameNode || unit.nodeBuffer.subtreeSize(typeNode) != 1)
        {
            return std::nullopt;
        }

        return m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(typeNode));
    }

    bool CompileTimeEvaluator::isInsideConstantValue() const noexcept
    {
        return !m_constantsInProgress.empty();
    }

    TokenKind CompileTimeEvaluator::tokenKindOf(const CompilationUnit& unit, u32 node) const
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        return tokens.getToken(static_cast<i32>(unit.nodeBuffer.mainToken(node))).kind;
    }

    SourceLocation CompileTimeEvaluator::locationOf(const CompilationUnit& unit, u32 node) const
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        return NodeSpans::expressionLocation(unit.nodeBuffer, tokens, node);
    }

    void CompileTimeEvaluator::reportFormNotSupported(const CompilationUnit& unit, u32 expressionNode)
    {
        m_diagnostics.addStaticConditionFormNotSupportedError(unit.source, locationOf(unit, expressionNode));
    }
}
