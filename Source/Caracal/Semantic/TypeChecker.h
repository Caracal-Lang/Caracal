#pragma once

#include <Caracal/API.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/IR/IREmitter.h>
#include <Caracal/Optimization/OperatorFolding.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/IR/ValueRef.h>
#include <Caracal/Semantic/BodyCheckContext.h>
#include <Caracal/Semantic/BuiltinTypeDescription.h>
#include <Caracal/Semantic/CompileTimeEvaluator.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Semantic/Parameter.h>
#include <Caracal/Semantic/Scope.h>
#include <Caracal/Semantic/SemanticContext.h>
#include <Caracal/Semantic/StaticIfBranches.h>
#include <Caracal/Semantic/TokenNameIds.h>
#include <Caracal/Semantic/TypeCheckState.h>
#include <Caracal/Semantic/TypeCheckerOptions.h>
#include <Caracal/Syntax/NodeBuffer.h>
#include <Caracal/Syntax/NodeIndex.h>

#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Caracal
{
    enum class ArgumentRank : u8
    {
        Variadic,
        WidenedToSigned64,
        WidenedToSigned32,
        WidenedToSigned16,
        WidenedSameSign64,
        WidenedSameSign32,
        WidenedSameSign16,
        Contextual,
        Exact
    };

    struct NestedTypeArgument
    {
        Type templateType{ Type::Undefined() };
        size_t fieldIndex = 0;
        Type specialization{ Type::Undefined() };
        size_t argumentIndex = 0;
        Type typeParameter{ Type::Undefined() };
    };

    struct TypeParameterPath
    {
        Type templateType{ Type::Undefined() };
        size_t parameterIndex = 0;
        std::vector<Type> specializations{};
        std::optional<NestedTypeArgument> nestedArgument{};
    };

    struct RankingCandidate
    {
        Type overload;
        std::vector<Type> typeArguments{};
        std::vector<Parameter> parameters{};
    };

    class CARACAL_API TypeChecker
    {
    public:
        TypeChecker(
            CompilationContext& compilationContext,
            bool isPreludePass,
            DiagnosticsBag& diagnostics,
            Module& irModule);

        CARACAL_DELETE_COPY_DELETE_MOVE(TypeChecker)

        [[nodiscard]] bool typeCheck();

    private:
        struct TypeVisit
        {
            Type type;
            const TypeVisit* parent;
        };

        struct ExpressionContext
        {
            std::optional<Type> contextualNumberType;
            bool negatedLiteral = false;
            bool wantsAddress = false;
            bool receiverPosition = false;
        };

        struct ArgumentContext
        {
            std::optional<Type> contextualNumberType;
            bool wantsAddress = false;
        };

        struct InferenceCallee
        {
            std::string name;
            std::string memberName;
            std::vector<Type> typeParameters;
            std::vector<Type> parameterTypes;
            std::string receiverText{};
        };

        enum class DefaultValueOwnerKind
        {
            Function,
            Constructor,
            Method,
        };

        struct DefaultValueOwner
        {
            NodeIndex declaration;
            DefaultValueOwnerKind kind;
        };

        enum class SignatureDeclarationKind
        {
            GenericType,
            Function,
            Type,
            Enum,
        };

        struct SignatureDeclaration
        {
            NodeIndex declaration;
            SignatureDeclarationKind kind;
        };

        struct PendingSpecialization
        {
            Type specialization;
            NodeIndex diagnosticLocationNode;
            std::optional<size_t> callerIndex;
            size_t depth;
        };

        struct CheckedValue
        {
            Type type;
            ValueRef value{};
            std::optional<FoldValue> folded{};
            bool signFolded = false;

            CheckedValue(Type checkedType)
                : type{ checkedType }
            {
            }
        };

        struct InitConstantRecord
        {
            SourceLocation location;
            SourceTextSharedPtr source;
        };

        struct SourcePosition
        {
            const SourceText* source = nullptr;
            i32 startIndex = -1;

            bool operator==(const SourcePosition&) const = default;
        };

        struct SourcePositionHash
        {
            [[nodiscard]] size_t operator()(const SourcePosition& position) const noexcept;
        };

        struct LexicalBinding
        {
            Type type;
            SourceTextSharedPtr source;
            std::optional<SourceLocation> location;
            VariableBindingKind kind = VariableBindingKind::LocalVariable;
            bool wasRead = false;
            bool referencesConstant = false;
            u32 scopeIndex = 0;
            std::optional<FoldValue> folded{};
        };

        struct ScopeFrame
        {
            u32 boundNamesStart = 0;
            ScopeKind kind = ScopeKind::Invalid;
        };

        struct CapturedArrayElement
        {
            u32 node;
            ValueRef value;
            std::optional<FoldValue> folded;
        };

        struct ConstructorDestination
        {
            NodeIndex call;
            ValueRef address;
            bool loadResult = false;
        };

        struct EnumNumbering
        {
            bool isFlag = false;
            i32 step = 1;
        };

        class TopLevelCheckScope
        {
        public:
            explicit TopLevelCheckScope(TypeChecker& typeChecker);
            ~TopLevelCheckScope() noexcept;
            TopLevelCheckScope(const TopLevelCheckScope&) = delete;
            TopLevelCheckScope& operator=(const TopLevelCheckScope&) = delete;

        private:
            TypeChecker& m_typeChecker;
            BodyCheckContext m_savedBodyContext;
            std::vector<Diagnostic> m_parkedDiagnostics;
            size_t m_diagnosticCount = 0;
        };

        class SuspendedEmissionScope
        {
        public:
            explicit SuspendedEmissionScope(TypeChecker& typeChecker) noexcept;
            ~SuspendedEmissionScope() noexcept;
            SuspendedEmissionScope(const SuspendedEmissionScope&) = delete;
            SuspendedEmissionScope& operator=(const SuspendedEmissionScope&) = delete;

            [[nodiscard]] bool addedError() const noexcept;
            [[nodiscard]] std::vector<Diagnostic> takeDiagnostics();

        private:
            TypeChecker& m_typeChecker;
            IREmitter::EmissionPosition m_emissionPosition;
            size_t m_diagnosticCount = 0;
            bool m_sawUnfoldedIntrinsicCall = false;
            bool m_leadingDotRootPending = false;
        };

        void collectDeclarations();
        void collectUnitDeclarations(CompilationUnit& unit);
        void collectStatementDeclarations(CompilationUnit& unit, std::span<const u32> statements);
        void evaluateStaticConditions();
        void addEvaluatorDeclarations(CompileTimeEvaluator& evaluator);
        void collectFunctionDeclaration(const CompilationUnit& unit, u32 index);
        void collectTestDeclaration(const CompilationUnit& unit, u32 index);
        void collectEnumDeclaration(const CompilationUnit& unit, u32 index);
        void collectTypeDeclaration(const CompilationUnit& unit, u32 index);
        void collectBuiltinTypeDeclaration(const CompilationUnit& unit, u32 index);
        void collectMethodDeclarations();
        void collectMethodAnnotationsBefore(const CompilationUnit& unit, u32 methodIndex, const TypeDefinition& typeDefinition, std::vector<u32>& annotations) const;
        [[nodiscard]] const std::vector<u32>& collectAddressTakenNameIds(const CompilationUnit& unit, u32 bodyIndex);
        [[nodiscard]] std::vector<u32> collectRootStatements(const NodeBuffer& buffer) const;
        [[nodiscard]] std::vector<Parameter> collectParameterNames(const CompilationUnit& unit, u32 parametersNode);

        [[nodiscard]] BuiltinTypeDescription extractPendingBuiltinTypeDescription(const CompilationUnit& unit) const;
        void reportDuplicateTypeDeclaration(const CompilationUnit& unit, u32 index, std::string_view name, Type existingType);
        void resolveWellKnownTypes();
        void checkUninitializedInitConstants();
        void typeCheckSignatures();
        void typeCheckEnumValues();
        void typeCheckSignatureDefaultValues();
        void reportInvalidOverloadSets();
        void removeInvalidOverloads(std::vector<NodeIndex>& declarations);
        [[nodiscard]] bool rejectInvalidOverload(NodeIndex declaration);
        [[nodiscard]] bool rejectInvalidMethodOverload(const CompilationUnit& unit, u32 methodIndex, TypeDefinition& typeDefinition);
        [[nodiscard]] Type resolveCallee(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet);
        [[nodiscard]] Type resolveMethodCallee(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet, bool isStaticCall);
        [[nodiscard]] Type resolveOverload(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet);
        [[nodiscard]] Type selectOverload(const CompilationUnit& unit, u32 callIndex, u32 nameExpressionIndex, const OverloadSet& overloadSet);
        [[nodiscard]] bool rankCandidate(const CompilationUnit& unit, u32 callIndex, const RankingCandidate& candidate, size_t argumentsStart, std::span<const Type> typesWithoutContext, std::vector<ArgumentRank>& ranks);
        [[nodiscard]] bool rankArgument(const CompilationUnit& unit, const RankingCandidate& candidate, size_t parameterIndex, u32 argumentValue, Type typeWithoutContext, ArgumentRank& rank);
        [[nodiscard]] bool acceptsVariadicArgument(const CompilationUnit& unit, u32 argumentValue, bool isExtern);
        [[nodiscard]] Type checkArgumentWithoutContext(const CompilationUnit& unit, u32 argumentValue, std::vector<Diagnostic>& argumentErrors);
        [[nodiscard]] Type checkArgumentWithoutEmission(const CompilationUnit& unit, u32 argumentValue, const ExpressionContext& context);
        [[nodiscard]] bool isUnresolvedOverloadCall(NodeIndex call) const noexcept;
        void typeCheckFunctionSignature(const CompilationUnit& unit, u32 index);
        void bindTypeParameters(const CompilationUnit& unit, u32 typeParametersNode, const std::vector<Type>& types);
        void addTypeParameterBindings(const CompilationUnit& unit, u32 typeParametersNode, const std::vector<Type>& types);
        [[nodiscard]] CheckedValue typeCheckGenericFunctionCall(const CompilationUnit& unit, u32 index, u32 typeArgumentsNode, const OverloadSet& overloadSet, const ExpressionContext& context);
        [[nodiscard]] Type resolveGenericCallee(const CompilationUnit& unit, u32 index, u32 typeArgumentsNode, const OverloadSet& overloadSet);
        [[nodiscard]] bool isConversionOfFloatLiteralToFloat(const CompilationUnit& unit, u32 callIndex, Type targetType) const;
        [[nodiscard]] Type inferMethodTemplateCallee(const CompilationUnit& unit, u32 callIndex, Type methodTemplate, u32 receiverIndex);
        [[nodiscard]] Type specializationOf(Type templateType, const std::vector<Type>& typeArguments);
        [[nodiscard]] Type tryGetInferredCallee(const CompilationUnit& unit, u32 callIndex, Type templateType) const noexcept;
        void addPendingSpecialization(Type specialization, NodeIndex diagnosticLocationNode);
        void typeCheckPendingSpecializations();
        void checkPendingSpecialization(size_t pendingIndex, bool runsBeforeMain);
        void requireSpecializationBody(Type specialization);
        [[nodiscard]] Type typeCheckGenericTypeName(const CompilationUnit& unit, u32 index, Type templateType);
        void reportTemplateFieldsThatContainTheirType(Type templateType, const std::vector<Parameter>& constructorParameters, const std::unordered_set<i32>& checkedTemplates);
        [[nodiscard]] bool templateFieldsReach(Type fromTemplate, Type targetTemplate, const std::unordered_set<i32>& checkedTemplates, std::unordered_set<i32>& visitedTemplates);
        void reportTemplateFieldsThatNest(Type templateType, const std::unordered_set<i32>& checkedTemplates);
        [[nodiscard]] std::optional<TypeParameterPath> tryFindNestingCycle(const TypeParameterPath& path, Type targetTemplate, size_t targetParameter, const std::unordered_set<i32>& checkedTemplates, std::set<std::tuple<i32, size_t, bool>>& visitedPaths);
        void reportTypeArgumentsNest(Type templateType, size_t fieldIndex, const TypeParameterPath& cycle);
        void typeCheckTypeSpecializationConstructor(Type constructorType);
        void typeCheckTypeSpecializationMethod(Type methodType);
        [[nodiscard]] NodeIndex beginTypeSpecializationCheck(Type specialization);
        void typeCheckFunctionSpecialization(Type specialization);
        void bindFieldsOf(const CompilationUnit& unit, Type type);
        void resetSpecializationNodeTypes(const CompilationUnit& unit, u32 body);
        void addSpecializationCallLabels(size_t diagnosticCount, size_t pendingIndex);
        void reportInvalidTypeParameters(const CompilationUnit& unit, u32 typeParametersNode);
        void reportMethodTypeParametersThatHideTypeParameters(const CompilationUnit& unit, u32 methodTypeParametersNode, Type templateType);
        [[nodiscard]] CheckedValue typeCheckInferredGenericFunctionCall(const CompilationUnit& unit, u32 index, Type templateType, const ExpressionContext& context);
        [[nodiscard]] bool typeCheckArgumentsForInference(const CompilationUnit& unit, u32 callIndex, std::vector<u32>& argumentValues, std::vector<Type>& argumentTypes);
        [[nodiscard]] InferenceCallee functionInferenceCallee(Type templateType);
        [[nodiscard]] std::vector<Type> inferTypeArguments(const CompilationUnit& unit, u32 callIndex, const InferenceCallee& callee, std::span<const u32> argumentValues, std::span<const Type> argumentTypes, bool reportsErrors);
        [[nodiscard]] bool isStaticCallOfGenericType(const CompilationUnit& unit, u32 receiver, u32 member) const;
        [[nodiscard]] Type typeCheckInferredStaticCallReceiver(const CompilationUnit& unit, u32 index, u32 receiver, u32 call);
        [[nodiscard]] const OperatorSignature* tryRegisterSpecializationOperatorMethod(Type type, BinaryOperatorKind operation);
        [[nodiscard]] RankingCandidate candidateForRanking(const CompilationUnit& unit, u32 callIndex, Type candidate, size_t argumentsStart, std::span<const Type> typesWithoutContext);
        [[nodiscard]] Type calleeOfSelectedCandidate(const RankingCandidate& selected);
        [[nodiscard]] Type methodOfTypeSpecialization(Type templateMethod, const std::vector<Type>& typeArguments);
        [[nodiscard]] Type specializedMethodOf(Type typeSpecialization, Type templateMethod, const std::vector<Type>& methodTypeArguments);
        void reportGenericParameterDefaultValues(const CompilationUnit& unit, const std::vector<Parameter>& parameters, const std::vector<u32>& parameterNodes);
        void typeCheckFunctionDefaultValues(const CompilationUnit& unit, u32 index);
        void typeCheckMethodDefaultValues(const CompilationUnit& unit, u32 methodIndex);
        void typeCheckConstructorDefaultValues(const CompilationUnit& unit, u32 typeIndex);
        void addDefaultValueOwner(const CompilationUnit& unit, u32 index, DefaultValueOwnerKind kind, std::span<const Parameter> parameters);
        void typeCheckTypeSignature(const CompilationUnit& unit, u32 index);
        void typeCheckMethodSignature(const CompilationUnit& unit, u32 methodIndex, Type typeType);
        void validateStaticMethodTypeName(const CompilationUnit& unit, u32 methodIndex, TypeDefinition& typeDefinition);
        void typeCheckConstructorSignature(const CompilationUnit& unit, u32 typeIndex, Type typeType);
        [[nodiscard]] Type typeCheckTypeNameNode(const CompilationUnit& unit, u32 index);
        [[nodiscard]] Type typeCheckArrayTypeNameNode(const CompilationUnit& unit, u32 index);
        [[nodiscard]] std::vector<Parameter> typeCheckParametersNode(const CompilationUnit& unit, u32 index, bool checksDefaultValues = true);
        void typeCheckDefaultValue(const CompilationUnit& unit, u32 parameterIndex, Type parameterType, std::span<const Parameter> earlierParameters);
        void typeCheckDefaultValues(const CompilationUnit& unit, std::span<const u32> parameterNodes, std::span<const Parameter> parameters);
        [[nodiscard]] bool emitsTestsOf(const CompilationUnit& unit) const noexcept;
        void typeCheckSourceTextDefault(const CompilationUnit& unit, u32 defaultIndex, std::span<const Parameter> earlierParameters);
        [[nodiscard]] std::vector<Type> typeCheckReturnTypesNode(const CompilationUnit& unit, u32 index);
        [[nodiscard]] i32 convertToI32(const CompilationUnit& unit, u32 numberLiteralIndex);
        void pushScope(ScopeKind kind);
        void popScope(bool emitUnusedWarnings = false);
        [[nodiscard]] ScopeKind currentScopeKind() const noexcept;
        [[nodiscard]] bool currentScopeIsGlobal() const noexcept;
        void emitUnusedVariableWarnings(const ScopeFrame& frame);
        [[nodiscard]] u32 internName(std::string_view lexeme);
        void internUnitIdentifiers(const CompilationUnit& unit);

        [[nodiscard]] u32 nameIdOf(const CompilationUnit& unit, u32 index) const noexcept
        {
            return m_tokenNameIds.nameIdOf(unit, index);
        }

        void addVariableBinding(u32 nameId, Type type, std::optional<SourceLocation> location, const SourceTextSharedPtr& source, VariableBindingKind kind, bool referencesConstant = false);

        [[nodiscard]] const LexicalBinding* tryGetBinding(u32 nameId) const noexcept
        {
            if (nameId < m_bindingsByName.size() && !m_bindingsByName[nameId].empty() && m_bindingsByName[nameId].back().scopeIndex >= m_bodyContext.firstScopeIndex)
            {
                return &m_bindingsByName[nameId].back();
            }
            if (nameId < m_globalBindingIndexByNameId.size() && m_globalBindingIndexByNameId[nameId] != NoGlobalBinding)
            {
                return &m_globalBindings[m_globalBindingIndexByNameId[nameId]];
            }
            return nullptr;
        }

        [[nodiscard]] bool isTypeNameExpression(const CompilationUnit& unit, u32 expression) const noexcept;
        [[nodiscard]] const LexicalBinding* tryGetConflictingBinding(u32 nameId) const noexcept;
        [[nodiscard]] ValueRef addressOfName(const CompilationUnit& unit, u32 nameNode);
        [[nodiscard]] bool nameIsInitConstant(const CompilationUnit& unit, u32 nameNode) const;

        [[nodiscard]] LexicalBinding* tryGetBindingMutable(u32 nameId) noexcept
        {
            if (nameId < m_bindingsByName.size() && !m_bindingsByName[nameId].empty() && m_bindingsByName[nameId].back().scopeIndex >= m_bodyContext.firstScopeIndex)
            {
                return &m_bindingsByName[nameId].back();
            }
            if (nameId < m_globalBindingIndexByNameId.size() && m_globalBindingIndexByNameId[nameId] != NoGlobalBinding)
            {
                return &m_globalBindings[m_globalBindingIndexByNameId[nameId]];
            }
            return nullptr;
        }

        void typeCheckGlobalConstants();
        void requireGlobalConstant(u32 index);
        [[nodiscard]] bool requireGlobalConstantForName(const CompilationUnit& unit, u32 nameNode);
        void reportDependencyCycle(const CompilationUnit& unit, const SourceLocation& location, NodeIndex declaration);
        void typeCheckTypeFieldDefinitions();
        void requireFields(Type type, bool runsBeforeMain);
        [[nodiscard]] bool requireFieldsForAccess(const CompilationUnit& unit, u32 memberAccess, Type type);
        void requireCalleeBeforeMain(Type functionType);
        void typeCheckFieldsOfType(const CompilationUnit& unit, u32 index, Type typeType);
        void typeCheckGenericTypeSignature(NodeIndex declaration);
        void typeCheckGenericTypeMembers();
        void typeCheckTemplateFields(NodeIndex declaration, Type templateType);
        void typeCheckTemplateConstructorParameters(const CompilationUnit& unit, u32 parametersNode, const std::vector<Parameter>& parameters);
        void reportTypesThatContainThemselves();
        void reportFieldsThatContainTheirType(const TypeDefinition& definition, const TypeVisit* parent, std::unordered_set<i32>& finishedTypes);
        void typeCheckFunctionDefinitions();
        void requireFunctionBody(u32 index, bool runsBeforeMain);
        void requireGenericFunctionDeclaration(Type templateType, bool runsBeforeMain);
        void typeCheckGenericFunctionDeclaration(NodeIndex declaration);
        void typeCheckMethodTemplateDeclarations();
        void requireMethodTemplateDeclaration(Type templateMethod, bool runsBeforeMain);
        [[nodiscard]] Type checkOnlySpecializationOf(Type templateType);
        void typeCheckMethodDeclaration(Type templateMethod, Type method);
        void requireFieldInitializerDeclarations(Type templateType, bool runsBeforeMain);
        [[nodiscard]] bool hasErrorSince(size_t diagnosticCount) const;
        void checkArgumentsOfUnresolvedCall(const CompilationUnit& unit, u32 callIndex);
        void checkTypedArgumentsOfUnresolvedCall(const CompilationUnit& unit, u32 callIndex, std::span<const Type> argumentTypes);
        void typeCheckTestDefinitions();
        void typeCheckTestsStub();
        void copyTestsStubParameters();
        void typeCheckTypeMethodDefinitions();
        void requireMethodBody(Type methodType, bool runsBeforeMain);
        void typeCheckStatement(const CompilationUnit& unit, u32 index);
        void typeCheckStatementNode(const CompilationUnit& unit, u32 index);
        void recordLoweringFailure(const CompilationUnit& unit, u32 index, bool failedBefore);
        void reportLoweringFailure();
        void reportInternalError(const CompilationUnit& unit, u32 index, const std::string& problem);
        void typeCheckConstantDeclaration(const CompilationUnit& unit, u32 index);
        void typeCheckInitConstantDeclaration(const CompilationUnit& unit, u32 index);
        void typeCheckVariableDeclaration(const CompilationUnit& unit, u32 index);
        void typeCheckExpressionStatement(const CompilationUnit& unit, u32 index);
        void typeCheckAssignmentStatement(const CompilationUnit& unit, u32 index);
        void typeCheckFunctionDefinitionStatement(const CompilationUnit& unit, u32 index);
        void typeCheckFunctionBody(const CompilationUnit& unit, u32 index, Type functionType);
        void bindParameters(const CompilationUnit& unit, u32 parametersNode, const FunctionDefinition& functionDefinition, bool emitBody);
        void typeCheckTestDefinitionStatement(const CompilationUnit& unit, u32 index);
        void emitTestsStubBody();
        void typeCheckEnumSignature(const CompilationUnit& unit, u32 index);
        void requireEnumValues(u32 index);
        [[nodiscard]] bool requireEnumValuesForAccess(const CompilationUnit& unit, u32 memberAccess, Type enumType);
        void typeCheckEnumFieldValues(const CompilationUnit& unit, u32 index, EnumNumbering numbering);
        void typeCheckTypeFieldDeclaration(const CompilationUnit& unit, u32 index, Type typeType, i32 fieldIndex);
        void emitTypeFieldInitializer(const CompilationUnit& unit, u32 index, Type typeType, i32 fieldIndex, Type fieldType, const CheckedValue& checkedFieldRight);
        void typeCheckTemplateFieldDeclaration(const CompilationUnit& unit, u32 index, Type templateType, i32 fieldIndex);
        [[nodiscard]] bool keepErrorsThatDoNotDependOnTypeParameters(const CompilationUnit& unit, u32 expression, size_t diagnosticCount);
        void markVariableBindingsReadBy(const CompilationUnit& unit, u32 expression);
        void reportFieldTypeDependsOnTypeParameter(const CompilationUnit& unit, u32 index, size_t diagnosticCount);
        void typeCheckSpecializationFieldDeclaration(const CompilationUnit& unit, u32 index, Type specialization, i32 fieldIndex);
        void typeCheckMethodBody(const CompilationUnit& unit, u32 index, FunctionDefinition& methodDefinition);
        void typeCheckTemplateMethodSignature(const CompilationUnit& unit, u32 methodIndex, Type templateType);
        void typeCheckIfStatement(const CompilationUnit& unit, u32 index);
        void typeCheckTrailingIfStatement(const CompilationUnit& unit, u32 index);
        void typeCheckWhileStatement(const CompilationUnit& unit, u32 index);
        void typeCheckReturnStatement(const CompilationUnit& unit, u32 index);
        void typeCheckBlockNode(const CompilationUnit& unit, u32 index);
        void typeCheckStatementInNewScope(const CompilationUnit& unit, u32 index);
        [[nodiscard]] bool receiverChainIsConstant(const CompilationUnit& unit, u32 expressionIndex, std::string& rootName, bool& referencesConstant);

        [[nodiscard]] CheckedValue typeCheckExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckGroupingExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckUnaryExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckBinaryExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckOperatorChain(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckBinaryOperator(const CompilationUnit& unit, u32 index, CheckedValue checkedLeft, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckRightOperand(const CompilationUnit& unit, u32 index, CheckedValue& checkedLeft, const ExpressionContext& context);
        void widenSmallerOperand(CheckedValue& left, CheckedValue& right);
        void widenOperand(CheckedValue& operand, Type targetType, const BuiltinTypeDescription& targetDescription);
        [[nodiscard]] ExpressionContext contextForLiteralOperand(Type otherOperandType, const ExpressionContext& context) const;
        [[nodiscard]] CheckedValue typeCheckNameExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckFunctionCallExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckResolvedFunctionCall(const CompilationUnit& unit, u32 index, Type functionType, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckMemberAccessExpression(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckConversionCall(const CompilationUnit& unit, u32 index, Type conversionTemplate, const ExpressionContext& context);
        [[nodiscard]] bool checkConversionSource(const CompilationUnit& unit, u32 callIndex, Type conversion);
        [[nodiscard]] CheckedValue finishResolvedMethodCall(const CompilationUnit& unit, u32 index, u32 callIndex, u32 nameExpressionIndex, Type methodType, const ExpressionContext& context, std::optional<ValueRef> implicitArgument = std::nullopt);
        [[nodiscard]] bool typeCheckCallArguments(const CompilationUnit& unit, u32 callIndex, Type functionType, const ExpressionContext& context, ValueRef& emittedCallValue, std::optional<FoldValue>& emittedCallFold, std::optional<ValueRef> implicitArgument = std::nullopt);

        [[nodiscard]] u32 constructorCallReceiver(const CompilationUnit& unit, u32 strippedIndex) const;
        [[nodiscard]] bool isGenericTypeConstructorCall(const CompilationUnit& unit, u32 strippedIndex) const;
        [[nodiscard]] Type tryResolveConstructedType(const CompilationUnit& unit, u32 strippedIndex);
        void pushConstructorDestination(const CompilationUnit& unit, u32 constructorExpression, ValueRef address, bool loadResult);
        [[nodiscard]] ValueRef memberReceiverAddress(const CompilationUnit& unit, u32 leftIndex);
        [[nodiscard]] ValueRef arrayReceiverAddress(const CompilationUnit& unit, u32 leftIndex, const CheckedValue& checkedLeft, Type receiverType);
        [[nodiscard]] ValueRef addressOfExpression(const CompilationUnit& unit, u32 index);
        [[nodiscard]] Type resolveAggregateInitializerType(const CompilationUnit& unit, Type declaredType, u32 strippedInitializer, Type constructedType, bool& initializerWantsAddress);
        void emitLocalBinding(const CompilationUnit& unit, u32 nameId, std::string_view name, Type bindingType, Type rightType, u32 strippedRight, const CheckedValue& checkedRight, bool referencesConstant, ValueRef aggregateDestination, bool constructorFilled);
        [[nodiscard]] bool memberLeftYieldsAddress(const CompilationUnit& unit, u32 leftIndex);
        [[nodiscard]] bool isArrayAtCall(const CompilationUnit& unit, u32 callIndex) const;
        [[nodiscard]] bool initializerNeedsGlobalInit(const CompilationUnit& unit, u32 index);
        [[nodiscard]] bool returnedNameNeedsCopy(const CompilationUnit& unit, u32 index, Type type) const;
        [[nodiscard]] bool expressionIsAddressable(const CompilationUnit& unit, u32 index) const;
        [[nodiscard]] bool typeHasDynamicArrayField(Type type, const TypeVisit* parent = nullptr) const;
        void emitDynamicArrayFieldCopies(ValueRef address, Type type, const TypeVisit* parent = nullptr);
        [[nodiscard]] ValueRef emitCopyOfValue(ValueRef value, Type type);
        [[nodiscard]] ValueRef copyValueIfNeeded(const CompilationUnit& unit, u32 index, ValueRef value, Type type);
        [[nodiscard]] bool assignmentTargetGoesThroughCall(const CompilationUnit& unit, u32 targetIndex) const;
        [[nodiscard]] ValueRef emitAssignmentTargetAddress(const CompilationUnit& unit, u32 targetIndex);
        void reportWriteToConstantReceiver(const CompilationUnit& unit, u32 receiverIndex, u32 targetIndex);
        [[nodiscard]] bool tryRecordExpressionEnumFieldConstant(const CompilationUnit& unit, Type enumType, std::string_view fieldName, u32 expressionIndex, const CheckedValue& checkedFieldValue);
        [[nodiscard]] bool canBeEnumBaseType(Type type) const noexcept;
        [[nodiscard]] std::string escapedStringContent(const CompilationUnit& unit, u32 literalIndex);
        void reportBinaryFoldFailure(const CompilationUnit& unit, FoldResultKind kind, Type operandType, u32 index, u32 rightIndex);
        void reportUnaryFoldFailure(const CompilationUnit& unit, FoldResultKind kind, Type operandType, u32 index);
        void emitCapturedArrayLiteral(const CompilationUnit& unit, u32 literalIndex, ValueRef destination, Type arrayType);
        [[nodiscard]] ValueRef emitArrayLiteralToTempSlot(const CompilationUnit& unit, u32 literalIndex, Type arrayType);
        [[nodiscard]] ValueRef materializeExpressionValue(const CompilationUnit& unit, u32 valueIndex, const CheckedValue& checkedValue);
        [[nodiscard]] std::optional<ConstantValue> tryBuildAggregateConstant(const CompilationUnit& unit, u32 literalIndex);
        [[nodiscard]] CheckedValue typeCheckNumberLiteral(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] CheckedValue typeCheckArrayLiteral(const CompilationUnit& unit, u32 index, const ExpressionContext& context);
        [[nodiscard]] Type coerceConditionType(Type conditionType, const CompilationUnit& unit, u32 conditionIndex);
        [[nodiscard]] bool isAssignableTo(Type sourceType, Type targetType) const noexcept;
        [[nodiscard]] std::optional<Type> contextualTypeForExpectedType(Type expectedType) const noexcept;
        [[nodiscard]] ArgumentContext argumentContextFor(const CompilationUnit& unit, const Parameter& parameter, u32 argumentValue) const noexcept;
        [[nodiscard]] bool tryAddArrayLengthMismatchError(const CompilationUnit& unit, const SourceLocation& location, Type expectedType, Type actualType);
        [[nodiscard]] bool areComparableTypes(Type leftType, Type rightType);

        [[nodiscard]] bool validateAnnotation(const CompilationUnit& unit, u32 annotationIndex, TokenKind targetKind, std::optional<i32>* i32ArgumentValue = nullptr, std::optional<std::string>* stringArgumentValue = nullptr, bool* requiredValue = nullptr);
        [[nodiscard]] bool validateBuiltinAnnotationArguments(const CompilationUnit& unit, u32 annotationIndex);
        [[nodiscard]] bool validateNamedAnnotationArguments(const CompilationUnit& unit, u32 annotationIndex, std::string_view namedStringArgument, std::optional<std::string>* stringArgumentValue, bool* requiredValue = nullptr);
        [[nodiscard]] bool validateCallableAnnotations(const CompilationUnit& unit, const std::vector<u32>& annotations, std::optional<std::string>& symbolName, bool& isRequired);
        void validateEnumAnnotation(const CompilationUnit& unit, u32 enumIndex, const std::vector<u32>& annotations, bool& isFlag, std::optional<i32>& stepValue);
        void validateTypeAnnotation(const CompilationUnit& unit, u32 typeIndex, const std::vector<u32>& annotations);

        [[nodiscard]] Token tokenAt(u16 fileId, u32 tokenIndex) const noexcept;
        [[nodiscard]] std::string_view nameOf(const CompilationUnit& unit, u32 index) const noexcept;
        [[nodiscard]] const SourceLocation& nameLocation(const CompilationUnit& unit, u32 index) const noexcept;
        [[nodiscard]] SourceLine tokenLine(const CompilationUnit& unit, u32 tokenIndex) const;
        [[nodiscard]] SourceLine nameLine(const CompilationUnit& unit, u32 index) const;
        [[nodiscard]] SourceLine statementLine(const CompilationUnit& unit, u32 index) const;
        [[nodiscard]] SourceLine closingBraceLine(const CompilationUnit& unit, u32 blockIndex) const;
        [[nodiscard]] SourceLocation annotationLocation(const CompilationUnit& unit, u32 index) const noexcept;
        void locateDefinitionName(NodeIndex definitionNode, SourceTextSharedPtr& source, std::optional<SourceLocation>& location) const noexcept;
        [[nodiscard]] std::optional<SourceLocation> methodNameLocation(const FunctionDefinition& methodDefinition) const noexcept;
        [[nodiscard]] bool pendingAnnotationsContain(const CompilationUnit& unit, std::string_view name) const noexcept;

        Type recordType(const CompilationUnit& unit, u32 index, Type type) noexcept
        {
            const auto offset = index - m_bodyContext.specializationNodeTypes.firstIndex;
            if (unit.fileId == m_bodyContext.specializationNodeTypes.fileId && offset < m_bodyContext.specializationNodeTypes.types.size())
            {
                m_bodyContext.specializationNodeTypes.types[offset] = type;
                return type;
            }

            m_module.setNodeType(NodeIndex{ unit.fileId, index }, type);
            return type;
        }

        [[nodiscard]] Type typeOfNode(NodeIndex node) const noexcept
        {
            const auto offset = node.index - m_bodyContext.specializationNodeTypes.firstIndex;
            if (node.fileId == m_bodyContext.specializationNodeTypes.fileId && offset < m_bodyContext.specializationNodeTypes.types.size())
            {
                return m_bodyContext.specializationNodeTypes.types[offset];
            }

            return m_module.typeOfNode(node);
        }

        [[nodiscard]] CompilationUnit& unitFor(NodeIndex index) const noexcept;
        [[nodiscard]] ValueRef emitDefaultArgumentExpression(NodeIndex defaultNode, Type parameterType);
        [[nodiscard]] ValueRef emitSourceTextDefault(const CompilationUnit& unit, size_t parameterIndex, const std::vector<Parameter>& parameters, size_t orderedStart, size_t parameterOffset);
        [[nodiscard]] ValueRef emitSourceLocationDefault(const CompilationUnit& unit, u32 callIndex);
        [[nodiscard]] ValueRef materializeValue(const CheckedValue& checked);
        [[nodiscard]] ValueRef dynamicArraySourceAddress(const CompilationUnit& unit, u32 nameNode, Type arrayType);

        CompilationContext& m_compilationContext;
        bool m_isPreludePass;
        SemanticContext& m_module;
        IREmitter m_emitter;
        const TypeCheckerOptions& m_options;
        DiagnosticsBag& m_diagnostics;

        std::vector<CompilationUnit*> m_units;
        std::vector<NodeIndex> m_globalConstantDeclarations;
        std::unordered_map<u32, u32> m_globalConstantIndexByNameId;
        std::vector<TypeCheckState> m_globalConstantStates;
        std::vector<NodeIndex> m_demandChain;
        std::vector<Diagnostic> m_demandedDiagnostics;
        std::vector<NodeIndex> m_functionDeclarations;
        std::vector<TypeCheckState> m_functionBodyStates;
        std::unordered_map<i32, u32> m_functionDeclarationIndexById;
        std::vector<NodeIndex> m_genericFunctionDeclarations;
        std::vector<NodeIndex> m_testDeclarations;
        NodeIndex m_testsStubDeclaration{};
        std::optional<NodeIndex> m_firstLoweringFailure;
        std::vector<NodeIndex> m_typeDeclarations;
        std::vector<NodeIndex> m_genericTypeDeclarations;
        std::vector<NodeIndex> m_enumDeclarations;
        std::unordered_map<u32, u32> m_enumIndexByTypeId;
        std::vector<TypeCheckState> m_enumValueStates;
        std::vector<EnumNumbering> m_enumNumberings;
        std::vector<DefaultValueOwner> m_defaultValueOwners;
        std::vector<SignatureDeclaration> m_signatureDeclarations;
        std::vector<PendingSpecialization> m_pendingSpecializations;
        std::unordered_map<i32, size_t> m_pendingSpecializationIndexById;
        std::unordered_map<i32, Type> m_checkOnlySpecializationByTemplateId;
        std::unordered_set<size_t> m_tooDeepChainStarts;
        std::unordered_set<SourcePosition, SourcePositionHash> m_reportedUnusedVariables;
        StaticIfBranches m_staticIfBranches;

        std::vector<u32> m_pendingAnnotations;
        std::vector<u32> m_childrenScratch;
        std::vector<u32> m_childrenStack;
        std::vector<u32> m_annotationScratch;
        std::vector<u32> m_callArgumentStack;
        std::vector<u32> m_orderedSlotStack;
        std::unordered_set<i32> m_genericFunctionsWithDeclarationErrors;
        std::unordered_set<i32> m_genericTypesWithFieldDeclarationErrors;
        std::unordered_set<i32> m_typesInFieldCycle;
        std::unordered_set<i32> m_checkedTemplates;
        std::vector<ValueRef> m_callArgumentValues;
        std::vector<u32> m_operatorChain;
        std::vector<u32> m_addressTakenScratch;

        Type m_defaultIntegerType = Type::Undefined();
        Type m_defaultFloatingType = Type::Undefined();
        Type m_defaultEnumBaseType = Type::Undefined();

        static constexpr u32 InvalidNameId = 0xFFFFFFFF;
        static constexpr u32 NoGlobalBinding = 0xFFFFFFFF;
        u32 m_thisNameId = 0;

        std::unordered_map<std::string_view, u32, TransparentStringHash, std::equal_to<>> m_nameIds;
        std::vector<std::string_view> m_nameLexemes;
        TokenNameIds m_tokenNameIds;
        std::vector<std::vector<LexicalBinding>> m_bindingsByName;
        std::vector<u32> m_globalBindingIndexByNameId;
        std::deque<LexicalBinding> m_globalBindings;
        std::vector<ConstructorDestination> m_constructorDestinations;
        std::unordered_map<u64, std::vector<CapturedArrayElement>> m_arrayLiteralElements;
        std::vector<u32> m_boundNames;
        std::vector<ScopeFrame> m_scopeFrames;
        BodyCheckContext m_bodyContext;
        std::unordered_map<std::string, InitConstantRecord> m_initConstants;
        std::unordered_map<std::string, SourceLocation> m_initConstantAssignments;
    };
}
