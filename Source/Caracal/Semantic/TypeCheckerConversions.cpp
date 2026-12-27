#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Constants.h>
#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>

#include <vector>

namespace Caracal
{
    TypeChecker::CheckedValue TypeChecker::typeCheckConversionCall(const CompilationUnit& unit, u32 index, Type conversionTemplate, const ExpressionContext& context)
    {
        const auto& buffer = unit.nodeBuffer;
        const auto binaryLayout = NodeLayout::binary(buffer, index);
        const auto callIndex = binaryLayout.right;
        const auto nameExpressionIndex = NodeLayout::subtreeBegin(buffer, callIndex);
        if (!isTypeNameExpression(unit, binaryLayout.left))
        {
            const auto& templateDefinition = m_module.getFunctionDefinition(conversionTemplate);
            m_diagnostics.addStaticMethodCalledWithoutTypeNameError(
                unit.source,
                ExpressionSourceLocation(m_compilationContext, unit, callIndex),
                templateDefinition.name(),
                formatTypeName(m_module, templateDefinition.parentType()));
            return Type::Undefined();
        }

        auto conversion = Type::Undefined();
        if (NodeLayout::functionCallHasTypeArguments(buffer, callIndex))
        {
            auto conversions = OverloadSet{};
            conversions.overloads.push_back(conversionTemplate);
            conversion = resolveGenericCallee(unit, callIndex, NodeLayout::functionCallTypeArguments(buffer, callIndex), conversions);
        }
        else if (isConversionOfFloatLiteralToFloat(unit, callIndex, m_module.getFunctionDefinition(conversionTemplate).parentType()))
        {
            // 0.1 in f64.from(0.1) is an f64
            conversion = specializationOf(conversionTemplate, { m_module.getFunctionDefinition(conversionTemplate).parentType() });
        }
        else
        {
            conversion = inferMethodTemplateCallee(unit, callIndex, conversionTemplate, binaryLayout.left);
        }
        if (conversion == Type::Undefined())
        {
            return Type::Undefined();
        }

        recordType(unit, nameExpressionIndex, conversion);
        if (!checkConversionSource(unit, callIndex, conversion))
        {
            return Type::Undefined();
        }

        return finishResolvedMethodCall(unit, index, callIndex, nameExpressionIndex, conversion, context);
    }

    bool TypeChecker::isConversionOfFloatLiteralToFloat(const CompilationUnit& unit, u32 callIndex, Type targetType) const
    {
        const auto* targetDescription = m_module.tryGetBuiltinTypeDescription(targetType);
        if (targetDescription == nullptr || targetDescription->kind != BuiltinTypeKind::Float)
        {
            return false;
        }

        auto arguments = std::vector<u32>{};
        NodeLayout::functionCall(unit.nodeBuffer, callIndex, arguments);
        if (arguments.size() != 1)
        {
            return false;
        }

        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const auto literal = tryGetUntypedNumberLiteral(unit.nodeBuffer, tokens, NodeLayout::argumentValue(unit.nodeBuffer, arguments.front()));
        if (!literal.has_value())
        {
            return false;
        }

        const auto lexeme = m_compilationContext.getLexeme(unit.fileId, unit.nodeBuffer.mainToken(*literal));
        const auto isFloatLiteral = lexeme.find('.') != std::string_view::npos;
        return isFloatLiteral;
    }

    bool TypeChecker::checkConversionSource(const CompilationUnit& unit, u32 callIndex, Type conversion)
    {
        const auto& definition = m_module.getFunctionDefinition(conversion);
        const auto sourceType = definition.parameters().front().type();
        const auto* sourceDescription = m_module.tryGetBuiltinTypeDescription(sourceType);
        const auto* targetDescription = m_module.tryGetBuiltinTypeDescription(definition.parentType());
        const auto isIntegerSource = sourceDescription != nullptr && sourceDescription->kind == BuiltinTypeKind::Int;
        const auto isFloatSource = sourceDescription != nullptr && sourceDescription->kind == BuiltinTypeKind::Float;
        const auto isFloatTarget = targetDescription != nullptr && targetDescription->kind == BuiltinTypeKind::Float;
        auto isAccepted = isIntegerSource || (isFloatSource && isFloatTarget);
        auto methodName = BuiltinFromMethodName;
        if (definition.intrinsicKind() == IntrinsicKind::ConvertTruncate)
        {
            isAccepted = isFloatSource;
            methodName = BuiltinTruncateMethodName;
        }

        if (isAccepted)
        {
            return true;
        }

        auto location = ExpressionSourceLocation(m_compilationContext, unit, callIndex);
        auto arguments = std::vector<u32>{};
        NodeLayout::functionCall(unit.nodeBuffer, callIndex, arguments);
        if (!arguments.empty())
        {
            location = ExpressionSourceLocation(m_compilationContext, unit, NodeLayout::argumentValue(unit.nodeBuffer, arguments.front()));
        }

        m_diagnostics.addConversionNotSupportedError(
            unit.source,
            location,
            formatTypeName(m_module, sourceType),
            formatTypeName(m_module, definition.parentType()),
            methodName,
            isIntegerSource || isFloatSource,
            isFloatTarget);
        return false;
    }
}
