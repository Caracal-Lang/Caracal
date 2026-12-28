#include <Caracal/Semantic/CompileTimeEvaluator.h>

#include <Caracal/Constants.h>
#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Semantic/EnumNumbering.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Syntax/BinaryOperatorKind.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/StringEscapes.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <array>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace Caracal
{
    [[nodiscard]] static CompileTimeValue BaseValueOf(const CompileTimeValue& value)
    {
        if (const auto* enumeration = value.enumValue())
        {
            return std::visit([](const auto& baseValue) { return CompileTimeValue{ baseValue }; }, enumeration->baseValue);
        }

        return value;
    }

    [[nodiscard]] static bool IsEnumOfBaseType(const CompileTimeValue& value, std::string_view typeName) noexcept
    {
        const auto* enumeration = value.enumValue();
        return enumeration != nullptr && enumeration->baseTypeName == typeName;
    }

    struct EnumIntegerType
    {
        bool isSigned;
        i32 bits;
    };

    [[nodiscard]] static std::optional<EnumIntegerType> EnumIntegerTypeOf(std::string_view baseTypeName)
    {
        const auto zero = zeroOfNumberType(baseTypeName);
        if (!zero || !isIntegerFoldValue(*zero))
        {
            return std::nullopt;
        }

        return std::visit([](const auto number)
            {
                using Number = std::remove_const_t<decltype(number)>;
                return EnumIntegerType{ std::is_signed_v<Number>, static_cast<i32>(sizeof(Number) * 8) };
            }, *zero);
    }

    [[nodiscard]] static BuiltinTypeDescription NumberDescriptionOf(const FoldValue& value)
    {
        return std::visit([](const auto number)
            {
                using Number = std::remove_const_t<decltype(number)>;
                auto kind = BuiltinTypeKind::Int;
                if constexpr (std::is_floating_point_v<Number>)
                {
                    kind = BuiltinTypeKind::Float;
                }
                return BuiltinTypeDescription{ kind, static_cast<i32>(sizeof(Number) * 8), std::is_signed_v<Number> };
            }, value);
    }

    static void WidenSmallerNumber(CompileTimeValue& left, CompileTimeValue& right)
    {
        if (!left.isNumber() || !right.isNumber())
        {
            return;
        }

        const auto leftDescription = NumberDescriptionOf(*left.foldValue());
        const auto rightDescription = NumberDescriptionOf(*right.foldValue());
        if (isWideningConversion(leftDescription, rightDescription))
        {
            left = CompileTimeValue{ convertFoldValue(*left.foldValue(), rightDescription) };
        }
        else if (isWideningConversion(rightDescription, leftDescription))
        {
            right = CompileTimeValue{ convertFoldValue(*right.foldValue(), leftDescription) };
        }
    }

    [[nodiscard]] static std::optional<FoldValue> EnumNumberOfType(std::string_view baseTypeName, i64 number)
    {
        if (baseTypeName == "bool")
        {
            return FoldValue{ number != 0 };
        }

        const auto zero = zeroOfNumberType(baseTypeName);
        if (!zero)
        {
            return std::nullopt;
        }

        return std::visit([number](const auto typeZero) { return FoldValue{ static_cast<std::remove_const_t<decltype(typeZero)>>(number) }; }, *zero);
    }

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
            {
                addNonConstant(unit, statementIndex, NonConstantKind::Declaration);
                break;
            }
            case NodeKind::EnumDefinitionStatement:
            {
                addNonConstant(unit, statementIndex, NonConstantKind::Declaration);
                addEnum(unit, statementIndex);
                break;
            }
            case NodeKind::StaticIfStatement:
            {
                addBranchDeclarations(unit, statementIndex);
                break;
            }
            default:
            {
                break;
            }
        }
    }

    void CompileTimeEvaluator::addBranchDeclarations(const CompilationUnit& unit, u32 staticIfIndex)
    {
        const auto layout = NodeLayout::staticIfStatement(unit.nodeBuffer, staticIfIndex);
        auto branches = std::vector<u32>{ layout.thenBlock };
        if (layout.hasElse)
        {
            branches.push_back(layout.elseBranch);
        }

        for (const auto branch : branches)
        {
            if (unit.nodeBuffer.kind(branch) == NodeKind::StaticIfStatement)
            {
                addBranchDeclarations(unit, branch);
                continue;
            }

            auto statements = std::vector<u32>{};
            NodeLayout::collectChildren(unit.nodeBuffer, branch, statements);
            for (const auto statement : statements)
            {
                if (unit.nodeBuffer.kind(statement) == NodeKind::StaticIfStatement)
                {
                    addBranchDeclarations(unit, statement);
                }
                else
                {
                    addStaticIfDeclaration(unit, statement);
                }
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
            {
                addNonConstant(unit, statementIndex, NonConstantKind::Declaration);
                break;
            }
            case NodeKind::EnumDefinitionStatement:
            {
                addNonConstant(unit, statementIndex, NonConstantKind::EnumInStaticIf);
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

    void CompileTimeEvaluator::addEnum(const CompilationUnit& unit, u32 enumIndex)
    {
        const auto enumDeclaration = EnumDeclaration{ &unit, enumIndex, ConstantState::NotEvaluated, {}, {} };
        m_enumsByNameId.try_emplace(m_tokenNameIds.nameIdOf(unit, enumIndex), enumDeclaration);
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluate(const CompilationUnit& unit, u32 expressionNode)
    {
        return evaluateExpression(unit, expressionNode, std::nullopt);
    }

    std::optional<bool> CompileTimeEvaluator::evaluateCondition(const CompilationUnit& unit, u32 conditionNode)
    {
        auto condition = evaluate(unit, conditionNode);
        if (!condition)
        {
            return std::nullopt;
        }

        if (IsEnumOfBaseType(*condition, "bool"))
        {
            condition = BaseValueOf(*condition);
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

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateNegatedIntegerLiteral(const CompilationUnit& unit, u32 numberNode, const std::optional<FoldValue>& literalType)
    {
        const auto type = numberTypeOf(unit, numberNode, literalType);
        if (!type || !isIntegerFoldValue(*type))
        {
            return std::nullopt;
        }

        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(numberNode));
        const auto negatedValue = tryParseNegatedIntegerLiteral(lexeme, NumberDescriptionOf(*type));
        if (!negatedValue)
        {
            return std::nullopt;
        }

        return CompileTimeValue{ foldValueOf(*negatedValue) };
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

    std::optional<FoldValue> CompileTimeEvaluator::literalTypeBesideOperand(const std::optional<CompileTimeValue>& otherOperand, const std::optional<FoldValue>& literalType)
    {
        if (!otherOperand || !otherOperand->isNumber())
        {
            return literalType;
        }

        return *otherOperand->foldValue();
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
            const auto negatedLiteral = evaluateNegatedIntegerLiteral(unit, operandNode, literalType);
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
        if (operatorKind == BinaryOperatorKind::MemberAccess)
        {
            const auto methodName = numberMethodNameOf(unit, binaryNode);
            if (methodName == BuiltinFromMethodName || methodName == BuiltinTruncateMethodName)
            {
                return evaluateConversionCall(unit, binaryNode);
            }

            if (methodName == BuiltinDivideTruncateMethodName || methodName == BuiltinRemainderMethodName)
            {
                return evaluateIntegerDivisionCall(unit, binaryNode);
            }

            return evaluateEnumField(unit, binaryNode);
        }

        const auto fold = BinaryFoldOf(operatorKind);
        if (fold == nullptr)
        {
            reportFormNotSupported(unit, binaryNode);
            return std::nullopt;
        }

        const auto binaryLayout = NodeLayout::binary(unit.nodeBuffer, binaryNode);
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const auto isLeftLiteral = isUntypedNumberLiteral(unit.nodeBuffer, tokens, binaryLayout.left);
        const auto isRightLiteral = isUntypedNumberLiteral(unit.nodeBuffer, tokens, binaryLayout.right);
        auto left = std::optional<CompileTimeValue>{};
        auto right = std::optional<CompileTimeValue>{};
        if (isLeftLiteral && !isRightLiteral)
        {
            right = evaluateExpression(unit, binaryLayout.right, literalType);
            left = evaluateExpression(unit, binaryLayout.left, literalTypeBesideOperand(right, literalType));
        }
        else if (isRightLiteral && !isLeftLiteral)
        {
            left = evaluateExpression(unit, binaryLayout.left, literalType);
            right = evaluateExpression(unit, binaryLayout.right, literalTypeBesideOperand(left, literalType));
        }
        else
        {
            left = evaluateExpression(unit, binaryLayout.left, literalType);
            right = evaluateExpression(unit, binaryLayout.right, literalType);
        }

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
        if (!isLogical)
        {
            WidenSmallerNumber(*left, *right);
        }

        const auto leftTypeName = left->typeName();
        const auto rightTypeName = right->typeName();
        const auto isEnumWithBaseType = !isArithmetic && (IsEnumOfBaseType(*left, rightTypeName) || IsEnumOfBaseType(*right, leftTypeName));
        if (leftTypeName != rightTypeName && !isEnumWithBaseType)
        {
            if (!isInsideConstantValue())
            {
                const auto& operatorLocation = m_compilationContext.sourceLocation(unit.fileId, unit.nodeBuffer.mainToken(binaryNode));
                const auto operatorName = formatBinaryOperator(operatorKind);
                if (isArithmetic)
                {
                    m_diagnostics.addArithmeticOperandTypeMismatchError(unit.source, operatorLocation, operatorName, std::string(leftTypeName), std::string(rightTypeName));
                }
                else
                {
                    m_diagnostics.addComparisonOperandTypeMismatchError(unit.source, operatorLocation, operatorName, std::string(leftTypeName), std::string(rightTypeName));
                }
            }

            return std::nullopt;
        }

        auto leftOperand = *left;
        auto rightOperand = *right;
        if (!isArithmetic)
        {
            leftOperand = BaseValueOf(*left);
            rightOperand = BaseValueOf(*right);
        }

        auto expectedOperands = std::string_view{};
        if (isLogical && !leftOperand.isBool())
        {
            expectedOperands = "'bool' operands";
        }
        else if (!isLogical && !isEquality && !leftOperand.isNumber())
        {
            expectedOperands = "numeric operands";
        }
        else if (isEquality && leftOperand.isFloat())
        {
            expectedOperands = "operands that can be compared for equality";
        }

        if (!expectedOperands.empty())
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addBinaryOperandTypeMismatchError(
                    unit.source,
                    m_compilationContext.sourceLocation(unit.fileId, unit.nodeBuffer.mainToken(binaryNode)),
                    formatBinaryOperator(operatorKind),
                    std::string(leftTypeName),
                    std::string(expectedOperands));
            }

            return std::nullopt;
        }

        if (const auto* leftText = leftOperand.text())
        {
            const auto isEqual = *leftText == *rightOperand.text();
            if (operatorKind == BinaryOperatorKind::Equal)
            {
                return CompileTimeValue{ FoldValue{ isEqual } };
            }

            return CompileTimeValue{ FoldValue{ !isEqual } };
        }

        const auto result = fold(*leftOperand.foldValue(), *rightOperand.foldValue());
        if (result.kind == FoldResultKind::DivideByZero && isIntegerFoldValue(*leftOperand.foldValue()))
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

    std::string_view CompileTimeEvaluator::numberMethodNameOf(const CompilationUnit& unit, u32 memberAccessNode) const
    {
        const auto& buffer = unit.nodeBuffer;
        const auto memberLayout = NodeLayout::binary(buffer, memberAccessNode);
        if (buffer.kind(memberLayout.left) != NodeKind::NameExpression || buffer.subtreeSize(memberLayout.left) > 1
            || buffer.kind(memberLayout.right) != NodeKind::FunctionCallExpression)
        {
            return {};
        }

        const auto targetZero = zeroOfNumberType(m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(memberLayout.left)));
        if (!targetZero)
        {
            return {};
        }

        const auto callee = NodeLayout::functionCallee(buffer, memberLayout.right);
        const auto methodName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(callee));
        if (methodName != BuiltinFromMethodName && !isIntegerFoldValue(*targetZero))
        {
            return {};
        }

        return methodName;
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateConversionCall(const CompilationUnit& unit, u32 memberAccessNode)
    {
        if (m_isInsideEnumValue)
        {
            return std::nullopt;
        }

        const auto& buffer = unit.nodeBuffer;
        const auto memberLayout = NodeLayout::binary(buffer, memberAccessNode);
        auto arguments = std::vector<u32>{};
        const auto callLayout = NodeLayout::functionCall(buffer, memberLayout.right, arguments);
        if (callLayout.hasTypeArguments || arguments.size() != 1 || NodeLayout::isNamedArgument(buffer, arguments.front()))
        {
            reportFormNotSupported(unit, memberAccessNode);
            return std::nullopt;
        }

        const auto targetTypeName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(memberLayout.left));
        const auto targetZero = *zeroOfNumberType(targetTypeName);
        const auto isFloatTarget = isFloatFoldValue(targetZero);
        auto literalType = std::optional<FoldValue>{};
        if (isFloatTarget && isUntypedNumberLiteral(buffer, m_compilationContext.tokenBuffer(unit.fileId), arguments.front()))
        {
            // 0.1 in f64.from(0.1) is an f64
            literalType = targetZero;
        }

        const auto argument = evaluateExpression(unit, arguments.front(), literalType);
        if (!argument)
        {
            return std::nullopt;
        }

        const auto callee = NodeLayout::functionCallee(buffer, memberLayout.right);
        const auto methodName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(callee));
        const auto isTruncate = methodName == BuiltinTruncateMethodName;
        auto isAccepted = argument->isNumber() && (isFloatTarget || !argument->isFloat());
        if (isTruncate)
        {
            isAccepted = argument->isFloat();
        }

        if (!isAccepted)
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addConversionNotSupportedError(
                    unit.source,
                    expressionSourceLocationOf(unit, arguments.front()),
                    std::string(argument->typeName()),
                    std::string(targetTypeName),
                    std::string(methodName),
                    argument->isNumber(),
                    isFloatTarget);
            }

            return std::nullopt;
        }

        const auto targetDescription = NumberDescriptionOf(targetZero);
        if (isTruncate)
        {
            return CompileTimeValue{ foldFloatToInteger(*argument->foldValue(), targetDescription) };
        }

        return CompileTimeValue{ convertFoldValue(*argument->foldValue(), targetDescription) };
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateIntegerDivisionCall(const CompilationUnit& unit, u32 memberAccessNode)
    {
        if (m_isInsideEnumValue)
        {
            return std::nullopt;
        }

        const auto& buffer = unit.nodeBuffer;
        const auto memberLayout = NodeLayout::binary(buffer, memberAccessNode);
        auto arguments = std::vector<u32>{};
        const auto callLayout = NodeLayout::functionCall(buffer, memberLayout.right, arguments);
        if (callLayout.hasTypeArguments 
            || arguments.size() != 2
            || NodeLayout::isNamedArgument(buffer, arguments[0]) 
            || NodeLayout::isNamedArgument(buffer, arguments[1]))
        {
            reportFormNotSupported(unit, memberAccessNode);
            return std::nullopt;
        }

        const auto targetTypeName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(memberLayout.left));
        const auto targetZero = *zeroOfNumberType(targetTypeName);
        const auto targetDescription = NumberDescriptionOf(targetZero);
        auto operands = std::array<FoldValue, 2>{};
        for (size_t i = 0; i < operands.size(); ++i)
        {
            const auto argument = evaluateExpression(unit, arguments[i], targetZero);
            if (!argument)
            {
                return std::nullopt;
            }

            const auto hasTargetType = argument->isNumber() && argument->typeName() == targetTypeName;
            if (!hasTargetType && (!argument->isNumber() || !isWideningConversion(NumberDescriptionOf(*argument->foldValue()), targetDescription)))
            {
                reportFormNotSupported(unit, memberAccessNode);
                return std::nullopt;
            }

            operands[i] = convertFoldValue(*argument->foldValue(), targetDescription);
        }

        auto result = FoldResult{ FoldResultKind::NotFoldable, FoldValue{} };
        if (numberMethodNameOf(unit, memberAccessNode) == BuiltinRemainderMethodName)
        {
            result = foldRemainder(operands[0], operands[1]);
        }
        else
        {
            result = foldIntegerDivision(operands[0], operands[1]);
        }

        if (result.kind == FoldResultKind::Value)
        {
            return CompileTimeValue{ result.value };
        }

        if (!isInsideConstantValue())
        {
            if (result.kind == FoldResultKind::DivideByZero)
            {
                m_diagnostics.addDivisionByZeroError(unit.source, expressionSourceLocationOf(unit, arguments[1]));
            }
            else
            {
                m_diagnostics.addConstantOverflowError(unit.source, expressionSourceLocationOf(unit, memberLayout.right), std::string(targetTypeName));
            }
        }

        return std::nullopt;
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateEnumField(const CompilationUnit& unit, u32 memberAccessNode)
    {
        // the type checker reports errors for enum fields
        if (m_isInsideEnumValue)
        {
            return std::nullopt;
        }

        const auto& buffer = unit.nodeBuffer;
        const auto memberLayout = NodeLayout::binary(buffer, memberAccessNode);
        if (buffer.kind(memberLayout.left) != NodeKind::NameExpression || buffer.subtreeSize(memberLayout.left) > 1
            || buffer.kind(memberLayout.right) != NodeKind::NameExpression || buffer.subtreeSize(memberLayout.right) > 1)
        {
            reportFormNotSupported(unit, memberAccessNode);
            return std::nullopt;
        }

        const auto enumNameId = m_tokenNameIds.nameIdOf(unit, memberLayout.left);
        const auto entry = m_enumsByNameId.find(enumNameId);
        if (entry == m_enumsByNameId.end())
        {
            reportNotAnEnum(unit, memberAccessNode, memberLayout.left, enumNameId);
            return std::nullopt;
        }

        auto& enumDeclaration = entry->second;
        if (enumDeclaration.state == ConstantState::NotEvaluated)
        {
            evaluateEnum(enumDeclaration);
        }

        const auto enumName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(memberLayout.left));
        const auto fieldName = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(memberLayout.right));
        const auto fieldNameId = m_tokenNameIds.nameIdOf(unit, memberLayout.right);
        const EnumFieldValue* field = nullptr;
        for (const auto& candidate : enumDeclaration.fields)
        {
            if (candidate.nameId == fieldNameId)
            {
                field = &candidate;
                break;
            }
        }

        if (field == nullptr)
        {
            if (!isInsideConstantValue())
            {
                m_diagnostics.addUnknownEnumFieldError(unit.source, locationOf(unit, memberLayout.right), std::string(enumName), std::string(fieldName));
            }

            return std::nullopt;
        }

        if (!field->value)
        {
            m_diagnostics.addStaticConditionConstantValueNotKnownError(
                unit.source,
                locationOf(unit, memberAccessNode),
                std::string(enumName) + "." + std::string(fieldName));
            return std::nullopt;
        }

        return CompileTimeValue{ CompileTimeEnumValue{ enumName, enumDeclaration.baseTypeName, *field->value } };
    }

    // temporary copy of TypeChecker::typeCheckEnumSignature and TypeChecker::typeCheckEnumFieldValues that reports no errors
    void CompileTimeEvaluator::evaluateEnum(EnumDeclaration& enumDeclaration)
    {
        const auto& unit = *enumDeclaration.unit;
        const auto& buffer = unit.nodeBuffer;
        const auto numbering = enumNumberingOf(unit, enumDeclaration.declarationIndex);
        auto children = std::vector<u32>{};
        NodeLayout::collectChildren(buffer, enumDeclaration.declarationIndex, children);
        auto firstField = size_t{ 0 };
        auto baseTypeName = std::optional<std::string_view>{};
        auto isBaseTypeKnown = true;
        if (!children.empty() && buffer.kind(children.front()) != NodeKind::EnumFieldDeclaration)
        {
            baseTypeName = explicitTypeName(unit, children.front());
            isBaseTypeKnown = baseTypeName.has_value();
            firstField = 1;
        }

        const auto defaultBaseTypeName = std::string_view{ m_compilationContext.options().defaultEnumBaseType };
        auto numbers = std::vector<std::optional<i64>>{};
        auto nextNumber = std::optional<i64>{ 0 };
        auto flagIndex = size_t{ 0 };
        for (auto fieldPosition = firstField; fieldPosition < children.size(); ++fieldPosition)
        {
            const auto fieldNode = children[fieldPosition];
            const auto nameId = m_tokenNameIds.nameIdOf(unit, fieldNode);
            auto isDuplicate = false;
            for (const auto& field : enumDeclaration.fields)
            {
                isDuplicate = isDuplicate || field.nameId == nameId;
            }

            if (isDuplicate)
            {
                continue;
            }

            enumDeclaration.fields.push_back(EnumFieldValue{ nameId, std::nullopt });
            numbers.push_back(std::nullopt);
            if (!numbering || !isBaseTypeKnown)
            {
                continue;
            }

            const auto fieldBaseTypeName = baseTypeName.value_or(defaultBaseTypeName);
            const auto valueExpression = NodeLayout::optionalChild(buffer, fieldNode);
            if (numbering->isFlag)
            {
                const auto integerType = EnumIntegerTypeOf(fieldBaseTypeName);
                const auto fits = !integerType || flagIndex < static_cast<size_t>(enumValueBits(integerType->isSigned, integerType->bits));
                if (!valueExpression.hasChild && fits)
                {
                    auto flagNumber = i64{ 0 };
                    if (flagIndex < 64)
                    {
                        flagNumber = static_cast<i64>(u64{ 1 } << flagIndex);
                    }

                    numbers.back() = flagNumber;
                }

                ++flagIndex;
            }
            else if (valueExpression.hasChild)
            {
                const auto isInsideEnumValue = m_isInsideEnumValue;
                m_isInsideEnumValue = true;
                const auto value = evaluateExpression(unit, valueExpression.child, zeroOfNumberType(fieldBaseTypeName));
                m_isInsideEnumValue = isInsideEnumValue;
                if (!value)
                {
                    nextNumber = std::nullopt;
                    continue;
                }

                // a string literal is a cstring in a cstring enum
                auto valueTypeName = value->typeName();
                if (value->text() != nullptr && baseTypeName == "cstring")
                {
                    valueTypeName = "cstring";
                }

                if (!baseTypeName)
                {
                    baseTypeName = valueTypeName;
                }
                else if (*baseTypeName != valueTypeName)
                {
                    nextNumber = std::nullopt;
                    continue;
                }

                if (const auto* folded = value->foldValue())
                {
                    enumDeclaration.fields.back().value = *folded;
                    if (isIntegerFoldValue(*folded))
                    {
                        nextNumber = addEnumStep(enumIntegerOf(*folded), numbering->step);
                    }
                }
                else
                {
                    enumDeclaration.fields.back().value = *value->text();
                }
            }
            else
            {
                const auto integerType = EnumIntegerTypeOf(fieldBaseTypeName);
                if (nextNumber && (!integerType || enumNumberFits(integerType->isSigned, integerType->bits, *nextNumber)))
                {
                    numbers.back() = nextNumber;
                }

                nextNumber = addEnumStep(nextNumber, numbering->step);
            }
        }

        enumDeclaration.baseTypeName = baseTypeName.value_or(defaultBaseTypeName);
        for (size_t fieldIndex = 0; fieldIndex < numbers.size(); ++fieldIndex)
        {
            if (numbers[fieldIndex])
            {
                if (const auto value = EnumNumberOfType(enumDeclaration.baseTypeName, *numbers[fieldIndex]))
                {
                    enumDeclaration.fields[fieldIndex].value = *value;
                }
            }
        }

        enumDeclaration.state = ConstantState::Evaluated;
    }

    std::optional<CompileTimeEvaluator::EnumNumbering> CompileTimeEvaluator::enumNumberingOf(const CompilationUnit& unit, u32 enumIndex) const
    {
        const auto& buffer = unit.nodeBuffer;
        auto annotations = std::vector<u32>{};
        NodeLayout::collectAnnotationsBefore(buffer, enumIndex, annotations);
        auto numbering = EnumNumbering{ false, 1 };
        auto hasStep = false;
        for (const auto annotation : annotations)
        {
            const auto name = m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(annotation));
            auto arguments = std::vector<u32>{};
            NodeLayout::collectChildren(buffer, annotation, arguments);
            if (name == FlagAnnotationName && arguments.empty())
            {
                numbering.isFlag = true;
                continue;
            }

            if (name != StepAnnotationName || arguments.size() != 1 || buffer.kind(arguments.front()) != NodeKind::NumberLiteral)
            {
                return std::nullopt;
            }

            const auto type = numberTypeOf(unit, arguments.front(), std::nullopt);
            if (!type || !std::holds_alternative<i32>(*type))
            {
                return std::nullopt;
            }

            const auto step = tryParseNumberFoldValue(m_compilationContext.getLexeme(unit.fileId, buffer.mainToken(arguments.front())), *type);
            if (!step)
            {
                return std::nullopt;
            }

            numbering.step = std::get<i32>(*step);
            hasStep = true;
        }

        if (numbering.isFlag && hasStep)
        {
            return std::nullopt;
        }

        return numbering;
    }

    std::optional<CompileTimeValue> CompileTimeEvaluator::evaluateName(const CompilationUnit& unit, u32 nameNode)
    {
        // the type checker reports errors for enum fields
        if (m_isInsideEnumValue)
        {
            return std::nullopt;
        }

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
            case NonConstantKind::EnumInStaticIf:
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

        m_diagnostics.addConstantDependsOnItselfError(unit.source, locationOf(unit, nameNode), cycleNames);
    }

    void CompileTimeEvaluator::reportNotAnEnum(const CompilationUnit& unit, u32 memberAccessNode, u32 nameNode, u32 nameId)
    {
        const auto entry = m_nonConstantsByNameId.find(nameId);
        if (entry != m_nonConstantsByNameId.end() && entry->second == NonConstantKind::EnumInStaticIf)
        {
            const auto name = std::string(m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(nameNode)));
            m_diagnostics.addStaticConditionUsesConstantInStaticIfError(unit.source, locationOf(unit, nameNode), name);
            return;
        }

        if (entry != m_nonConstantsByNameId.end() || m_constantsByNameId.contains(nameId))
        {
            reportFormNotSupported(unit, memberAccessNode);
            return;
        }

        reportNonConstant(unit, nameNode, nameId);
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
        return !m_constantsInProgress.empty() || m_isInsideEnumValue;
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
        // the type checker reports errors for enum fields
        if (m_isInsideEnumValue)
        {
            return;
        }

        m_diagnostics.addStaticConditionFormNotSupportedError(unit.source, locationOf(unit, expressionNode));
    }
}
