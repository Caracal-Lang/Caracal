#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Constants.h>
#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/OperatorRegistration.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>

#include <string_view>
#include <utility>
#include <vector>

namespace Caracal
{
    // each specialization gets constructor and method stubs
    void TypeChecker::typeCheckGenericTypeSignatures()
    {
        CARACAL_ZONE_NAMED("check.genericTypeSignatures");
        for (const auto declaration : m_genericTypeDeclarations)
        {
            const auto& unit = unitFor(declaration);
            const auto templateType = typeOfNode(declaration);
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, declaration.index);
            const auto typeParameters = m_module.genericTypeData(m_module.getTypeDefinition(templateType)).typeParameters;
            
            auto annotations = std::vector<u32>{};
            NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, declaration.index, annotations);
            std::erase_if(annotations, [this, &unit](u32 annotation) { return nameOf(unit, annotation) == BuiltinAnnotationName; });
            validateTypeAnnotation(unit, declaration.index, annotations);
            
            bindTypeParameters(unit, typeLayout.typeParameters, typeParameters);

            pushScope(ScopeKind::Type);
            auto constructorParameters = std::vector<Parameter>{};
            if (typeLayout.hasConstructorParameters)
            {
                constructorParameters = typeCheckParametersNode(unit, typeLayout.constructorParameters, false);
            }

            auto bodyStatements = std::vector<u32>{};
            NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) == NodeKind::MethodDefinitionStatement)
                {
                    typeCheckTemplateMethodSignature(unit, bodyStatement, templateType);
                }
            }

            popScope(false);
            m_typeArguments.clear();
            m_module.setTemplateSignatures(m_module.getTypeDefinition(templateType), std::move(constructorParameters));
        }
    }

    void TypeChecker::typeCheckGenericTypeMembers()
    {
        CARACAL_ZONE_NAMED("check.genericTypeMembers");
        auto checkedTemplates = std::unordered_set<i32>{};
        for (const auto declaration : m_genericTypeDeclarations)
        {
            const auto& unit = unitFor(declaration);
            const auto templateType = typeOfNode(declaration);
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, declaration.index);
            const auto& templateData = m_module.genericTypeData(m_module.getTypeDefinition(templateType));
            const auto typeParameters = templateData.typeParameters;
            const auto constructorParameters = templateData.constructorParameters;

            bindTypeParameters(unit, typeLayout.typeParameters, typeParameters);

            pushScope(ScopeKind::Type);
            if (typeLayout.hasConstructorParameters)
            {
                typeCheckTemplateConstructorParameters(unit, typeLayout.constructorParameters, constructorParameters);
            }

            auto fieldIndex = 0;
            auto bodyStatements = std::vector<u32>{};
            NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::TypeFieldDeclaration)
                {
                    continue;
                }

                typeCheckTemplateFieldDeclaration(unit, bodyStatement, templateType, fieldIndex);
                ++fieldIndex;
            }

            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) == NodeKind::MethodDefinitionStatement)
                {
                    typeCheckTemplateMethodDefaultValues(unit, bodyStatement);
                }
            }

            popScope(true);
            m_typeArguments.clear();
            checkedTemplates.insert(templateType.id());
            reportTemplateFieldsThatContainTheirType(templateType, constructorParameters, checkedTemplates);
            reportTemplateFieldsThatNest(templateType, checkedTemplates);
            m_module.setTemplateFields(m_module.getTypeDefinition(templateType));
        }
    }

    void TypeChecker::typeCheckTemplateConstructorParameters(const CompilationUnit& unit, u32 parametersNode, const std::vector<Parameter>& parameters)
    {
        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, parametersNode, parameterNodes);
        typeCheckDefaultValues(unit, parameterNodes, parameters);

        for (size_t position = 0; position < parameterNodes.size(); ++position)
        {
            const auto nameId = internName(parameters[position].name());
            const auto* existing = tryGetBinding(nameId);
            if (existing == nullptr || existing->scopeIndex != static_cast<u32>(m_scopeFrames.size() - 1))
            {
                addVariableBinding(nameId, parameters[position].type(), nameLocation(unit, parameterNodes[position]), unit.source, VariableBindingKind::Parameter);
            }
        }
    }

    void TypeChecker::typeCheckTemplateMethodDefaultValues(const CompilationUnit& unit, u32 methodIndex)
    {
        const auto methodType = typeOfNode(NodeIndex{ unit.fileId, methodIndex });
        if (methodType == Type::Undefined())
        {
            return;
        }

        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
        const auto& methodDefinition = m_module.getFunctionDefinition(methodType);
        const auto typeBindingCount = m_typeArguments.size();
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
        m_typeArguments.erase(m_typeArguments.begin() + static_cast<std::ptrdiff_t>(typeBindingCount), m_typeArguments.end());
    }

    Type TypeChecker::typeCheckGenericTypeName(const CompilationUnit& unit, u32 index, Type templateType)
    {
        auto typeArgumentNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, NodeLayout::lastChild(index), typeArgumentNodes);
        const auto typeParameterCount = m_module.genericTypeData(m_module.getTypeDefinition(templateType)).typeParameters.size();
        if (typeArgumentNodes.size() != typeParameterCount)
        {
            m_diagnostics.addWrongNumberOfTypeArgumentsError(
                unit.source,
                NodeSpans::typeNameSpan(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), index),
                std::string(nameOf(unit, index)),
                typeParameterCount,
                typeArgumentNodes.size());
            return Type::Undefined();
        }

        auto typeArguments = std::vector<Type>{};
        for (const auto typeArgumentNode : typeArgumentNodes)
        {
            const auto typeArgument = typeCheckTypeNameNode(unit, typeArgumentNode);
            if (typeArgument == Type::Undefined())
            {
                return Type::Undefined();
            }
            if (typeArgument.isReference())
            {
                m_diagnostics.addReferenceTypeArgumentError(
                    unit.source,
                    NodeSpans::typeNameSpan(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), typeArgumentNode));
                return Type::Undefined();
            }
            typeArguments.push_back(typeArgument);
        }

        return m_module.getOrCreateTypeSpecialization(templateType, std::move(typeArguments));
    }

    [[nodiscard]] static OverloadSet StaticMethodOverloadSet(const SemanticContext& module, const TypeDefinition& definition, std::string_view methodName)
    {
        auto staticMethods = OverloadSet{};
        const auto* overloadSet = definition.tryGetMethodOverloadSet(methodName);
        if (overloadSet == nullptr)
        {
            return staticMethods;
        }

        for (const auto method : overloadSet->overloads)
        {
            const auto* methodDefinition = module.tryGetFunctionDefinition(method);
            if (methodDefinition != nullptr && methodDefinition->functionType() == FunctionType::StaticMethod)
            {
                staticMethods.overloads.push_back(method);
            }
        }

        return staticMethods;
    }

    bool TypeChecker::isStaticCallOfGenericType(const CompilationUnit& unit, u32 receiver, u32 member) const
    {
        const auto& buffer = unit.nodeBuffer;
        if (m_genericTypeDeclarations.empty()
            || buffer.kind(member) != NodeKind::FunctionCallExpression
            || buffer.kind(receiver) != NodeKind::NameExpression
            || tryGetBinding(nameIdOf(unit, receiver)) != nullptr)
        {
            return false;
        }

        const auto type = m_module.tryGetTypeByName(nameOf(unit, receiver));
        if (type.kind() != TypeKind::Type)
        {
            return false;
        }

        const auto& definition = m_module.getTypeDefinition(type);
        if (!definition.isTemplate() || !m_module.genericTypeData(definition).hasSignatures)
        {
            return false;
        }

        const auto memberName = nameOf(unit, NodeLayout::subtreeBegin(buffer, member));
        if (memberName == "new")
        {
            return true;
        }

        return !StaticMethodOverloadSet(m_module, definition, memberName).overloads.empty();
    }

    Type TypeChecker::typeCheckInferredStaticCallReceiver(const CompilationUnit& unit, u32 index, u32 receiver, u32 call)
    {
        const auto templateType = m_module.tryGetTypeByName(nameOf(unit, receiver));
        const auto memberNameIndex = NodeLayout::subtreeBegin(unit.nodeBuffer, call);
        const auto memberName = std::string(nameOf(unit, memberNameIndex));
        const auto staticMethods = StaticMethodOverloadSet(m_module, m_module.getTypeDefinition(templateType), memberName);
        if (staticMethods.isOverloaded())
        {
            // the receiver is the parent type of the selected method, Box'i32 for Box'i32.make
            const auto methodType = resolveOverload(unit, call, memberNameIndex, staticMethods);
            if (methodType == Type::Undefined())
            {
                return Type::Undefined();
            }

            return recordType(unit, receiver, m_module.getFunctionDefinition(methodType).parentType());
        }

        auto argumentValues = std::vector<u32>{};
        auto argumentTypes = std::vector<Type>{};
        if (!typeCheckArgumentsForInference(unit, call, argumentValues, argumentTypes))
        {
            return Type::Undefined();
        }

        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto& templateData = m_module.genericTypeData(templateDefinition);
        auto callee = InferenceCallee{ templateDefinition.name(), memberName, templateData.typeParameters, {} };
        if (memberName == "new")
        {
            for (const auto& parameter : templateData.constructorParameters)
            {
                callee.parameterTypes.push_back(parameter.type().toBaseType());
            }
        }
        else
        {
            for (const auto& parameter : m_module.getFunctionDefinition(staticMethods.firstOverload()).parameters())
            {
                callee.parameterTypes.push_back(parameter.type().toBaseType());
            }
        }

        auto typeArguments = inferTypeArguments(unit, index, callee, argumentValues, argumentTypes, true);
        if (typeArguments.empty())
        {
            return Type::Undefined();
        }

        const auto specialization = m_module.getOrCreateTypeSpecialization(templateType, std::move(typeArguments));
        return recordType(unit, receiver, specialization);
    }

    void TypeChecker::typeCheckTypeSpecializationConstructor(Type constructorType)
    {
        const auto specialization = m_module.getFunctionDefinition(constructorType).parentType();
        const auto templateNode = beginTypeSpecializationCheck(specialization);
        const auto& unit = unitFor(templateNode);
        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, templateNode.index);

        auto parameterNodes = std::vector<u32>{};
        if (typeLayout.hasConstructorParameters)
        {
            NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.constructorParameters, parameterNodes);
        }

        const auto emitsBody = !m_isDeclarationCheck;
        pushScope(ScopeKind::Type);
        if (emitsBody)
        {
            m_emitter.setAddressTakenLocals({});
            m_emitter.beginFunction(m_module.getFunctionDefinition(constructorType), nameLine(unit, templateNode.index));
        }
        const auto parameters = m_module.getFunctionDefinition(constructorType).parameters();
        for (size_t position = 0; position < parameters.size(); ++position)
        {
            const auto nameId = internName(parameters[position].name());
            // first parameter is implicit this
            if (position > 0 && position - 1 < parameterNodes.size())
            {
                addVariableBinding(nameId, parameters[position].type(), nameLocation(unit, parameterNodes[position - 1]), unit.source, VariableBindingKind::Parameter);
            }
            if (emitsBody)
            {
                m_emitter.emitParameter(nameId, static_cast<i32>(position), parameters[position]);
            }
        }

        auto fieldIndex = 0;
        auto bodyStatements = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.body, bodyStatements);
        for (const auto bodyStatement : bodyStatements)
        {
            if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::TypeFieldDeclaration)
            {
                continue;
            }

            // typeCheckTemplateFieldDeclaration checks a field without an explicit type
            if (m_isDeclarationCheck && !NodeLayout::declaration(unit.nodeBuffer, bodyStatement).hasExplicitType)
            {
                ++fieldIndex;
                continue;
            }

            const bool failedBeforeField = m_emitter.emissionFailed();
            if (m_options.recordsSourceLocations)
            {
                const ScopedValue<SourceLine> sourceLineScope{ m_emitter.currentSourceLine(), statementLine(unit, bodyStatement) };
                typeCheckSpecializationFieldDeclaration(unit, bodyStatement, specialization, fieldIndex);
            }
            else
            {
                typeCheckSpecializationFieldDeclaration(unit, bodyStatement, specialization, fieldIndex);
            }

            recordLoweringFailure(unit, bodyStatement, failedBeforeField);
            ++fieldIndex;
        }

        if (emitsBody)
        {
            m_emitter.endFunction();
        }
        popScope(false);
    }

    // Box'T.equals for == and Box'T.notEquals for !=
    const OperatorSignature* TypeChecker::tryRegisterSpecializationOperatorMethod(Type type, BinaryOperatorKind operation)
    {
        const auto methodName = methodNameOfOperator(operation);
        if (methodName.empty() || !type.isBaseType() || type.kind() != TypeKind::Type || !m_module.getTypeDefinition(type).isSpecialization())
        {
            return nullptr;
        }

        const auto* overloadSet = m_module.tryGetMethodOverloadSet(m_module.getTypeDefinition(type), methodName);
        if (overloadSet == nullptr)
        {
            return nullptr;
        }

        const auto methods = overloadSet->overloads;
        for (const auto method : methods)
        {
            const auto& definition = m_module.getFunctionDefinition(method);
            if (definition.functionType() != FunctionType::StaticMethod || definition.isTemplate())
            {
                continue;
            }

            auto& typeDefinition = m_module.getTypeDefinition(type);
            if (tryAddOperatorMethod(typeDefinition, type, method, operation, m_module))
            {
                return typeDefinition.tryGetOperatorSignature(operation);
            }
        }

        return nullptr;
    }

    // binds the type parameters of the template to the type arguments of the specialization
    // copies bodyNodeTypes of the specialization into m_specializationNodeTypes
    // returns the definition node of the template
    NodeIndex TypeChecker::beginTypeSpecializationCheck(Type specialization)
    {
        const auto& specializationDefinition = m_module.getTypeDefinition(specialization);
        const auto templateNode = specializationDefinition.definitionNode();
        const auto typeArguments = m_module.genericTypeData(specializationDefinition).typeArguments;
        const auto& unit = unitFor(templateNode);
        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, templateNode.index);
        bindTypeParameters(unit, typeLayout.typeParameters, typeArguments);

        resetSpecializationNodeTypes(unit, typeLayout.body);
        const auto& bodyNodeTypes = m_module.genericTypeData(m_module.getTypeDefinition(specialization)).bodyNodeTypes;
        if (bodyNodeTypes.size() == m_specializationNodeTypes.types.size())
        {
            m_specializationNodeTypes.types = bodyNodeTypes;
        }

        return templateNode;
    }
}
