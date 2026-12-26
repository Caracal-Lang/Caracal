#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Constants.h>
#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/OperatorRegistration.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Caracal
{
    [[nodiscard]] static SourceLocation ParametersNodeSpan(const CompilationContext& context, const CompilationUnit& unit, u32 parametersIndex)
    {
        return NodeSpans::parametersNodeSpan(unit.nodeBuffer, context.tokenBuffer(unit.fileId), parametersIndex);
    }

    [[nodiscard]] static std::optional<SourceLocation> TypeFieldLocation(
        const CompilationContext& compilationContext,
        const StaticIfBranches& staticIfBranches,
        const TypeDefinition& typeDefinition,
        const FieldDefinition& fieldDefinition)
    {
        const auto definitionNode = typeDefinition.definitionNode();
        if (definitionNode.index == InvalidNodeIndex)
        {
            return std::nullopt;
        }

        const auto& buffer = compilationContext.nodeBuffer(definitionNode.fileId);
        const auto typeLayout = NodeLayout::typeDefinition(buffer, definitionNode.index);
        std::vector<u32> bodyStatements;
        staticIfBranches.collectActiveChildren(compilationContext.units()[definitionNode.fileId], typeLayout.body, bodyStatements);

        auto remaining = fieldDefinition.index();
        for (const auto statement : bodyStatements)
        {
            if (buffer.kind(statement) == NodeKind::AnnotationNode)
            {
                continue;
            }

            if (remaining > 0)
            {
                --remaining;
                continue;
            }

            if (buffer.kind(statement) != NodeKind::TypeFieldDeclaration)
            {
                return std::nullopt;
            }

            const auto declarationLayout = NodeLayout::declaration(buffer, statement);
            return compilationContext.sourceLocation(definitionNode.fileId, buffer.mainToken(declarationLayout.left));
        }

        return std::nullopt;
    }

    void TypeChecker::collectMethodDeclarations()
    {
        for (const auto typeDeclaration : m_typeDeclarations)
        {
            const auto& unit = unitFor(typeDeclaration);
            const auto typeIndex = typeDeclaration.index;
            const auto typeType = m_module.tryGetTypeByName(nameOf(unit, typeIndex));
            if (typeType == Type::Undefined())
            {
                reportInternalError(unit, typeIndex, "this type is not registered");
                continue;
            }

            auto& typeDefinition = m_module.getTypeDefinition(typeType);
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex);
            const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
            auto annotations = std::vector<u32>{};
            NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, typeIndex, annotations);
            const auto isBuiltin = NodeLayout::annotationsContain(unit.nodeBuffer, tokens, annotations, BuiltinAnnotationName);
            auto bodyStatements = std::vector<u32>{};
            m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::MethodDefinitionStatement)
                {
                    continue;
                }

                const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, bodyStatement);
                const auto modifier = unit.nodeBuffer.methodModifier(tokens, methodLayout.methodName);
                const auto methodName = nameOf(unit, methodLayout.methodName);
                if (unit.nodeBuffer.methodNameIsNew(tokens, methodLayout.methodName))
                {
                    auto constructorLocation = nameLocation(unit, typeIndex);
                    if (typeLayout.hasConstructorParameters)
                    {
                        constructorLocation = ParametersNodeSpan(m_compilationContext, unit, typeLayout.constructorParameters);
                    }

                    m_diagnostics.addTypeDotNewDeclarationError(
                        unit.source,
                        nameLocation(unit, methodLayout.methodName),
                        constructorLocation,
                        std::string(nameOf(unit, typeIndex)));
                    continue;
                }

                std::vector<Parameter> declarationParameters{};
                if (modifier != MethodModifier::Static)
                {
                    declarationParameters.emplace_back(ImplicitThisName, typeDefinition.type().toReference());
                }

                const auto parameterNames = collectParameterNames(unit, methodLayout.parameters);
                declarationParameters.insert(declarationParameters.end(), parameterNames.begin(), parameterNames.end());

                const auto existingType = tryGetOverload(typeDefinition.tryGetMethodOverloadSet(methodName));
                if (isBuiltin && existingType != Type::Undefined())
                {
                    m_diagnostics.addDuplicateBuiltinMethodDeclarationError(
                        unit.source,
                        nameLocation(unit, methodLayout.methodName),
                        std::string(methodName),
                        typeDefinition.name(),
                        methodNameLocation(m_module.getFunctionDefinition(existingType)));
                    continue;
                }

                auto& methodDefinition = m_module.createMethod(typeDefinition, modifier, std::string(methodName), std::move(declarationParameters), std::vector<Type>());
                methodDefinition.setDefinitionNode(NodeIndex{ unit.fileId, bodyStatement });
                if (!isBuiltin)
                {
                    methodDefinition.setBodyCheckState(TypeCheckState::NotChecked);
                }

                m_module.setNodeType(NodeIndex{ unit.fileId, bodyStatement }, methodDefinition.type());
                if (methodLayout.hasTypeParameters)
                {
                    auto typeParameters = std::vector<Type>{};
                    NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.typeParameters, m_childrenScratch);
                    for (const auto typeParameterIndex : m_childrenScratch)
                    {
                        const auto typeParameter = m_module.createTypeParameter(nameOf(unit, typeParameterIndex));
                        m_module.setNodeType(NodeIndex{ unit.fileId, typeParameterIndex }, typeParameter);
                        typeParameters.push_back(typeParameter);
                    }
                    m_module.setTypeParameters(methodDefinition, std::move(typeParameters));
                }
            }

            if (isBuiltin)
            {
                // builtin types are not constructible, they get no synthesized constructor
                continue;
            }

            std::vector<Parameter> constructorParameters{};
            constructorParameters.emplace_back(ImplicitThisName, typeType.toReference());

            if (typeLayout.hasConstructorParameters)
            {
                const auto parameterNames = collectParameterNames(unit, typeLayout.constructorParameters);
                constructorParameters.insert(constructorParameters.end(), parameterNames.begin(), parameterNames.end());
            }

            static_cast<void>(m_module.createConstructor(typeDefinition, std::move(constructorParameters)));
        }
    }

    void TypeChecker::collectMethodAnnotationsBefore(const CompilationUnit& unit, u32 methodIndex, const TypeDefinition& typeDefinition, std::vector<u32>& annotations) const
    {
        NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, methodIndex, annotations);
        if (typeDefinition.definitionNode().index == InvalidNodeIndex)
        {
            return;
        }

        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, typeDefinition.definitionNode().index);
        const auto bodyBegin = NodeLayout::subtreeBegin(unit.nodeBuffer, typeLayout.body);
        std::erase_if(annotations, [bodyBegin](u32 annotation) { return annotation < bodyBegin; });
    }

    void TypeChecker::typeCheckTypeSignature(const CompilationUnit& unit, u32 index)
    {
        const auto typeType = m_module.tryGetTypeByName(nameOf(unit, index));
        if (typeType == Type::Undefined())
        {
            reportInternalError(unit, index, "this type is not registered");
            return;
        }

        auto annotations = std::vector<u32>{};
        NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, index, annotations);
        validateTypeAnnotation(unit, index, annotations);

        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, index);
        const auto isBuiltin = NodeLayout::annotationsContain(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), annotations, BuiltinAnnotationName);
        if (isBuiltin)
        {
            if (typeLayout.hasConstructorParameters)
            {
                m_diagnostics.addBuiltinTypeConstructorIgnoredWarning(
                    unit.source,
                    ParametersNodeSpan(m_compilationContext, unit, typeLayout.constructorParameters),
                    std::string(nameOf(unit, index)));
            }
        }
        else
        {
            typeCheckConstructorSignature(unit, index, typeType);
        }

        auto bodyStatements = std::vector<u32>{};
        m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
        for (const auto bodyStatement : bodyStatements)
        {
            if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::MethodDefinitionStatement)
            {
                continue;
            }

            const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, bodyStatement);
            if (unit.nodeBuffer.methodNameIsNew(m_compilationContext.tokenBuffer(unit.fileId), methodLayout.methodName))
            {
                continue;
            }

            if (typeOfNode(NodeIndex{ unit.fileId, bodyStatement }) == Type::Undefined())
            {
                continue;
            }

            typeCheckMethodSignature(unit, bodyStatement, typeType);
            auto& typeDefinition = m_module.getTypeDefinition(typeType);
            if (!isBuiltin && rejectInvalidMethodOverload(unit, bodyStatement, typeDefinition))
            {
                continue;
            }

            if (isBuiltin)
            {
                validateBuiltinMethod(m_compilationContext, unit, bodyStatement, typeDefinition, typeType, m_module, m_diagnostics);
            }
            else
            {
                validateStaticMethodTypeName(unit, bodyStatement, typeDefinition);
                registerOperatorMethod(m_compilationContext, unit, bodyStatement, typeDefinition, typeType, m_module);
            }
        }
    }

    void TypeChecker::typeCheckConstructorDefaultValues(const CompilationUnit& unit, u32 typeIndex)
    {
        const auto typeType = m_module.tryGetTypeByName(nameOf(unit, typeIndex));
        const auto constructorType = tryGetOverload(m_module.getTypeDefinition(typeType).tryGetMethodOverloadSet("new"));
        auto parameters = m_module.getFunctionDefinition(constructorType).parameters();
        parameters.erase(parameters.begin());
        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex).constructorParameters, parameterNodes);

        pushScope(ScopeKind::Type);
        typeCheckDefaultValues(unit, parameterNodes, parameters);
        popScope(false);
    }

    void TypeChecker::typeCheckMethodSignature(const CompilationUnit& unit, u32 methodIndex, Type typeType)
    {
        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
        const auto methodName = nameOf(unit, methodLayout.methodName);
        auto methodType = typeOfNode(NodeIndex{ unit.fileId, methodIndex });
        if (methodType == Type::Undefined())
        {
            reportInternalError(unit, methodIndex, "this method has no type");
            return;
        }

        if (methodLayout.hasTypeParameters)
        {
            reportInvalidTypeParameters(unit, methodLayout.typeParameters);
            const auto typeParameters = m_module.genericFunctionData(m_module.getFunctionDefinition(methodType)).typeParameters;
            bindTypeParameters(unit, methodLayout.typeParameters, typeParameters);
        }

        pushScope(ScopeKind::Method);
        auto parameters = typeCheckParametersNode(unit, methodLayout.parameters, false);
        auto returns = typeCheckReturnTypesNode(unit, methodLayout.returnTypes);
        popScope(false);
        m_bodyContext.typeArguments.clear();

        auto& methodDefinition = m_module.getFunctionDefinition(methodType);

        auto annotations = std::vector<u32>{};
        collectMethodAnnotationsBefore(unit, methodIndex, m_module.getTypeDefinition(typeType), annotations);

        std::optional<std::string> symbolName;
        auto isRequiredExtern = false;
        const auto isExtern = validateCallableAnnotations(unit, annotations, symbolName, isRequiredExtern);
        if (isExtern && isRequiredExtern)
        {
            m_module.markExternRequired(methodType);
        }
        if (isExtern && !m_isPreludePass)
        {
            m_emitter.recordExternDefinition(methodType);
        }
        if (isExtern && !symbolName.has_value())
        {
            // methods need to specify the extern symbol name
            for (const auto annotation : annotations)
            {
                if (nameOf(unit, annotation) == ExternAnnotationName)
                {
                    m_diagnostics.addExternMethodRequiresSymbolError(unit.source, annotationLocation(unit, annotation), methodDefinition.fullName());
                    break;
                }
            }
        }

        auto parameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.parameters, parameterNodes);
        const auto isVariadic = !parameterNodes.empty() && NodeLayout::isVariadicParameter(unit.nodeBuffer, parameterNodes.back());
        if (isVariadic && !isExtern)
        {
            m_diagnostics.addNonExternVariadicFunctionError(
                unit.source,
                ParameterSpan(m_compilationContext, unit, parameterNodes.back()),
                std::string(methodName));
        }
        if (methodLayout.hasTypeParameters)
        {
            reportGenericParameterDefaultValues(unit, parameters, parameterNodes);
            if (isExtern)
            {
                m_diagnostics.addExternGenericFunctionError(unit.source, nameLocation(unit, methodLayout.methodName), std::string(methodName));
            }
        }

        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        if (unit.nodeBuffer.methodModifier(tokens, methodLayout.methodName) != MethodModifier::Static)
        {
            parameters.insert(parameters.begin(), Parameter{ ImplicitThisName, typeType.toReference() });
        }
        addDefaultValueOwner(unit, methodIndex, DefaultValueOwnerKind::Method, parameters);
        methodDefinition.setParameters(std::move(parameters));
        methodDefinition.setReturnTypes(std::move(returns));
        methodDefinition.setIsVariadic(isVariadic);
        methodDefinition.setSymbolName(std::move(symbolName));
        methodDefinition.setIsExtern(isExtern);
    }

    void TypeChecker::validateStaticMethodTypeName(const CompilationUnit& unit, u32 methodIndex, TypeDefinition& typeDefinition)
    {
        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        if (!unit.nodeBuffer.methodHasTypeName(tokens, methodLayout.methodName))
        {
            return;
        }

        const auto typeNameToken = unit.nodeBuffer.methodTypeNameToken(tokens, methodLayout.methodName);
        const auto typeName = m_compilationContext.getLexeme(unit.fileId, typeNameToken);
        if (typeName == typeDefinition.name())
        {
            return;
        }

        m_diagnostics.addStaticMethodTypeNameMismatchError(
            unit.source,
            m_compilationContext.sourceLocation(unit.fileId, typeNameToken),
            std::string(typeName),
            typeDefinition.name(),
            std::string(nameOf(unit, methodLayout.methodName)));
    }

    void TypeChecker::typeCheckConstructorSignature(const CompilationUnit& unit, u32 typeIndex, Type typeType)
    {
        auto constructorType = tryGetOverload(m_module.getTypeDefinition(typeType).tryGetMethodOverloadSet("new"));
        if (constructorType == Type::Undefined())
        {
            reportInternalError(unit, typeIndex, "this type has no constructor");
            return;
        }

        std::vector<Parameter> constructorParameters{};
        constructorParameters.emplace_back(ImplicitThisName, typeType.toReference());

        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex);
        if (typeLayout.hasConstructorParameters)
        {
            pushScope(ScopeKind::Type);
            auto declaredConstructorParameters = typeCheckParametersNode(unit, typeLayout.constructorParameters, false);
            popScope(false);
            addDefaultValueOwner(unit, typeIndex, DefaultValueOwnerKind::Constructor, declaredConstructorParameters);

            constructorParameters.insert(
                constructorParameters.end(),
                declaredConstructorParameters.begin(),
                declaredConstructorParameters.end());
        }

        auto& constructorDefinition = m_module.getFunctionDefinition(constructorType);
        constructorDefinition.setParameters(std::move(constructorParameters));
        constructorDefinition.setReturnTypes(std::vector<Type>{});
    }

    [[nodiscard]] static Type TemplateOfFieldType(const SemanticContext& context, Type fieldType) noexcept
    {
        while (fieldType.kind() == TypeKind::FixedArray && !fieldType.isReference())
        {
            fieldType = context.getArrayElementType(fieldType);
        }
        if (fieldType.isReference())
        {
            return Type::Undefined();
        }

        return context.templateOf(fieldType);
    }

    // if First'T is checked before Second'T, a cycle of the 2 produces an error at the field of Second'T
    void TypeChecker::reportTemplateFieldsThatContainTheirType(Type templateType, const std::vector<Parameter>& constructorParameters, const std::unordered_set<i32>& checkedTemplates)
    {
        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto typeName = m_module.specializationName(templateDefinition.name(), m_module.genericTypeData(templateDefinition).typeParameters);
        auto selfContainingFields = std::vector<size_t>{};
        const auto& fields = templateDefinition.fields();
        for (size_t position = 0; position < fields.size(); ++position)
        {
            const auto fieldTemplate = TemplateOfFieldType(m_module, fields[position].type());
            auto visitedTemplates = std::unordered_set<i32>{};
            if (fieldTemplate == Type::Undefined() || !templateFieldsReach(fieldTemplate, templateType, checkedTemplates, visitedTemplates))
            {
                continue;
            }

            selfContainingFields.push_back(position);
            const auto location = TypeFieldLocation(m_compilationContext, m_staticIfBranches, templateDefinition, fields[position]);
            if (location.has_value())
            {
                m_diagnostics.addTypeContainsItselfError(
                    unitFor(templateDefinition.definitionNode()).source,
                    location.value(),
                    fields[position].name(),
                    typeName,
                    formatTypeName(m_module, fields[position].type()));
            }
        }

        if (selfContainingFields.empty())
        {
            return;
        }

        auto selfContainingConstructorParameters = std::vector<size_t>{};
        for (size_t position = 0; position < constructorParameters.size(); ++position)
        {
            const auto parameterTemplate = TemplateOfFieldType(m_module, constructorParameters[position].type());
            auto visitedTemplates = std::unordered_set<i32>{};
            if (parameterTemplate != Type::Undefined() && templateFieldsReach(parameterTemplate, templateType, checkedTemplates, visitedTemplates))
            {
                selfContainingConstructorParameters.push_back(position);
            }
        }

        m_module.setSelfContainingMembers(templateDefinition, std::move(selfContainingFields), std::move(selfContainingConstructorParameters));
    }

    bool TypeChecker::templateFieldsReach(Type fromTemplate, Type targetTemplate, const std::unordered_set<i32>& checkedTemplates, std::unordered_set<i32>& visitedTemplates)
    {
        if (fromTemplate == targetTemplate)
        {
            return true;
        }
        if (!checkedTemplates.contains(fromTemplate.id()) || !visitedTemplates.insert(fromTemplate.id()).second)
        {
            return false;
        }

        for (const auto& field : m_module.getTypeDefinition(fromTemplate).fields())
        {
            const auto fieldTemplate = TemplateOfFieldType(m_module, field.type());
            if (fieldTemplate != Type::Undefined() && templateFieldsReach(fieldTemplate, targetTemplate, checkedTemplates, visitedTemplates))
            {
                return true;
            }
        }

        return false;
    }

    static void CollectTypeSpecializations(const SemanticContext& context, Type type, std::vector<Type>& specializations)
    {
        const auto baseType = type.toBaseType();
        if (IsArrayKind(baseType.kind()))
        {
            CollectTypeSpecializations(context, context.getArrayElementType(baseType), specializations);
            return;
        }
        if (baseType.kind() != TypeKind::Type)
        {
            return;
        }
        const auto& definition = context.getTypeDefinition(baseType);
        if (!definition.isSpecialization())
        {
            return;
        }

        specializations.push_back(baseType);
        for (const auto typeArgument : context.genericTypeData(definition).typeArguments)
        {
            CollectTypeSpecializations(context, typeArgument, specializations);
        }
    }

    [[nodiscard]] static std::vector<TypeParameterPath> PathsThroughField(const SemanticContext& context, const TypeParameterPath& path, size_t fieldIndex)
    {
        const auto& definition = context.getTypeDefinition(path.templateType);
        const auto typeParameter = context.genericTypeData(definition).typeParameters[path.parameterIndex];
        auto specializations = std::vector<Type>{};
        CollectTypeSpecializations(context, definition.fields()[fieldIndex].type(), specializations);

        auto paths = std::vector<TypeParameterPath>{};
        for (const auto specialization : specializations)
        {
            const auto& typeArguments = context.genericTypeData(context.getTypeDefinition(specialization)).typeArguments;
            for (size_t position = 0; position < typeArguments.size(); ++position)
            {
                if (!context.containsTypeParameter(typeArguments[position], typeParameter))
                {
                    continue;
                }

                auto longerPath = TypeParameterPath{ context.templateOf(specialization), position, path.specializations, path.nestedArgument };
                longerPath.specializations.push_back(specialization);
                if (!longerPath.nestedArgument.has_value() && typeArguments[position] != typeParameter)
                {
                    longerPath.nestedArgument = NestedTypeArgument{ path.templateType, fieldIndex, specialization, position, typeParameter };
                }
                paths.push_back(std::move(longerPath));
            }
        }
        return paths;
    }

    // returns U and [T; 2] for the names T and U of Pair'T,U and the path Pair'U,[T; 2]
    [[nodiscard]] static std::vector<std::string> ReplaceTypeParametersAlongPath(const SemanticContext& context, const std::vector<Type>& specializations, Type startTemplate, std::vector<std::string> names)
    {
        auto typeParameters = context.genericTypeData(context.getTypeDefinition(startTemplate)).typeParameters;
        for (const auto specialization : specializations)
        {
            auto nextNames = std::vector<std::string>{};
            for (const auto typeArgument : context.genericTypeData(context.getTypeDefinition(specialization)).typeArguments)
            {
                nextNames.push_back(context.nameWithReplacedTypeParameters(typeArgument, typeParameters, names));
            }
            names = std::move(nextNames);
            typeParameters = context.genericTypeData(context.getTypeDefinition(context.templateOf(specialization))).typeParameters;
        }
        return names;
    }

    // if First'T is checked before Second'T, a cycle of the 2 produces an error at the field of Second'T
    void TypeChecker::reportTemplateFieldsThatNest(Type templateType, const std::unordered_set<i32>& checkedTemplates)
    {
        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto& templateData = m_module.genericTypeData(templateDefinition);
        const auto parameterCount = templateData.typeParameters.size();
        const auto selfContainingFields = templateData.selfContainingFields;
        const auto fieldCount = templateDefinition.fields().size();
        auto nestingFields = std::vector<size_t>{};
        for (size_t position = 0; position < fieldCount; ++position)
        {
            if (std::ranges::find(selfContainingFields, position) != selfContainingFields.end())
            {
                continue;
            }

            auto nests = false;
            for (size_t parameterIndex = 0; parameterIndex < parameterCount && !nests; ++parameterIndex)
            {
                const auto emptyPath = TypeParameterPath{ templateType, parameterIndex };
                for (const auto& path : PathsThroughField(m_module, emptyPath, position))
                {
                    auto visitedPaths = std::set<std::tuple<i32, size_t, bool>>{};
                    const auto cycle = tryFindNestingCycle(path, templateType, parameterIndex, checkedTemplates, visitedPaths);
                    if (cycle.has_value())
                    {
                        reportTypeArgumentsNest(templateType, position, cycle.value());
                        nests = true;
                        break;
                    }
                }
            }
            if (nests)
            {
                nestingFields.push_back(position);
            }
        }

        if (!nestingFields.empty())
        {
            m_module.setNestingFields(templateDefinition, std::move(nestingFields));
        }
    }

    void TypeChecker::reportTypeArgumentsNest(Type templateType, size_t fieldIndex, const TypeParameterPath& cycle)
    {
        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto& field = templateDefinition.fields()[fieldIndex];
        const auto location = TypeFieldLocation(m_compilationContext, m_staticIfBranches, templateDefinition, field);
        if (!location.has_value())
        {
            return;
        }

        auto parameterNames = std::vector<std::string>{};
        for (const auto typeParameter : m_module.genericTypeData(templateDefinition).typeParameters)
        {
            parameterNames.emplace_back(m_module.getNameByType(typeParameter));
        }
        const auto argumentNames = ReplaceTypeParametersAlongPath(m_module, cycle.specializations, templateType, parameterNames);
        const auto nextArgumentNames = ReplaceTypeParametersAlongPath(m_module, cycle.specializations, templateType, argumentNames);
        const auto& nestedArgument = cycle.nestedArgument.value();
        const auto& nestingTemplateDefinition = m_module.getTypeDefinition(nestedArgument.templateType);
        const auto& nestingField = nestingTemplateDefinition.fields()[nestedArgument.fieldIndex];
        const auto& nestedDefinition = m_module.getTypeDefinition(m_module.templateOf(nestedArgument.specialization));
        const auto& nestedArguments = m_module.genericTypeData(m_module.getTypeDefinition(nestedArgument.specialization)).typeArguments;

        auto nesting = TypeArgumentsNesting{};
        nesting.fieldName = field.name();
        nesting.neededTypeName = SemanticContext::specializationName(templateDefinition.name(), argumentNames);
        nesting.nextTypeName = SemanticContext::specializationName(templateDefinition.name(), nextArgumentNames);
        if (cycle.specializations.size() > 1)
        {
            nesting.throughTypeName = formatTypeName(m_module, cycle.specializations.front());
        }
        nesting.nestedTemplateName = nestedDefinition.name();
        nesting.typeParameterName = std::string(m_module.getNameByType(nestedArgument.typeParameter));
        nesting.nestedArgumentName = formatTypeName(m_module, nestedArguments[nestedArgument.argumentIndex]);
        auto unnestedArgumentNames = std::vector<std::string>{};
        for (const auto typeArgument : nestedArguments)
        {
            unnestedArgumentNames.push_back(formatTypeName(m_module, typeArgument));
        }
        unnestedArgumentNames[nestedArgument.argumentIndex] = nesting.typeParameterName;
        nesting.unnestedTypeName = SemanticContext::specializationName(nestedDefinition.name(), unnestedArgumentNames);
        if (nestedArgument.templateType != templateType || nestedArgument.fieldIndex != fieldIndex)
        {
            nesting.nestingFieldName = nestingField.name();
            nesting.nestingSource = unitFor(nestingTemplateDefinition.definitionNode()).source;
            nesting.nestingLocation = TypeFieldLocation(m_compilationContext, m_staticIfBranches, nestingTemplateDefinition, nestingField);
        }

        m_diagnostics.addTypeArgumentsNestWithoutEndError(unitFor(templateDefinition.definitionNode()).source, location.value(), nesting);
    }

    std::optional<TypeParameterPath> TypeChecker::tryFindNestingCycle(const TypeParameterPath& path, Type targetTemplate, size_t targetParameter, const std::unordered_set<i32>& checkedTemplates, std::set<std::tuple<i32, size_t, bool>>& visitedPaths)
    {
        if (path.templateType == targetTemplate && path.parameterIndex == targetParameter && path.nestedArgument.has_value())
        {
            return path;
        }
        if (!checkedTemplates.contains(path.templateType.id())
            || !visitedPaths.insert(std::tuple{ path.templateType.id(), path.parameterIndex, path.nestedArgument.has_value() }).second)
        {
            return std::nullopt;
        }

        const auto fieldCount = m_module.getTypeDefinition(path.templateType).fields().size();
        for (size_t fieldIndex = 0; fieldIndex < fieldCount; ++fieldIndex)
        {
            for (const auto& longerPath : PathsThroughField(m_module, path, fieldIndex))
            {
                auto cycle = tryFindNestingCycle(longerPath, targetTemplate, targetParameter, checkedTemplates, visitedPaths);
                if (cycle.has_value())
                {
                    return cycle;
                }
            }
        }

        return std::nullopt;
    }

    void TypeChecker::reportTypesThatContainThemselves()
    {
        std::unordered_set<i32> finishedTypes;
        for (const auto& definition : m_module.typeDefinitions())
        {
            if (!finishedTypes.contains(definition.type().id()))
            {
                reportFieldsThatContainTheirType(definition, nullptr, finishedTypes);
            }
        }
    }

    // type A { b := B.new() } with type B { a := A.new() } reports only a
    void TypeChecker::reportFieldsThatContainTheirType(const TypeDefinition& definition, const TypeVisit* parent, std::unordered_set<i32>& finishedTypes)
    {
        const auto current = TypeVisit{ definition.type(), parent };
        auto hasTypeField = false;
        for (const auto& field : definition.fields())
        {
            auto fieldType = field.type();
            while (fieldType.kind() == TypeKind::FixedArray && !fieldType.isReference())
            {
                fieldType = m_module.getArrayElementType(fieldType);
            }

            // a dynamic array keeps its elements in a buffer
            if (fieldType.kind() != TypeKind::Type || fieldType.isReference() || finishedTypes.contains(fieldType.id()))
            {
                continue;
            }

            hasTypeField = true;
            auto closesPath = false;
            for (auto* visit = &current; visit != nullptr; visit = visit->parent)
            {
                if (visit->type == fieldType)
                {
                    closesPath = true;
                    break;
                }
            }

            if (!closesPath)
            {
                reportFieldsThatContainTheirType(m_module.getTypeDefinition(fieldType), &current, finishedTypes);
                continue;
            }

            const auto location = TypeFieldLocation(m_compilationContext, m_staticIfBranches, definition, field);
            if (location.has_value())
            {
                m_diagnostics.addTypeContainsItselfError(
                    unitFor(definition.definitionNode()).source,
                    location.value(),
                    field.name(),
                    definition.name(),
                    formatTypeName(m_module, fieldType));
            }
        }

        // a second visit of a type with no type field does nothing
        if (hasTypeField)
        {
            finishedTypes.insert(definition.type().id());
        }
    }

    void TypeChecker::typeCheckTypeFieldDefinitions()
    {
        CARACAL_ZONE_NAMED("check.typeFieldDefinitions");
        for (const auto declaration : m_typeDeclarations)
        {
            const auto typeType = m_module.tryGetTypeByName(nameOf(unitFor(declaration), declaration.index));
            if (typeType == Type::Undefined())
            {
                reportInternalError(unitFor(declaration), declaration.index, "this type is not registered");
                continue;
            }

            requireFields(typeType, false);
        }
    }

    void TypeChecker::requireFields(Type type, bool runsBeforeMain)
    {
        auto& typeDefinition = m_module.getTypeDefinition(type);
        if (typeDefinition.fieldCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        if (typeDefinition.isSpecialization())
        {
            const auto templateType = m_module.genericTypeData(typeDefinition).templateType;
            requireFields(templateType, runsBeforeMain);
            if (m_module.getTypeDefinition(templateType).fieldCheckState() == TypeCheckState::Checked)
            {
                m_module.createTypeSpecializationFields(type);
                m_module.getTypeDefinition(type).setFieldCheckState(TypeCheckState::Checked);
            }
            return;
        }

        const auto declaration = typeDefinition.definitionNode();
        const auto isTemplate = typeDefinition.isTemplate();
        typeDefinition.setFieldCheckState(TypeCheckState::InProgress);
        m_demandChain.push_back(declaration);
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            m_bodyContext.runsBeforeMain = runsBeforeMain;
            // constructor default values are checked before beginFunction and emit nothing into .global_init
            const auto emissionPosition = m_emitter.suspendEmission();
            if (isTemplate)
            {
                typeCheckTemplateFields(declaration, type);
            }
            else
            {
                typeCheckFieldsOfType(unitFor(declaration), declaration.index, type);
            }
            m_emitter.resumeEmission(emissionPosition);
        }
        m_demandChain.pop_back();
        m_module.getTypeDefinition(type).setFieldCheckState(TypeCheckState::Checked);
    }

    bool TypeChecker::requireFieldsForAccess(const CompilationUnit& unit, u32 memberAccess, Type type)
    {
        auto fieldOwner = type;
        const auto& typeDefinition = m_module.getTypeDefinition(type);
        if (typeDefinition.isSpecialization())
        {
            fieldOwner = m_module.genericTypeData(typeDefinition).templateType;
        }

        const auto& fieldOwnerDefinition = m_module.getTypeDefinition(fieldOwner);
        const auto declaration = fieldOwnerDefinition.definitionNode();
        if (fieldOwnerDefinition.fieldCheckState() == TypeCheckState::InProgress && m_demandChain.back() != declaration)
        {
            for (auto entry = std::ranges::find(m_demandChain, declaration); entry != m_demandChain.end(); ++entry)
            {
                if (unitFor(*entry).nodeBuffer.kind(entry->index) == NodeKind::TypeDefinitionStatement)
                {
                    m_typesInFieldCycle.insert(m_module.typeOfNode(*entry).id());
                }
            }
            reportDependencyCycle(unit, ExpressionSourceLocation(m_compilationContext, unit, memberAccess), declaration);
            return false;
        }

        // default values can check fields of types in globals
        const auto inDefaultValue = m_bodyContext.declarationContext == DeclarationContext::DefaultValue;
        requireFields(type, m_bodyContext.runsBeforeMain || inDefaultValue);
        return true;
    }

    void TypeChecker::requireCalleeBeforeMain(Type functionType)
    {
        const auto inDefaultValue = m_bodyContext.declarationContext == DeclarationContext::DefaultValue;
        if (!m_bodyContext.runsBeforeMain && !inDefaultValue)
        {
            return;
        }

        const auto& definition = m_module.getFunctionDefinition(functionType);
        if (definition.functionType() == FunctionType::SynthesizedConstructor)
        {
            const auto constructedType = definition.parentType();
            requireFields(constructedType, true);
            if (m_bodyContext.runsBeforeMain)
            {
                requireSpecializationBody(functionType);
            }
            return;
        }

        if (!m_bodyContext.runsBeforeMain || m_bodyContext.declarationContext == DeclarationContext::GlobalConstant)
        {
            return;
        }

        if (definition.functionType() == FunctionType::FreeFunction)
        {
            if (const auto entry = m_functionDeclarationIndexById.find(functionType.id()); entry != m_functionDeclarationIndexById.end())
            {
                requireFunctionBody(entry->second, true);
            }
            else if (definition.isSpecialization())
            {
                requireSpecializationBody(functionType);
            }
            return;
        }

        if (definition.isSpecialization())
        {
            requireSpecializationBody(functionType);
            return;
        }

        requireMethodBody(functionType, true);
    }

    void TypeChecker::typeCheckFieldsOfType(const CompilationUnit& unit, u32 index, Type typeType)
    {
        std::vector<u32> annotations;
        NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, index, annotations);
        auto isBuiltin = false;
        for (const auto annotation : annotations)
        {
            if (nameOf(unit, annotation) == BuiltinAnnotationName)
            {
                isBuiltin = true;
                break;
            }
        }

        if (isBuiltin)
        {
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, index);
            std::vector<u32> bodyStatements;
            m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::TypeFieldDeclaration)
                {
                    continue;
                }

                const auto fieldLayout = NodeLayout::declaration(unit.nodeBuffer, bodyStatement);
                m_diagnostics.addBuiltinTypeFieldIgnoredWarning(
                    unit.source,
                    ExpressionSourceLocation(m_compilationContext, unit, fieldLayout.left),
                    std::string(nameOf(unit, fieldLayout.left)));
            }

            return;
        }

        pushScope(ScopeKind::Type);

        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, index);
        const auto constructorType = tryGetOverload(m_module.getTypeDefinition(typeType).tryGetMethodOverloadSet("new"));
        const auto emitConstructor = constructorType != Type::Undefined();
        if (typeLayout.hasConstructorParameters)
        {
            static_cast<void>(typeCheckParametersNode(unit, typeLayout.constructorParameters));
        }

        if (emitConstructor)
        {
            auto& constructorDefinition = m_module.getFunctionDefinition(constructorType);
            m_emitter.beginFunction(constructorDefinition, nameLine(unit, index), {});
            const auto& constructorParameters = constructorDefinition.parameters();
            for (size_t i = 0; i < constructorParameters.size(); ++i)
            {
                m_emitter.emitParameter(internName(constructorParameters[i].name()), static_cast<i32>(i), constructorParameters[i]);
            }
        }

        auto fieldIndex = 0;
        std::vector<u32> bodyStatements;
        m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
        const ScopedValue<DeclarationContext> declarationContextScope{ m_bodyContext.declarationContext, DeclarationContext::FieldInitializer };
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
                typeCheckTypeFieldDeclaration(unit, bodyStatement, typeType, fieldIndex);
            }
            else
            {
                typeCheckTypeFieldDeclaration(unit, bodyStatement, typeType, fieldIndex);
            }

            recordLoweringFailure(unit, bodyStatement, failedBeforeField);
            ++fieldIndex;
        }

        if (emitConstructor)
        {
            m_emitter.endFunction(closingBraceLine(unit, typeLayout.body));
        }

        popScope(true);
    }

    void TypeChecker::typeCheckTypeMethodDefinitions()
    {
        CARACAL_ZONE_NAMED("check.typeMethodDefinitions");
        for (const auto declaration : m_typeDeclarations)
        {
            const auto& unit = unitFor(declaration);
            const auto index = declaration.index;

            const auto typeType = m_module.tryGetTypeByName(nameOf(unit, index));
            if (typeType == Type::Undefined())
            {
                reportInternalError(unit, index, "this type is not registered");
                continue;
            }

            std::vector<u32> annotations;
            NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, index, annotations);
            auto isBuiltin = false;
            for (const auto annotation : annotations)
            {
                if (nameOf(unit, annotation) == BuiltinAnnotationName)
                {
                    isBuiltin = true;
                    break;
                }
            }

            if (isBuiltin)
            {
                const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, index);
                std::vector<u32> bodyStatements;
                m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
                for (const auto bodyStatement : bodyStatements)
                {
                    if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::MethodDefinitionStatement)
                    {
                        continue;
                    }

                    const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, bodyStatement);
                    if (unit.nodeBuffer.subtreeSize(methodLayout.body) > 1)
                    {
                        m_diagnostics.addBuiltinMethodBodyIgnoredWarning(
                            unit.source,
                            nameLocation(unit, methodLayout.methodName),
                            std::string(nameOf(unit, methodLayout.methodName)));
                    }
                }

                continue;
            }

            const ScopedValue<Type> currentTypeScope{ m_bodyContext.currentType, typeType };
            pushScope(ScopeKind::Type);
            bindFieldsOf(unit, typeType);

            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, index);
            std::vector<u32> bodyStatements;
            m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::MethodDefinitionStatement)
                {
                    continue;
                }

                const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, bodyStatement);
                if (unit.nodeBuffer.methodNameIsNew(m_compilationContext.tokenBuffer(unit.fileId), methodLayout.methodName))
                {
                    continue;
                }

                const auto methodType = typeOfNode(NodeIndex{ unit.fileId, bodyStatement });
                if (methodType == Type::Undefined() || methodLayout.hasTypeParameters)
                {
                    continue;
                }

                auto& methodDefinition = m_module.getFunctionDefinition(methodType);
                if (methodDefinition.bodyCheckState() != TypeCheckState::NotChecked)
                {
                    continue;
                }

                methodDefinition.setBodyCheckState(TypeCheckState::Checked);
                typeCheckMethodBody(unit, bodyStatement, methodDefinition);
            }

            popScope(false);
        }
    }

    void TypeChecker::requireMethodBody(Type methodType, bool runsBeforeMain)
    {
        auto& methodDefinition = m_module.getFunctionDefinition(methodType);
        if (methodDefinition.bodyCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        const auto declaration = methodDefinition.definitionNode();
        const auto parentType = methodDefinition.parentType();
        methodDefinition.setBodyCheckState(TypeCheckState::InProgress);
        const auto& unit = unitFor(declaration);
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            m_bodyContext.runsBeforeMain = runsBeforeMain;
            m_bodyContext.currentType = parentType;
            requireFields(parentType, runsBeforeMain);
            pushScope(ScopeKind::Type);
            bindFieldsOf(unit, parentType);
            typeCheckMethodBody(unit, declaration.index, m_module.getFunctionDefinition(methodType));
            popScope(false);
        }
        m_module.getFunctionDefinition(methodType).setBodyCheckState(TypeCheckState::Checked);
    }

    void TypeChecker::typeCheckTypeFieldDeclaration(const CompilationUnit& unit, u32 index, Type typeType, i32 fieldIndex)
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, index);

        const auto fieldName = nameOf(unit, declarationLayout.left);
        const auto& typeDefinition = m_module.getTypeDefinition(typeType);
        const auto& existingField = typeDefinition.tryGetFieldByName(fieldName);
        if (existingField.type() != Type::Undefined())
        {
            m_diagnostics.addDuplicateTypeFieldDeclarationError(
                unit.source,
                nameLocation(unit, declarationLayout.left),
                std::string(fieldName),
                TypeFieldLocation(m_compilationContext, m_staticIfBranches, typeDefinition, existingField));
            return;
        }

        auto fieldType = Type::Undefined();
        if (declarationLayout.hasExplicitType)
        {
            fieldType = typeCheckTypeNameNode(unit, declarationLayout.explicitType);
        }

        auto checkedFieldRight = CheckedValue{ Type::Undefined() };
        {
            auto context = ExpressionContext{};
            // use the explicit field type for the initializer
            context.contextualNumberType = contextualTypeForExpectedType(fieldType);
            checkedFieldRight = typeCheckExpression(unit, declarationLayout.right, context);
        }
        const auto expressionType = checkedFieldRight.type;

        if (fieldType == Type::Undefined())
        {
            fieldType = expressionType;
        }
        else if (expressionType != Type::Undefined() && !isAssignableTo(expressionType, fieldType))
        {
            const auto location = NodeSpans::expressionLocation(unit.nodeBuffer, tokens, declarationLayout.right);
            if (!tryAddArrayLengthMismatchError(unit, location, fieldType, expressionType))
            {
                m_diagnostics.addTypeFieldInitializerMismatchError(
                    unit.source,
                    location,
                    formatTypeName(m_module, fieldType),
                    formatTypeName(m_module, expressionType));
            }
        }

        if (fieldType == Type::Undefined())
        {
            return;
        }

        // ownership rule: we dont allow storing references or slices in types
        if (fieldType.isReference() || fieldType.kind() == TypeKind::Slice)
        {
            m_diagnostics.addReferenceOrSliceFieldError(
                unit.source,
                nameLocation(unit, declarationLayout.left));
        }

        recordType(unit, declarationLayout.left, fieldType);
        recordType(unit, index, fieldType);

        m_module.getTypeDefinition(typeType).addField(fieldType, std::string(fieldName), fieldIndex, unit.nodeBuffer.isConstantTypeField(tokens, index));
        emitTypeFieldInitializer(unit, index, typeType, fieldIndex, fieldType, checkedFieldRight);
    }

    void TypeChecker::typeCheckTemplateFieldDeclaration(const CompilationUnit& unit, u32 index, Type templateType, i32 fieldIndex)
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, index);
        const auto fieldName = nameOf(unit, declarationLayout.left);
        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto& existingField = templateDefinition.tryGetFieldByName(fieldName);
        if (existingField.type() != Type::Undefined())
        {
            m_diagnostics.addDuplicateTypeFieldDeclarationError(
                unit.source,
                nameLocation(unit, declarationLayout.left),
                std::string(fieldName),
                TypeFieldLocation(m_compilationContext, m_staticIfBranches, templateDefinition, existingField));
            return;
        }

        auto fieldType = Type::Undefined();
        if (declarationLayout.hasExplicitType)
        {
            fieldType = typeCheckTypeNameNode(unit, declarationLayout.explicitType);
            markVariableBindingsReadBy(unit, declarationLayout.right);
        }
        else
        {
            const auto diagnosticCount = m_diagnostics.diagnostics().size();
            fieldType = typeCheckExpression(unit, declarationLayout.right, ExpressionContext{}).type;
            if (fieldType == Type::Undefined() && m_diagnostics.diagnostics().size() > diagnosticCount)
            {
                const auto& diagnostics = m_diagnostics.diagnostics();
                const auto reportedCycle = std::any_of(
                    diagnostics.begin() + static_cast<std::ptrdiff_t>(diagnosticCount),
                    diagnostics.end(),
                    [](const Diagnostic& diagnostic) { return diagnostic.kind() == DiagnosticKind::T0133_ConstantDependsOnItself; });
                if (!reportedCycle)
                {
                    reportFieldTypeDependsOnTypeParameter(unit, index, diagnosticCount);
                }
                return;
            }
        }

        if (fieldType == Type::Undefined())
        {
            return;
        }

        // ownership rule: we dont allow storing references or slices in types
        if (fieldType.isReference() || fieldType.kind() == TypeKind::Slice)
        {
            m_diagnostics.addReferenceOrSliceFieldError(
                unit.source,
                nameLocation(unit, declarationLayout.left));
        }

        recordType(unit, declarationLayout.left, fieldType);
        recordType(unit, index, fieldType);
        m_module.getTypeDefinition(templateType).addField(fieldType, std::string(fieldName), fieldIndex, unit.nodeBuffer.isConstantTypeField(tokens, index));
    }

    // doubled := value %+ value fails on T for now
    void TypeChecker::reportFieldTypeDependsOnTypeParameter(const CompilationUnit& unit, u32 index, size_t diagnosticCount)
    {
        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, index);
        auto typeParameter = Type::Undefined();
        for (auto node = NodeLayout::subtreeBegin(unit.nodeBuffer, declarationLayout.right); node <= declarationLayout.right; ++node)
        {
            const auto nodeType = typeOfNode(NodeIndex{ unit.fileId, node }).toBaseType();
            if (nodeType.kind() == TypeKind::TypeParameter)
            {
                typeParameter = nodeType;
                break;
            }
        }
        if (typeParameter == Type::Undefined() || keepErrorsThatDoNotDependOnTypeParameters(unit, declarationLayout.right, diagnosticCount))
        {
            return;
        }

        const auto location = NodeSpans::expressionLocation(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), declarationLayout.right);
        const auto initializerText = unit.source->text.substr(
            static_cast<size_t>(location.startIndex),
            static_cast<size_t>(location.endIndex - location.startIndex));
        m_diagnostics.removeDiagnosticsAfter(diagnosticCount);
        m_diagnostics.addFieldTypeDependsOnTypeParameterError(
            unit.source,
            location,
            std::string(nameOf(unit, declarationLayout.left)),
            std::string(m_module.getNameByType(typeParameter)),
            std::string(initializerText));
    }

    bool TypeChecker::keepErrorsThatDoNotDependOnTypeParameters(const CompilationUnit& unit, u32 expression, size_t diagnosticCount)
    {
        const auto typeArguments = m_bodyContext.typeArguments;
        for (auto& typeArgument : m_bodyContext.typeArguments)
        {
            typeArgument.second = Type::Undefined();
        }

        auto namesWithTypeParameters = std::vector<u32>{};
        for (auto position = static_cast<size_t>(m_scopeFrames.back().boundNamesStart); position < m_boundNames.size(); ++position)
        {
            const auto nameId = m_boundNames[position];
            if (m_module.containsAnyTypeParameter(m_bindingsByName[nameId].back().type))
            {
                namesWithTypeParameters.push_back(nameId);
            }
        }

        const auto checkCount = m_diagnostics.diagnostics().size();
        pushScope(ScopeKind::Type);
        for (const auto nameId : namesWithTypeParameters)
        {
            addVariableBinding(nameId, Type::Undefined(), std::nullopt, nullptr, VariableBindingKind::Parameter);
        }
        resetSpecializationNodeTypes(unit, expression);
        {
            const ScopedValue<bool> declarationCheckScope{ m_bodyContext.isDeclarationCheck, true };
            static_cast<void>(typeCheckExpression(unit, expression, ExpressionContext{}));
        }
        m_bodyContext.specializationNodeTypes.types.clear();
        popScope(false);
        m_bodyContext.typeArguments = typeArguments;

        if (!hasErrorSince(checkCount))
        {
            m_diagnostics.removeDiagnosticsAfter(checkCount);
            return false;
        }

        auto errors = m_diagnostics.takeDiagnosticsAfter(checkCount);
        m_diagnostics.removeDiagnosticsAfter(diagnosticCount);
        m_diagnostics.addDiagnostics(std::move(errors));
        return true;
    }

    // marks the binding of the constructor parameters as read for value: T = value in generic types
    void TypeChecker::markVariableBindingsReadBy(const CompilationUnit& unit, u32 expression)
    {
        const auto diagnosticCount = m_diagnostics.diagnostics().size();
        resetSpecializationNodeTypes(unit, expression);
        {
            const ScopedValue<bool> declarationCheckScope{ m_bodyContext.isDeclarationCheck, true };
            static_cast<void>(typeCheckExpression(unit, expression, ExpressionContext{}));
        }
        m_bodyContext.specializationNodeTypes.types.clear();
        m_diagnostics.removeDiagnosticsAfter(diagnosticCount);
    }

    void TypeChecker::typeCheckSpecializationFieldDeclaration(const CompilationUnit& unit, u32 index, Type specialization, i32 fieldIndex)
    {
        auto fieldType = Type::Undefined();
        for (const auto& field : m_module.getTypeDefinition(specialization).fields())
        {
            if (field.index() == fieldIndex)
            {
                fieldType = field.type();
                break;
            }
        }
        if (fieldType == Type::Undefined())
        {
            return;
        }

        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, index);
        if (declarationLayout.hasExplicitType)
        {
            // records the explicit type, like i32 for T
            static_cast<void>(typeCheckTypeNameNode(unit, declarationLayout.explicitType));
        }

        auto context = ExpressionContext{};
        context.contextualNumberType = contextualTypeForExpectedType(fieldType);
        const auto checkedFieldRight = typeCheckExpression(unit, declarationLayout.right, context);
        const auto expressionType = checkedFieldRight.type;
        if (expressionType == Type::Undefined())
        {
            return;
        }
        if (!isAssignableTo(expressionType, fieldType))
        {
            const auto location = NodeSpans::expressionLocation(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), declarationLayout.right);
            if (!tryAddArrayLengthMismatchError(unit, location, fieldType, expressionType))
            {
                m_diagnostics.addTypeFieldInitializerMismatchError(
                    unit.source,
                    location,
                    formatTypeName(m_module, fieldType),
                    formatTypeName(m_module, expressionType));
            }
            return;
        }

        recordType(unit, declarationLayout.left, fieldType);
        recordType(unit, index, fieldType);
        if (!m_bodyContext.isDeclarationCheck)
        {
            emitTypeFieldInitializer(unit, index, specialization, fieldIndex, fieldType, checkedFieldRight);
        }
    }

    void TypeChecker::emitTypeFieldInitializer(const CompilationUnit& unit, u32 index, Type typeType, i32 fieldIndex, Type fieldType, const CheckedValue& checkedFieldRight)
    {
        const auto thisAddress = m_emitter.addressOfLocal(m_thisNameId);
        if (thisAddress.id() < 0)
        {
            return;
        }

        const auto declarationLayout = NodeLayout::declaration(unit.nodeBuffer, index);
        const auto expressionType = checkedFieldRight.type;
        const auto strippedField = NodeLayout::stripGroupings(unit.nodeBuffer, declarationLayout.right);
        if (unit.nodeBuffer.kind(strippedField) == NodeKind::ArrayLiteral
            && (fieldType.kind() == TypeKind::FixedArray || fieldType.kind() == TypeKind::DynamicArray))
        {
            // an array literal fills the field directly
            const auto fieldAddress = m_emitter.emitFieldAddress(thisAddress, typeType, fieldIndex, fieldType);
            emitCapturedArrayLiteral(unit, strippedField, fieldAddress, fieldType);
            return;
        }

        auto fieldValue = m_emitter.emitWidened(materializeValue(checkedFieldRight), expressionType.toValue(), fieldType.toValue());
        if (fieldType.kind() == TypeKind::DynamicArray && unit.nodeBuffer.kind(strippedField) == NodeKind::NameExpression)
        {
            // an owning array field deep copies its source
            // string reserves the nul byte its c string view relies on
            const auto sourceAddress = dynamicArraySourceAddress(unit, strippedField, fieldType);
            const auto reserveNulByte = typeType == m_module.wellKnown().string;
            fieldValue = m_emitter.emitArrayCopy(sourceAddress, fieldType, reserveNulByte);
        }
        else
        {
            fieldValue = copyValueIfNeeded(unit, strippedField, fieldValue, fieldType);
        }
        const auto fieldAddress = m_emitter.emitFieldAddress(thisAddress, typeType, fieldIndex, fieldType);
        m_emitter.emitStoreValue(fieldValue, fieldAddress, fieldType);
    }

    void TypeChecker::typeCheckTemplateMethodSignature(const CompilationUnit& unit, u32 methodIndex, Type templateType)
    {
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
        const auto methodName = std::string(nameOf(unit, methodLayout.methodName));
        const auto templateNode = m_module.getTypeDefinition(templateType).definitionNode();
        if (unit.nodeBuffer.methodNameIsNew(tokens, methodLayout.methodName))
        {
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, templateNode.index);
            auto constructorLocation = nameLocation(unit, templateNode.index);
            if (typeLayout.hasConstructorParameters)
            {
                constructorLocation = ParametersNodeSpan(m_compilationContext, unit, typeLayout.constructorParameters);
            }

            m_diagnostics.addTypeDotNewDeclarationError(
                unit.source,
                nameLocation(unit, methodLayout.methodName),
                constructorLocation,
                std::string(nameOf(unit, templateNode.index)));
            return;
        }

        // generic type method has the type parameters of its type, T in def get() T of Box'T
        // a method template also has its own, T and U in def map'U() of Box'T
        auto typeParameters = m_module.genericTypeData(m_module.getTypeDefinition(templateType)).typeParameters;
        const auto typeBindingCount = m_bodyContext.typeArguments.size();
        if (methodLayout.hasTypeParameters)
        {
            reportInvalidTypeParameters(unit, methodLayout.typeParameters);
            reportMethodTypeParametersThatHideTypeParameters(unit, methodLayout.typeParameters, templateType);
            auto methodTypeParameters = std::vector<Type>{};
            NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.typeParameters, m_childrenScratch);
            for (const auto typeParameterIndex : m_childrenScratch)
            {
                const auto typeParameter = m_module.createTypeParameter(nameOf(unit, typeParameterIndex));
                m_module.setNodeType(NodeIndex{ unit.fileId, typeParameterIndex }, typeParameter);
                methodTypeParameters.push_back(typeParameter);
            }
            addTypeParameterBindings(unit, methodLayout.typeParameters, methodTypeParameters);
            typeParameters.insert(typeParameters.end(), methodTypeParameters.begin(), methodTypeParameters.end());
        }

        const auto modifier = unit.nodeBuffer.methodModifier(tokens, methodLayout.methodName);
        pushScope(ScopeKind::Method);
        auto parameters = typeCheckParametersNode(unit, methodLayout.parameters, false);
        auto returnTypes = typeCheckReturnTypesNode(unit, methodLayout.returnTypes);
        popScope(false);
        m_bodyContext.typeArguments.erase(m_bodyContext.typeArguments.begin() + static_cast<std::ptrdiff_t>(typeBindingCount), m_bodyContext.typeArguments.end());
        if (methodLayout.hasTypeParameters)
        {
            auto parameterNodes = std::vector<u32>{};
            NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.parameters, parameterNodes);
            reportGenericParameterDefaultValues(unit, parameters, parameterNodes);
        }
        if (modifier != MethodModifier::Static)
        {
            parameters.insert(parameters.begin(), Parameter{ ImplicitThisName, templateType.toReference() });
        }

        const auto methodNode = NodeIndex{ unit.fileId, methodIndex };
        auto& templateDefinition = m_module.getTypeDefinition(templateType);
        auto& methodDefinition = m_module.createMethod(templateDefinition, modifier, methodName, std::move(parameters), std::move(returnTypes));
        methodDefinition.setDefinitionNode(methodNode);
        const auto methodType = methodDefinition.type();
        m_module.setNodeType(methodNode, methodType);
        m_module.setTypeParameters(m_module.getFunctionDefinition(methodType), std::move(typeParameters));
        if (rejectInvalidMethodOverload(unit, methodIndex, templateDefinition))
        {
            return;
        }

        validateStaticMethodTypeName(unit, methodIndex, templateDefinition);

        auto annotations = std::vector<u32>{};
        collectMethodAnnotationsBefore(unit, methodIndex, templateDefinition, annotations);
        auto symbolName = std::optional<std::string>{};
        auto isRequiredExtern = false;
        if (validateCallableAnnotations(unit, annotations, symbolName, isRequiredExtern))
        {
            const auto typeName = m_module.specializationName(templateDefinition.name(), m_module.genericTypeData(templateDefinition).typeParameters);
            m_diagnostics.addExternGenericFunctionError(unit.source, nameLocation(unit, methodLayout.methodName), typeName + "." + methodName);
        }

        m_module.addTemplateMethod(templateDefinition, methodType);
        m_module.getFunctionDefinition(methodType).setBodyCheckState(TypeCheckState::NotChecked);
    }

    void TypeChecker::typeCheckTypeSpecializationMethod(Type methodType)
    {
        const auto& methodDefinition = m_module.getFunctionDefinition(methodType);
        const auto specialization = methodDefinition.parentType();
        const auto methodNode = methodDefinition.definitionNode();
        const auto& unit = unitFor(beginTypeSpecializationCheck(specialization));

        const ScopedValue<Type> currentTypeScope{ m_bodyContext.currentType, specialization };
        pushScope(ScopeKind::Type);
        bindFieldsOf(unit, specialization);

        // records the types of the signature nodes, as i32 for T
        recordType(unit, methodNode.index, methodType);
        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodNode.index);
        auto signatureNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.parameters, signatureNodes);
        for (const auto parameterNode : signatureNodes)
        {
            static_cast<void>(typeCheckTypeNameNode(unit, NodeLayout::parameter(unit.nodeBuffer, parameterNode).typeName));
        }
        NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.returnTypes, signatureNodes);
        for (const auto returnTypeNode : signatureNodes)
        {
            static_cast<void>(typeCheckTypeNameNode(unit, returnTypeNode));
        }

        typeCheckMethodBody(unit, methodNode.index, m_module.getFunctionDefinition(methodType));
        popScope(false);
    }

    void TypeChecker::bindFieldsOf(const CompilationUnit& unit, Type type)
    {
        const auto& typeDefinition = m_module.getTypeDefinition(type);
        for (const auto& fieldDefinition : typeDefinition.fields())
        {
            addVariableBinding(
                internName(fieldDefinition.name()),
                fieldDefinition.type(),
                TypeFieldLocation(m_compilationContext, m_staticIfBranches, typeDefinition, fieldDefinition),
                unit.source,
                VariableBindingKind::Field);
        }
    }

    void TypeChecker::typeCheckMethodBody(const CompilationUnit& unit, u32 index, FunctionDefinition& methodDefinition)
    {
        CARACAL_ZONE_NAMED("check.methodBody");
        const auto methodType = methodDefinition.type();
        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        const ScopedValue<Type> returnTypeScope{ m_bodyContext.currentReturnType, Type::Void() };
        const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, index);

        const auto isStatic = unit.nodeBuffer.methodHasTypeName(tokens, methodLayout.methodName);
        if (isStatic)
        {
            pushScope(ScopeKind::StaticMethod);
        }
        else
        {
            pushScope(ScopeKind::Method);
        }

        collectMethodAnnotationsBefore(unit, index, m_module.getTypeDefinition(m_bodyContext.currentType), m_annotationScratch);
        auto isExternMethod = false;
        for (const auto annotation : m_annotationScratch)
        {
            if (nameOf(unit, annotation) == ExternAnnotationName)
            {
                isExternMethod = true;
                break;
            }
        }

        const auto emitBody = !isExternMethod && !m_bodyContext.isDeclarationCheck;
        if (emitBody)
        {
            m_emitter.beginFunction(methodDefinition, nameLine(unit, index), collectAddressTakenNameIds(unit, methodLayout.body));
        }

        const auto& parameters = methodDefinition.parameters();
        NodeLayout::collectChildren(unit.nodeBuffer, methodLayout.parameters, m_childrenScratch);
        for (size_t i = 0; i < parameters.size(); ++i)
        {
            auto location = std::optional<SourceLocation>{};
            if (i < m_childrenScratch.size())
            {
                location = NodeSpans::parameterLocation(unit.nodeBuffer, tokens, m_childrenScratch[i]);
            }
            const auto nameId = internName(parameters[i].name());
            addVariableBinding(nameId, parameters[i].type(), location, unit.source, VariableBindingKind::Parameter);
            if (emitBody)
            {
                m_emitter.emitParameter(nameId, static_cast<i32>(i), parameters[i]);
            }
        }

        const auto& returnTypes = methodDefinition.returnTypes();
        if (returnTypes.size() == 1)
        {
            m_bodyContext.currentReturnType = returnTypes[0];
        }

        m_bodyContext.currentFunctionName = methodDefinition.fullName();
        typeCheckBlockNode(unit, methodLayout.body);
        m_bodyContext.currentFunctionName.clear();
        if (emitBody)
        {
            m_emitter.endFunction(closingBraceLine(unit, methodLayout.body));
        }

        const auto isExtern = isExternMethod;
        if (!isExtern
            && m_bodyContext.currentReturnType != Type::Void()
            && m_bodyContext.currentReturnType != Type::Undefined()
            && !StatementGuaranteesReturn(unit.nodeBuffer, tokens, methodLayout.body))
        {
            m_diagnostics.addMissingReturnError(
                unit.source,
                nameLocation(unit, methodLayout.methodName),
                // the body walk can move the definition store, resolve again
                m_module.getFunctionDefinition(methodType).name(),
                formatTypeName(m_module, m_bodyContext.currentReturnType));
        }

        popScope(!isExtern);
    }
}
