#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Constants.h>
#include <Caracal/Profiling.h>
#include <Caracal/Semantic/ArgumentBinder.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>

#include <algorithm>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Caracal
{
    [[nodiscard]] static bool IsCompilerCalledFunctionName(std::string_view functionName) noexcept
    {
        return functionName == UserMainFunctionName || functionName == EntryPointFunctionName || functionName == TestsStubName;
    }

    [[nodiscard]] static bool HasUndefinedParameter(const FunctionDefinition& definition) noexcept
    {
        for (const auto& parameter : definition.parameters())
        {
            if (parameter.type() == Type::Undefined())
            {
                return true;
            }
        }

        return false;
    }

    [[nodiscard]] static std::optional<size_t> TypeParameterPosition(const SemanticContext& module, const FunctionDefinition& definition, Type type) noexcept
    {
        const auto baseType = type.toBaseType();
        if (baseType.kind() != TypeKind::TypeParameter)
        {
            return std::nullopt;
        }

        const auto& typeParameters = module.genericFunctionData(definition).typeParameters;
        const auto found = std::ranges::find(typeParameters, baseType);
        if (found == typeParameters.end())
        {
            return std::nullopt;
        }

        return static_cast<size_t>(found - typeParameters.begin());
    }

    // thing'T(x: T) and thing'U(x: U) have the same parameter types
    // thing'T(x: T) and thing'T,U(x: T) are different, because their counts of type parameters differ
    [[nodiscard]] static bool HaveSameParameterTypes(const SemanticContext& module, const FunctionDefinition& left, const FunctionDefinition& right) noexcept
    {
        const auto& leftParameters = left.parameters();
        const auto& rightParameters = right.parameters();
        if (leftParameters.size() != rightParameters.size())
        {
            return false;
        }
        if (left.isTemplate()
            && right.isTemplate()
            && module.genericFunctionData(left).typeParameters.size() != module.genericFunctionData(right).typeParameters.size())
        {
            return false;
        }

        for (size_t index = 0; index < leftParameters.size(); ++index)
        {
            const auto leftType = leftParameters[index].type();
            const auto rightType = rightParameters[index].type();
            const auto leftPosition = TypeParameterPosition(module, left, leftType);
            const auto rightPosition = TypeParameterPosition(module, right, rightType);
            if (!leftPosition.has_value() && !rightPosition.has_value())
            {
                if (leftType != rightType)
                {
                    return false;
                }
                continue;
            }

            if (leftPosition != rightPosition
                || leftType.isReference() != rightType.isReference()
                || leftType.isOptional() != rightType.isOptional())
            {
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] static bool IsStaticMethod(const FunctionDefinition& definition) noexcept
    {
        return definition.functionType() == FunctionType::StaticMethod;
    }

    [[nodiscard]] static bool IsCalledThroughTypeName(const FunctionDefinition& definition) noexcept
    {
        return !definition.hasImplicitThis() || definition.functionType() == FunctionType::SynthesizedConstructor;
    }

    // an extern without a symbol argument uses its name as the C symbol
    [[nodiscard]] static std::optional<std::string> ExternSymbol(const FunctionDefinition& definition)
    {
        if (!definition.isExtern())
        {
            return std::nullopt;
        }

        if (definition.symbolName().has_value())
        {
            return definition.symbolName();
        }

        return definition.fullName();
    }

    // first we check the same signedness and then the closest size
    [[nodiscard]] static ArgumentRank RankOfWidening(const SemanticContext& module, Type argumentType, Type parameterType) noexcept
    {
        const auto* argumentDescription = module.tryGetBuiltinTypeDescription(argumentType);
        const auto* parameterDescription = module.tryGetBuiltinTypeDescription(parameterType);
        // a mutable slice to an immutable slice
        if (argumentDescription == nullptr || parameterDescription == nullptr)
        {
            return ArgumentRank::WidenedSameSign64;
        }

        const auto isSameSign = argumentDescription->isSigned == parameterDescription->isSigned;
        if (parameterDescription->bits <= 16)
        {
            if (isSameSign)
            {
                return ArgumentRank::WidenedSameSign16;
            }
            return ArgumentRank::WidenedToSigned16;
        }
        if (parameterDescription->bits <= 32)
        {
            if (isSameSign)
            {
                return ArgumentRank::WidenedSameSign32;
            }
            return ArgumentRank::WidenedToSigned32;
        }
        if (isSameSign)
        {
            return ArgumentRank::WidenedSameSign64;
        }
        return ArgumentRank::WidenedToSigned64;
    }

    [[nodiscard]] static bool IsBetterCandidate(std::span<const ArgumentRank> candidate, std::span<const ArgumentRank> other) noexcept
    {
        auto isBetterForOne = false;
        for (size_t position = 0; position < candidate.size(); ++position)
        {
            if (candidate[position] < other[position])
            {
                return false;
            }
            if (candidate[position] > other[position])
            {
                isBetterForOne = true;
            }
        }

        return isBetterForOne;
    }

    [[nodiscard]] static bool IsBestCandidate(std::span<const ArgumentRank> ranks, size_t argumentCount, size_t candidate, size_t candidateCount) noexcept
    {
        const auto candidateRanks = ranks.subspan(candidate * argumentCount, argumentCount);
        for (size_t other = 0; other < candidateCount; ++other)
        {
            if (other != candidate && !IsBetterCandidate(candidateRanks, ranks.subspan(other * argumentCount, argumentCount)))
            {
                return false;
            }
        }

        return true;
    }

    // Box'T.get for Box'i32.get, Undefined for non-generic functions
    [[nodiscard]] static Type TemplateOfCandidate(const SemanticContext& module, const RankingCandidate& candidate) noexcept
    {
        if (!candidate.typeArguments.empty())
        {
            return candidate.overload;
        }

        const auto* definition = module.tryGetFunctionDefinition(candidate.overload);
        if (!definition->isSpecialization())
        {
            return Type::Undefined();
        }

        return module.genericFunctionData(*definition).templateType;
    }

    [[nodiscard]] static bool IsMoreConcreteCandidate(const SemanticContext& module, const RankingCandidate& candidate, const RankingCandidate& other) noexcept
    {
        const auto otherTemplate = TemplateOfCandidate(module, other);
        if (otherTemplate == Type::Undefined())
        {
            return false;
        }
        const auto candidateTemplate = TemplateOfCandidate(module, candidate);
        if (candidateTemplate == Type::Undefined())
        {
            return true;
        }

        const auto& candidateParameters = module.tryGetFunctionDefinition(candidateTemplate)->parameters();
        const auto& otherParameters = module.tryGetFunctionDefinition(otherTemplate)->parameters();
        if (candidateParameters.size() != otherParameters.size())
        {
            return false;
        }

        auto isMoreConcreteForOne = false;
        for (size_t position = 0; position < candidateParameters.size(); ++position)
        {
            const auto candidateIsTypeParameter = candidateParameters[position].type().toBaseType().kind() == TypeKind::TypeParameter;
            const auto otherIsTypeParameter = otherParameters[position].type().toBaseType().kind() == TypeKind::TypeParameter;
            if (candidateIsTypeParameter && !otherIsTypeParameter)
            {
                return false;
            }
            if (!candidateIsTypeParameter && otherIsTypeParameter)
            {
                isMoreConcreteForOne = true;
            }
        }

        return isMoreConcreteForOne;
    }

    [[nodiscard]] static const RankingCandidate* TryGetMostConcreteCandidate(
        const SemanticContext& module,
        std::span<const RankingCandidate> candidates,
        std::span<const ArgumentRank> ranks,
        size_t argumentCount) noexcept
    {
        for (size_t candidate = 0; candidate < candidates.size(); ++candidate)
        {
            const auto candidateRanks = ranks.subspan(candidate * argumentCount, argumentCount);
            auto isBest = true;
            for (size_t other = 0; other < candidates.size() && isBest; ++other)
            {
                if (other == candidate)
                {
                    continue;
                }

                const auto otherRanks = ranks.subspan(other * argumentCount, argumentCount);
                isBest = IsBetterCandidate(candidateRanks, otherRanks)
                    || (std::ranges::equal(candidateRanks, otherRanks) && IsMoreConcreteCandidate(module, candidates[candidate], candidates[other]));
            }

            if (isBest)
            {
                return &candidates[candidate];
            }
        }

        return nullptr;
    }

    TypeChecker::SuspendedEmissionScope::SuspendedEmissionScope(TypeChecker& typeChecker) noexcept
        : m_typeChecker{ typeChecker }
        , m_emissionPosition{ typeChecker.m_emitter.suspendEmission() }
        , m_diagnosticCount{ typeChecker.m_diagnostics.diagnostics().size() }
        , m_sawUnfoldedIntrinsicCall{ typeChecker.m_bodyContext.sawUnfoldedIntrinsicCall }
        , m_leadingDotRootPending{ typeChecker.m_bodyContext.leadingDotRootPending }
    {
        ++m_typeChecker.m_bodyContext.suspendedEmissionDepth;
    }

    TypeChecker::SuspendedEmissionScope::~SuspendedEmissionScope() noexcept
    {
        --m_typeChecker.m_bodyContext.suspendedEmissionDepth;
        m_typeChecker.m_emitter.resumeEmission(m_emissionPosition);
        m_typeChecker.m_diagnostics.removeDiagnosticsAfter(m_diagnosticCount);
        if (m_typeChecker.m_bodyContext.suspendedEmissionDepth == 0 && !m_typeChecker.m_demandedDiagnostics.empty())
        {
            m_typeChecker.m_diagnostics.addDiagnostics(std::exchange(m_typeChecker.m_demandedDiagnostics, {}));
        }
        m_typeChecker.m_bodyContext.sawUnfoldedIntrinsicCall = m_sawUnfoldedIntrinsicCall;
        m_typeChecker.m_bodyContext.leadingDotRootPending = m_leadingDotRootPending;
    }

    bool TypeChecker::SuspendedEmissionScope::addedError() const noexcept
    {
        const auto& diagnostics = m_typeChecker.m_diagnostics.diagnostics();
        for (size_t index = m_diagnosticCount; index < diagnostics.size(); ++index)
        {
            if (diagnostics[index].level() == DiagnosticLevel::Error)
            {
                return true;
            }
        }

        return false;
    }

    std::vector<Diagnostic> TypeChecker::SuspendedEmissionScope::takeDiagnostics()
    {
        return m_typeChecker.m_diagnostics.takeDiagnosticsAfter(m_diagnosticCount);
    }

    Type TypeChecker::checkArgumentWithoutContext(const CompilationUnit& unit, u32 argumentValue, std::vector<Diagnostic>& argumentErrors)
    {
        auto scope = SuspendedEmissionScope{ *this };
        const auto argumentType = typeCheckExpression(unit, argumentValue, ExpressionContext{}).type;
        if (scope.addedError() || argumentType == Type::Undefined())
        {
            auto diagnostics = scope.takeDiagnostics();
            argumentErrors.insert(argumentErrors.end(), std::make_move_iterator(diagnostics.begin()), std::make_move_iterator(diagnostics.end()));
            return Type::Undefined();
        }

        return argumentType;
    }

    Type TypeChecker::checkArgumentWithoutEmission(const CompilationUnit& unit, u32 argumentValue, const ExpressionContext& context)
    {
        auto scope = SuspendedEmissionScope{ *this };
        const auto argumentType = typeCheckExpression(unit, argumentValue, context).type;
        if (scope.addedError())
        {
            return Type::Undefined();
        }

        return argumentType;
    }

    bool TypeChecker::isUnresolvedOverloadCall(NodeIndex call) const noexcept
    {
        return std::ranges::find(m_bodyContext.unresolvedOverloadCalls, call) != m_bodyContext.unresolvedOverloadCalls.end();
    }

    Type TypeChecker::resolveCallee(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet)
    {
        if (!overloadSet.isOverloaded())
        {
            return overloadSet.firstOverload();
        }

        return resolveOverload(unit, callIndex, nameExpressionIndex, overloadSet);
    }

    Type TypeChecker::resolveMethodCallee(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet, bool isStaticCall)
    {
        if (!overloadSet.isOverloaded())
        {
            return overloadSet.firstOverload();
        }

        auto candidates = OverloadSet{};
        for (const auto member : overloadSet.overloads)
        {
            if (IsCalledThroughTypeName(m_module.getFunctionDefinition(member)) == isStaticCall)
            {
                candidates.overloads.push_back(member);
            }
        }

        if (candidates.overloads.empty())
        {
            return overloadSet.firstOverload();
        }

        return resolveCallee(unit, callIndex, nameExpressionIndex, candidates);
    }

    Type TypeChecker::resolveOverload(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet)
    {
        CARACAL_ZONE_NAMED("check.resolveOverload");
        const auto callee = selectOverload(unit, callIndex, nameExpressionIndex, overloadSet);
        if (m_bodyContext.suspendedEmissionDepth == 0)
        {
            m_bodyContext.unresolvedOverloadCalls.clear();
        }

        return callee;
    }

    Type TypeChecker::selectOverload(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet)
    {
        const auto storedCallee = typeOfNode(NodeIndex{ unit.fileId, nameExpressionIndex });
        if (std::ranges::find(overloadSet.overloads, storedCallee) != overloadSet.overloads.end())
        {
            return storedCallee;
        }
        for (const auto member : overloadSet.overloads)
        {
            const auto inferredCallee = tryGetInferredCallee(unit, callIndex, member);
            if (inferredCallee != Type::Undefined())
            {
                return inferredCallee;
            }
        }

        const auto call = NodeIndex{ unit.fileId, callIndex };
        if (m_bodyContext.suspendedEmissionDepth > 0 && isUnresolvedOverloadCall(call))
        {
            return Type::Undefined();
        }

        const auto& buffer = unit.nodeBuffer;
        NodeLayout::functionCall(buffer, callIndex, m_childrenScratch);
        const auto argumentsStart = m_callArgumentStack.size();
        m_callArgumentStack.insert(m_callArgumentStack.end(), m_childrenScratch.begin(), m_childrenScratch.end());
        const auto argumentCount = m_callArgumentStack.size() - argumentsStart;

        auto typesWithoutContext = std::vector<Type>{};
        typesWithoutContext.reserve(argumentCount);
        auto argumentErrors = std::vector<Diagnostic>{};
        for (size_t position = 0; position < argumentCount; ++position)
        {
            const auto argumentValue = NodeLayout::argumentValue(buffer, m_callArgumentStack[argumentsStart + position]);
            typesWithoutContext.push_back(checkArgumentWithoutContext(unit, argumentValue, argumentErrors));
        }

        auto viableCandidates = std::vector<RankingCandidate>{};
        auto ranks = std::vector<ArgumentRank>{};
        for (const auto member : overloadSet.overloads)
        {
            auto candidate = candidateForRanking(unit, callIndex, member, argumentsStart, typesWithoutContext);
            if (candidate.overload != Type::Undefined() && rankCandidate(unit, callIndex, candidate, argumentsStart, typesWithoutContext, ranks))
            {
                viableCandidates.push_back(std::move(candidate));
            }
        }
        m_callArgumentStack.resize(argumentsStart);

        const auto location = NodeSpans::expressionSourceLocation(buffer, m_compilationContext.tokenBuffer(unit.fileId), callIndex);
        if (viableCandidates.empty())
        {
            m_bodyContext.unresolvedOverloadCalls.push_back(call);
            if (!argumentErrors.empty())
            {
                m_diagnostics.addDiagnostics(std::move(argumentErrors));
                return Type::Undefined();
            }
            if (m_bodyContext.isDeclarationCheck && std::ranges::find(typesWithoutContext, Type::Undefined()) != typesWithoutContext.end())
            {
                checkTypedArgumentsOfUnresolvedCall(unit, callIndex, typesWithoutContext);
                return Type::Undefined();
            }

            m_diagnostics.addNoOverloadMatchesCallError(unit.source, location, std::string(nameOf(unit, nameExpressionIndex)));
            return Type::Undefined();
        }

        for (size_t candidate = 0; candidate < viableCandidates.size(); ++candidate)
        {
            if (IsBestCandidate(ranks, argumentCount, candidate, viableCandidates.size()))
            {
                return recordType(unit, nameExpressionIndex, calleeOfSelectedCandidate(viableCandidates[candidate]));
            }
        }

        const auto* mostConcreteCandidate = TryGetMostConcreteCandidate(m_module, viableCandidates, ranks, argumentCount);
        if (mostConcreteCandidate != nullptr)
        {
            return recordType(unit, nameExpressionIndex, calleeOfSelectedCandidate(*mostConcreteCandidate));
        }

        auto areGenericFunctions = true;
        for (const auto& candidate : viableCandidates)
        {
            if (TemplateOfCandidate(m_module, candidate) == Type::Undefined())
            {
                areGenericFunctions = false;
                break;
            }
        }

        m_bodyContext.unresolvedOverloadCalls.push_back(call);
        m_diagnostics.addCallMatchesMoreThanOneOverloadError(
            unit.source,
            location,
            std::string(nameOf(unit, nameExpressionIndex)),
            areGenericFunctions);
        return Type::Undefined();
    }

    bool TypeChecker::rankCandidate(const CompilationUnit& unit, u32 callIndex, const RankingCandidate& candidate, size_t argumentsStart, std::span<const Type> typesWithoutContext, std::vector<ArgumentRank>& ranks)
    {
        const auto argumentCount = typesWithoutContext.size();
        const auto orderedStart = m_orderedSlotStack.size();
        const auto diagnosticCount = m_diagnostics.diagnostics().size();
        const auto& definition = m_module.getFunctionDefinition(candidate.overload);
        const auto* parameters = &definition.parameters();
        if (!candidate.typeArguments.empty())
        {
            parameters = &candidate.parameters;
        }
        const auto isExtern = definition.isExtern();
        size_t parameterOffset = 0;
        if (definition.hasImplicitThis())
        {
            parameterOffset = 1;
        }
        const auto binding = bindCallArguments(
            m_compilationContext,
            unit,
            callIndex,
            std::span<const u32>{ m_callArgumentStack }.subspan(argumentsStart, argumentCount),
            *parameters,
            parameterOffset,
            definition.isVariadic(),
            definition.name(),
            m_diagnostics,
            m_orderedSlotStack,
            orderedStart);
        m_diagnostics.removeDiagnosticsAfter(diagnosticCount);
        const auto fixedParameterCount = m_orderedSlotStack.size() - orderedStart;
        if (!binding.ok)
        {
            m_orderedSlotStack.resize(orderedStart);
            return false;
        }

        const auto& buffer = unit.nodeBuffer;
        const auto ranksStart = ranks.size();
        auto isAccepted = true;
        for (size_t position = 0; position < argumentCount && isAccepted; ++position)
        {
            const auto argumentValue = NodeLayout::argumentValue(buffer, m_callArgumentStack[argumentsStart + position]);
            auto parameterIndex = fixedParameterCount;
            for (size_t slot = 0; slot < fixedParameterCount; ++slot)
            {
                if (m_orderedSlotStack[orderedStart + slot] == argumentValue)
                {
                    parameterIndex = slot;
                    break;
                }
            }

            auto rank = ArgumentRank::Variadic;
            if (parameterIndex == fixedParameterCount)
            {
                isAccepted = acceptsVariadicArgument(unit, argumentValue, isExtern);
            }
            else
            {
                isAccepted = rankArgument(unit, candidate, parameterIndex + parameterOffset, argumentValue, typesWithoutContext[position], rank);
            }
            ranks.push_back(rank);
        }
        m_orderedSlotStack.resize(orderedStart);

        if (!isAccepted)
        {
            ranks.resize(ranksStart);
        }
        return isAccepted;
    }

    // false if the argument does not fit the parameter
    bool TypeChecker::rankArgument(const CompilationUnit& unit, const RankingCandidate& candidate, size_t parameterIndex, u32 argumentValue, Type typeWithoutContext, ArgumentRank& rank)
    {
        // a check of an argument can move the definition
        const Parameter* parameter = nullptr;
        if (candidate.typeArguments.empty())
        {
            parameter = &m_module.getFunctionDefinition(candidate.overload).parameters()[parameterIndex];
        }
        else
        {
            parameter = &candidate.parameters[parameterIndex];
        }
        const auto parameterType = parameter->type();
        const auto argumentContext = argumentContextFor(unit, *parameter, argumentValue);
        auto context = ExpressionContext{};
        context.contextualNumberType = argumentContext.contextualNumberType;
        context.wantsAddress = argumentContext.wantsAddress;

        const auto argumentType = checkArgumentWithoutEmission(unit, argumentValue, context);
        if (argumentType == Type::Undefined() || parameterType == Type::Undefined() || !isAssignableTo(argumentType, parameterType))
        {
            return false;
        }

        if (parameterType == typeWithoutContext)
        {
            rank = ArgumentRank::Exact;
        }
        else if (parameterType == argumentType)
        {
            rank = ArgumentRank::Contextual;
        }
        else
        {
            rank = RankOfWidening(m_module, argumentType, parameterType);
        }
        return true;
    }

    // a C function gets a string literal in ... as a cstring
    bool TypeChecker::acceptsVariadicArgument(const CompilationUnit& unit, u32 argumentValue, bool isExtern)
    {
        auto context = ExpressionContext{};
        if (isExtern)
        {
            context.contextualNumberType = m_module.wellKnown().cstring;
        }

        const auto argumentType = checkArgumentWithoutEmission(unit, argumentValue, context);
        return argumentType != Type::Undefined() && argumentType != Type::Void();
    }

    void TypeChecker::reportInvalidOverloadSets()
    {
        CARACAL_ZONE_NAMED("check.overloadSets");
        removeInvalidOverloads(m_functionDeclarations);
        removeInvalidOverloads(m_genericFunctionDeclarations);
    }

    void TypeChecker::removeInvalidOverloads(std::vector<NodeIndex>& declarations)
    {
        auto acceptedDeclarations = std::vector<NodeIndex>{};
        acceptedDeclarations.reserve(declarations.size());
        for (const auto declaration : declarations)
        {
            if (!rejectInvalidOverload(declaration))
            {
                acceptedDeclarations.push_back(declaration);
            }
        }

        declarations = std::move(acceptedDeclarations);
    }

    bool TypeChecker::rejectInvalidOverload(NodeIndex declaration)
    {
        const auto functionType = typeOfNode(declaration);
        const auto& definition = m_module.getFunctionDefinition(functionType);
        if (HasUndefinedParameter(definition))
        {
            return false;
        }

        const auto* overloadSet = m_module.tryGetOverloadSet(definition.fullName());
        auto earlierDefinitions = std::vector<const FunctionDefinition*>{};
        for (const auto memberType : overloadSet->overloads)
        {
            if (memberType == functionType)
            {
                break;
            }

            const auto& memberDefinition = m_module.getFunctionDefinition(memberType);
            if (!HasUndefinedParameter(memberDefinition))
            {
                earlierDefinitions.push_back(&memberDefinition);
            }
        }

        if (earlierDefinitions.empty())
        {
            return false;
        }

        const auto& unit = unitFor(declaration);
        auto otherSource = SourceTextSharedPtr{};
        auto otherLocation = std::optional<SourceLocation>{};
        auto isRejected = false;
        for (const auto* earlierDefinition : earlierDefinitions)
        {
            if (HaveSameParameterTypes(m_module, definition, *earlierDefinition))
            {
                locateDefinitionName(earlierDefinition->definitionNode(), otherSource, otherLocation);
                m_diagnostics.addDuplicateFunctionDeclarationError(
                    unit.source,
                    nameLocation(unit, declaration.index),
                    definition.fullName(),
                    otherSource,
                    otherLocation);
                isRejected = true;
                break;
            }
        }

        const auto symbol = ExternSymbol(definition);
        if (!isRejected && symbol.has_value())
        {
            for (const auto* earlierDefinition : earlierDefinitions)
            {
                if (ExternSymbol(*earlierDefinition) == symbol)
                {
                    locateDefinitionName(earlierDefinition->definitionNode(), otherSource, otherLocation);
                    m_diagnostics.addExternOverloadsShareSymbolError(
                        unit.source,
                        nameLocation(unit, declaration.index),
                        definition.fullName(),
                        symbol.value(),
                        otherSource,
                        otherLocation);
                    isRejected = true;
                    break;
                }
            }
        }

        if (!isRejected && IsCompilerCalledFunctionName(definition.fullName()))
        {
            locateDefinitionName(earlierDefinitions.front()->definitionNode(), otherSource, otherLocation);
            m_diagnostics.addCompilerCalledFunctionHasOverloadsError(
                unit.source,
                nameLocation(unit, declaration.index),
                definition.fullName(),
                otherSource,
                otherLocation);
            isRejected = true;
        }

        if (isRejected)
        {
            m_module.removeOverload(definition.fullName(), functionType);
            m_module.setNodeType(declaration, Type::Undefined());
        }

        return isRejected;
    }

    bool TypeChecker::rejectInvalidMethodOverload(const CompilationUnit& unit, u32 methodIndex, TypeDefinition& typeDefinition)
    {
        const auto methodNode = NodeIndex{ unit.fileId, methodIndex };
        const auto methodType = typeOfNode(methodNode);
        const auto& definition = m_module.getFunctionDefinition(methodType);
        if (HasUndefinedParameter(definition))
        {
            return false;
        }

        for (const auto memberType : typeDefinition.tryGetMethodOverloadSet(definition.name())->overloads)
        {
            if (memberType == methodType)
            {
                return false;
            }

            const auto& memberDefinition = m_module.getFunctionDefinition(memberType);
            if (HasUndefinedParameter(memberDefinition)
                || IsStaticMethod(memberDefinition) != IsStaticMethod(definition)
                || !HaveSameParameterTypes(m_module, definition, memberDefinition))
            {
                continue;
            }

            const auto methodLayout = NodeLayout::methodDefinition(unit.nodeBuffer, methodIndex);
            m_diagnostics.addDuplicateMethodDeclarationError(
                unit.source,
                nameLocation(unit, methodLayout.methodName),
                definition.name(),
                typeDefinition.name(),
                methodNameLocation(memberDefinition));
            typeDefinition.removeMethod(definition.name(), methodType);
            m_module.setNodeType(methodNode, Type::Undefined());
            return true;
        }

        return false;
    }
}
