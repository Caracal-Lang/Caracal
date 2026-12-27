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

    bool TypeChecker::checkConversionSource(const CompilationUnit& unit, u32 callIndex, Type conversion)
    {
        const auto& definition = m_module.getFunctionDefinition(conversion);
        const auto sourceType = definition.parameters().front().type();
        const auto* sourceDescription = m_module.tryGetBuiltinTypeDescription(sourceType);
        auto acceptedKind = BuiltinTypeKind::Int;
        auto methodName = BuiltinWrapMethodName;
        if (definition.intrinsicKind() == IntrinsicKind::ConvertTruncate)
        {
            acceptedKind = BuiltinTypeKind::Float;
            methodName = BuiltinTruncateMethodName;
        }

        if (sourceDescription != nullptr && sourceDescription->kind == acceptedKind)
        {
            return true;
        }

        const auto isNumberSource = sourceDescription != nullptr
            && (sourceDescription->kind == BuiltinTypeKind::Int || sourceDescription->kind == BuiltinTypeKind::Float);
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
            isNumberSource);
        return false;
    }
}
