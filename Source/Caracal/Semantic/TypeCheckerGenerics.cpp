#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/SliceParameterPromotion.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Caracal
{
    static constexpr size_t MaximumSpecializationDepth = 64;

    TypeChecker::CheckedValue TypeChecker::typeCheckGenericFunctionCall(
        const CompilationUnit& unit,
        u32 index,
        u32 typeArgumentsNode,
        const OverloadSet& overloadSet,
        const ExpressionContext& context)
    {
        const auto specialization = resolveGenericCallee(unit, index, typeArgumentsNode, overloadSet);
        if (specialization == Type::Undefined())
        {
            return Type::Undefined();
        }

        return typeCheckResolvedFunctionCall(unit, index, specialization, context);
    }

    Type TypeChecker::resolveGenericCallee(const CompilationUnit& unit, u32 index, u32 typeArgumentsNode, const OverloadSet& overloadSet)
    {
        auto typeArgumentNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, typeArgumentsNode, typeArgumentNodes);

        auto hasTemplate = false;
        size_t typeParameterCount = 0;
        auto templates = std::vector<Type>{};
        for (const auto member : overloadSet.overloads)
        {
            const auto& memberDefinition = m_module.getFunctionDefinition(member);
            if (!memberDefinition.isTemplate())
            {
                continue;
            }

            hasTemplate = true;
            typeParameterCount = m_module.genericFunctionData(memberDefinition).typeParameters.size();
            if (typeParameterCount == typeArgumentNodes.size())
            {
                templates.push_back(member);
            }
        }

        const auto calleeIndex = NodeLayout::functionCallee(unit.nodeBuffer, index);
        const auto calleeName = std::string(nameOf(unit, calleeIndex));
        if (!hasTemplate)
        {
            m_diagnostics.addTypeArgumentsOnNonGenericFunctionError(
                unit.source,
                ExpressionSourceLocation(m_compilationContext, unit, index),
                calleeName);
            return Type::Undefined();
        }
        if (templates.empty())
        {
            m_diagnostics.addWrongNumberOfTypeArgumentsError(
                unit.source,
                ExpressionSourceLocation(m_compilationContext, unit, index),
                calleeName,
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
                if (m_bodyContext.isDeclarationCheck)
                {
                    checkArgumentsOfUnresolvedCall(unit, index);
                }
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

        auto specializations = OverloadSet{};
        for (const auto templateType : templates)
        {
            specializations.overloads.push_back(specializationOf(templateType, typeArguments));
        }

        auto specialization = specializations.firstOverload();
        if (specializations.isOverloaded())
        {
            specialization = selectOverload(unit, index, calleeIndex, specializations);
        }

        return specialization;
    }

    Type TypeChecker::inferMethodTemplateCallee(const CompilationUnit& unit, u32 callIndex, Type methodTemplate, u32 receiverIndex)
    {
        const auto inferredCallee = tryGetInferredCallee(unit, callIndex, methodTemplate);
        if (inferredCallee != Type::Undefined())
        {
            return inferredCallee;
        }

        auto argumentValues = std::vector<u32>{};
        auto argumentTypes = std::vector<Type>{};
        if (!typeCheckArgumentsForInference(unit, callIndex, argumentValues, argumentTypes))
        {
            return Type::Undefined();
        }

        auto callee = functionInferenceCallee(methodTemplate);
        // receiverIndex is invalid in methods
        if (receiverIndex != InvalidNodeIndex)
        {
            const auto location = NodeSpans::expressionSourceLocation(unit.nodeBuffer, m_compilationContext.tokenBuffer(unit.fileId), receiverIndex);
            callee.receiverText = unit.source->text.substr(
                static_cast<size_t>(location.startIndex),
                static_cast<size_t>(location.endIndex - location.startIndex));
        }
        callee.receiverText += ".";

        const auto typeArguments = inferTypeArguments(unit, callIndex, callee, argumentValues, argumentTypes, true);
        if (typeArguments.empty())
        {
            return Type::Undefined();
        }

        return specializationOf(methodTemplate, typeArguments);
    }

    void TypeChecker::reportInvalidTypeParameters(const CompilationUnit& unit, u32 typeParametersNode)
    {
        auto typeParameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, typeParametersNode, typeParameterNodes);
        for (size_t position = 0; position < typeParameterNodes.size(); ++position)
        {
            const auto name = nameOf(unit, typeParameterNodes[position]);
            auto isDuplicate = false;
            for (size_t earlier = 0; earlier < position && !isDuplicate; ++earlier)
            {
                if (nameOf(unit, typeParameterNodes[earlier]) == name)
                {
                    m_diagnostics.addDuplicateTypeParameterError(
                        unit.source,
                        nameLocation(unit, typeParameterNodes[position]),
                        std::string(name),
                        nameLocation(unit, typeParameterNodes[earlier]));
                    isDuplicate = true;
                }
            }

            if (!isDuplicate && m_module.tryGetTypeByName(name) != Type::Undefined())
            {
                m_diagnostics.addTypeParameterWithNameOfTypeError(
                    unit.source,
                    nameLocation(unit, typeParameterNodes[position]),
                    std::string(name));
            }
        }
    }

    void TypeChecker::reportMethodTypeParametersThatHideTypeParameters(const CompilationUnit& unit, u32 methodTypeParametersNode, Type templateType)
    {
        const auto& templateDefinition = m_module.getTypeDefinition(templateType);
        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, templateDefinition.definitionNode().index);
        auto typeParameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, typeLayout.typeParameters, typeParameterNodes);
        auto methodTypeParameterNodes = std::vector<u32>{};
        NodeLayout::collectChildren(unit.nodeBuffer, methodTypeParametersNode, methodTypeParameterNodes);
        for (const auto methodTypeParameterNode : methodTypeParameterNodes)
        {
            const auto name = nameOf(unit, methodTypeParameterNode);
            for (const auto typeParameterNode : typeParameterNodes)
            {
                if (nameOf(unit, typeParameterNode) == name)
                {
                    m_diagnostics.addMethodTypeParameterHidesTypeParameterError(
                        unit.source,
                        nameLocation(unit, methodTypeParameterNode),
                        std::string(name),
                        templateDefinition.name(),
                        nameLocation(unit, typeParameterNode));
                    break;
                }
            }
        }
    }

    void TypeChecker::reportGenericParameterDefaultValues(const CompilationUnit& unit, const std::vector<Parameter>& parameters, const std::vector<u32>& parameterNodes)
    {
        for (size_t position = 0; position < parameters.size() && position < parameterNodes.size(); ++position)
        {
            const auto& parameter = parameters[position];
            const auto baseType = parameter.type().toBaseType();
            if (parameter.hasDefaultNode() && baseType.kind() == TypeKind::TypeParameter)
            {
                m_diagnostics.addGenericParameterDefaultValueError(
                    unit.source,
                    ParameterSpan(m_compilationContext, unit, parameterNodes[position]),
                    parameter.name(),
                    std::string(m_module.getNameByType(baseType)));
            }
        }
    }

    struct TypeParameterBinding
    {
        size_t typeParameterPosition;
        Type typeArgument;
    };

    // T against i32 binds T = i32, even in [T; 2] and Box'T
    // Pair'T,U against Pair'i32,bool gives 2 bindings
    static void MatchTypeParameters(
        const SemanticContext& module,
        const std::vector<Type>& typeParameters,
        Type parameterType,
        Type argumentType,
        std::vector<TypeParameterBinding>& bindings) noexcept
    {
        const auto parameterBase = parameterType.toBaseType();
        const auto argumentValue = argumentType.toValue();
        if (argumentValue == Type::Undefined())
        {
            return;
        }

        if (parameterBase.kind() == TypeKind::TypeParameter)
        {
            const auto found = std::ranges::find(typeParameters, parameterBase);
            if (found != typeParameters.end())
            {
                bindings.push_back(TypeParameterBinding{ static_cast<size_t>(found - typeParameters.begin()), argumentValue });
            }
            return;
        }

        if (parameterBase.kind() == TypeKind::Type)
        {
            if (argumentValue.kind() != TypeKind::Type)
            {
                return;
            }

            const auto& parameterDefinition = module.getTypeDefinition(parameterBase);
            const auto& argumentDefinition = module.getTypeDefinition(argumentValue);
            if (!parameterDefinition.isSpecialization() || !argumentDefinition.isSpecialization())
            {
                return;
            }

            const auto& parameterData = module.genericTypeData(parameterDefinition);
            const auto& argumentData = module.genericTypeData(argumentDefinition);
            if (parameterData.templateType != argumentData.templateType)
            {
                return;
            }
            for (size_t position = 0; position < parameterData.typeArguments.size(); ++position)
            {
                MatchTypeParameters(module, typeParameters, parameterData.typeArguments[position], argumentData.typeArguments[position], bindings);
            }
            return;
        }

        const auto isArray = parameterBase.kind() == TypeKind::FixedArray
            || parameterBase.kind() == TypeKind::DynamicArray
            || parameterBase.kind() == TypeKind::Slice;
        if (!isArray || parameterBase.kind() != argumentValue.kind())
        {
            return;
        }
        if (parameterBase.kind() == TypeKind::FixedArray && module.getArrayLength(parameterBase) != module.getArrayLength(argumentValue))
        {
            return;
        }

        MatchTypeParameters(module, typeParameters, module.getArrayElementType(parameterBase), module.getArrayElementType(argumentValue), bindings);
    }

    [[nodiscard]] static bool IsPlainNumberLiteral(const NodeBuffer& buffer, u32 index) noexcept
    {
        return buffer.kind(index) == NodeKind::NumberLiteral && buffer.subtreeSize(index) == 1;
    }

    TypeChecker::CheckedValue TypeChecker::typeCheckInferredGenericFunctionCall(
        const CompilationUnit& unit,
        u32 index,
        Type templateType,
        const ExpressionContext& context)
    {
        const auto inferredCallee = tryGetInferredCallee(unit, index, templateType);
        if (inferredCallee != Type::Undefined())
        {
            return typeCheckResolvedFunctionCall(unit, index, inferredCallee, context);
        }

        auto argumentValues = std::vector<u32>{};
        auto argumentTypes = std::vector<Type>{};
        if (!typeCheckArgumentsForInference(unit, index, argumentValues, argumentTypes))
        {
            return Type::Undefined();
        }

        const auto typeArguments = inferTypeArguments(unit, index, functionInferenceCallee(templateType), argumentValues, argumentTypes, true);
        if (typeArguments.empty())
        {
            return Type::Undefined();
        }

        return typeCheckResolvedFunctionCall(unit, index, specializationOf(templateType, typeArguments), context);
    }

    bool TypeChecker::typeCheckArgumentsForInference(const CompilationUnit& unit, u32 callIndex, std::vector<u32>& argumentValues, std::vector<Type>& argumentTypes)
    {
        NodeLayout::functionCall(unit.nodeBuffer, callIndex, argumentValues);
        auto argumentErrors = std::vector<Diagnostic>{};
        for (auto& argumentValue : argumentValues)
        {
            argumentValue = NodeLayout::argumentValue(unit.nodeBuffer, argumentValue);
            argumentTypes.push_back(checkArgumentWithoutContext(unit, argumentValue, argumentErrors));
        }

        if (!argumentErrors.empty())
        {
            m_diagnostics.addDiagnostics(std::move(argumentErrors));
            return false;
        }
        if (m_bodyContext.isDeclarationCheck && std::ranges::find(argumentTypes, Type::Undefined()) != argumentTypes.end())
        {
            checkTypedArgumentsOfUnresolvedCall(unit, callIndex, argumentTypes);
            return false;
        }

        return true;
    }

    TypeChecker::InferenceCallee TypeChecker::functionInferenceCallee(Type templateType)
    {
        const auto& templateDefinition = m_module.getFunctionDefinition(templateType);
        auto callee = InferenceCallee{ templateDefinition.name(), {}, m_module.genericFunctionData(templateDefinition).typeParameters, {} };
        const auto& parameters = templateDefinition.parameters();
        size_t firstArgumentParameter = 0;
        if (templateDefinition.hasImplicitThis())
        {
            firstArgumentParameter = 1;
        }
        for (size_t position = firstArgumentParameter; position < parameters.size(); ++position)
        {
            callee.parameterTypes.push_back(parameters[position].type().toBaseType());
        }

        return callee;
    }

    // empty result means inference failed
    std::vector<Type> TypeChecker::inferTypeArguments(
        const CompilationUnit& unit,
        u32 callIndex,
        const InferenceCallee& callee,
        std::span<const u32> argumentValues,
        std::span<const Type> argumentTypes,
        bool reportsErrors)
    {
        const auto& typeParameters = callee.typeParameters;
        const auto& parameterTypes = callee.parameterTypes;
        const auto argumentCount = std::min(argumentValues.size(), parameterTypes.size());
        auto typeArguments = std::vector<Type>(typeParameters.size(), Type::Undefined());
        auto bindingArguments = std::vector<u32>(typeParameters.size(), InvalidNodeIndex);
        auto bindings = std::vector<TypeParameterBinding>{};
        for (const auto bindsLiterals : { false, true })
        {
            for (size_t position = 0; position < argumentCount; ++position)
            {
                const auto argumentValue = argumentValues[position];
                if (IsPlainNumberLiteral(unit.nodeBuffer, argumentValue) != bindsLiterals)
                {
                    continue;
                }

                bindings.clear();
                MatchTypeParameters(m_module, typeParameters, parameterTypes[position], argumentTypes[position], bindings);
                for (const auto binding : bindings)
                {
                    const auto typeParameterPosition = binding.typeParameterPosition;
                    auto& typeArgument = typeArguments[typeParameterPosition];
                    // skip a literal if a non-literal argument set the type argument
                    if (bindsLiterals && typeArgument != Type::Undefined() && !IsPlainNumberLiteral(unit.nodeBuffer, bindingArguments[typeParameterPosition]))
                    {
                        continue;
                    }
                    if (typeArgument != Type::Undefined() && typeArgument != binding.typeArgument)
                    {
                        if (reportsErrors)
                        {
                            m_diagnostics.addConflictingTypeInferenceError(
                                unit.source,
                                ExpressionSourceLocation(m_compilationContext, unit, argumentValue),
                                ExpressionSourceLocation(m_compilationContext, unit, bindingArguments[typeParameterPosition]),
                                callee.name,
                                callee.memberName,
                                callee.receiverText,
                                std::string(m_module.getNameByType(typeParameters[typeParameterPosition])),
                                formatTypeName(m_module, typeArgument),
                                formatTypeName(m_module, binding.typeArgument));
                        }
                        return {};
                    }

                    typeArgument = binding.typeArgument;
                    bindingArguments[typeParameterPosition] = argumentValue;
                }
            }
        }

        for (size_t position = 0; position < typeArguments.size(); ++position)
        {
            if (typeArguments[position] == Type::Undefined())
            {
                if (reportsErrors)
                {
                    m_diagnostics.addCannotInferTypeParameterError(
                        unit.source,
                        ExpressionSourceLocation(m_compilationContext, unit, callIndex),
                        callee.name,
                        callee.memberName,
                        callee.receiverText,
                        std::string(m_module.getNameByType(typeParameters[position])),
                        typeParameters.size());
                }
                return {};
            }
        }

        return typeArguments;
    }

    RankingCandidate TypeChecker::candidateForRanking(
        const CompilationUnit& unit,
        u32 callIndex,
        Type candidate,
        size_t argumentsStart,
        std::span<const Type> typesWithoutContext)
    {
        if (!m_module.getFunctionDefinition(candidate).isTemplate())
        {
            return RankingCandidate{ candidate };
        }

        auto argumentValues = std::vector<u32>{};
        for (size_t position = 0; position < typesWithoutContext.size(); ++position)
        {
            argumentValues.push_back(NodeLayout::argumentValue(unit.nodeBuffer, m_callArgumentStack[argumentsStart + position]));
        }

        auto typeArguments = inferTypeArguments(unit, callIndex, functionInferenceCallee(candidate), argumentValues, typesWithoutContext, false);
        if (typeArguments.empty())
        {
            return RankingCandidate{ Type::Undefined() };
        }

        auto parameters = m_module.specializedParameters(candidate, typeArguments);
        return RankingCandidate{ candidate, std::move(typeArguments), std::move(parameters) };
    }

    Type TypeChecker::calleeOfSelectedCandidate(const RankingCandidate& selected)
    {
        if (selected.typeArguments.empty())
        {
            return selected.overload;
        }

        const auto parentType = m_module.getFunctionDefinition(selected.overload).parentType();
        if (parentType != Type::Undefined() && m_module.getTypeDefinition(parentType).isTemplate())
        {
            return methodOfTypeSpecialization(selected.overload, selected.typeArguments);
        }

        return specializationOf(selected.overload, selected.typeArguments);
    }

    // Box'i32.make for Box'T.make with T = i32
    // Box'i32.wrap'bool for Box'T.wrap'U with T = i32 and U = bool
    Type TypeChecker::methodOfTypeSpecialization(Type templateMethod, const std::vector<Type>& typeArguments)
    {
        const auto templateType = m_module.getFunctionDefinition(templateMethod).parentType();
        const auto typeParameterCount = static_cast<std::ptrdiff_t>(m_module.genericTypeData(m_module.getTypeDefinition(templateType)).typeParameters.size());
        const auto specialization = m_module.getOrCreateTypeSpecialization(
            templateType,
            std::vector<Type>(typeArguments.begin(), typeArguments.begin() + typeParameterCount));
        return specializedMethodOf(
            specialization,
            templateMethod,
            std::vector<Type>(typeArguments.begin() + typeParameterCount, typeArguments.end()));
    }

    Type TypeChecker::specializedMethodOf(Type typeSpecialization, Type templateMethod, const std::vector<Type>& methodTypeArguments)
    {
        const auto methodName = m_module.getFunctionDefinition(templateMethod).name();
        const auto* overloadSet = m_module.tryGetMethodOverloadSet(m_module.getTypeDefinition(typeSpecialization), methodName);
        for (const auto method : overloadSet->overloads)
        {
            const auto& methodDefinition = m_module.getFunctionDefinition(method);
            if (m_module.genericFunctionData(methodDefinition).templateType != templateMethod)
            {
                continue;
            }
            if (!methodDefinition.isTemplate())
            {
                return method;
            }

            return specializationOf(method, methodTypeArguments);
        }

        return Type::Undefined();
    }

    Type TypeChecker::specializationOf(Type templateType, const std::vector<Type>& typeArguments)
    {
        const auto existing = m_module.tryGetSpecialization(templateType, typeArguments);
        if (existing != Type::Undefined())
        {
            return existing;
        }

        const auto specialization = m_module.createSpecialization(templateType, typeArguments);
        promoteReadOnlySliceParametersOfSpecialization(
            m_compilationContext,
            m_module,
            specialization,
            m_module.getFunctionDefinition(specialization).definitionNode());
        return specialization;
    }

    Type TypeChecker::tryGetInferredCallee(const CompilationUnit& unit, u32 callIndex, Type templateType) const noexcept
    {
        const auto callee = typeOfNode(NodeIndex{ unit.fileId, NodeLayout::functionCallee(unit.nodeBuffer, callIndex) });
        const auto* definition = m_module.tryGetFunctionDefinition(callee);
        if (definition == nullptr || m_module.genericFunctionData(*definition).templateType != templateType)
        {
            return Type::Undefined();
        }

        return callee;
    }

    void TypeChecker::requireGenericFunctionDeclaration(Type templateType, bool runsBeforeMain)
    {
        auto& definition = m_module.getFunctionDefinition(templateType);
        if (definition.bodyCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        const auto declaration = definition.definitionNode();
        definition.setBodyCheckState(TypeCheckState::InProgress);
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            m_bodyContext.runsBeforeMain = runsBeforeMain;
            // the declaration check emits nothing into an open function or .global_init
            const auto emissionPosition = m_emitter.suspendEmission();
            typeCheckGenericFunctionDeclaration(declaration);
            m_emitter.resumeEmission(emissionPosition);
        }
        m_module.getFunctionDefinition(templateType).setBodyCheckState(TypeCheckState::Checked);
    }

    [[nodiscard]] static Type CheckedTemplateOf(const SemanticContext& module, const FunctionDefinition& definition) noexcept
    {
        const auto templateType = module.genericFunctionData(definition).templateType;
        const auto* templateDefinition = module.tryGetFunctionDefinition(templateType);
        if (templateDefinition == nullptr)
        {
            return templateType;
        }

        const auto stubTemplate = module.genericFunctionData(*templateDefinition).templateType;
        if (stubTemplate != Type::Undefined())
        {
            return stubTemplate;
        }
        return templateType;
    }

    void TypeChecker::requireSpecializationBody(Type specialization)
    {
        const auto entry = m_pendingSpecializationIndexById.find(specialization.id());
        if (entry == m_pendingSpecializationIndexById.end())
        {
            return;
        }

        const auto pendingIndex = entry->second;
        const auto& definition = m_module.getFunctionDefinition(specialization);
        const auto functionType = definition.functionType();
        const auto checkedTemplate = CheckedTemplateOf(m_module, definition);
        if (functionType == FunctionType::FreeFunction)
        {
            requireGenericFunctionDeclaration(checkedTemplate, true);
            checkPendingSpecialization(pendingIndex, true);
            return;
        }

        const auto parentType = definition.parentType();
        requireFields(parentType, true);
        const auto hasCheckedFields = m_module.getTypeDefinition(parentType).fieldCheckState() == TypeCheckState::Checked;
        if (functionType != FunctionType::SynthesizedConstructor)
        {
            if (hasCheckedFields)
            {
                requireMethodTemplateDeclaration(checkedTemplate, true);
            }
            checkPendingSpecialization(pendingIndex, true);
        }
        else if (hasCheckedFields)
        {
            requireFieldInitializerDeclarations(m_module.templateOf(parentType), true);
            checkPendingSpecialization(pendingIndex, true);
        }
    }

    void TypeChecker::typeCheckGenericFunctionDeclaration(NodeIndex declaration)
    {
        const auto templateType = typeOfNode(declaration);
        const auto& unit = unitFor(declaration);
        const auto functionLayout = NodeLayout::functionDefinition(unit.nodeBuffer, declaration.index);
        const auto typeParameterCount = m_module.genericFunctionData(m_module.getFunctionDefinition(templateType)).typeParameters.size();
        const auto undefinedTypeArguments = std::vector<Type>(typeParameterCount, Type::Undefined());
        bindTypeParameters(unit, functionLayout.typeParameters, undefinedTypeArguments);

        // its signature has Type::Undefined() for each T, and it gets no body
        const auto declarationSignature = specializationOf(templateType, undefinedTypeArguments);

        resetSpecializationNodeTypes(unit, functionLayout.body);

        const auto diagnosticCount = m_diagnostics.diagnostics().size();
        m_bodyContext.isDeclarationCheck = true;
        typeCheckFunctionBody(unit, declaration.index, declarationSignature);
        if (hasErrorSince(diagnosticCount))
        {
            m_genericFunctionsWithDeclarationErrors.insert(templateType.id());
        }
    }

    bool TypeChecker::hasErrorSince(size_t diagnosticCount) const
    {
        const auto& diagnostics = m_diagnostics.diagnostics();
        for (auto position = diagnosticCount; position < diagnostics.size(); ++position)
        {
            if (diagnostics[position].level() == DiagnosticLevel::Error)
            {
                return true;
            }
        }
        return false;
    }

    // true for Box'i32.map'bool, false for Box'i32.get
    [[nodiscard]] static bool SpecializesMethodTypeParameters(const SemanticContext& module, const FunctionDefinition& definition) noexcept
    {
        if (!definition.isSpecialization())
        {
            return false;
        }

        const auto* templateDefinition = module.tryGetFunctionDefinition(module.genericFunctionData(definition).templateType);
        return templateDefinition != nullptr && templateDefinition->parentType() == definition.parentType();
    }

    // false for Box'i32.map'bool, true for Box'i32.get and Box'i32.new
    [[nodiscard]] static bool IsSpecializedOnlyByItsType(const SemanticContext& module, const FunctionDefinition& definition) noexcept
    {
        const auto parentType = definition.parentType();
        return parentType.kind() == TypeKind::Type
            && module.getTypeDefinition(parentType).isSpecialization()
            && !SpecializesMethodTypeParameters(module, definition);
    }

    [[nodiscard]] static bool HasFieldWithExplicitType(const StaticIfBranches& staticIfBranches, const CompilationUnit& unit, u32 typeIndex)
    {
        const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, typeIndex);
        auto bodyStatements = std::vector<u32>{};
        staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
        for (const auto bodyStatement : bodyStatements)
        {
            if (unit.nodeBuffer.kind(bodyStatement) == NodeKind::TypeFieldDeclaration
                && NodeLayout::declaration(unit.nodeBuffer, bodyStatement).hasExplicitType)
            {
                return true;
            }
        }
        return false;
    }

    void TypeChecker::typeCheckMethodTemplateDeclarations()
    {
        CARACAL_ZONE_NAMED("check.methodTemplateDeclarations");
        for (const auto declaration : m_genericTypeDeclarations)
        {
            const auto templateType = typeOfNode(declaration);
            if (templateType == Type::Undefined())
            {
                continue;
            }

            requireFieldInitializerDeclarations(templateType, false);
            const auto templateMethods = m_module.genericTypeData(m_module.getTypeDefinition(templateType)).methods;
            for (const auto templateMethod : templateMethods)
            {
                requireMethodTemplateDeclaration(templateMethod, false);
            }
        }

        for (const auto declaration : m_typeDeclarations)
        {
            const auto& unit = unitFor(declaration);
            const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, declaration.index);
            auto bodyStatements = std::vector<u32>{};
            m_staticIfBranches.collectActiveChildren(unit, typeLayout.body, bodyStatements);
            for (const auto bodyStatement : bodyStatements)
            {
                if (unit.nodeBuffer.kind(bodyStatement) != NodeKind::MethodDefinitionStatement
                    || !NodeLayout::methodDefinition(unit.nodeBuffer, bodyStatement).hasTypeParameters)
                {
                    continue;
                }

                const auto methodTemplate = typeOfNode(NodeIndex{ unit.fileId, bodyStatement });
                if (methodTemplate == Type::Undefined() || !m_module.getFunctionDefinition(methodTemplate).isTemplate())
                {
                    continue;
                }

                requireMethodTemplateDeclaration(methodTemplate, false);
            }
        }
    }

    Type TypeChecker::checkOnlySpecializationOf(Type templateType)
    {
        if (const auto entry = m_checkOnlySpecializationByTemplateId.find(templateType.id()); entry != m_checkOnlySpecializationByTemplateId.end())
        {
            return entry->second;
        }

        const auto checkOnlySpecialization = m_module.createCheckOnlySpecialization(templateType);
        const auto* constructors = m_module.tryGetMethodOverloadSet(m_module.getTypeDefinition(checkOnlySpecialization), "new");
        if (constructors != nullptr && !constructors->overloads.empty())
        {
            m_module.getFunctionDefinition(constructors->firstOverload()).setBodyCheckState(TypeCheckState::NotChecked);
        }
        m_checkOnlySpecializationByTemplateId.emplace(templateType.id(), checkOnlySpecialization);
        return checkOnlySpecialization;
    }

    void TypeChecker::requireMethodTemplateDeclaration(Type templateMethod, bool runsBeforeMain)
    {
        auto& definition = m_module.getFunctionDefinition(templateMethod);
        if (definition.bodyCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        definition.setBodyCheckState(TypeCheckState::InProgress);
        const auto parentType = definition.parentType();
        auto typeParameterCount = m_module.genericFunctionData(definition).typeParameters.size();
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            m_bodyContext.runsBeforeMain = runsBeforeMain;
            requireFields(parentType, runsBeforeMain);
            const auto emissionPosition = m_emitter.suspendEmission();
            auto method = Type::Undefined();
            if (m_module.getTypeDefinition(parentType).isTemplate())
            {
                typeParameterCount -= m_module.genericTypeData(m_module.getTypeDefinition(parentType)).typeParameters.size();
                method = specializedMethodOf(checkOnlySpecializationOf(parentType), templateMethod, std::vector<Type>(typeParameterCount, Type::Undefined()));
            }
            else
            {
                method = specializationOf(templateMethod, std::vector<Type>(typeParameterCount, Type::Undefined()));
            }
            if (method != Type::Undefined())
            {
                typeCheckMethodDeclaration(templateMethod, method);
            }
            m_emitter.resumeEmission(emissionPosition);
        }
        m_module.getFunctionDefinition(templateMethod).setBodyCheckState(TypeCheckState::Checked);
    }

    void TypeChecker::typeCheckMethodDeclaration(Type templateMethod, Type method)
    {
        const auto diagnosticCount = m_diagnostics.diagnostics().size();
        m_bodyContext.isDeclarationCheck = true;
        if (IsSpecializedOnlyByItsType(m_module, m_module.getFunctionDefinition(method)))
        {
            typeCheckTypeSpecializationMethod(method);
        }
        else
        {
            typeCheckFunctionSpecialization(method);
        }
        if (hasErrorSince(diagnosticCount))
        {
            m_genericFunctionsWithDeclarationErrors.insert(templateMethod.id());
        }
    }

    void TypeChecker::requireFieldInitializerDeclarations(Type templateType, bool runsBeforeMain)
    {
        const auto declaration = m_module.getTypeDefinition(templateType).definitionNode();
        if (!HasFieldWithExplicitType(m_staticIfBranches, unitFor(declaration), declaration.index))
        {
            return;
        }

        const auto checkOnlySpecialization = checkOnlySpecializationOf(templateType);
        const auto* constructors = m_module.tryGetMethodOverloadSet(m_module.getTypeDefinition(checkOnlySpecialization), "new");
        if (constructors == nullptr || constructors->overloads.empty())
        {
            return;
        }

        const auto constructor = constructors->firstOverload();
        auto& definition = m_module.getFunctionDefinition(constructor);
        if (definition.bodyCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        definition.setBodyCheckState(TypeCheckState::InProgress);
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            m_bodyContext.runsBeforeMain = runsBeforeMain;
            m_bodyContext.isDeclarationCheck = true;
            const auto emissionPosition = m_emitter.suspendEmission();
            const auto diagnosticCount = m_diagnostics.diagnostics().size();
            typeCheckTypeSpecializationConstructor(constructor);
            if (hasErrorSince(diagnosticCount))
            {
                m_genericTypesWithFieldDeclarationErrors.insert(templateType.id());
            }
            m_emitter.resumeEmission(emissionPosition);
        }
        m_module.getFunctionDefinition(constructor).setBodyCheckState(TypeCheckState::Checked);
    }

    void TypeChecker::checkArgumentsOfUnresolvedCall(const CompilationUnit& unit, u32 callIndex)
    {
        auto argumentNodes = std::vector<u32>{};
        NodeLayout::functionCall(unit.nodeBuffer, callIndex, argumentNodes);
        for (const auto argumentNode : argumentNodes)
        {
            static_cast<void>(typeCheckExpression(unit, NodeLayout::argumentValue(unit.nodeBuffer, argumentNode), ExpressionContext{}));
        }
    }

    void TypeChecker::checkTypedArgumentsOfUnresolvedCall(const CompilationUnit& unit, u32 callIndex, std::span<const Type> argumentTypes)
    {
        auto argumentNodes = std::vector<u32>{};
        NodeLayout::functionCall(unit.nodeBuffer, callIndex, argumentNodes);
        for (size_t position = 0; position < argumentNodes.size(); ++position)
        {
            if (argumentTypes[position] != Type::Undefined())
            {
                static_cast<void>(typeCheckExpression(unit, NodeLayout::argumentValue(unit.nodeBuffer, argumentNodes[position]), ExpressionContext{}));
            }
        }
    }

    void TypeChecker::addPendingSpecialization(Type specialization, NodeIndex diagnosticLocationNode)
    {
        if (m_bodyContext.isDeclarationCheck || m_pendingSpecializationIndexById.contains(specialization.id()))
        {
            return;
        }

        const auto& specializationDefinition = m_module.getFunctionDefinition(specialization);
        const auto& specializationData = m_module.genericFunctionData(specializationDefinition);
        if (m_module.containsAnyTypeParameter(specializationData.typeArguments)
            || m_module.containsAnyTypeParameter(specializationDefinition.parentType()))
        {
            return;
        }

        size_t depth = 1;
        if (m_bodyContext.checkedPendingIndex.has_value())
        {
            depth = m_pendingSpecializations[m_bodyContext.checkedPendingIndex.value()].depth + 1;
        }
        if (depth > MaximumSpecializationDepth)
        {
            auto firstIndex = m_bodyContext.checkedPendingIndex.value();
            while (m_pendingSpecializations[firstIndex].callerIndex.has_value())
            {
                firstIndex = m_pendingSpecializations[firstIndex].callerIndex.value();
            }

            if (!m_tooDeepChainStarts.insert(firstIndex).second)
            {
                return;
            }

            auto calleeName = std::string{};
            if (specializationDefinition.functionType() == FunctionType::SynthesizedConstructor)
            {
                // the constructor name includes the type parameter, like Box'T.new
                const auto& templateDefinition = m_module.getTypeDefinition(m_module.templateOf(specializationDefinition.parentType()));
                calleeName = m_module.specializationName(templateDefinition.name(), m_module.genericTypeData(templateDefinition).typeParameters) + ".new";
            }
            else
            {
                calleeName = m_module.getFunctionDefinition(specializationData.templateType).name();
            }

            const auto& unit = unitFor(diagnosticLocationNode);
            const auto firstDiagnosticLocationNode = m_pendingSpecializations[firstIndex].diagnosticLocationNode;
            const auto& firstUnit = unitFor(firstDiagnosticLocationNode);
            m_diagnostics.addGenericCallsNestedTooDeeplyError(
                unit.source,
                ExpressionSourceLocation(m_compilationContext, unit, diagnosticLocationNode.index),
                calleeName,
                MaximumSpecializationDepth,
                firstUnit.source,
                ExpressionSourceLocation(m_compilationContext, firstUnit, firstDiagnosticLocationNode.index));
            return;
        }

        m_module.getFunctionDefinition(specialization).setBodyCheckState(TypeCheckState::NotChecked);
        m_pendingSpecializationIndexById.emplace(specialization.id(), m_pendingSpecializations.size());
        m_pendingSpecializations.push_back(PendingSpecialization{ specialization, diagnosticLocationNode, m_bodyContext.checkedPendingIndex, depth });
    }

    void TypeChecker::addSpecializationCallLabels(size_t diagnosticCount, size_t pendingIndex)
    {
        auto labelIndex = std::optional<size_t>{ pendingIndex };
        while (labelIndex.has_value())
        {
            const auto pending = m_pendingSpecializations[labelIndex.value()];
            if (pending.diagnosticLocationNode.index == InvalidNodeIndex)
            {
                labelIndex = pending.callerIndex;
                continue;
            }

            const auto& diagnosticLocationUnit = unitFor(pending.diagnosticLocationNode);
            m_diagnostics.addSpecializationCallLabels(
                diagnosticCount,
                diagnosticLocationUnit.source,
                ExpressionSourceLocation(m_compilationContext, diagnosticLocationUnit, pending.diagnosticLocationNode.index),
                m_module.getFunctionDefinition(pending.specialization).fullName());
            labelIndex = pending.callerIndex;
        }
    }

    void TypeChecker::typeCheckPendingSpecializations()
    {
        CARACAL_ZONE_NAMED("check.pendingSpecializations");
        for (size_t pendingIndex = 0; pendingIndex < m_pendingSpecializations.size(); ++pendingIndex)
        {
            checkPendingSpecialization(pendingIndex, false);
        }

        m_pendingSpecializations.clear();
        m_tooDeepChainStarts.clear();
    }

    void TypeChecker::checkPendingSpecialization(size_t pendingIndex, bool runsBeforeMain)
    {
        const auto specialization = m_pendingSpecializations[pendingIndex].specialization;
        auto& definition = m_module.getFunctionDefinition(specialization);
        if (definition.bodyCheckState() != TypeCheckState::NotChecked)
        {
            return;
        }

        const auto parentType = definition.parentType();
        const auto isSpecializedOnlyByItsType = IsSpecializedOnlyByItsType(m_module, definition);
        const auto isConstructor = definition.functionType() == FunctionType::SynthesizedConstructor;
        if (m_genericFunctionsWithDeclarationErrors.contains(CheckedTemplateOf(m_module, definition).id()))
        {
            return;
        }
        if (isConstructor && m_genericTypesWithFieldDeclarationErrors.contains(m_module.templateOf(parentType).id()))
        {
            return;
        }

        definition.setBodyCheckState(TypeCheckState::InProgress);
        const TopLevelCheckScope topLevelCheckScope{ *this };
        m_bodyContext.runsBeforeMain = runsBeforeMain;
        const auto diagnosticCount = m_diagnostics.diagnostics().size();
        m_bodyContext.checkedPendingIndex = pendingIndex;
        if (!isSpecializedOnlyByItsType)
        {
            typeCheckFunctionSpecialization(specialization);
        }
        else if (isConstructor)
        {
            typeCheckTypeSpecializationConstructor(specialization);
        }
        else
        {
            typeCheckTypeSpecializationMethod(specialization);
        }
        addSpecializationCallLabels(diagnosticCount, pendingIndex);

        if (isSpecializedOnlyByItsType)
        {
            if (runsBeforeMain)
            {
                auto& nodeTypes = m_bodyContext.specializationNodeTypes.types;
                const auto& storedNodeTypes = m_module.genericTypeData(m_module.getTypeDefinition(parentType)).bodyNodeTypes;
                for (size_t position = 0; position < storedNodeTypes.size(); ++position)
                {
                    if (nodeTypes[position] == Type::Undefined())
                    {
                        nodeTypes[position] = storedNodeTypes[position];
                    }
                }
            }
            m_module.setBodyNodeTypes(m_module.getTypeDefinition(parentType), std::move(m_bodyContext.specializationNodeTypes.types));
        }
        else
        {
            m_module.setBodyNodeTypes(m_module.getFunctionDefinition(specialization), std::move(m_bodyContext.specializationNodeTypes.types));
        }
        m_module.getFunctionDefinition(specialization).setBodyCheckState(TypeCheckState::Checked);
    }

    void TypeChecker::typeCheckFunctionSpecialization(Type specialization)
    {
        const auto& definition = m_module.getFunctionDefinition(specialization);
        const auto templateNode = definition.definitionNode();
        const auto& unit = unitFor(templateNode);
        if (unit.nodeBuffer.kind(templateNode.index) == NodeKind::MethodDefinitionStatement)
        {
            const auto parentType = definition.parentType();
            const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, templateNode.index);
            const auto& parentDefinition = m_module.getTypeDefinition(parentType);
            if (parentDefinition.isSpecialization())
            {
                const auto typeLayout = NodeLayout::typeDefinition(unit.nodeBuffer, parentDefinition.definitionNode().index);
                bindTypeParameters(unit, typeLayout.typeParameters, m_module.genericTypeData(parentDefinition).typeArguments);
                addTypeParameterBindings(unit, methodLayout.typeParameters, m_module.genericFunctionData(definition).typeArguments);
            }
            else
            {
                bindTypeParameters(unit, methodLayout.typeParameters, m_module.genericFunctionData(definition).typeArguments);
            }
            resetSpecializationNodeTypes(unit, methodLayout.body);
            const ScopedValue<Type> currentTypeScope{ m_bodyContext.currentType, parentType };
            pushScope(ScopeKind::Type);
            bindFieldsOf(unit, parentType);
            typeCheckMethodBody(unit, templateNode.index, m_module.getFunctionDefinition(specialization));
            popScope(false);
            return;
        }

        const auto functionLayout = NodeLayout::functionDefinition(unit.nodeBuffer, templateNode.index);
        bindTypeParameters(unit, functionLayout.typeParameters, m_module.genericFunctionData(definition).typeArguments);
        resetSpecializationNodeTypes(unit, functionLayout.body);
        typeCheckFunctionBody(unit, templateNode.index, specialization);
    }

    void TypeChecker::resetSpecializationNodeTypes(const CompilationUnit& unit, u32 body)
    {
        const auto bodyBegin = NodeLayout::subtreeBegin(unit.nodeBuffer, body);
        m_bodyContext.specializationNodeTypes.fileId = unit.fileId;
        m_bodyContext.specializationNodeTypes.firstIndex = bodyBegin;
        m_bodyContext.specializationNodeTypes.types.assign(body - bodyBegin + 1, Type::Undefined());
    }
}
