#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Semantic/SliceParameterPromotion.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>
#include <Caracal/Syntax/TokenBuffer.h>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Caracal
{
    [[nodiscard]] static SourceLocation TypeNameSpan(const CompilationContext& context, const CompilationUnit& unit, u32 index)
    {
        return NodeSpans::typeNameSpan(unit.nodeBuffer, context.tokenBuffer(unit.fileId), index);
    }

    void TypeChecker::typeCheckSignatures()
    {
        CARACAL_ZONE_NAMED("check.signatures");
        for (const auto& signatureDeclaration : m_signatureDeclarations)
        {
            const auto& unit = unitFor(signatureDeclaration.declaration);
            const auto index = signatureDeclaration.declaration.index;
            switch (signatureDeclaration.kind)
            {
                case SignatureDeclarationKind::GenericType:
                {
                    typeCheckGenericTypeSignature(signatureDeclaration.declaration);
                    break;
                }
                case SignatureDeclarationKind::Function:
                {
                    typeCheckFunctionSignature(unit, index);
                    break;
                }
                case SignatureDeclarationKind::Type:
                {
                    typeCheckTypeSignature(unit, index);
                    break;
                }
                case SignatureDeclarationKind::Enum:
                {
                    typeCheckEnumSignature(unit, index);
                    break;
                }
            }
        }

        reportInvalidOverloadSets();
        copyTestsStubParameters();
        promoteReadOnlySliceParameters(m_compilationContext, m_module, m_functionDeclarations, m_typeDeclarations, m_staticIfBranches);

        m_functionBodyStates.assign(m_functionDeclarations.size(), TypeCheckState::NotChecked);
        for (u32 index = 0; index < m_functionDeclarations.size(); ++index)
        {
            m_functionDeclarationIndexById.try_emplace(typeOfNode(m_functionDeclarations[index]).id(), index);
        }
    }

    void TypeChecker::typeCheckSignatureDefaultValues()
    {
        CARACAL_ZONE_NAMED("check.signatureDefaultValues");
        for (const auto& owner : m_defaultValueOwners)
        {
            const auto& unit = unitFor(owner.declaration);
            switch (owner.kind)
            {
                case DefaultValueOwnerKind::Function:
                {
                    typeCheckFunctionDefaultValues(unit, owner.declaration.index);
                    break;
                }
                case DefaultValueOwnerKind::Constructor:
                {
                    typeCheckConstructorDefaultValues(unit, owner.declaration.index);
                    break;
                }
                case DefaultValueOwnerKind::Method:
                {
                    typeCheckMethodDefaultValues(unit, owner.declaration.index);
                    break;
                }
            }
        }
    }

    void TypeChecker::addDefaultValueOwner(const CompilationUnit& unit, u32 index, DefaultValueOwnerKind kind, std::span<const Parameter> parameters)
    {
        if (std::ranges::any_of(parameters, &Parameter::hasDefaultNode))
        {
            m_defaultValueOwners.push_back(DefaultValueOwner{ NodeIndex{ unit.fileId, index }, kind });
        }
    }

    void TypeChecker::typeCheckFunctionSignature(const CompilationUnit& unit, u32 index)
    {
        const auto functionLayout = NodeLayout::functionDefinition(unit.nodeBuffer, index);
        auto functionType = typeOfNode(NodeIndex{ unit.fileId, index });
        if (functionType == Type::Undefined())
        {
            reportInternalError(unit, index, "this function has no type");
            return;
        }

        if (functionLayout.hasTypeParameters)
        {
            reportInvalidTypeParameters(unit, functionLayout.typeParameters);
            const auto& typeParameters = m_module.genericFunctionData(m_module.getFunctionDefinition(functionType)).typeParameters;
            bindTypeParameters(unit, functionLayout.typeParameters, typeParameters);
        }

        pushScope(ScopeKind::Function);
        auto parameters = typeCheckParametersNode(unit, functionLayout.parameters, false);
        auto returns = typeCheckReturnTypesNode(unit, functionLayout.returnTypes);
        popScope(false);
        m_bodyContext.typeArguments.clear();

        const auto functionName = nameOf(unit, index);

        auto& functionDefinition = m_module.getFunctionDefinition(functionType);
        auto annotations = std::vector<u32>{};
        NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, index, annotations);
        std::optional<std::string> symbolName;
        auto isRequiredExtern = false;
        const auto isExtern = validateCallableAnnotations(unit, annotations, symbolName, isRequiredExtern);
        if (isExtern && functionLayout.hasTypeParameters)
        {
            m_diagnostics.addExternGenericFunctionError(unit.source, nameLocation(unit, index), std::string(functionName));
        }
        else if (isExtern && isRequiredExtern)
        {
            m_module.markExternRequired(functionType);
        }

        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, functionLayout.parameters, parameterNodes);
        const auto isVariadic = !parameterNodes.empty() && NodeLayout::isVariadicParameter(unit.nodeBuffer, parameterNodes.back());
        if (functionLayout.hasTypeParameters)
        {
            reportGenericParameterDefaultValues(unit, parameters, parameterNodes);
        }
        if (isVariadic && !isExtern)
        {
            m_diagnostics.addNonExternVariadicFunctionError(
                unit.source,
                ParameterSpan(m_compilationContext, unit, parameterNodes.back()),
                std::string(functionName));
        }
        addDefaultValueOwner(unit, index, DefaultValueOwnerKind::Function, parameters);
        functionDefinition.setParameters(std::move(parameters));
        functionDefinition.setReturnTypes(std::move(returns));
        functionDefinition.setIsVariadic(isVariadic);
        functionDefinition.setSymbolName(std::move(symbolName));
        functionDefinition.setIsExtern(isExtern);
    }

    void TypeChecker::bindTypeParameters(const CompilationUnit& unit, u32 typeParametersNode, const std::vector<Type>& types)
    {
        m_bodyContext.typeArguments.clear();
        addTypeParameterBindings(unit, typeParametersNode, types);
    }

    void TypeChecker::addTypeParameterBindings(const CompilationUnit& unit, u32 typeParametersNode, const std::vector<Type>& types)
    {
        NodeLayout::collectChildren(unit.nodeBuffer, typeParametersNode, m_childrenScratch);
        for (size_t position = 0; position < m_childrenScratch.size(); ++position)
        {
            m_bodyContext.typeArguments.emplace_back(nameOf(unit, m_childrenScratch[position]), types[position]);
        }
    }

    Type TypeChecker::typeCheckTypeNameNode(const CompilationUnit& unit, u32 index)
    {
        if (unit.nodeBuffer.kind(index) == NodeKind::ArrayTypeNameNode)
        {
            return typeCheckArrayTypeNameNode(unit, index);
        }

        const auto name = nameOf(unit, index);
        auto type = Type::Undefined();
        auto isTypeParameter = false;
        for (const auto& [typeParameterName, typeArgument] : m_bodyContext.typeArguments)
        {
            if (typeParameterName == name)
            {
                type = typeArgument;
                isTypeParameter = true;
                break;
            }
        }
        if (!isTypeParameter)
        {
            type = m_module.tryGetTypeByName(name);
        }
        const auto hasTypeArguments = unit.nodeBuffer.subtreeSize(index) > 1;
        const auto isTemplate = !isTypeParameter
            && type.kind() == TypeKind::Type
            && (hasTypeArguments || !m_genericTypeDeclarations.empty())
            && m_module.getTypeDefinition(type).isTemplate();
        if (type != Type::Undefined() && hasTypeArguments && !isTemplate)
        {
            m_diagnostics.addTypeArgumentsOnNonGenericTypeError(
                unit.source,
                NodeSpans::typeNameSpan(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), index),
                std::string(name));
            return Type::Undefined();
        }
        if (isTemplate && !hasTypeArguments)
        {
            m_diagnostics.addTypeArgumentsMissingError(
                unit.source,
                nameLocation(unit, index),
                std::string(name),
                m_module.genericTypeData(m_module.getTypeDefinition(type)).typeParameters.size());
            return Type::Undefined();
        }
        if (isTemplate)
        {
            type = typeCheckGenericTypeName(unit, index, type);
            if (type == Type::Undefined())
            {
                return Type::Undefined();
            }
        }

        if (type != Type::Undefined())
        {
            if (!m_isPreludePass)
            {
                m_module.markPreludeTypeRequired(type);
            }

            const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
            if (unit.nodeBuffer.isReference(tokens, index))
            {
                if (type.isReference())
                {
                    reportInternalError(unit, index, "this type is already a reference");
                    return Type::Undefined();
                }
                type = type.toReference();
            }
            // TODO nullable handling
            return recordType(unit, index, type);
        }
        else if (!isTypeParameter)
        {
            m_diagnostics.addUnknownTypeError(unit.source, nameLocation(unit, index), std::string(name));
        }

        return Type::Undefined();
    }

    Type TypeChecker::typeCheckArrayTypeNameNode(const CompilationUnit& unit, u32 index)
    {
        const auto arrayTypeLayout = NodeLayout::arrayTypeName(unit.nodeBuffer, index);
        auto elementType = typeCheckTypeNameNode(unit, arrayTypeLayout.elementType);
        if (elementType == Type::Undefined())
        {
            return Type::Undefined();
        }

        // ownership rule: arrays cant store references or slices
        if (elementType.isReference() || elementType.kind() == TypeKind::Slice)
        {
            m_diagnostics.addReferenceOrSliceArrayElementError(
                unit.source,
                TypeNameSpan(m_compilationContext, unit, arrayTypeLayout.elementType));
        }
        else if (elementType.kind() == TypeKind::DynamicArray)
        {
            m_diagnostics.addDynamicArrayElementError(
                unit.source,
                TypeNameSpan(m_compilationContext, unit, arrayTypeLayout.elementType));
        }

        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        auto arrayType = Type::Undefined();
        switch (unit.nodeBuffer.arrayKind(tokens, index))
        {
            case ArrayTypeKind::Slice:
            {
                arrayType = m_module.getOrCreateArrayType(TypeKind::Slice, elementType, 0);
                break;
            }
            case ArrayTypeKind::Fixed:
            {
                if (!arrayTypeLayout.hasLength)
                {
                    return Type::Undefined();
                }

                const auto length = convertToI32(unit, arrayTypeLayout.lengthLiteral);
                arrayType = m_module.getOrCreateArrayType(TypeKind::FixedArray, elementType, length);
                break;
            }
            case ArrayTypeKind::Dynamic:
            {
                arrayType = m_module.getOrCreateArrayType(TypeKind::DynamicArray, elementType, 0);
                break;
            }
        }

        if (unit.nodeBuffer.isReference(tokens, index))
        {
            arrayType = arrayType.toReference();
        }

        return recordType(unit, index, arrayType);
    }

    void TypeChecker::typeCheckSourceTextDefault(const CompilationUnit& unit, u32 defaultIndex, std::span<const Parameter> earlierParameters)
    {
        const auto namedParameter = nameOf(unit, defaultIndex);
        for (const auto& parameter : earlierParameters)
        {
            if (parameter.name() == namedParameter)
            {
                return;
            }
        }

        m_diagnostics.addSourceTextMustReferToEarlierParameterError(unit.source, nameLocation(unit, defaultIndex), std::string(namedParameter));
    }

    void TypeChecker::typeCheckDefaultValue(const CompilationUnit& unit, u32 parameterIndex, Type parameterType, std::span<const Parameter> earlierParameters)
    {
        const auto parameterLayout = NodeLayout::parameter(unit.nodeBuffer, parameterIndex);
        auto defaultContext = ExpressionContext{};
        defaultContext.contextualNumberType = parameterType;
        auto checkedDefault = CheckedValue{ Type::Undefined() };
        {
            const ScopedValue<DeclarationContext> declarationContextScope{ m_bodyContext.declarationContext, DeclarationContext::DefaultValue };
            checkedDefault = typeCheckExpression(unit, parameterLayout.defaultValue, defaultContext);
        }
        const auto defaultType = checkedDefault.type;
        if (checkedDefault.folded.has_value())
        {
            m_emitter.recordDefaultArgumentFold(unit.fileId, parameterLayout.defaultValue, checkedDefault.folded.value());
        }
        if (defaultType != Type::Undefined() && !isAssignableTo(defaultType, parameterType))
        {
            const auto location = ExpressionSourceLocation(m_compilationContext, unit, parameterLayout.defaultValue);
            if (!tryAddArrayLengthMismatchError(unit, location, parameterType, defaultType))
            {
                m_diagnostics.addDefaultParameterTypeMismatchError(
                    unit.source,
                    location,
                    formatTypeName(m_module, parameterType),
                    formatTypeName(m_module, defaultType));
            }
        }
        if (unit.nodeBuffer.kind(parameterLayout.defaultValue) == NodeKind::SourceTextDefault)
        {
            typeCheckSourceTextDefault(unit, parameterLayout.defaultValue, earlierParameters);
        }
    }

    void TypeChecker::typeCheckDefaultValues(const CompilationUnit& unit, std::span<const u32> parameterNodes, std::span<const Parameter> parameters)
    {
        for (size_t position = 0; position < parameterNodes.size(); ++position)
        {
            if (NodeLayout::parameter(unit.nodeBuffer, parameterNodes[position]).hasDefaultValue)
            {
                typeCheckDefaultValue(unit, parameterNodes[position], parameters[position].type(), parameters.first(position));
            }
        }
    }

    void TypeChecker::typeCheckFunctionDefaultValues(const CompilationUnit& unit, u32 index)
    {
        const auto functionType = typeOfNode(NodeIndex{ unit.fileId, index });
        if (functionType == Type::Undefined())
        {
            return;
        }

        const auto functionLayout = NodeLayout::functionDefinition(unit.nodeBuffer, index);
        const auto& parameters = m_module.getFunctionDefinition(functionType).parameters();
        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, functionLayout.parameters, parameterNodes);

        pushScope(ScopeKind::Function);
        for (size_t position = 0; position < parameterNodes.size(); ++position)
        {
            if (NodeLayout::parameter(unit.nodeBuffer, parameterNodes[position]).hasDefaultValue
                && !m_module.containsAnyTypeParameter(parameters[position].type()))
            {
                typeCheckDefaultValue(unit, parameterNodes[position], parameters[position].type(), std::span<const Parameter>(parameters.data(), position));
            }
        }
        popScope(false);
    }

    void TypeChecker::typeCheckMethodDefaultValues(const CompilationUnit& unit, u32 methodIndex)
    {
        const auto methodType = typeOfNode(NodeIndex{ unit.fileId, methodIndex });
        if (methodType == Type::Undefined())
        {
            return;
        }

        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
        const auto& methodDefinition = m_module.getFunctionDefinition(methodType);
        const auto typeBindingCount = m_bodyContext.typeArguments.size();
        if (methodLayout.hasTypeParameters)
        {
            const auto& typeParameters = m_module.genericFunctionData(methodDefinition).typeParameters;
            const auto methodTypeParameters = std::vector<Type>(typeParameters.begin() + static_cast<std::ptrdiff_t>(typeBindingCount), typeParameters.end());
            addTypeParameterBindings(unit, methodLayout.typeParameters, methodTypeParameters);
        }

        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.parameters, parameterNodes);
        auto parameters = methodDefinition.parameters();
        if (methodDefinition.functionType() != FunctionType::StaticMethod)
        {
            parameters.erase(parameters.begin());
        }

        pushScope(ScopeKind::Method);
        typeCheckDefaultValues(unit, parameterNodes, parameters);
        popScope(false);
        m_bodyContext.typeArguments.erase(m_bodyContext.typeArguments.begin() + static_cast<std::ptrdiff_t>(typeBindingCount), m_bodyContext.typeArguments.end());
    }

    std::vector<Parameter> TypeChecker::typeCheckParametersNode(const CompilationUnit& unit, u32 index, bool checksDefaultValues)
    {
        std::vector<Parameter> parameters{};
        auto seenDefault = false;

        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, index, parameterNodes);

        // parameter names stay out of scope in this loop
        // default values cannot reference other parameters
        for (const auto parameterIndex : parameterNodes)
        {
            const auto parameterLayout = NodeLayout::parameter(unit.nodeBuffer, parameterIndex);
            const auto isVariadic = NodeLayout::isVariadicParameter(unit.nodeBuffer, parameterIndex);
            auto parameterName = std::string_view{};
            if (isVariadic)
            {
                parameterName = "varargs";
            }
            else
            {
                parameterName = nameOf(unit, parameterIndex);
            }

            auto parameterType = typeCheckTypeNameNode(unit, parameterLayout.typeName);
            if (parameterType == Type::Void())
            {
                m_diagnostics.addVoidParameterTypeError(
                    unit.source,
                    ParameterSpan(m_compilationContext, unit, parameterIndex),
                    std::string(parameterName));

                parameterType = Type::Undefined();
            }
            m_module.setNodeType(NodeIndex{ unit.fileId, parameterIndex }, parameterType);

            if (parameterLayout.hasDefaultValue)
            {
                if (checksDefaultValues)
                {
                    typeCheckDefaultValue(unit, parameterIndex, parameterType, parameters);
                }
                seenDefault = true;
            }
            else if (seenDefault && !isVariadic)
            {
                // once a parameter with a default value is seen, all following parameters must have defaults
                m_diagnostics.addNonTrailingDefaultParameterError(
                    unit.source,
                    ParameterSpan(m_compilationContext, unit, parameterIndex),
                    std::string(parameterName));
            }

            auto parameter = Parameter{ parameterName, parameterType, nullptr };
            if (parameterLayout.hasDefaultValue)
            {
                parameter.setDefaultValueNode(NodeIndex{ unit.fileId, parameterLayout.defaultValue });
            }
            parameters.push_back(std::move(parameter));
        }

        // finally add parameter names into the current scope
        for (const auto parameterIndex : parameterNodes)
        {
            if (nameOf(unit, parameterIndex) == "_")
            {
                continue;
            }

            auto nameId = 0u;
            if (NodeLayout::isVariadicParameter(unit.nodeBuffer, parameterIndex))
            {
                nameId = internName("varargs");
            }
            else
            {
                nameId = nameIdOf(unit, parameterIndex);
            }

            // a parameter can have the name of a global
            const auto* existing = tryGetBinding(nameId);
            if (existing == nullptr || existing->scopeIndex != static_cast<u32>(m_scopeFrames.size() - 1))
            {
                addVariableBinding(nameId, typeOfNode(NodeIndex{ unit.fileId, parameterIndex }), nameLocation(unit, parameterIndex), unit.source, VariableBindingKind::Parameter);
            }
            else
            {
                m_diagnostics.addDuplicateParameterDeclarationError(
                    unit.source,
                    nameLocation(unit, parameterIndex),
                    std::string(m_nameLexemes[nameId]),
                    existing->source,
                    existing->location);
            }
        }

        return parameters;
    }

    std::vector<Type> TypeChecker::typeCheckReturnTypesNode(const CompilationUnit& unit, u32 index)
    {
        std::vector<Type> types{};
        auto returnTypeNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, index, returnTypeNodes);
        for (const auto returnTypeNode : returnTypeNodes)
        {
            auto returnType = typeCheckTypeNameNode(unit, returnTypeNode);
            // ownership rule: returning references or slices is not allowed
            if (returnType.isReference() || returnType.kind() == TypeKind::Slice)
            {
                m_diagnostics.addReferenceOrSliceReturnError(
                    unit.source,
                    TypeNameSpan(m_compilationContext, unit, returnTypeNode));
            }
            types.push_back(returnType);
        }
        if (types.size() > 1)
        {
            reportInternalError(unit, returnTypeNodes[1], "the type checker supports only 1 return type");
            types.resize(1, Type::Undefined());
        }
        return types;
    }

    i32 TypeChecker::convertToI32(const CompilationUnit& unit, u32 numberLiteralIndex)
    {
        const auto literalType = typeCheckNumberLiteral(unit, numberLiteralIndex, ExpressionContext{}).type;
        if (literalType == Type::Undefined() || literalType != m_module.wellKnown().i32)
        {
            return 0;
        }

        const auto parsedValue = tryParseNumberLiteralValue(nameOf(unit, numberLiteralIndex), literalType, m_module);
        if (!parsedValue.has_value())
        {
            m_diagnostics.addNumberLiteralOutOfRangeError(
                unit.source,
                nameLocation(unit, numberLiteralIndex),
                std::string(nameOf(unit, numberLiteralIndex)),
                formatTypeName(m_module, m_module.wellKnown().i32));
            return 0;
        }

        return std::get<i32>(parsedValue.value());
    }
}
