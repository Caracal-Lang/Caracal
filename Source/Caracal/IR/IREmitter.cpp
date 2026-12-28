#include <Caracal/IR/IREmitter.h>

#include <Caracal/Constants.h>
#include <Caracal/Profiling.h>
#include <Caracal/IR/ConstantPool.h>
#include <Caracal/IR/ConstructedGlobalDeclaration.h>
#include <Caracal/IR/GlobalConstantDeclaration.h>
#include <Caracal/IR/GlobalReferenceDeclaration.h>
#include <Caracal/ScopedValue.h>

#include <algorithm>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace Caracal
{
    // add(x: i32, y: i32) becomes add$i32,i32
    [[nodiscard]] static std::string SignatureName(const SemanticContext& semanticContext, const FunctionDefinition& definition)
    {
        auto signatureName = definition.fullName() + "$";
        const auto& parameters = definition.parameters();
        for (size_t index = 0; index < parameters.size(); ++index)
        {
            if (index > 0)
            {
                signatureName += ",";
            }

            auto parameterType = parameters[index].type();
            if (semanticContext.isImmutableSlice(parameterType))
            {
                parameterType = semanticContext.tryGetMutableSliceType(parameterType);
            }
            if (parameterType.isReference())
            {
                signatureName += "ref.";
            }
            signatureName += semanticContext.getNameByType(parameterType);
        }

        return signatureName;
    }

    static void RegisterSpecialization(Module& module, const SemanticContext& semanticContext, const TypeDefinition& definition)
    {
        if (!definition.isSpecialization())
        {
            return;
        }

        const auto& genericData = semanticContext.genericTypeData(definition);
        const auto& templateDefinition = semanticContext.getTypeDefinition(genericData.templateType);
        module.registerSpecialization(definition.type(), templateDefinition.name(), genericData.typeArguments);
    }

    static TypeDeclaration MakeTypeDeclaration(const TypeDefinition& definition)
    {
        TypeDeclaration typeDeclaration{ definition.name(), definition.type() };
        for (const auto& fieldDefinition : definition.fields())
        {
            typeDeclaration.addField(fieldDefinition.name(), fieldDefinition.type(), fieldDefinition.isConstant());
        }

        std::vector<TypeDeclaration::Method> methods;
        methods.reserve(definition.methods().size());
        for (const auto& [methodName, overloadSet] : definition.methods())
        {
            for (const auto methodType : overloadSet.overloads)
            {
                methods.push_back(TypeDeclaration::Method{ methodName, methodType.id() });
            }
        }

        std::ranges::sort(methods, {}, &TypeDeclaration::Method::functionId);
        for (auto& method : methods)
        {
            typeDeclaration.addMethod(std::move(method.name), method.functionId);
        }

        return typeDeclaration;
    }

    ConstantValue IREmitter::constantFromFold(const FoldValue& value) noexcept
    {
        return std::visit(
            [](const auto& payload)
            {
                return ConstantValue::FromLiteralData(ConstantValue::LiteralData{ payload });
            },
            value);
    }

    IREmitter::IREmitter(SemanticContext& semanticContext, Module& module)
        : m_semanticContext{ semanticContext }
        , m_module{ module }
    {
        const auto& preludePool = semanticContext.preludeFunctionPool();
        m_module.constants() = preludePool.constants();
        for (const auto& name : preludePool.names())
        {
            static_cast<void>(m_module.internName(name));
        }
    }

    bool IREmitter::canEmit() const noexcept
    {
        return m_functionState.currentBuilder != nullptr
            && m_functionState.currentBlockIndex != NoBlockIndex
            && !m_functionState.currentBuilder->hasTerminator(m_functionState.currentBlockIndex);
    }

    void IREmitter::recordEmissionFailure() noexcept
    {
        if (canEmit())
        {
            m_emissionFailed = true;
        }
    }

    bool IREmitter::canEmitWith(std::initializer_list<ValueRef> operands)
    {
        if (!canEmit())
        {
            return false;
        }

        for (const auto operand : operands)
        {
            if (operand.id() < 0)
            {
                m_emissionFailed = true;
                return false;
            }
        }

        return true;
    }

    TemporaryId IREmitter::nextTemporaryId() noexcept
    {
        return m_functionState.nextTemporaryId++;
    }

    ValueRef IREmitter::appendValueInstruction(const Instruction& instruction)
    {
        m_functionState.currentBuilder->appendInstruction(m_functionState.currentBlockIndex, instruction);
        return ValueRef{ instruction.resultId };
    }

    void IREmitter::appendInstruction(const Instruction& instruction)
    {
        m_functionState.currentBuilder->appendInstruction(m_functionState.currentBlockIndex, instruction);
    }

    ValueRef IREmitter::appendBinaryInstruction(InstructionKind kind, ValueRef left, ValueRef right, Type type)
    {
        return appendValueInstruction(Instruction::CreateBinary(kind, nextTemporaryId(), type, left.id(), right.id()));
    }

    ValueRef IREmitter::appendComparisonInstruction(InstructionKind kind, ValueRef left, ValueRef right, Type type, Type operandType)
    {
        return appendValueInstruction(Instruction::CreateComparison(kind, nextTemporaryId(), type, left.id(), right.id(), operandType));
    }

    ValueRef IREmitter::appendUnaryInstruction(InstructionKind kind, ValueRef operand, Type type)
    {
        return appendValueInstruction(Instruction::CreateUnary(kind, nextTemporaryId(), type, operand.id()));
    }

    void IREmitter::appendStoreInstruction(ValueRef value, ValueRef address, Type type)
    {
        appendInstruction(Instruction::CreateStoreValue(type, value.id(), address.id()));
    }

    ValueRef IREmitter::appendCallInstruction(FunctionId functionId, std::span<const ValueRef> arguments, Type resultType)
    {
        m_operandBuffer.clear();
        for (const auto argument : arguments)
        {
            m_operandBuffer.push_back(argument.id());
        }
        const auto operandStart = m_functionState.currentBuilder->appendOperands(m_operandBuffer);

        const auto operandCount = static_cast<u32>(arguments.size());
        if (resultType == Type::Void())
        {
            return appendValueInstruction(Instruction::CreateCallVoid(functionId, operandStart, operandCount));
        }

        return appendValueInstruction(Instruction::CreateCall(nextTemporaryId(), resultType, functionId, operandStart, operandCount));
    }

    u32 IREmitter::appendPhiInstruction(u32 blockIndex, TemporaryId resultId, Type type, std::span<const PhiInput> inputs)
    {
        const auto instructionIndex = m_functionState.currentBuilder->appendInstruction(blockIndex, Instruction::CreatePhi(resultId, type));
        m_functionState.currentBuilder->setPhiInputs(instructionIndex, inputs);
        return instructionIndex;
    }

    u32 IREmitter::addBlock(BlockId id, BlockLabel label)
    {
        return m_functionState.currentBuilder->addBlock(id, label);
    }

    BlockId IREmitter::currentBlockId() const noexcept
    {
        return m_functionState.currentBuilder->blockId(m_functionState.currentBlockIndex);
    }

    bool IREmitter::currentBlockFallsThrough() const noexcept
    {
        return m_functionState.currentBlockIndex != NoBlockIndex && !m_functionState.currentBuilder->hasTerminator(m_functionState.currentBlockIndex);
    }

    void IREmitter::setJump(u32 blockIndex, BlockId targetBlockId)
    {
        m_functionState.currentBuilder->setTerminator(blockIndex, Instruction::CreateJump(targetBlockId));
    }

    void IREmitter::setBranch(u32 blockIndex, ValueRef condition, BlockId trueBlockId, BlockId falseBlockId)
    {
        m_functionState.currentBuilder->setTerminator(blockIndex, Instruction::CreateBranch(condition.id(), trueBlockId, falseBlockId));
    }

    // if both main and caracalMain exist, caracalMain becomes the C entry point and main is renamed
    // runs once before the first function is emitted, all definitions are known by then
    void IREmitter::computeEntryPointFlags()
    {
        if (m_entryPointFlagsComputed)
        {
            return;
        }
        m_entryPointFlagsComputed = true;
        m_completedFunctions.reserve(m_semanticContext.functionDefinitions().size());

        auto hasUserMain = false;
        auto hasEntryPoint = false;
        for (const auto& functionDefinition : m_semanticContext.functionDefinitions())
        {
            if (functionDefinition.functionType() != FunctionType::FreeFunction)
            {
                continue;
            }

            if (functionDefinition.fullName() == UserMainFunctionName)
            {
                hasUserMain = true;
            }
            else if (functionDefinition.fullName() == EntryPointFunctionName)
            {
                hasEntryPoint = true;
            }
        }
        m_emitEntryPoint = hasUserMain && hasEntryPoint;
    }

    void IREmitter::beginFunction(const FunctionDefinition& definition, SourceLine sourceLine, const std::vector<u32>& addressTakenLocals)
    {
        CARACAL_ZONE_NAMED("emit.beginFunction");
        computeEntryPointFlags();

        if (m_functionState.pendingFunction.has_value() || !m_globalInit.resumePoints.empty())
        {
            if (m_functionState.holdsGlobalInitCounters)
            {
                saveGlobalInitCounters();
            }

            // endFunction restores the state of the open function or of .global_init
            m_outerFunctionStates.push_back(std::exchange(m_functionState, FunctionEmissionState{}));
        }
        if (m_recordsSourceLines)
        {
            m_functionState.functionBuilder.recordSourceLinesFrom(&m_functionState.currentSourceLine);
        }

        m_functionState.addressTakenLocals.assign(addressTakenLocals.begin(), addressTakenLocals.end());
        m_functionState.locals.clear();
        m_functionState.nextTemporaryId = 0;
        m_functionState.nextLocalSlotId = 0;
        m_functionState.nextBlockId = 0;
        m_functionState.currentCalledPreludeFunctions.clear();
        m_functionState.currentCalledPreludeFunctionIds.clear();

        auto returnType = Type::Void();
        if (!definition.returnTypes().empty())
        {
            returnType = definition.returnTypes().front();
        }

        std::vector<IRParameter> parameters;
        for (const auto& parameter : definition.parameters())
        {
            parameters.emplace_back(parameter.name(), parameter.type());
        }

        m_functionState.pendingFunction.emplace(Function{ definition.type().id(), definition.fullName(), std::move(parameters), returnType });
        auto* function = &m_functionState.pendingFunction.value();
        function->setSourceLine(sourceLine);
        m_functionState.currentSourceLine = sourceLine;
        if (!definition.isExtern())
        {
            function->setSymbolName(SignatureName(m_semanticContext, definition));
        }
        
        // caracalMain is emitted as the C symbol main
        // without caracalMain the user's main is the C symbol main
        if (m_emitEntryPoint && definition.fullName() == EntryPointFunctionName)
        {
            function->setSymbolName(CRuntimeEntrySymbolName);
        }
        else if (!m_emitEntryPoint && definition.fullName() == UserMainFunctionName)
        {
            function->setSymbolName(CRuntimeEntrySymbolName);
        }

        const auto blockId = m_functionState.nextBlockId++;
        m_functionState.currentBuilder = &m_functionState.functionBuilder;
        m_functionState.currentBlockIndex = addBlock(blockId, BlockLabel::Entry);
        m_functionState.currentReturnType = returnType;
    }

    void IREmitter::endFunction(SourceLine closingBraceLine)
    {
        CARACAL_ZONE_NAMED("emit.endFunction");
        // breakpoints in void functions can stop at closing braces
        m_functionState.currentSourceLine = closingBraceLine;
        if (canEmit())
        {
            if (m_functionState.currentReturnType == Type::Void())
            {
                m_functionState.currentBuilder->setTerminator(m_functionState.currentBlockIndex, Instruction::CreateReturn());
            }
            else
            {
                m_functionState.currentBuilder->setTerminator(m_functionState.currentBlockIndex, Instruction::CreateUnreachable());
            }
        }

        if (m_functionState.pendingFunction.has_value())
        {
            m_functionState.pendingFunction->setTemporaryCount(m_functionState.nextTemporaryId);
            m_functionState.functionBuilder.finish(m_functionState.pendingFunction.value());
            if (m_isPreludePass)
            {
                m_semanticContext.preludeFunctionPool().add(PreludeFunctionBody{ std::move(m_functionState.pendingFunction.value()), std::move(m_functionState.currentCalledPreludeFunctions) });
                m_functionState.currentCalledPreludeFunctions.clear();
                m_functionState.currentCalledPreludeFunctionIds.clear();
            }
            else
            {
                m_completedFunctions.push_back(std::move(m_functionState.pendingFunction.value()));
            }
            m_functionState.pendingFunction.reset();
        }
        m_functionState.currentBuilder = nullptr;
        m_functionState.currentBlockIndex = NoBlockIndex;
        m_functionState.locals.clear();
        m_functionState.loopContexts.clear();
        m_functionState.addressTakenLocals.clear();
        if (!m_outerFunctionStates.empty())
        {
            m_functionState = std::move(m_outerFunctionStates.back());
            m_outerFunctionStates.pop_back();
            if (m_functionState.holdsGlobalInitCounters)
            {
                loadGlobalInitCounters();
            }
        }
    }

    ValueRef IREmitter::emitConstant(ConstantValue value, Type type)
    {
        CARACAL_ZONE_DETAIL("emit.constant");
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto result = nextTemporaryId();
        const auto* literal = value.tryGetLiteralData();
        if (literal == nullptr)
        {
            const auto constantIndex = m_module.constants().addConstant(std::move(value));
            return appendValueInstruction(Instruction::CreatePooledConstant(result, type, constantIndex));
        }

        if (const auto* text = std::get_if<std::string>(literal); text != nullptr)
        {
            const auto range = m_module.constants().addString(*text);
            return appendValueInstruction(Instruction::CreateStringConstant(result, type, range.offset, range.length));
        }

        return appendValueInstruction(Instruction::CreateScalarConstant(result, type, static_cast<u32>(literal->index()), scalarConstantBits(*literal)));
    }

    ValueRef IREmitter::emitFoldedConstant(const FoldValue& value, Type type)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        return appendValueInstruction(Instruction::CreateScalarConstant(nextTemporaryId(), type, static_cast<u32>(value.index()), scalarConstantBits(value)));
    }

    void IREmitter::emitReturn()
    {
        if (!canEmit())
        {
            return;
        }

        m_functionState.currentBuilder->setTerminator(m_functionState.currentBlockIndex, Instruction::CreateReturn());
    }

    void IREmitter::emitReturnValue(ValueRef value)
    {
        if (!canEmitWith({ value }))
        {
            return;
        }

        m_functionState.currentBuilder->setTerminator(m_functionState.currentBlockIndex, Instruction::CreateReturnValue(value.id()));
    }

    ValueRef IREmitter::emitLoad(ValueRef address, Type valueType)
    {
        if (!canEmitWith({ address }))
        {
            return ValueRef{};
        }

        return appendUnaryInstruction(InstructionKind::LoadValue, address, valueType);
    }

    u32 IREmitter::moduleNameIdOf(u32 checkerNameId, std::string_view name)
    {
        if (checkerNameId >= m_moduleNameIdByCheckerNameId.size())
        {
            m_moduleNameIdByCheckerNameId.resize(static_cast<size_t>(checkerNameId) + 1, NoModuleNameId);
        }

        auto& moduleNameId = m_moduleNameIdByCheckerNameId[checkerNameId];
        if (moduleNameId == NoModuleNameId)
        {
            moduleNameId = m_module.internName(name);
        }
        return moduleNameId;
    }

    ValueRef IREmitter::allocateLocalSlot(u32 moduleNameId, Type valueType, ValueRef initialValue, i32 variable)
    {
        CARACAL_ZONE_NAMED("emit.allocateLocalSlot");
        const auto localId = m_functionState.nextLocalSlotId++;
        m_functionState.currentBuilder->appendPrologueInstruction(m_functionState.currentBlockIndex, Instruction::CreateAllocateLocal(valueType, localId, moduleNameId, variable));
        const auto address = appendValueInstruction(Instruction::CreateAddressOf(nextTemporaryId(), valueType.toReference(), localId));

        if (initialValue.id() >= 0)
        {
            appendStoreInstruction(initialValue, address, valueType);
        }

        return address;
    }

    void IREmitter::emitParameter(u32 nameId, i32 position, const Parameter& parameter)
    {
        CARACAL_ZONE_NAMED("emit.emitParameter");
        if (!canEmit())
        {
            return;
        }

        const ScopedValue<SourceLine> sourceLineScope{ m_functionState.currentSourceLine, SourceLine{ m_functionState.currentSourceLine.fileId, SourceLine::NoDebugLocation } };
        const auto parameterType = parameter.type();
        const auto parameterId = appendValueInstruction(Instruction::CreateParameter(nextTemporaryId(), parameterType, position));

        const auto needsAddressStorage = parameterType.isReference()
            || parameterType.kind() == TypeKind::Type
            || parameterType.kind() == TypeKind::FixedArray
            || m_storesLocalsInSlots
            || std::binary_search(m_functionState.addressTakenLocals.begin(), m_functionState.addressTakenLocals.end(), nameId);
        if (!needsAddressStorage)
        {
            m_functionState.locals.set(nameId, LocalState{ parameterId, parameterType, LocalStorageKind::Value });
            return;
        }

        if (parameterType.isReference())
        {
            if (m_storesLocalsInSlots)
            {
                // only the debugger reads this slot
                static_cast<void>(allocateLocalSlot(moduleNameIdOf(nameId, parameter.name()), parameterType, parameterId, position + 1));
            }

            m_functionState.locals.set(nameId, LocalState{ parameterId, parameterType, LocalStorageKind::Address });
            return;
        }

        const auto address = allocateLocalSlot(moduleNameIdOf(nameId, parameter.name()), parameterType, parameterId, position + 1);
        m_functionState.locals.set(nameId, LocalState{ address, parameterType, LocalStorageKind::Address });
    }

    void IREmitter::emitLocalDeclaration(u32 nameId, std::string_view name, Type localType, ValueRef value)
    {
        CARACAL_ZONE_DETAIL("emit.localDeclaration");
        if (!canEmitWith({ value }))
        {
            return;
        }

        if (localType.isReference()
            || localType.kind() == TypeKind::FixedArray
            || localType.kind() == TypeKind::DynamicArray)
        {
            return;
        }

        if (localType.kind() == TypeKind::Type)
        {
            const auto address = allocateLocalSlot(moduleNameIdOf(nameId, name), localType, value, LocalVariableSlot);
            m_functionState.locals.set(nameId, LocalState{ address, localType, LocalStorageKind::Address });
            return;
        }

        if (m_storesLocalsInSlots || std::binary_search(m_functionState.addressTakenLocals.begin(), m_functionState.addressTakenLocals.end(), nameId))
        {
            const auto address = allocateLocalSlot(moduleNameIdOf(nameId, name), localType, value, LocalVariableSlot);
            m_functionState.locals.set(nameId, LocalState{ address, localType, LocalStorageKind::Address });
            return;
        }

        m_functionState.locals.set(nameId, LocalState{ value, localType, LocalStorageKind::Value });
    }

    void IREmitter::setPreludeMode(bool isPreludePass) noexcept
    {
        m_isPreludePass = isPreludePass;
    }

    void IREmitter::setNameLexemes(const std::vector<std::string_view>& lexemes) noexcept
    {
        m_nameLexemes = &lexemes;
    }

    std::string_view IREmitter::nameLexeme(u32 nameId) const noexcept
    {
        if (m_nameLexemes == nullptr || nameId >= m_nameLexemes->size())
        {
            return std::string_view{};
        }

        return (*m_nameLexemes)[nameId];
    }

    void IREmitter::emitRefLocalDeclaration(u32 nameId, std::string_view name, Type refType, ValueRef address)
    {
        if (!canEmitWith({ address }))
        {
            return;
        }

        if (m_storesLocalsInSlots)
        {
            // only the debugger reads this slot
            static_cast<void>(allocateLocalSlot(moduleNameIdOf(nameId, name), refType, address, LocalVariableSlot));
        }

        m_functionState.locals.set(nameId, LocalState{ address, refType, LocalStorageKind::Address });
    }

    void IREmitter::removeLocal(u32 nameId)
    {
        m_functionState.locals.remove(nameId);
    }

    ValueRef IREmitter::addressOfLocal(u32 nameId)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto* local = m_functionState.locals.tryGet(nameId);
        if (local == nullptr || local->storageKind != LocalStorageKind::Address)
        {
            return ValueRef{};
        }

        return local->value;
    }

    ValueRef IREmitter::allocateAggregateSlot(u32 nameId, std::string_view name, Type type)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto address = allocateLocalSlot(moduleNameIdOf(nameId, name), type, ValueRef{}, LocalVariableSlot);
        m_functionState.locals.set(nameId, LocalState{ address, type, LocalStorageKind::Address });
        return address;
    }

    ValueRef IREmitter::allocateTempAggregateSlot(std::string_view name, Type type)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        return allocateLocalSlot(m_module.internName(name), type, ValueRef{}, TemporarySlot);
    }

    ValueRef IREmitter::spillToTempSlot(ValueRef value, Type valueType)
    {
        if (!canEmitWith({ value }))
        {
            return ValueRef{};
        }

        return allocateLocalSlot(m_module.internName("temp"), valueType, value, TemporarySlot);
    }

    ValueRef IREmitter::emitFieldAddress(ValueRef objectAddress, Type objectType, i32 fieldIndex, Type fieldType)
    {
        if (!canEmitWith({ objectAddress }))
        {
            return ValueRef{};
        }

        return appendValueInstruction(Instruction::CreateFieldAddress(nextTemporaryId(), fieldType.toReference(), objectAddress.id(), fieldIndex, objectType));
    }

    ValueRef IREmitter::emitElementAddress(ValueRef baseAddress, Type arrayType, ValueRef index, Type elementType)
    {
        if (!canEmitWith({ baseAddress, index }))
        {
            return ValueRef{};
        }

        return appendValueInstruction(Instruction::CreateElementAddress(nextTemporaryId(), elementType, baseAddress.id(), index.id(), arrayType));
    }

    ValueRef IREmitter::elementBaseAddress(ValueRef receiverAddress, Type receiverType, Type elementType)
    {
        if (receiverType.kind() != TypeKind::Slice && receiverType.kind() != TypeKind::DynamicArray)
        {
            return receiverAddress;
        }

        const auto dataPointerAddress = emitFieldAddress(receiverAddress, receiverType, 0, elementType.toReference());
        return emitLoad(dataPointerAddress, elementType.toReference());
    }

    ValueRef IREmitter::emitElementAddressForReceiver(ValueRef receiverAddress, Type receiverType, ValueRef index)
    {
        if (!canEmitWith({ receiverAddress, index }))
        {
            return ValueRef{};
        }

        const auto elementType = m_semanticContext.getArrayElementType(receiverType);
        const auto baseAddress = elementBaseAddress(receiverAddress, receiverType, elementType);
        return emitElementAddress(baseAddress, receiverType, index, elementType);
    }

    ValueRef IREmitter::emitElementAccess(ValueRef receiverAddress, Type receiverType, ValueRef index, Type resultType, bool wantsElementAddress)
    {
        const auto elementAddress = emitElementAddressForReceiver(receiverAddress, receiverType, index);
        if (elementAddress.id() < 0 || wantsElementAddress)
        {
            return elementAddress;
        }

        return emitLoad(elementAddress, resultType);
    }

    ValueRef IREmitter::emitSliceIntrinsic(ValueRef receiverAddress, Type receiverType, Type sliceType)
    {
        if (!canEmitWith({ receiverAddress }))
        {
            return ValueRef{};
        }

        auto baseAddress = receiverAddress;
        auto sourceArrayType = receiverType;
        if (receiverType.kind() == TypeKind::Type)
        {
            const auto& bytesField = m_semanticContext.getTypeDefinition(receiverType).tryGetFieldByName("_bytes");
            if (bytesField.type() == Type::Undefined())
            {
                return ValueRef{};
            }

            baseAddress = emitFieldAddress(baseAddress, receiverType, 0, bytesField.type());
            sourceArrayType = bytesField.type();
        }

        auto sliceLength = ValueRef{};
        if (sourceArrayType.kind() == TypeKind::FixedArray)
        {
            sliceLength = emitConstant(ConstantValue::FromI32(m_semanticContext.getArrayLength(sourceArrayType)), m_semanticContext.wellKnown().i32);
        }
        else
        {
            const auto elementType = m_semanticContext.getArrayElementType(sourceArrayType);
            const auto arrayAddress = baseAddress;
            const auto dataPointerAddress = emitFieldAddress(arrayAddress, sourceArrayType, 0, elementType.toReference());
            baseAddress = emitLoad(dataPointerAddress, elementType.toReference());
            const auto lengthAddress = emitFieldAddress(arrayAddress, sourceArrayType, 1, m_semanticContext.wellKnown().i32);
            sliceLength = emitLoad(lengthAddress, m_semanticContext.wellKnown().i32);
        }

        return emitMakeSlice(baseAddress, sliceLength, sliceType);
    }

    ValueRef IREmitter::emitStringToCString(ValueRef receiverAddress, Type receiverType)
    {
        if (!canEmitWith({ receiverAddress }))
        {
            return ValueRef{};
        }

        const auto& bytesField = m_semanticContext.getTypeDefinition(receiverType).tryGetFieldByName("_bytes");
        if (bytesField.type() == Type::Undefined())
        {
            return ValueRef{};
        }

        const auto elementType = m_semanticContext.getArrayElementType(bytesField.type());
        const auto bytesAddress = emitFieldAddress(receiverAddress, receiverType, 0, bytesField.type());
        const auto dataPointerAddress = emitFieldAddress(bytesAddress, bytesField.type(), 0, elementType.toReference());
        return emitLoad(dataPointerAddress, m_semanticContext.wellKnown().cstring);
    }

    ValueRef IREmitter::emitMakeSlice(ValueRef baseAddress, ValueRef length, Type sliceType)
    {
        if (!canEmitWith({ baseAddress, length }))
        {
            return ValueRef{};
        }

        return appendBinaryInstruction(InstructionKind::MakeSlice, baseAddress, length, sliceType);
    }

    ValueRef IREmitter::emitDynamicArrayStorage(ValueRef destinationAddress, Type arrayType, i32 count)
    {
        if (!canEmitWith({ destinationAddress }))
        {
            return ValueRef{};
        }

        const auto elementType = m_semanticContext.getArrayElementType(arrayType);
        auto capacity = count;
        if (capacity < 8)
        {
            capacity = 8;
        }

        // calloc(capacity, sizeof(element)) provides the zeroed backing buffer
        const auto capacityArgument = emitConstant(ConstantValue::FromI64(capacity), m_semanticContext.wellKnown().i64);
        const auto elementSize = appendValueInstruction(Instruction::CreateSizeOf(nextTemporaryId(), m_semanticContext.wellKnown().i64, elementType));

        const auto callocId = m_semanticContext.tryGetExternFunctionByFullName("C.calloc").id();
        const ValueRef callocArguments[] = { capacityArgument, elementSize };
        const auto dataPointer = appendCallInstruction(callocId, callocArguments, m_semanticContext.wellKnown().rawptr);

        emitDynamicArrayDescriptor(destinationAddress, arrayType, dataPointer, count, capacity);
        return dataPointer;
    }

    void IREmitter::emitDynamicArrayDescriptor(ValueRef destinationAddress, Type arrayType, ValueRef dataPointer, i32 length, i32 capacity)
    {
        const auto elementType = m_semanticContext.getArrayElementType(arrayType);
        const auto dataFieldAddress = emitFieldAddress(destinationAddress, arrayType, 0, elementType.toReference());
        appendStoreInstruction(dataPointer, dataFieldAddress, elementType.toReference());

        const auto lengthValue = emitConstant(ConstantValue::FromI32(length), m_semanticContext.wellKnown().i32);
        const auto lengthFieldAddress = emitFieldAddress(destinationAddress, arrayType, 1, m_semanticContext.wellKnown().i32);
        appendStoreInstruction(lengthValue, lengthFieldAddress, m_semanticContext.wellKnown().i32);

        const auto capacityValue = emitConstant(ConstantValue::FromI32(capacity), m_semanticContext.wellKnown().i32);
        const auto capacityFieldAddress = emitFieldAddress(destinationAddress, arrayType, 2, m_semanticContext.wellKnown().i32);
        appendStoreInstruction(capacityValue, capacityFieldAddress, m_semanticContext.wellKnown().i32);
    }

    ValueRef IREmitter::emitCStringEquality(BinaryOperatorKind operation, ValueRef left, ValueRef right)
    {
        if (!canEmitWith({ left, right }))
        {
            return ValueRef{};
        }

        const auto strcmpId = m_semanticContext.tryGetExternFunctionByFullName("C.strcmp").id();
        const ValueRef strcmpArguments[] = { left, right };
        const auto comparison = appendCallInstruction(strcmpId, strcmpArguments, m_semanticContext.wellKnown().i32);

        const auto zero = emitConstant(ConstantValue::FromI32(0), m_semanticContext.wellKnown().i32);
        return emitBinary(operation, comparison, zero, m_semanticContext.wellKnown().boolean, m_semanticContext.wellKnown().i32);
    }

    void IREmitter::emitStringLiteralIntoAddress(ValueRef destinationAddress, std::string_view escaped)
    {
        if (!canEmitWith({ destinationAddress }))
        {
            return;
        }

        const auto stringType = m_semanticContext.wellKnown().string;
        const auto& typeDefinition = m_semanticContext.getTypeDefinition(stringType);
        const auto& bytesField = typeDefinition.tryGetFieldByName("_bytes");
        if (bytesField.type() == Type::Undefined())
        {
            return;
        }

        const auto bytesType = bytesField.type();
        const auto bytesAddress = emitFieldAddress(destinationAddress, stringType, 0, bytesType);
        const auto data = emitConstant(ConstantValue::FromString(std::string(escaped)), m_semanticContext.wellKnown().cstring);
        const auto length = static_cast<i32>(escaped.size());
        emitDynamicArrayDescriptor(bytesAddress, bytesType, data, length, length);
    }

    void IREmitter::emitArrayAdd(ValueRef receiverAddress, ValueRef value, Type receiverType)
    {
        if (!canEmitWith({ receiverAddress, value }))
        {
            return;
        }

        const auto reallocId = m_semanticContext.tryGetExternFunctionByFullName("C.realloc").id();
        appendInstruction(Instruction::CreateArrayAdd(receiverType, receiverAddress.id(), value.id(), reallocId));
    }

    void IREmitter::emitArrayRemove(ValueRef receiverAddress, ValueRef index, Type receiverType)
    {
        if (!canEmitWith({ receiverAddress, index }))
        {
            return;
        }

        const auto memmoveId = m_semanticContext.tryGetExternFunctionByFullName("C.memmove").id();
        appendInstruction(Instruction::CreateArrayRemove(receiverType, receiverAddress.id(), index.id(), memmoveId));
    }

    ValueRef IREmitter::emitArrayCopy(ValueRef sourceAddress, Type arrayType, bool reserveNulByte)
    {
        if (!canEmitWith({ sourceAddress }))
        {
            return ValueRef{};
        }

        const auto callocId = m_semanticContext.tryGetExternFunctionByFullName("C.calloc").id();
        const auto memmoveId = m_semanticContext.tryGetExternFunctionByFullName("C.memmove").id();
        return appendValueInstruction(Instruction::CreateArrayCopy(nextTemporaryId(), arrayType, sourceAddress.id(), callocId, memmoveId, reserveNulByte));
    }

    void IREmitter::emitStoreValue(ValueRef value, ValueRef address, Type type)
    {
        if (!canEmitWith({ value, address }))
        {
            return;
        }

        appendStoreInstruction(value, address, type);
    }

    ValueRef IREmitter::emitRefValue(u32 nameId, Type valueType)
    {
        const auto address = addressOfLocal(nameId);
        if (address.id() < 0)
        {
            return ValueRef{};
        }

        return emitLoad(address, valueType);
    }

    ValueRef IREmitter::emitDefensiveRefCopy(ValueRef address, Type valueType)
    {
        if (!canEmitWith({ address }))
        {
            return ValueRef{};
        }

        const auto value = emitLoad(address, valueType);
        return allocateLocalSlot(m_module.internName("refConstTemp"), valueType, value, TemporarySlot);
    }

    ValueRef IREmitter::peekLocal(u32 nameId)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto* local = m_functionState.locals.tryGet(nameId);
        if (local == nullptr || local->storageKind != LocalStorageKind::Value)
        {
            return ValueRef{};
        }

        return local->value;
    }

    void IREmitter::emitLocalAssignment(u32 nameId, ValueRef value)
    {
        if (!canEmitWith({ value }))
        {
            return;
        }

        auto* local = m_functionState.locals.tryGetMutable(nameId);
        if (local == nullptr)
        {
            recordEmissionFailure();
            return;
        }

        if (local->storageKind == LocalStorageKind::Address)
        {
            appendStoreInstruction(value, local->value, local->type.toValue());
            return;
        }

        local->value = value;
    }

    ValueRef IREmitter::readLocal(u32 nameId)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto* local = m_functionState.locals.tryGet(nameId);
        if (local == nullptr)
        {
            recordEmissionFailure();
            return ValueRef{};
        }

        if (local->storageKind == LocalStorageKind::Address)
        {
            return emitLoad(local->value, local->type.toValue());
        }

        return local->value;
    }

    ValueRef IREmitter::emitWidened(ValueRef value, Type sourceType, Type targetType)
    {
        CARACAL_ZONE_DETAIL("emit.widened");
        if (!canEmit() || value.id() < 0 || sourceType == targetType || !sourceType.isBaseType() || !targetType.isBaseType())
        {
            return value;
        }

        const auto* sourceDescription = m_semanticContext.tryGetBuiltinTypeDescription(sourceType);
        const auto* targetDescription = m_semanticContext.tryGetBuiltinTypeDescription(targetType);
        if (sourceDescription == nullptr
            || targetDescription == nullptr
            || sourceDescription->kind != targetDescription->kind
            || sourceDescription->bits >= targetDescription->bits)
        {
            return value;
        }

        if (sourceDescription->kind == BuiltinTypeKind::Int)
        {
            return appendValueInstruction(Instruction::CreateConversion(InstructionKind::IntWiden, nextTemporaryId(), targetType, value.id(), sourceType));
        }
        else if (sourceDescription->kind == BuiltinTypeKind::Float)
        {
            return appendValueInstruction(Instruction::CreateConversion(InstructionKind::FloatWiden, nextTemporaryId(), targetType, value.id(), sourceType));
        }

        return value;
    }

    ValueRef IREmitter::emitConversion(ValueRef value, Type sourceType, Type targetType)
    {
        if (!canEmit() || value.id() < 0)
        {
            return ValueRef{};
        }

        const auto* sourceDescription = m_semanticContext.tryGetBuiltinTypeDescription(sourceType);
        const auto* targetDescription = m_semanticContext.tryGetBuiltinTypeDescription(targetType);
        if (sourceType == targetType || sourceDescription == nullptr || targetDescription == nullptr)
        {
            return value;
        }

        const auto isFloatSource = sourceDescription->kind == BuiltinTypeKind::Float;
        const auto isFloatTarget = targetDescription->kind == BuiltinTypeKind::Float;
        if (isFloatSource && !isFloatTarget)
        {
            return appendValueInstruction(Instruction::CreateConversion(InstructionKind::FloatToInt, nextTemporaryId(), targetType, value.id(), sourceType));
        }

        if (isFloatTarget && !isFloatSource)
        {
            return emitIntToFloat(value, sourceType, targetType);
        }

        if (sourceDescription->bits < targetDescription->bits)
        {
            return emitWidened(value, sourceType, targetType);
        }

        if (isFloatSource)
        {
            return appendValueInstruction(Instruction::CreateConversion(InstructionKind::FloatNarrow, nextTemporaryId(), targetType, value.id(), sourceType));
        }

        return appendValueInstruction(Instruction::CreateConversion(InstructionKind::IntWrap, nextTemporaryId(), targetType, value.id(), sourceType));
    }

    ValueRef IREmitter::emitIntToFloat(ValueRef value, Type sourceType, Type targetType)
    {
        if (!canEmit() || value.id() < 0)
        {
            return ValueRef{};
        }

        return appendValueInstruction(Instruction::CreateConversion(InstructionKind::IntToFloat, nextTemporaryId(), targetType, value.id(), sourceType));
    }

    ValueRef IREmitter::emitBinary(BinaryOperatorKind binaryOperator, ValueRef left, ValueRef right, Type resultType, Type operandType)
    {
        if (!canEmit() || left.id() < 0 || right.id() < 0)
        {
            return ValueRef{};
        }

        switch (binaryOperator)
        {
            case BinaryOperatorKind::AdditionWrapping:
            {
                return appendBinaryInstruction(InstructionKind::Add, left, right, resultType);
            }
            case BinaryOperatorKind::SubtractionWrapping:
            {
                return appendBinaryInstruction(InstructionKind::Subtract, left, right, resultType);
            }
            case BinaryOperatorKind::MultiplicationWrapping:
            {
                return appendBinaryInstruction(InstructionKind::Multiply, left, right, resultType);
            }
            case BinaryOperatorKind::Division:
            {
                return appendBinaryInstruction(InstructionKind::Divide, left, right, resultType);
            }
            case BinaryOperatorKind::Equal:
            {
                return appendComparisonInstruction(InstructionKind::Equal, left, right, resultType, operandType);
            }
            case BinaryOperatorKind::NotEqual:
            {
                return appendComparisonInstruction(InstructionKind::NotEqual, left, right, resultType, operandType);
            }
            case BinaryOperatorKind::LessThan:
            {
                return appendComparisonInstruction(InstructionKind::LessThan, left, right, resultType, operandType);
            }
            case BinaryOperatorKind::LessOrEqual:
            {
                return appendComparisonInstruction(InstructionKind::LessOrEqual, left, right, resultType, operandType);
            }
            case BinaryOperatorKind::GreaterThan:
            {
                return appendComparisonInstruction(InstructionKind::GreaterThan, left, right, resultType, operandType);
            }
            case BinaryOperatorKind::GreaterOrEqual:
            {
                return appendComparisonInstruction(InstructionKind::GreaterOrEqual, left, right, resultType, operandType);
            }
            default:
            {
                // the result id is used up even though no instruction is written
                m_functionState.nextTemporaryId++;
                return ValueRef{};
            }
        }
    }

    ValueRef IREmitter::emitUnary(UnaryOperatorKind unaryOperator, ValueRef operand, Type resultType)
    {
        if (!canEmit() || operand.id() < 0)
        {
            return ValueRef{};
        }

        switch (unaryOperator)
        {
            case UnaryOperatorKind::ValueNegation:
            {
                return appendUnaryInstruction(InstructionKind::ValueNegation, operand, resultType);
            }
            case UnaryOperatorKind::LogicalNegation:
            {
                return appendUnaryInstruction(InstructionKind::LogicalNegation, operand, resultType);
            }
            default:
            {
                // the result id is used up even though no instruction is written
                m_functionState.nextTemporaryId++;
                return ValueRef{};
            }
        }
    }

    ValueRef IREmitter::emitIntegerIntrinsic(IntrinsicKind intrinsicKind, std::span<const ValueRef> arguments, Type resultType)
    {
        if (arguments.empty() || !canEmitWith({ arguments[0] }))
        {
            return ValueRef{};
        }

        if (intrinsicKind == IntrinsicKind::BitNot)
        {
            return appendUnaryInstruction(InstructionKind::BitNot, arguments[0], resultType);
        }

        if (arguments.size() < 2 || arguments[1].id() < 0)
        {
            return ValueRef{};
        }

        switch (intrinsicKind)
        {
            case IntrinsicKind::BitAnd:
            {
                return appendBinaryInstruction(InstructionKind::BitAnd, arguments[0], arguments[1], resultType);
            }
            case IntrinsicKind::BitOr:
            {
                return appendBinaryInstruction(InstructionKind::BitOr, arguments[0], arguments[1], resultType);
            }
            case IntrinsicKind::BitXor:
            {
                return appendBinaryInstruction(InstructionKind::BitXor, arguments[0], arguments[1], resultType);
            }
            case IntrinsicKind::ShiftLeft:
            case IntrinsicKind::ShiftRight:
            {
                // mask the amount so out of range shifts stay defined
                auto maskValue = 31;
                if (const auto* description = m_semanticContext.tryGetBuiltinTypeDescription(resultType))
                {
                    maskValue = description->bits - 1;
                }

                const auto mask = emitConstant(ConstantValue::FromI32(maskValue), m_semanticContext.wellKnown().i32);
                const auto maskedAmount = appendBinaryInstruction(InstructionKind::BitAnd, arguments[1], mask, m_semanticContext.wellKnown().i32);
                if (intrinsicKind == IntrinsicKind::ShiftLeft)
                {
                    return appendBinaryInstruction(InstructionKind::ShiftLeft, arguments[0], maskedAmount, resultType);
                }
                return appendBinaryInstruction(InstructionKind::ShiftRight, arguments[0], maskedAmount, resultType);
            }
            case IntrinsicKind::DivideTruncate:
            {
                return appendBinaryInstruction(InstructionKind::Divide, arguments[0], arguments[1], resultType);
            }
            case IntrinsicKind::Remainder:
            {
                return appendBinaryInstruction(InstructionKind::Remainder, arguments[0], arguments[1], resultType);
            }
            default:
            {
                return ValueRef{};
            }
        }
    }

    ValueRef IREmitter::emitCall(FunctionId functionId, std::span<const ValueRef> arguments, Type resultType)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        return appendCallInstruction(functionId, arguments, resultType);
    }

    ShortCircuitFrame IREmitter::beginShortCircuit(bool isLogicalAnd, ValueRef leftValue)
    {
        if (!canEmit() || leftValue.id() < 0)
        {
            return ShortCircuitFrame{};
        }

        ShortCircuitFrame frame;
        frame.conditionBlockId = currentBlockId();
        frame.rightBlockId = m_functionState.nextBlockId++;
        frame.leftValue = leftValue;
        frame.isLogicalAnd = isLogicalAnd;
        frame.active = true;
        if (isLogicalAnd)
        {
            m_functionState.currentBlockIndex = addBlock(frame.rightBlockId, BlockLabel::AndRhs);
        }
        else
        {
            m_functionState.currentBlockIndex = addBlock(frame.rightBlockId, BlockLabel::OrRhs);
        }
        return frame;
    }

    void IREmitter::discardShortCircuit(const ShortCircuitFrame& frame)
    {
        if (!frame.active || m_functionState.currentBuilder == nullptr)
        {
            return;
        }

        // if the right side folded, no blocks were added and the rhs block is still the last one
        // only reuse the block id if the block was really removed, otherwise two blocks share the id
        if (m_functionState.currentBuilder->popLastBlock(frame.rightBlockId))
        {
            m_functionState.nextBlockId--;
        }

        m_functionState.currentBlockIndex = m_functionState.currentBuilder->blockIndex(frame.conditionBlockId);
    }

    ValueRef IREmitter::endShortCircuit(const ShortCircuitFrame& frame, ValueRef rightValue)
    {
        if (!frame.active || !canEmit())
        {
            return ValueRef{};
        }

        if (rightValue.id() < 0)
        {
            recordEmissionFailure();
            return ValueRef{};
        }

        const auto mergeId = m_functionState.nextBlockId++;
        const auto conditionBlockIndex = m_functionState.currentBuilder->blockIndex(frame.conditionBlockId);
        auto mergeBlockIndex = NoBlockIndex;
        if (frame.isLogicalAnd)
        {
            // a false left side jumps straight to the merge block
            mergeBlockIndex = addBlock(mergeId, BlockLabel::AndMerge);
            setBranch(conditionBlockIndex, frame.leftValue, frame.rightBlockId, mergeId);
        }
        else
        {
            // a true left side jumps straight to the merge block
            mergeBlockIndex = addBlock(mergeId, BlockLabel::OrMerge);
            setBranch(conditionBlockIndex, frame.leftValue, mergeId, frame.rightBlockId);
        }

        const auto rightExitBlockId = currentBlockId();
        setJump(m_functionState.currentBlockIndex, mergeId);
        m_functionState.currentBlockIndex = mergeBlockIndex;

        const PhiInput phiInputs[] =
        {
            PhiInput{ frame.conditionBlockId, frame.leftValue.id() },
            PhiInput{ rightExitBlockId, rightValue.id() },
        };

        const auto result = m_functionState.nextTemporaryId++;
        appendPhiInstruction(m_functionState.currentBlockIndex, result, m_semanticContext.wellKnown().boolean, phiInputs);
        return ValueRef{ result };
    }

    std::vector<u32> IREmitter::sortedDefinedLocalIds(const LocalsMap& locals) const
    {
        CARACAL_ZONE_NAMED("emit.sortedDefinedLocalIds");
        std::vector<u32> ids;
        ids.reserve(locals.size());
        for (const auto& [nameId, localState] : locals)
        {
            if (localState.type == Type::Undefined())
            {
                continue;
            }
            ids.push_back(nameId);
        }

        // phis for locals are emitted in name order
        std::sort(ids.begin(), ids.end(), [this](u32 left, u32 right)
        {
            return nameLexeme(left) < nameLexeme(right);
        });
        return ids;
    }

    void IREmitter::mergeLocals(u32 blockIndex, const std::vector<IncomingLocals>& incomingValues)
    {
        CARACAL_ZONE_NAMED("emit.mergeLocals");
        LocalsMap mergedLocals;
        if (incomingValues.empty())
        {
            mergedLocals.finishBuild();
            m_functionState.locals = std::move(mergedLocals);
            return;
        }

        const auto& firstIncoming = incomingValues.front().values;
        mergedLocals.reserve(firstIncoming.size());
        std::vector<PhiInput> phiInputs;
        for (const auto nameId : sortedDefinedLocalIds(firstIncoming))
        {
            // only merge locals defined along every incoming edge
            const auto definedOnAllEdges = std::all_of(
                incomingValues.begin(),
                incomingValues.end(),
                [nameId](const IncomingLocals& incoming)
                {
                    return incoming.values.contains(nameId);
                });
            if (!definedOnAllEdges)
            {
                continue;
            }

            const auto& firstState = firstIncoming.get(nameId);
            const auto requiresPhi = std::any_of(
                incomingValues.begin() + 1,
                incomingValues.end(),
                [nameId, &firstState](const IncomingLocals& incoming)
                {
                    return incoming.values.get(nameId).value.id() != firstState.value.id();
                });
            if (!requiresPhi)
            {
                mergedLocals.append(nameId, firstState);
                continue;
            }

            phiInputs.clear();
            for (const auto& incoming : incomingValues)
            {
                phiInputs.push_back(PhiInput{ incoming.predecessorBlockId, incoming.values.get(nameId).value.id() });
            }

            const auto phiId = m_functionState.nextTemporaryId++;
            auto phiType = firstState.type;
            if (firstState.storageKind == LocalStorageKind::Address)
            {
                phiType = phiType.toReference();
            }

            appendPhiInstruction(blockIndex, phiId, phiType, phiInputs);
            mergedLocals.append(nameId, LocalState{ ValueRef{ phiId }, firstState.type, firstState.storageKind });
        }

        mergedLocals.finishBuild();
        m_functionState.locals = std::move(mergedLocals);
    }

    IfFrame IREmitter::beginIf(ValueRef condition, bool hasElse)
    {
        CARACAL_ZONE_NAMED("emit.beginIf");
        if (!canEmitWith({ condition }))
        {
            return IfFrame{};
        }

        IfFrame frame;
        frame.active = true;
        frame.hasElse = hasElse;
        frame.conditionExitBlockId = currentBlockId();
        frame.preBranchValues = m_functionState.locals;
        frame.trueBlockId = m_functionState.nextBlockId++;
        const auto trueBlockIndex = addBlock(frame.trueBlockId, BlockLabel::IfTrue);

        if (hasElse)
        {
            frame.falseBlockId = m_functionState.nextBlockId++;
            setBranch(m_functionState.currentBlockIndex, condition, frame.trueBlockId, frame.falseBlockId);
        }
        else
        {
            frame.continuationBlockId = m_functionState.nextBlockId++;
            setBranch(m_functionState.currentBlockIndex, condition, frame.trueBlockId, frame.continuationBlockId);
        }

        m_functionState.currentBlockIndex = trueBlockIndex;
        return frame;
    }

    void IREmitter::endIfThen(IfFrame& frame)
    {
        CARACAL_ZONE_NAMED("emit.endIfThen");
        if (!frame.active)
        {
            return;
        }

        frame.trueFallsThrough = currentBlockFallsThrough();
        if (m_functionState.currentBlockIndex != NoBlockIndex)
        {
            frame.trueExitBlockId = currentBlockId();
        }
        frame.trueExitValues = std::move(m_functionState.locals);

        if (frame.hasElse)
        {
            m_functionState.currentBlockIndex = addBlock(frame.falseBlockId, BlockLabel::IfFalse);
            m_functionState.locals = std::move(frame.preBranchValues);
        }
    }

    void IREmitter::endIf(IfFrame& frame)
    {
        CARACAL_ZONE_NAMED("emit.endIf");
        if (!frame.active)
        {
            return;
        }

        if (!frame.hasElse)
        {
            const auto continuationBlockIndex = addBlock(frame.continuationBlockId, BlockLabel::IfContinuation);

            std::vector<IncomingLocals> continuationInputs;
            continuationInputs.push_back(IncomingLocals{ frame.conditionExitBlockId, std::move(frame.preBranchValues) });
            if (frame.trueFallsThrough)
            {
                setJump(m_functionState.currentBuilder->blockIndex(frame.trueExitBlockId), frame.continuationBlockId);
                continuationInputs.push_back(IncomingLocals{ frame.trueExitBlockId, std::move(frame.trueExitValues) });
            }

            mergeLocals(continuationBlockIndex, continuationInputs);
            m_functionState.currentBlockIndex = continuationBlockIndex;
            return;
        }

        const auto falseFallsThrough = currentBlockFallsThrough();
        auto falseExitBlockId = BlockId{ -1 };
        if (m_functionState.currentBlockIndex != NoBlockIndex)
        {
            falseExitBlockId = currentBlockId();
        }
        auto falseExitValues = std::move(m_functionState.locals);

        if (!frame.trueFallsThrough && !falseFallsThrough)
        {
            m_functionState.currentBlockIndex = NoBlockIndex;
            return;
        }

        frame.continuationBlockId = m_functionState.nextBlockId++;
        const auto continuationBlockIndex = addBlock(frame.continuationBlockId, BlockLabel::IfContinuation);

        std::vector<IncomingLocals> continuationInputs;
        if (frame.trueFallsThrough)
        {
            setJump(m_functionState.currentBuilder->blockIndex(frame.trueExitBlockId), frame.continuationBlockId);
            continuationInputs.push_back(IncomingLocals{ frame.trueExitBlockId, std::move(frame.trueExitValues) });
        }
        if (falseFallsThrough)
        {
            setJump(m_functionState.currentBlockIndex, frame.continuationBlockId);
            continuationInputs.push_back(IncomingLocals{ falseExitBlockId, std::move(falseExitValues) });
        }

        mergeLocals(continuationBlockIndex, continuationInputs);
        m_functionState.currentBlockIndex = continuationBlockIndex;
    }

    WhileFrame IREmitter::beginWhile()
    {
        CARACAL_ZONE_NAMED("emit.beginWhile");
        if (!canEmit())
        {
            return WhileFrame{};
        }

        WhileFrame frame;
        frame.active = true;
        frame.entryBlockId = currentBlockId();
        frame.preLoopValues = m_functionState.locals;
        frame.conditionBlockId = m_functionState.nextBlockId++;
        frame.loopBlockId = m_functionState.nextBlockId++;
        frame.continuationBlockId = m_functionState.nextBlockId++;

        setJump(m_functionState.currentBlockIndex, frame.conditionBlockId);
        const auto conditionBlockIndex = addBlock(frame.conditionBlockId, BlockLabel::WhileCondition);

        // every value local gets a loop header phi, its inputs patch at endWhile
        frame.loopHeaderValues.reserve(frame.preLoopValues.size());
        for (const auto nameId : sortedDefinedLocalIds(frame.preLoopValues))
        {
            const auto& localState = frame.preLoopValues.get(nameId);
            if (localState.storageKind == LocalStorageKind::Address)
            {
                frame.loopHeaderValues.append(nameId, localState);
                continue;
            }

            const PhiInput phiInputs[] = { PhiInput{ frame.entryBlockId, localState.value.id() } };
            const auto phiId = m_functionState.nextTemporaryId++;
            const auto phiInstructionIndex = appendPhiInstruction(conditionBlockIndex, phiId, localState.type, phiInputs);

            frame.loopHeaderValues.append(nameId, LocalState{ ValueRef{ phiId }, localState.type, LocalStorageKind::Value });
            frame.loopHeaderPhis.push_back(LoopHeaderPhi{ nameId, phiInstructionIndex });
        }

        frame.loopHeaderValues.finishBuild();
        m_functionState.locals = frame.loopHeaderValues;
        m_functionState.currentBlockIndex = conditionBlockIndex;
        return frame;
    }

    void IREmitter::beginWhileBody(WhileFrame& frame, ValueRef condition)
    {
        CARACAL_ZONE_NAMED("emit.beginWhileBody");
        if (!frame.active)
        {
            return;
        }

        if (condition.id() < 0)
        {
            recordEmissionFailure();
            frame.active = false;
            return;
        }

        frame.conditionExitBlockId = currentBlockId();
        setBranch(m_functionState.currentBlockIndex, condition, frame.loopBlockId, frame.continuationBlockId);

        const auto loopBlockIndex = addBlock(frame.loopBlockId, BlockLabel::WhileBody);
        m_functionState.loopContexts.push_back(LoopContext{ frame.conditionBlockId, frame.continuationBlockId, {}, {} });
        m_functionState.locals = frame.loopHeaderValues;
        m_functionState.currentBlockIndex = loopBlockIndex;
    }

    void IREmitter::endWhile(WhileFrame& frame)
    {
        CARACAL_ZONE_NAMED("emit.endWhile");
        if (!frame.active)
        {
            return;
        }

        auto conditionInputs = std::move(m_functionState.loopContexts.back().conditionInputs);
        auto continuationInputs = std::move(m_functionState.loopContexts.back().continuationInputs);
        m_functionState.loopContexts.pop_back();

        if (currentBlockFallsThrough())
        {
            conditionInputs.push_back(IncomingLocals{ currentBlockId(), std::move(m_functionState.locals) });
            setJump(m_functionState.currentBlockIndex, frame.conditionBlockId);
        }

        std::vector<PhiInput> phiInputs;
        for (const auto& loopHeaderPhi : frame.loopHeaderPhis)
        {
            phiInputs.clear();
            phiInputs.push_back(PhiInput{ frame.entryBlockId, frame.preLoopValues.get(loopHeaderPhi.nameId).value.id() });
            for (const auto& conditionInput : conditionInputs)
            {
                phiInputs.push_back(PhiInput{ conditionInput.predecessorBlockId, conditionInput.values.get(loopHeaderPhi.nameId).value.id() });
            }

            m_functionState.currentBuilder->setPhiInputs(loopHeaderPhi.instructionIndex, phiInputs);
        }

        const auto continuationBlockIndex = addBlock(frame.continuationBlockId, BlockLabel::WhileContinuation);

        // a false condition leaves the loop with the locals as they were at the loop header
        continuationInputs.insert(continuationInputs.begin(), IncomingLocals{ frame.conditionExitBlockId, std::move(frame.loopHeaderValues) });
        mergeLocals(continuationBlockIndex, continuationInputs);
        m_functionState.currentBlockIndex = continuationBlockIndex;
    }

    void IREmitter::emitBreak()
    {
        if (!canEmit() || m_functionState.loopContexts.empty())
        {
            return;
        }

        auto& loopContext = m_functionState.loopContexts.back();
        loopContext.continuationInputs.push_back(IncomingLocals{ currentBlockId(), m_functionState.locals });
        setJump(m_functionState.currentBlockIndex, loopContext.continuationBlockId);
        m_functionState.currentBlockIndex = NoBlockIndex;
    }

    void IREmitter::emitSkip()
    {
        if (!canEmit() || m_functionState.loopContexts.empty())
        {
            return;
        }

        auto& loopContext = m_functionState.loopContexts.back();
        loopContext.conditionInputs.push_back(IncomingLocals{ currentBlockId(), m_functionState.locals });
        setJump(m_functionState.currentBlockIndex, loopContext.conditionBlockId);
        m_functionState.currentBlockIndex = NoBlockIndex;
    }

    void IREmitter::emitGlobalConstant(std::string_view name, Type type, ConstantValue value)
    {
        m_module.addGlobalConstant(GlobalConstantDeclaration{ std::string(name), type, std::move(value) });
        m_globalTypes.insert_or_assign(std::string(name), type);
    }

    void IREmitter::emitGlobalReference(std::string_view name, Type type, std::string_view targetName)
    {
        // the target has to be emitted as a global before a reference to it
        if (m_globalTypes.find(targetName) == m_globalTypes.end())
        {
            return;
        }

        m_module.addGlobalReference(GlobalReferenceDeclaration{ std::string(name), type, std::string(targetName) });
        m_globalTypes.insert_or_assign(std::string(name), type);
    }

    void IREmitter::emitConstructedGlobal(std::string_view name, Type type)
    {
        m_module.addConstructedGlobal(ConstructedGlobalDeclaration{ std::string(name), type });
        m_globalTypes.insert_or_assign(std::string(name), type);
    }

    ValueRef IREmitter::beginGlobalInitConstruction(std::string_view name, Type type)
    {
        emitConstructedGlobal(name, type);
        resumeGlobalInitEffects();
        return emitGlobalAddress(name);
    }

    void IREmitter::resumeGlobalInitEffects()
    {
        if (!m_globalInit.function.has_value())
        {
            m_globalInit.function.emplace(Function{ FunctionId{ -1 }, GlobalInitializerName, {}, Type::Void() });
            static_cast<void>(m_globalInit.builder.addBlock(m_globalInit.nextBlockId++, BlockLabel::Entry));
        }

        auto resumePoint = ResumePoint{ EmissionPosition{ m_functionState.currentBuilder, m_functionState.currentBlockIndex }, std::nullopt };
        if (!m_functionState.holdsGlobalInitCounters)
        {
            resumePoint.functionCounters = EmissionCounters{ m_functionState.nextTemporaryId, m_functionState.nextLocalSlotId, m_functionState.nextBlockId };
            loadGlobalInitCounters();
        }
        m_globalInit.resumePoints.push_back(resumePoint);

        if (m_functionState.currentBuilder != &m_globalInit.builder)
        {
            m_functionState.currentBlockIndex = m_globalInit.builder.blockIndex(0);
        }
        m_functionState.currentBuilder = &m_globalInit.builder;
        m_functionState.currentReturnType = Type::Void();
    }

    void IREmitter::suspendGlobalInit()
    {
        if (m_globalInit.resumePoints.empty())
        {
            return;
        }

        const auto resumePoint = m_globalInit.resumePoints.back();
        m_globalInit.resumePoints.pop_back();
        if (resumePoint.functionCounters.has_value())
        {
            if (m_functionState.currentBuilder != nullptr)
            {
                saveGlobalInitCounters();
            }

            m_functionState.nextTemporaryId = resumePoint.functionCounters->nextTemporaryId;
            m_functionState.nextLocalSlotId = resumePoint.functionCounters->nextLocalSlotId;
            m_functionState.nextBlockId = resumePoint.functionCounters->nextBlockId;
            m_functionState.holdsGlobalInitCounters = false;
        }
        m_functionState.currentBuilder = resumePoint.position.builder;
        m_functionState.currentBlockIndex = resumePoint.position.blockIndex;
    }

    void IREmitter::saveGlobalInitCounters() noexcept
    {
        m_globalInit.nextTemporaryId = m_functionState.nextTemporaryId;
        m_globalInit.nextLocalSlotId = m_functionState.nextLocalSlotId;
        m_globalInit.nextBlockId = m_functionState.nextBlockId;
    }

    void IREmitter::loadGlobalInitCounters() noexcept
    {
        m_functionState.nextTemporaryId = m_globalInit.nextTemporaryId;
        m_functionState.nextLocalSlotId = m_globalInit.nextLocalSlotId;
        m_functionState.nextBlockId = m_globalInit.nextBlockId;
        m_functionState.holdsGlobalInitCounters = true;
    }

    IREmitter::EmissionPosition IREmitter::suspendEmission() noexcept
    {
        const auto position = EmissionPosition{ m_functionState.currentBuilder, m_functionState.currentBlockIndex };
        m_functionState.currentBuilder = nullptr;
        m_functionState.currentBlockIndex = NoBlockIndex;
        return position;
    }

    void IREmitter::resumeEmission(EmissionPosition position) noexcept
    {
        m_functionState.currentBuilder = position.builder;
        m_functionState.currentBlockIndex = position.blockIndex;
    }

    ValueRef IREmitter::emitGlobalAddress(std::string_view name)
    {
        if (!canEmit())
        {
            return ValueRef{};
        }

        const auto global = m_globalTypes.find(name);
        if (global == m_globalTypes.end())
        {
            return ValueRef{};
        }

        const auto storage = emitGlobalStorageAddress(name, global->second);
        if (!global->second.isReference())
        {
            return storage;
        }

        return emitLoad(storage, global->second);
    }

    ValueRef IREmitter::emitGlobalStorageAddress(std::string_view name, Type type)
    {
        const auto nameId = m_module.internName(name);
        return appendValueInstruction(Instruction::CreateAddressOfGlobal(nextTemporaryId(), type.toReference(), nameId));
    }

    void IREmitter::emitGlobalReferenceInitialization(std::string_view name, ValueRef targetAddress)
    {
        if (!canEmitWith({ targetAddress }))
        {
            return;
        }

        const auto global = m_globalTypes.find(name);
        if (global == m_globalTypes.end())
        {
            recordEmissionFailure();
            return;
        }

        const auto storage = emitGlobalStorageAddress(name, global->second);
        appendStoreInstruction(targetAddress, storage, global->second);
    }

    ValueRef IREmitter::readGlobal(std::string_view name)
    {
        const auto address = emitGlobalAddress(name);
        if (address.id() < 0)
        {
            return ValueRef{};
        }

        return emitLoad(address, m_globalTypes.find(name)->second.toValue());
    }

    void IREmitter::emitGlobalAssignment(std::string_view name, ValueRef value)
    {
        if (!canEmitWith({ value }))
        {
            return;
        }

        const auto address = emitGlobalAddress(name);
        if (address.id() < 0)
        {
            return;
        }

        appendStoreInstruction(value, address, m_globalTypes.find(name)->second.toValue());
    }

    void IREmitter::recordEnumFieldConstant(i32 enumTypeId, std::string fieldName, ConstantValue constant, std::optional<FoldValue> folded)
    {
        m_enumFieldConstants.insert_or_assign(
            std::make_pair(enumTypeId, std::move(fieldName)),
            EnumFieldConstant{ std::move(constant), std::move(folded) });
    }

    const IREmitter::EnumFieldConstant* IREmitter::tryGetEnumFieldConstant(i32 enumTypeId, const std::string& fieldName) const
    {
        const auto found = m_enumFieldConstants.find(std::make_pair(enumTypeId, fieldName));
        if (found == m_enumFieldConstants.end())
        {
            return nullptr;
        }
        return &found->second;
    }

    [[nodiscard]] static ConstantValue::LiteralData EnumIntegerLiteral(const BuiltinTypeDescription& description, i64 value) noexcept
    {
        switch (description.bits)
        {
            case 8:
            {
                if (description.isSigned)
                {
                    return static_cast<i8>(value);
                }
                return static_cast<u8>(value);
            }
            case 16:
            {
                if (description.isSigned)
                {
                    return static_cast<i16>(value);
                }
                return static_cast<u16>(value);
            }
            case 64:
            {
                if (description.isSigned)
                {
                    return value;
                }
                return static_cast<u64>(value);
            }
            default:
            {
                if (description.isSigned)
                {
                    return static_cast<i32>(value);
                }
                return static_cast<u32>(value);
            }
        }
    }

    std::optional<ConstantValue> IREmitter::makeEnumConstantValue(Type baseType, i64 value) const
    {
        const auto* description = m_semanticContext.tryGetBuiltinTypeDescription(baseType);
        if (description == nullptr)
        {
            return std::nullopt;
        }

        switch (description->kind)
        {
            case BuiltinTypeKind::Bool:
            {
                return ConstantValue::FromBool(value != 0);
            }
            case BuiltinTypeKind::Int:
            {
                return ConstantValue::FromLiteralData(EnumIntegerLiteral(*description, value));
            }
            case BuiltinTypeKind::Float:
            {
                if (description->bits == 64)
                {
                    return ConstantValue::FromF64(static_cast<f64>(value));
                }

                return ConstantValue::FromF32(static_cast<f32>(value));
            }
            case BuiltinTypeKind::Pointer:
            {
                return std::nullopt;
            }
        }

        return std::nullopt;
    }

    ValueRef IREmitter::emitEnumMemberConstant(Type enumType, const std::string& enumName, const std::string& fieldName, const ConstantValue& underlying)
    {
        const auto* literalData = underlying.tryGetLiteralData();
        if (literalData == nullptr)
        {
            return ValueRef{};
        }

        return emitConstant(ConstantValue::FromEnum(enumType, enumName, fieldName, *literalData), enumType);
    }

    void IREmitter::recordExternDefinition(Type functionType)
    {
        m_pendingExternDefinitions.push_back(functionType);
    }

    void IREmitter::recordCalledPreludeFunction(Type functionType)
    {
        if (!canEmit())
        {
            return;
        }

        const auto& definition = m_semanticContext.getFunctionDefinition(functionType);
        if (definition.symbolName().has_value() || definition.functionType() == FunctionType::Intrinsic)
        {
            return;
        }

        if (m_isPreludePass)
        {
            // we also need to record function calls in prelude bodies
            if (m_functionState.currentCalledPreludeFunctionIds.insert(functionType.id()).second)
            {
                m_functionState.currentCalledPreludeFunctions.push_back(functionType);
            }
            return;
        }

        if (!m_semanticContext.isPreludeFunctionDefinition(functionType))
        {
            return;
        }

        if (m_queuedPreludeFunctionIds.insert(functionType.id()).second)
        {
            m_requiredPreludeFunctions.push_back(functionType);
        }
    }

    void IREmitter::recordDefaultArgumentFold(u16 fileId, u32 defaultNode, FoldValue value)
    {
        m_parameterDefaultFolds.insert_or_assign((static_cast<u64>(fileId) << 32) | defaultNode, value);
    }

    ValueRef IREmitter::emitDefaultArgument(u16 fileId, u32 defaultNode, Type defaultType, Type parameterType)
    {
        const auto fold = m_parameterDefaultFolds.find((static_cast<u64>(fileId) << 32) | defaultNode);
        if (fold == m_parameterDefaultFolds.end())
        {
            return ValueRef{};
        }

        const auto defaultValue = emitFoldedConstant(fold->second, defaultType);
        return emitWidened(defaultValue, defaultType, parameterType);
    }

    void IREmitter::registerExternDefinition(const FunctionDefinition& definition)
    {
        const auto functionId = definition.type().id();
        if (m_module.tryGetExternFunction(functionId) != nullptr)
        {
            return;
        }

        std::vector<IRParameter> parameters;
        for (const auto& parameter : definition.parameters())
        {
            parameters.emplace_back(parameter.name(), parameter.type());
        }

        auto returnType = Type::Void();
        if (!definition.returnTypes().empty())
        {
            returnType = definition.returnTypes().front();
        }

        m_module.addExternFunction(ExternFunction{ functionId, definition.fullName(), definition.symbolName(), parameters, returnType });
    }

    bool IREmitter::installPreludeFunction(Type functionType)
    {
        auto preludeBody = m_semanticContext.preludeFunctionPool().take(functionType.id());
        if (!preludeBody.has_value())
        {
            return false;
        }

        for (const auto calledFunction : preludeBody->calledPreludeFunctions)
        {
            if (m_queuedPreludeFunctionIds.insert(calledFunction.id()).second)
            {
                m_requiredPreludeFunctions.push_back(calledFunction);
            }
        }
        m_module.addFunction(std::move(preludeBody->body));
        return true;
    }

    void IREmitter::finishModule()
    {
        CARACAL_ZONE_NAMED("emit.finishModule");
        m_module.setWellKnownTypes(m_semanticContext.wellKnown());
        registerBuiltinTypes();
        registerRequiredExterns();
        installCompletedFunctions();
        installRequiredPreludeFunctions();
        installGlobalInit();
        registerPendingExterns();
        addRequiredPreludeTypes();
        addTypeDeclarations();
        registerArrayTypes();
        addEnumDeclarations();
    }

    void IREmitter::registerBuiltinTypes()
    {
        CARACAL_ZONE_NAMED("finish.registerBuiltinTypes");
        for (const auto& [typeId, description] : m_semanticContext.builtinTypeDescriptions())
        {
            const auto builtinType = Type{ typeId, TypeKind::Builtin };
            m_module.registerBuiltinTypeDescription(builtinType, description);
            m_module.registerTypeName(builtinType, std::string(m_semanticContext.getNameByType(builtinType)));
        }
    }

    void IREmitter::registerRequiredExterns()
    {
        CARACAL_ZONE_NAMED("finish.registerRequiredExterns");
        for (const auto functionType : m_semanticContext.requiredExternFunctions())
        {
            registerExternDefinition(m_semanticContext.getFunctionDefinition(functionType));
        }
    }

    void IREmitter::installCompletedFunctions()
    {
        CARACAL_ZONE_NAMED("finish.installCompletedFunctions");
        // we also need to reserve space for the prelude functions, growing the module later would move every function in it
        m_module.reserveFunctions(m_module.functions().size() + m_completedFunctions.size() + m_requiredPreludeFunctions.size());
        std::unordered_map<i32, size_t> completedById;
        completedById.reserve(m_completedFunctions.size());
        for (size_t completedIndex = 0; completedIndex < m_completedFunctions.size(); ++completedIndex)
        {
            completedById.insert_or_assign(m_completedFunctions[completedIndex].id(), completedIndex);
        }

        for (size_t definitionIndex = m_semanticContext.preludeFunctionDefinitionCount(); definitionIndex < m_semanticContext.functionDefinitions().size(); ++definitionIndex)
        {
            const auto functionId = m_semanticContext.functionDefinitions()[definitionIndex].type().id();
            if (const auto completed = completedById.find(functionId); completed != completedById.end())
            {
                m_module.addFunction(std::move(m_completedFunctions[completed->second]));
                m_completedFunctions[completed->second] = Function{};
            }
        }
    }

    void IREmitter::installRequiredPreludeFunctions()
    {
        for (size_t queueIndex = 0; queueIndex < m_requiredPreludeFunctions.size(); ++queueIndex)
        {
            if (!installPreludeFunction(m_requiredPreludeFunctions[queueIndex]))
            {
                // set directly, recordEmissionFailure ignores failures outside a function
                m_emissionFailed = true;
            }
        }
    }

    void IREmitter::installGlobalInit()
    {
        if (!m_globalInit.function.has_value())
        {
            return;
        }

        auto& function = m_globalInit.function.value();
        auto& builder = m_globalInit.builder;
        const auto entryBlockIndex = builder.blockIndex(0);
        if (!builder.hasTerminator(entryBlockIndex))
        {
            builder.setTerminator(entryBlockIndex, Instruction::CreateReturn());
        }
        function.setTemporaryCount(m_globalInit.nextTemporaryId);
        builder.finish(function);
        m_module.setGlobalInit(std::move(function));
        m_globalInit.function.reset();
    }

    void IREmitter::registerPendingExterns()
    {
        for (const auto functionType : m_pendingExternDefinitions)
        {
            registerExternDefinition(m_semanticContext.getFunctionDefinition(functionType));
        }
    }

    void IREmitter::addRequiredPreludeTypes()
    {
        CARACAL_ZONE_NAMED("finish.addRequiredPreludeTypes");
        for (const auto requiredType : m_semanticContext.requiredPreludeTypes())
        {
            const auto& definition = m_semanticContext.getTypeDefinition(requiredType);
            RegisterSpecialization(m_module, m_semanticContext, definition);
            m_module.addType(MakeTypeDeclaration(definition));
        }
    }

    void IREmitter::addTypeDeclarations()
    {
        CARACAL_ZONE_NAMED("finish.addTypeDeclarations");
        for (size_t typeIndex = m_semanticContext.preludeTypeDefinitionCount(); typeIndex < m_semanticContext.typeDefinitions().size(); ++typeIndex)
        {
            const auto& definition = m_semanticContext.typeDefinitions()[typeIndex];
            if (definition.definitionNode().index == InvalidNodeIndex
                || definition.type().kind() == TypeKind::Builtin
                || definition.type() == Type::Undefined()
                || definition.isTemplate()
                || definition.containsAnyTypeParameter()
                || definition.isCheckOnly())
            {
                continue;
            }

            RegisterSpecialization(m_module, m_semanticContext, definition);
            m_module.addType(MakeTypeDeclaration(definition));
        }
    }

    // array types have no TypeDeclaration, the printer needs their canonical names
    void IREmitter::registerArrayTypes()
    {
        CARACAL_ZONE_NAMED("finish.registerArrayTypes");
        for (const auto arrayType : m_semanticContext.arrayTypes())
        {
            m_module.registerTypeName(arrayType, std::string(m_semanticContext.getNameByType(arrayType)));
            m_module.registerArrayType(
                arrayType,
                m_semanticContext.getArrayElementType(arrayType),
                m_semanticContext.getArrayLength(arrayType),
                m_semanticContext.isImmutableSlice(arrayType));
        }
    }

    void IREmitter::addEnumDeclarations()
    {
        CARACAL_ZONE_NAMED("finish.addEnumDeclarations");
        for (const auto& enumDefinition : m_semanticContext.enumDefinitions())
        {
            auto enumDeclaration = EnumDeclaration{ enumDefinition.name(), enumDefinition.type(), enumDefinition.baseType() };
            auto complete = true;
            for (const auto& field : enumDefinition.fields())
            {
                if (field.hasConstantValue())
                {
                    const auto constant = makeEnumConstantValue(enumDefinition.baseType(), field.value());
                    if (!constant.has_value())
                    {
                        complete = false;
                        break;
                    }
                    enumDeclaration.addField(field.name(), constant.value());
                    continue;
                }

                const auto* fieldConstant = tryGetEnumFieldConstant(enumDefinition.type().id(), field.name());
                if (fieldConstant == nullptr)
                {
                    complete = false;
                    break;
                }
                enumDeclaration.addField(field.name(), fieldConstant->constant);
            }

            if (complete)
            {
                m_module.addEnum(std::move(enumDeclaration));
            }
        }
    }
}
