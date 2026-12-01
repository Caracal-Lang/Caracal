#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Syntax/BinaryOperatorKind.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/StringEscapes.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <string>
#include <variant>

namespace Caracal
{
    [[nodiscard]] static BinaryFoldFunction BinaryFoldOf(BinaryOperatorKind operatorKind) noexcept
    {
        switch (operatorKind)
        {
            case BinaryOperatorKind::AdditionWrapping:
            {
                return &foldAddition;
            }
            case BinaryOperatorKind::SubtractionWrapping:
            {
                return &foldSubtraction;
            }
            case BinaryOperatorKind::MultiplicationWrapping:
            {
                return &foldMultiplication;
            }
            case BinaryOperatorKind::Division:
            {
                return &foldFloatDivision;
            }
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

        if (!condition->isBool())
        {
            m_diagnostics.addNonBoolIfConditionError(
                unit.source,
                locationOf(unit, conditionNode),
                std::string(condition->typeName()));
            return std::nullopt;
        }

        return std::get<bool>(*condition->foldValue());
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
            case NodeKind::StringLiteral:
            {
                const auto lexeme = m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(expressionNode));
                return CompileTimeValue{ replaceEscapeSequences(lexeme.substr(1, lexeme.size() - 2)) };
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
                return evaluateUnary(unit, expressionNode, literalType);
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
        const auto type = numberTypeOf(unit, numberNode, literalType);
        if (!type)
        {
            reportFormNotSupported(unit, numberNode);
            return std::nullopt;
        }

        const auto tokenIndex = unit.nodeBuffer.mainToken(numberNode);
        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, tokenIndex);
        const auto value = tryParseNumberFoldValue(lexeme, *type);
        if (!value)
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addNumberLiteralOutOfRangeError(
                    unit.source,
                    m_compilationContext.sourceLocation(unit.fileId, tokenIndex),
                    std::string(lexeme),
                    std::string(foldValueTypeName(*type)));
            }

            return std::nullopt;
        }

        return CompileTimeValue{ *value };
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateNegatedI32Literal(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType)
    {
        const auto type = numberTypeOf(unit, numberNode, literalType);
        if (!type || !std::holds_alternative<i32>(*type))
        {
            return std::nullopt;
        }

        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(numberNode));
        if (tryParseNumberFoldValue(lexeme, *type))
        {
            return std::nullopt;
        }

        const auto negatedValue = tryParseNegatedI32Literal(lexeme);
        if (!negatedValue)
        {
            return std::nullopt;
        }

        return CompileTimeValue{ FoldValue{ *negatedValue } };
    }

    std::optional<FoldValue> CompileTimeEvaluator::numberTypeOf(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType) const
    {
        const auto suffix = NodeLayout::optionalChild(unit.nodeBuffer, numberNode);
        if (suffix.hasChild)
        {
            const auto suffixName = explicitTypeName(unit, suffix.child);
            if (!suffixName)
            {
                return std::nullopt;
            }

            return zeroOfNumberType(*suffixName);
        }

        const auto& options = m_compilationContext.options();
        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(numberNode));
        if (lexeme.find('.') != std::string_view::npos)
        {
            if (literalType && isFloatFoldValue(*literalType))
            {
                return literalType;
            }

            return zeroOfNumberType(options.defaultFloatingType);
        }

        if (literalType && isIntegerFoldValue(*literalType))
        {
            return literalType;
        }

        return zeroOfNumberType(options.defaultIntegerType);
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateUnary(const CompilationUnit& unit, u32 unaryNode, const std::optional<FoldValue>& literalType)
    {
        const auto operatorKind = tokenKindOf(unit, unaryNode);
        if (operatorKind != TokenKind::Bang && operatorKind != TokenKind::Minus)
        {
            reportFormNotSupported(unit, unaryNode);
            return std::nullopt;
        }

        const auto operandNode = NodeLayout::unaryOperand(unaryNode);
        if (operatorKind == TokenKind::Minus && unit.nodeBuffer.kind(operandNode) == NodeKind::NumberLiteral)
        {
            const auto negatedLiteral = evaluateNegatedI32Literal(unit, operandNode, literalType);
            if (negatedLiteral)
            {
                return negatedLiteral;
            }
        }

        const auto operand = evaluateExpression(unit, operandNode, literalType);
        if (!operand)
        {
            return std::nullopt;
        }

        if (operatorKind == TokenKind::Bang)
        {
            if (!operand->isBool())
            {
                if (!isInsideConstantValue())
                {
                    m_diagnostics.addUnaryOperandTypeMismatchError(
                        unit.source,
                        expressionSourceLocationOf(unit, unaryNode),
                        "!",
                        std::string(operand->typeName()),
                        "a 'bool' operand");
                }

                return std::nullopt;
            }

            return CompileTimeValue{ FoldValue{ !std::get<bool>(*operand->foldValue()) } };
        }

        if (!operand->isNumber())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addUnaryOperandTypeMismatchError(
                    unit.source,
                    expressionSourceLocationOf(unit, unaryNode),
                    "-",
                    std::string(operand->typeName()),
                    "a numeric operand");
            }

            return std::nullopt;
        }

        const auto result = foldValueNegation(*operand->foldValue());
        if (result.kind == FoldResultKind::Overflow)
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addConstantOverflowError(
                    unit.source,
                    expressionSourceLocationOf(unit, unaryNode),
                    std::string(operand->typeName()));
            }

            return std::nullopt;
        }

        if (result.kind != FoldResultKind::Value)
        {
            reportFormNotSupported(unit, unaryNode);
            return std::nullopt;
        }

        return CompileTimeValue{ result.value };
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

        const auto isLogical = operatorKind == BinaryOperatorKind::LogicalAnd || operatorKind == BinaryOperatorKind::LogicalOr;
        const auto isEquality = operatorKind == BinaryOperatorKind::Equal || operatorKind == BinaryOperatorKind::NotEqual;
        const auto isWrapping = operatorKind == BinaryOperatorKind::AdditionWrapping
            || operatorKind == BinaryOperatorKind::SubtractionWrapping
            || operatorKind == BinaryOperatorKind::MultiplicationWrapping;
        const auto isArithmetic = isWrapping || operatorKind == BinaryOperatorKind::Division;
        if (left->typeName() != right->typeName())
        {
            if (!isInsideConstantValue())
            {
                const auto& operatorLocation = m_compilationContext.sourceLocation(unit.fileId, unit.nodeBuffer.mainToken(binaryNode));
                const auto operatorName = formatBinaryOperator(operatorKind);
                const auto leftTypeName = std::string(left->typeName());
                const auto rightTypeName = std::string(right->typeName());
                if (isArithmetic)
                {
                    m_diagnostics.addArithmeticOperandTypeMismatchError(unit.source, operatorLocation, operatorName, leftTypeName, rightTypeName);
                }
                else
                {
                    m_diagnostics.addComparisonOperandTypeMismatchError(unit.source, operatorLocation, operatorName, leftTypeName, rightTypeName);
                }
            }

            return std::nullopt;
        }

        auto expectedOperands = std::string_view{};
        if (isLogical && !left->isBool())
        {
            expectedOperands = "'bool' operands";
        }
        else if (!isLogical && !isEquality && !left->isNumber())
        {
            expectedOperands = "numeric operands";
        }

        if (!expectedOperands.empty())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addBinaryOperandTypeMismatchError(
                    unit.source,
                    m_compilationContext.sourceLocation(unit.fileId, unit.nodeBuffer.mainToken(binaryNode)),
                    formatBinaryOperator(operatorKind),
                    std::string(left->typeName()),
                    std::string(expectedOperands));
            }

            return std::nullopt;
        }

        if (const auto* leftText = left->text())
        {
            const auto isEqual = *leftText == *right->text();
            if (operatorKind == BinaryOperatorKind::Equal)
            {
                return CompileTimeValue{ FoldValue{ isEqual } };
            }

            return CompileTimeValue{ FoldValue{ !isEqual } };
        }

        const auto result = fold(*left->foldValue(), *right->foldValue());
        if (result.kind == FoldResultKind::DivideByZero && isIntegerFoldValue(*left->foldValue()))
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addDivisionByZeroError(unit.source, expressionSourceLocationOf(unit, binaryLayout.right));
            }

            return std::nullopt;
        }

        const auto wraps = isWrapping && result.kind == FoldResultKind::Overflow;
        if (result.kind != FoldResultKind::Value && !wraps)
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
                literalType = zeroOfNumberType(*typeName);
            }
        }

        auto value = evaluateExpression(*constant.unit, declarationLayout.right, literalType);
        if (value && declarationLayout.hasExplicitType && typeName != value->typeName())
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

    SourceLocation CompileTimeEvaluator::expressionSourceLocationOf(const CompilationUnit& unit, u32 node) const
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        return NodeSpans::expressionSourceLocation(unit.nodeBuffer, tokens, node);
    }

    void CompileTimeEvaluator::reportFormNotSupported(const CompilationUnit& unit, u32 expressionNode)
    {
        m_diagnostics.addStaticConditionFormNotSupportedError(unit.source, locationOf(unit, expressionNode));
    }
}
