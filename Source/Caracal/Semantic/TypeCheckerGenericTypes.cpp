#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>

#include <utility>
#include <vector>

namespace Caracal
{
    // each T is bound to its own type parameter type
    // value := value gives a field of type T
    void TypeChecker::typeCheckGenericTypeMembers()
    {
        CARACAL_ZONE_NAMED("check.genericTypeMembers");
        for (const auto declaration : m_genericTypeDeclarations)
        {
            const auto& unit = unitFor(declaration);
            const auto templateType = typeOfNode(declaration);
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, declaration.index);
            const auto typeParameters = m_module.genericTypeData(m_module.getTypeDefinition(templateType)).typeParameters;
            bindTypeParameters(unit, typeLayout.typeParameters, typeParameters);

            pushScope(ScopeKind::Type);
            auto constructorParameters = std::vector<Parameter>{};
            if (typeLayout.hasConstructorParameters)
            {
                constructorParameters = typeCheckParametersNode(unit, typeLayout.constructorParameters);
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
                    typeCheckTemplateMethodSignature(unit, bodyStatement, templateType);
                }
            }

            popScope(true);
            m_typeArguments.clear();
            m_module.setTemplateConstructorParameters(m_module.getTypeDefinition(templateType), std::move(constructorParameters));

            // earlier type checker passes can queue specializations
            for (const auto specialization : m_module.typeSpecializationsOf(templateType))
            {
                addTypeSpecializationConstructor(specialization, m_module.genericTypeData(m_module.getTypeDefinition(specialization)).request);
            }
        }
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

        const auto request = NodeIndex{ unit.fileId, index };
        auto specialization = m_module.tryGetTypeSpecialization(templateType, typeArguments);
        if (specialization == Type::Undefined())
        {
            specialization = m_module.createTypeSpecialization(templateType, std::move(typeArguments), request);
        }

        if (m_module.genericTypeData(m_module.getTypeDefinition(templateType)).hasMembers)
        {
            addTypeSpecializationConstructor(specialization, request);
        }

        return specialization;
    }

    void TypeChecker::addTypeSpecializationConstructor(Type specialization, NodeIndex request)
    {
        m_module.createTypeSpecializationMembers(specialization);
        const auto constructorType = tryGetOverload(m_module.getTypeDefinition(specialization).tryGetMethodOverloadSet("new"));
        addPendingSpecialization(constructorType, request);
    }

    void TypeChecker::typeCheckTypeSpecializationConstructor(Type constructorType)
    {
        const auto specialization = m_module.getFunctionDefinition(constructorType).parentType();
        const auto& specializationDefinition = m_module.getTypeDefinition(specialization);
        const auto templateNode = specializationDefinition.definitionNode();
        const auto typeArguments = m_module.genericTypeData(specializationDefinition).typeArguments;
        const auto& unit = unitFor(templateNode);
        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, templateNode.index);
        bindTypeParameters(unit, typeLayout.typeParameters, typeArguments);
        loadTypeSpecializationNodeTypes(unit, typeLayout.body, specialization);

        auto parameterNodes = std::vector<u32>{};
        if (typeLayout.hasConstructorParameters)
        {
            NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.constructorParameters, parameterNodes);
        }

        pushScope(ScopeKind::Type);
        m_emitter.setAddressTakenLocals({});
        m_emitter.beginFunction(m_module.getFunctionDefinition(constructorType), nameLine(unit, templateNode.index));
        const auto parameters = m_module.getFunctionDefinition(constructorType).parameters();
        for (size_t position = 0; position < parameters.size(); ++position)
        {
            const auto nameId = internName(parameters[position].name());
            // first parameter is implicit this
            if (position > 0 && position - 1 < parameterNodes.size())
            {
                addVariableBinding(nameId, parameters[position].type(), nameLocation(unit, parameterNodes[position - 1]), unit.source, VariableBindingKind::Parameter);
            }
            m_emitter.emitParameter(nameId, static_cast<i32>(position), parameters[position]);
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

        m_emitter.endFunction();
        popScope(false);
    }

    void TypeChecker::loadTypeSpecializationNodeTypes(const CompilationUnit& unit, u32 body, Type specialization)
    {
        const auto bodyBegin = NodeLayout::subtreeBegin(unit.nodeBuffer, body);
        m_specializationNodeTypes.fileId = unit.fileId;
        m_specializationNodeTypes.firstIndex = bodyBegin;
        m_specializationNodeTypes.types = m_module.genericTypeData(m_module.getTypeDefinition(specialization)).bodyNodeTypes;
        if (m_specializationNodeTypes.types.size() != body - bodyBegin + 1)
        {
            m_specializationNodeTypes.types.assign(body - bodyBegin + 1, Type::Undefined());
        }
    }

    void TypeChecker::addTypeSpecializationMethod(Type methodType, NodeIndex call)
    {
        if (m_genericTypeDeclarations.empty())
        {
            return;
        }

        const auto& methodDefinition = m_module.getFunctionDefinition(methodType);
        const auto parentType = methodDefinition.parentType();
        if (methodDefinition.functionType() == FunctionType::SynthesizedConstructor
            || parentType.kind() != TypeKind::Type
            || !m_module.getTypeDefinition(parentType).isSpecialization())
        {
            return;
        }

        addPendingSpecialization(methodType, call);
    }
}
