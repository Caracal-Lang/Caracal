#include "SemanticContext.h"


#include <algorithm>
#include <array>
#include <utility>

namespace Caracal
{
    // value, reference, optional value, optional reference
    constexpr int VariantCount = 4;

    [[nodiscard]] static MethodModifier ToMethodModifier(FunctionType functionType)
    {
        switch (functionType)
        {
            case FunctionType::PrivateMethod:
            {
                return MethodModifier::Private;
            }
            case FunctionType::StaticMethod:
            {
                return MethodModifier::Static;
            }
            default:
            {
                return MethodModifier::Public;
            }
        }
    }

    [[nodiscard]] static FunctionType ToFunctionType(MethodModifier modifier)
    {
        switch (modifier)
        {
            case MethodModifier::Public:
                return FunctionType::PublicMethod;
            case MethodModifier::Private:
                return FunctionType::PrivateMethod;
            case MethodModifier::Static:
                return FunctionType::StaticMethod;
            default:
                return FunctionType::None;
        }
    }

    // C.strcmp(cstring, cstring) i32
    [[nodiscard]] static std::string CFunctionSignature(
        const SemanticContext& module,
        const std::string& functionName,
        const std::vector<Type>& parameterTypes,
        Type returnType)
    {
        auto signature = functionName + "(";
        for (size_t index = 0; index < parameterTypes.size(); ++index)
        {
            if (index > 0)
            {
                signature += ", ";
            }

            signature += module.getNameByType(parameterTypes[index]);
        }

        return signature + ") " + std::string(module.getNameByType(returnType));
    }

    [[nodiscard]] static bool CheckCompilerCalledCFunction(
        SemanticContext& module,
        DiagnosticsBag& diagnostics,
        const std::string& symbolName,
        const std::vector<Type>& parameterTypes,
        Type returnType)
    {
        const auto functionName = "C." + symbolName;
        const auto functionType = module.tryGetExternFunctionByFullName(functionName);
        if (functionType == Type::Undefined())
        {
            const auto signature = CFunctionSignature(module, functionName, parameterTypes, returnType);
            diagnostics.addPreludeCFunctionMissingError(symbolName, signature);
            return false;
        }

        const auto& definition = module.getFunctionDefinition(functionType);
        const auto& parameters = definition.parameters();
        auto matches = parameters.size() == parameterTypes.size()
            && definition.returnTypes().size() == 1
            && definition.returnTypes().front() == returnType;
        for (size_t index = 0; matches && index < parameterTypes.size(); ++index)
        {
            if (parameters[index].type() != parameterTypes[index])
            {
                matches = false;
            }
        }

        if (!matches)
        {
            const auto signature = CFunctionSignature(module, functionName, parameterTypes, returnType);
            diagnostics.addPreludeCFunctionMismatchError(functionName, signature);
            return false;
        }

        // the compiler emits calls to it, so the binding must carry required = true
        for (const auto requiredType : module.requiredExternFunctions())
        {
            if (requiredType == functionType)
            {
                return true;
            }
        }

        diagnostics.addPreludeCFunctionWithoutRequiredError(functionName);
        return false;
    }

    SemanticContext SemanticContext::WithBuiltins() noexcept
    {
        SemanticContext module{};
        module.createBuiltinType(Type::CVariadic(), "...", false);
        module.createBuiltinType(Type::Function(), "function", false);
        module.createBuiltinType(Type::Discard(), "discard", false);
        module.createBuiltinType(Type::Undefined(), "undefined", false);
        module.createBuiltinType(Type::Void(), "void", false);

        return module;
    }

    bool SemanticContext::finalizePrelude(bool preludeWasLoaded, DiagnosticsBag& diagnostics) noexcept
    {
        if (preludeWasLoaded)
        {
            const auto& wellKnownTypes = wellKnown();
            const std::array<std::pair<Type, std::string_view>, 8> neededTypes{ {
                { wellKnownTypes.boolean, "bool" },
                { wellKnownTypes.u8, "u8" },
                { wellKnownTypes.i32, "i32" },
                { wellKnownTypes.i64, "i64" },
                { wellKnownTypes.f32, "f32" },
                { wellKnownTypes.cstring, "cstring" },
                { wellKnownTypes.rawptr, "rawptr" },
                { wellKnownTypes.string, "string" } } };

            auto hasNeededTypes = true;
            for (const auto& [type, typeName] : neededTypes)
            {
                if (type == Type::Undefined())
                {
                    diagnostics.addPreludeTypeMissingError(std::string(typeName));
                    hasNeededTypes = false;
                }
            }

            if (!hasNeededTypes)
            {
                return false;
            }

            // the compiler emits calls to these bindings itself
            auto hasCalledCFunctions = CheckCompilerCalledCFunction(*this, diagnostics, "calloc", { wellKnownTypes.i64, wellKnownTypes.i64 }, wellKnownTypes.rawptr);
            hasCalledCFunctions &= CheckCompilerCalledCFunction(*this, diagnostics, "realloc", { wellKnownTypes.rawptr, wellKnownTypes.i64 }, wellKnownTypes.rawptr);
            hasCalledCFunctions &= CheckCompilerCalledCFunction(*this, diagnostics, "memmove", { wellKnownTypes.rawptr, wellKnownTypes.rawptr, wellKnownTypes.i64 }, wellKnownTypes.rawptr);
            hasCalledCFunctions &= CheckCompilerCalledCFunction(*this, diagnostics, "strcmp", { wellKnownTypes.cstring, wellKnownTypes.cstring }, wellKnownTypes.i32);
            if (!hasCalledCFunctions)
            {
                return false;
            }

            // slice() returns a read-only view of the string's bytes
            auto& stringDefinition = getTypeDefinition(wellKnownTypes.string);
            const auto immutableByteSlice = getOrCreateArrayType(TypeKind::Slice, wellKnownTypes.u8, 0, true);
            auto sliceParameters = std::vector<Parameter>{};
            sliceParameters.emplace_back(ImplicitThisName, wellKnownTypes.string.toReference());
            auto& sliceDefinition = createMethod(stringDefinition, MethodModifier::Public, "slice", sliceParameters, { immutableByteSlice });
            sliceDefinition.setFunctionType(FunctionType::Intrinsic);
            sliceDefinition.setIntrinsicKind(IntrinsicKind::ArraySlice);

            // toCString() returns the string's bytes as a nul terminated cstring for C calls
            auto toCStringParameters = std::vector<Parameter>{};
            toCStringParameters.emplace_back(ImplicitThisName, wellKnownTypes.string.toReference());
            auto& toCStringDefinition = createMethod(stringDefinition, MethodModifier::Public, "toCString", toCStringParameters, { wellKnownTypes.cstring });
            toCStringDefinition.setFunctionType(FunctionType::Intrinsic);
            toCStringDefinition.setIntrinsicKind(IntrinsicKind::StringToCString);
        }

        // prelude definitions only lower on demand, the boundary lets the lowerer skip them
        m_preludeFunctionDefinitionCount = m_functionDefinitions.size();
        m_preludeTypeDefinitionCount = m_typeDefinitions.size();

        m_nextId = std::max(m_nextId, 2000);
        return true;
    }

    const OverloadSet* SemanticContext::tryGetOverloadSet(std::string_view functionName) const noexcept
    {
        if (const auto result = m_overloadSetsByName.find(functionName); result != m_overloadSetsByName.end())
        {
            return &result->second;
        }

        return nullptr;
    }

    EnumDefinition& SemanticContext::getEnumDefinition(Type type) noexcept
    {
        static auto invalidEnum = EnumDefinition{ Type::Undefined(), std::string("???") };

        auto baseType = type.toBaseType();
        auto id = baseType.id();
        if (const auto index = m_enumDefinitionIndexById.find(id); index != m_enumDefinitionIndexById.end())
            return m_enumDefinitions.at(index->second);
        else
            return invalidEnum;
    }

    TypeDefinition& SemanticContext::getTypeDefinition(Type type) noexcept
    {
        static auto invalidType = TypeDefinition{ Type::Undefined(), std::string("???") };

        auto baseType = type.toBaseType();
        auto id = baseType.id();
        if (const auto index = m_typeDefinitionIndexById.find(id); index != m_typeDefinitionIndexById.end())
            return m_typeDefinitions.at(index->second);
        else
            return invalidType;
    }

    const TypeDefinition& SemanticContext::getTypeDefinition(Type type) const noexcept
    {
        static const auto invalidType = TypeDefinition{ Type::Undefined(), std::string("???") };

        if (const auto index = m_typeDefinitionIndexById.find(type.toBaseType().id()); index != m_typeDefinitionIndexById.end())
        {
            return m_typeDefinitions.at(index->second);
        }

        return invalidType;
    }

    const OperatorSignature* SemanticContext::tryGetOperatorSignature(Type type, BinaryOperatorKind operation) const noexcept
    {
        if (!type.isBaseType())
        {
            return nullptr;
        }

        const auto index = m_typeDefinitionIndexById.find(type.id());
        if (index == m_typeDefinitionIndexById.end())
        {
            return nullptr;
        }

        return m_typeDefinitions.at(index->second).tryGetOperatorSignature(operation);
    }

    const OperatorSignature* SemanticContext::tryGetOperatorSignature(Type type, UnaryOperatorKind operation) const noexcept
    {
        if (!type.isBaseType())
        {
            return nullptr;
        }

        const auto index = m_typeDefinitionIndexById.find(type.id());
        if (index == m_typeDefinitionIndexById.end())
        {
            return nullptr;
        }

        return m_typeDefinitions.at(index->second).tryGetOperatorSignature(operation);
    }

    FunctionDefinition& SemanticContext::getFunctionDefinition(Type type) noexcept
    {
        static auto invalidFunction = FunctionDefinition{ Type::Undefined(), Type::Undefined(), FunctionType::None, std::string("???"), std::string("???"), false };

        auto id = type.id();
        if (const auto index = m_functionDefinitionIndexById.find(id); index != m_functionDefinitionIndexById.end())
            return m_functionDefinitions.at(index->second);
        else
            return invalidFunction;
    }

    const FunctionDefinition* SemanticContext::tryGetFunctionDefinition(Type type) const noexcept
    {
        if (const auto index = m_functionDefinitionIndexById.find(type.id()); index != m_functionDefinitionIndexById.end())
            return &m_functionDefinitions.at(index->second);

        return nullptr;
    }

    Type SemanticContext::tryGetTypeByName(std::string_view name) const noexcept
    {
        if (const auto result = m_nameToTypes.find(name); result != m_nameToTypes.end())
            return result->second;

        return Type::Undefined();
    }

    std::string_view SemanticContext::getNameByType(Type type) const noexcept
    {
        auto baseType = type.toBaseType();
        auto id = baseType.id();
        if (m_typeNames.contains(id))
            return m_typeNames.at(id);
        else
            return std::string_view("undefined");
    }

    [[nodiscard]] static std::string BuildArrayTypeName(
        TypeKind arrayKind,
        const std::string& elementName,
        i32 length,
        bool immutableSlice)
    {
        auto name = "[" + elementName;
        if (immutableSlice)
        {
            name = "const " + name;
        }
        if (arrayKind == TypeKind::FixedArray)
        {
            name += "; " + std::to_string(length);
        }
        else if (arrayKind == TypeKind::DynamicArray)
        {
            name += "; _";
        }

        name += "]";
        return name;
    }

    size_t ArrayTypeKeyHash::operator()(const ArrayTypeKey& key) const noexcept
    {
        auto hash = static_cast<size_t>(static_cast<u32>(key.elementId)) * 1000003u;
        hash ^= static_cast<size_t>(static_cast<u32>(key.length)) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        hash ^= static_cast<size_t>(key.kind) * 31u + static_cast<size_t>(key.isImmutableSlice);
        return hash;
    }

    size_t GenericSpecializationHash::operator()(const GenericSpecialization& key) const noexcept
    {
        auto hash = static_cast<size_t>(static_cast<u32>(key.templateId)) * 1000003u;
        for (const auto typeArgumentId : key.typeArgumentIds)
        {
            hash ^= static_cast<size_t>(static_cast<u32>(typeArgumentId)) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        }
        return hash;
    }

    [[nodiscard]] static ArrayTypeKey CreateArrayTypeKey(
        TypeKind arrayKind,
        Type elementType,
        i32 length,
        bool immutableSlice) noexcept
    {
        auto keyLength = 0;
        if (arrayKind == TypeKind::FixedArray)
        {
            keyLength = length;
        }

        return ArrayTypeKey{ arrayKind, elementType.id(), keyLength, immutableSlice };
    }

    Type SemanticContext::getOrCreateArrayType(TypeKind arrayKind, Type elementType, i32 length, bool immutableSlice) noexcept
    {
        const auto key = CreateArrayTypeKey(arrayKind, elementType, length, immutableSlice);
        if (const auto existing = m_arrayTypesByKey.find(key); existing != m_arrayTypesByKey.end())
        {
            return existing->second;
        }

        auto arrayId = m_nextId += VariantCount;
        auto arrayType = Type{ arrayId, arrayKind };
        auto elementName = std::string(getNameByType(elementType));
        if (elementType.isReference())
        {
            elementName = "ref " + elementName;
        }
        m_typeNames.try_emplace(arrayId, BuildArrayTypeName(arrayKind, elementName, length, immutableSlice));
        m_arrayTypesByKey.emplace(key, arrayType);
        m_arrayTypeInfoById.try_emplace(arrayId, ArrayTypeInfo{ elementType, length, immutableSlice });
        m_arrayTypes.push_back(arrayType);

        return arrayType;
    }

    bool SemanticContext::isImmutableSlice(Type type) const noexcept
    {
        const auto id = type.toBaseType().id();
        if (const auto info = m_arrayTypeInfoById.find(id); info != m_arrayTypeInfoById.end())
        {
            return info->second.isImmutableSlice;
        }

        return false;
    }

    Type SemanticContext::tryGetMutableSliceType(Type immutableSlice) const noexcept
    {
        const auto key = CreateArrayTypeKey(TypeKind::Slice, getArrayElementType(immutableSlice), 0, false);
        if (const auto existing = m_arrayTypesByKey.find(key); existing != m_arrayTypesByKey.end())
        {
            return existing->second;
        }

        return Type::Undefined();
    }

    Type SemanticContext::getArrayElementType(Type type) const noexcept
    {
        const auto id = type.toBaseType().id();
        if (const auto info = m_arrayTypeInfoById.find(id); info != m_arrayTypeInfoById.end())
        {
            return info->second.elementType;
        }

        return Type::Undefined();
    }

    i32 SemanticContext::getArrayLength(Type type) const noexcept
    {
        const auto id = type.toBaseType().id();
        if (const auto info = m_arrayTypeInfoById.find(id); info != m_arrayTypeInfoById.end())
        {
            return info->second.length;
        }

        return 0;
    }

    bool SemanticContext::isPreludeFunctionDefinition(Type functionType) const noexcept
    {
        const auto index = m_functionDefinitionIndexById.find(functionType.toBaseType().id());
        if (index == m_functionDefinitionIndexById.end())
        {
            return false;
        }

        return index->second < m_preludeFunctionDefinitionCount;
    }

    bool SemanticContext::isPreludeTypeDefinition(Type type) const noexcept
    {
        const auto index = m_typeDefinitionIndexById.find(type.toBaseType().id());
        if (index == m_typeDefinitionIndexById.end())
        {
            return false;
        }

        return index->second < m_preludeTypeDefinitionCount;
    }

    void SemanticContext::markPreludeTypeRequired(Type type) noexcept
    {
        const auto baseType = type.toBaseType();
        if (baseType.kind() != TypeKind::Type || !isPreludeTypeDefinition(baseType))
        {
            return;
        }

        for (const auto existing : m_requiredPreludeTypes)
        {
            if (existing == baseType)
            {
                return;
            }
        }
        m_requiredPreludeTypes.push_back(baseType);

        for (const auto& field : getTypeDefinition(baseType).fields())
        {
            markPreludeTypeRequired(field.type());
        }
    }

    void SemanticContext::markExternRequired(Type functionType) noexcept
    {
        for (const auto existing : m_requiredExternFunctions)
        {
            if (existing == functionType)
            {
                return;
            }
        }

        m_requiredExternFunctions.push_back(functionType);
    }

    Type SemanticContext::tryGetExternFunctionByFullName(std::string_view fullName) const noexcept
    {
        for (const auto& definition : m_functionDefinitions)
        {
            if (definition.symbolName().has_value() && definition.fullName() == fullName)
            {
                return definition.type();
            }
        }

        return Type::Undefined();
    }

    Type SemanticContext::tryGetOrCreateArrayIntrinsic(Type arrayType, std::string_view methodName) noexcept
    {
        const auto baseArrayType = arrayType.toBaseType();
        const auto elementType = getArrayElementType(baseArrayType);
        if (elementType == Type::Undefined())
        {
            return Type::Undefined();
        }

        auto fullMethodName = std::string(getNameByType(baseArrayType)) + "." + std::string(methodName);
        if (const auto existing = m_arrayIntrinsicsByFullName.find(fullMethodName); existing != m_arrayIntrinsicsByFullName.end())
        {
            return existing->second;
        }


        // TODO replace the following code once we got generics + array prelude
        // lazily add the intrinsics for this array type
        auto parameters = std::vector<Parameter>{};
        auto returnTypes = std::vector<Type>{};
        if (methodName == "at")
        {
            parameters.emplace_back(ImplicitThisName, baseArrayType.toReference());
            parameters.emplace_back("index", m_wellKnownTypes.i32);
            returnTypes.push_back(elementType);
        }
        else if (methodName == "set")
        {
            parameters.emplace_back(ImplicitThisName, baseArrayType.toReference());
            parameters.emplace_back("index", m_wellKnownTypes.i32);
            parameters.emplace_back("value", elementType);
            returnTypes.push_back(Type::Void());
        }
        else if (methodName == "add" && baseArrayType.kind() == TypeKind::DynamicArray)
        {
            parameters.emplace_back(ImplicitThisName, baseArrayType.toReference());
            parameters.emplace_back("value", elementType);
            returnTypes.push_back(Type::Void());
        }
        else if (methodName == "remove" && baseArrayType.kind() == TypeKind::DynamicArray)
        {
            parameters.emplace_back(ImplicitThisName, baseArrayType.toReference());
            parameters.emplace_back("index", m_wellKnownTypes.i32);
            returnTypes.push_back(Type::Void());
        }
        else if (methodName == "slice" && baseArrayType.kind() != TypeKind::Slice)
        {
            parameters.emplace_back(ImplicitThisName, baseArrayType.toReference());
            returnTypes.push_back(getOrCreateArrayType(TypeKind::Slice, elementType, 0));
        }
        else
        {
            return Type::Undefined();
        }

        auto methodId = m_nextId += VariantCount;
        auto methodType = Type{ methodId, TypeKind::Method };
        m_functionDefinitions.emplace_back(methodType, baseArrayType, FunctionType::Intrinsic, std::string(methodName), fullMethodName, false, parameters, returnTypes);
        if (methodName == "at")
        {
            m_functionDefinitions.back().setIntrinsicKind(IntrinsicKind::ArrayAt);
        }
        else if (methodName == "set")
        {
            m_functionDefinitions.back().setIntrinsicKind(IntrinsicKind::ArraySet);
        }
        else if (methodName == "add")
        {
            m_functionDefinitions.back().setIntrinsicKind(IntrinsicKind::ArrayAdd);
        }
        else if (methodName == "remove")
        {
            m_functionDefinitions.back().setIntrinsicKind(IntrinsicKind::ArrayRemove);
        }
        else if (methodName == "slice")
        {
            m_functionDefinitions.back().setIntrinsicKind(IntrinsicKind::ArraySlice);
        }
        else
        {
            TODO("Unhandled array intrinsic method");
        }
        m_functionDefinitionIndexById.try_emplace(methodId, m_functionDefinitions.size() - 1);
        m_arrayIntrinsicsByFullName.try_emplace(std::move(fullMethodName), methodType);

        return methodType;
    }

    EnumDefinition& SemanticContext::createEnum(std::string_view name) noexcept
    {
        auto enumName = std::string(name);
        auto enumId = m_nextId += VariantCount;
        auto valueType = Type{ enumId, TypeKind::Enum };
        m_typeNames.try_emplace(enumId, enumName);
        m_nameToTypes.try_emplace(enumName, valueType);
        m_enumDefinitions.emplace_back(valueType, enumName);
        m_enumDefinitionIndexById.try_emplace(enumId, m_enumDefinitions.size() - 1);

        return m_enumDefinitions.back();
    }

    TypeDefinition& SemanticContext::createType(std::string_view name) noexcept
    {
        auto typeName = std::string(name);
        auto typeId = m_nextId += VariantCount;
        auto valueType = Type{ typeId, TypeKind::Type };
        m_typeNames.try_emplace(typeId, typeName);
        m_nameToTypes.try_emplace(typeName, valueType);
        m_typeDefinitions.emplace_back(valueType, typeName);
        m_typeDefinitionIndexById.try_emplace(typeId, m_typeDefinitions.size() - 1);

        return m_typeDefinitions.back();
    }

    Type SemanticContext::createTypeParameter(std::string_view name) noexcept
    {
        auto typeId = m_nextId += VariantCount;
        m_typeNames.try_emplace(typeId, std::string(name));

        return Type{ typeId, TypeKind::TypeParameter };
    }

    void SemanticContext::setTypeParameters(FunctionDefinition& definition, std::vector<Type> typeParameters) noexcept
    {
        auto& data = m_genericFunctionData.emplace_back();
        data.typeParameters = std::move(typeParameters);
        definition.setGenericData(GenericKind::Template, static_cast<i32>(m_genericFunctionData.size() - 1));
    }

    void SemanticContext::setSpecialization(FunctionDefinition& definition, Type templateType, std::vector<Type> typeArguments) noexcept
    {
        auto& data = m_genericFunctionData.emplace_back();
        data.templateType = templateType;
        data.typeArguments = std::move(typeArguments);
        definition.setGenericData(GenericKind::Specialization, static_cast<i32>(m_genericFunctionData.size() - 1));
    }

    const GenericFunctionData& SemanticContext::genericFunctionData(const FunctionDefinition& definition) const noexcept
    {
        static const auto notGeneric = GenericFunctionData{};

        if (definition.genericDataIndex() < 0)
        {
            return notGeneric;
        }
        return m_genericFunctionData[static_cast<size_t>(definition.genericDataIndex())];
    }

    [[nodiscard]] static GenericSpecialization CreateGenericSpecialization(Type templateType, const std::vector<Type>& typeArguments) noexcept
    {
        auto genericSpecialization = GenericSpecialization{ templateType.id(), {} };
        genericSpecialization.typeArgumentIds.reserve(typeArguments.size());
        for (const auto typeArgument : typeArguments)
        {
            genericSpecialization.typeArgumentIds.push_back(typeArgument.id());
        }

        return genericSpecialization;
    }

    Type SemanticContext::tryGetSpecialization(Type templateType, const std::vector<Type>& typeArguments) const noexcept
    {
        if (const auto existing = m_genericSpecializations.find(CreateGenericSpecialization(templateType, typeArguments)); existing != m_genericSpecializations.end())
        {
            return existing->second;
        }

        return Type::Undefined();
    }

    // for example T turns into i32, ref T turns into ref i32
    // [T; 4] for i32 becomes [i32; 4]
    Type SemanticContext::specializeType(
        Type type,
        const std::vector<Type>& typeParameters,
        const std::vector<Type>& typeArguments) noexcept
    {
        const auto baseType = type.toBaseType();
        auto specialized = baseType;
        if (baseType.kind() == TypeKind::TypeParameter)
        {
            const auto found = std::ranges::find(typeParameters, baseType);
            if (found != typeParameters.end())
            {
                specialized = typeArguments[static_cast<size_t>(found - typeParameters.begin())];
            }
        }
        else if (IsArrayKind(baseType.kind()))
        {
            const auto elementType = getArrayElementType(baseType);
            const auto specializedElement = specializeType(elementType, typeParameters, typeArguments);
            if (specializedElement == Type::Undefined())
            {
                specialized = Type::Undefined();
            }
            else if (specializedElement != elementType)
            {
                specialized = getOrCreateArrayType(baseType.kind(), specializedElement, getArrayLength(baseType), isImmutableSlice(baseType));
            }
        }
        else if (baseType.kind() == TypeKind::Type && getTypeDefinition(baseType).containsAnyTypeParameter())
        {
            specialized = specializeTypeSpecialization(baseType, typeParameters, typeArguments);
        }

        if (specialized == baseType)
        {
            return type;
        }
        if (type.isReference())
        {
            specialized = specialized.toReference();
        }
        if (type.isOptional())
        {
            specialized = specialized.toOptional();
        }
        return specialized;
    }

    Type SemanticContext::specializeTypeSpecialization(
        Type typeSpecialization,
        const std::vector<Type>& typeParameters,
        const std::vector<Type>& typeArguments) noexcept
    {
        const auto& specializationData = genericTypeData(getTypeDefinition(typeSpecialization));
        const auto templateType = specializationData.templateType;
        const auto genericArguments = specializationData.typeArguments;

        auto specializedArguments = std::vector<Type>{};
        for (const auto genericArgument : genericArguments)
        {
            const auto specializedArgument = specializeType(genericArgument, typeParameters, typeArguments);
            if (specializedArgument == Type::Undefined())
            {
                return Type::Undefined();
            }
            specializedArguments.push_back(specializedArgument);
        }

        return getOrCreateTypeSpecialization(templateType, std::move(specializedArguments));
    }

    void SemanticContext::appendSpecializedParameters(
        std::vector<Parameter>& parameters,
        std::span<const Parameter> templateParameters,
        const std::vector<Type>& typeParameters,
        const std::vector<Type>& typeArguments) noexcept
    {
        for (const auto& parameter : templateParameters)
        {
            auto& specialized = parameters.emplace_back(
                parameter.name(),
                specializeType(parameter.type(), typeParameters, typeArguments),
                parameter.defaultValue());
            specialized.setDefaultValueNode(parameter.defaultValueNode());
        }
    }

    std::vector<Type> SemanticContext::specializeTypes(
        std::span<const Type> types,
        const std::vector<Type>& typeParameters,
        const std::vector<Type>& typeArguments) noexcept
    {
        auto specialized = std::vector<Type>{};
        for (const auto type : types)
        {
            specialized.push_back(specializeType(type, typeParameters, typeArguments));
        }

        return specialized;
    }

    Type SemanticContext::createSpecialization(Type templateType, std::vector<Type> typeArguments) noexcept
    {
        // specializeType can create functions and move each FunctionDefinition
        const auto templateDefinition = getFunctionDefinition(templateType);
        const auto typeParameters = genericFunctionData(templateDefinition).typeParameters;
        auto name = specializationName(templateDefinition.fullName(), typeArguments);

        auto parameters = std::vector<Parameter>{};
        appendSpecializedParameters(parameters, templateDefinition.parameters(), typeParameters, typeArguments);
        auto returnTypes = specializeTypes(templateDefinition.returnTypes(), typeParameters, typeArguments);

        const auto definitionNode = templateDefinition.definitionNode();
        auto genericSpecialization = CreateGenericSpecialization(templateType, typeArguments);

        auto kind = TypeKind::Function;
        auto shortName = name;
        const auto parentType = templateDefinition.parentType();
        if (parentType != Type::Undefined())
        {
            kind = TypeKind::Method;
            shortName = specializationName(templateDefinition.name(), typeArguments);
        }

        const auto functionType = Type{ m_nextId += VariantCount, kind };
        auto& definition = m_functionDefinitions.emplace_back(
            functionType,
            parentType,
            templateDefinition.functionType(),
            shortName,
            name,
            false,
            std::move(parameters),
            std::move(returnTypes));
        m_functionDefinitionIndexById.try_emplace(functionType.id(), m_functionDefinitions.size() - 1);
        definition.setDefinitionNode(definitionNode);
        setSpecialization(definition, templateType, std::move(typeArguments));
        m_genericSpecializations.emplace(std::move(genericSpecialization), functionType);

        return functionType;
    }

    // the parameters of createSpecialization, with no function specialization
    std::vector<Parameter> SemanticContext::specializedParameters(Type templateType, const std::vector<Type>& typeArguments) noexcept
    {
        // specializeType can create functions and move each FunctionDefinition
        const auto templateDefinition = getFunctionDefinition(templateType);
        const auto typeParameters = genericFunctionData(templateDefinition).typeParameters;
        auto parameters = std::vector<Parameter>{};
        appendSpecializedParameters(parameters, templateDefinition.parameters(), typeParameters, typeArguments);
        return parameters;
    }

    std::string SemanticContext::specializationName(const std::string& templateName, const std::vector<Type>& typeArguments) const
    {
        auto typeArgumentNames = std::vector<std::string>{};
        for (const auto typeArgument : typeArguments)
        {
            typeArgumentNames.emplace_back(getNameByType(typeArgument));
        }

        return specializationName(templateName, typeArgumentNames);
    }

    std::string SemanticContext::specializationName(const std::string& templateName, const std::vector<std::string>& typeArgumentNames)
    {
        auto name = templateName + "'";
        for (size_t position = 0; position < typeArgumentNames.size(); ++position)
        {
            if (position > 0)
            {
                name += ",";
            }
            name += typeArgumentNames[position];
        }

        return name;
    }

    std::string SemanticContext::nameWithReplacedTypeParameters(Type type, const std::vector<Type>& typeParameters, const std::vector<std::string>& typeArgumentNames) const
    {
        const auto baseType = type.toBaseType();
        const auto typeParameter = std::ranges::find(typeParameters, baseType);
        auto name = std::string{};
        if (typeParameter != typeParameters.end())
        {
            name = typeArgumentNames[static_cast<size_t>(typeParameter - typeParameters.begin())];
        }
        else if (IsArrayKind(baseType.kind()))
        {
            const auto elementName = nameWithReplacedTypeParameters(getArrayElementType(baseType), typeParameters, typeArgumentNames);
            name = BuildArrayTypeName(baseType.kind(), elementName, getArrayLength(baseType), isImmutableSlice(baseType));
        }
        else if (baseType.kind() == TypeKind::Type && getTypeDefinition(baseType).isSpecialization())
        {
            const auto& data = genericTypeData(getTypeDefinition(baseType));
            auto argumentNames = std::vector<std::string>{};
            for (const auto typeArgument : data.typeArguments)
            {
                argumentNames.push_back(nameWithReplacedTypeParameters(typeArgument, typeParameters, typeArgumentNames));
            }
            name = specializationName(getTypeDefinition(data.templateType).name(), argumentNames);
        }
        else
        {
            name = std::string(getNameByType(baseType));
        }

        if (type.isReference())
        {
            name = "ref " + name;
        }
        return name;
    }

    void SemanticContext::setTypeParameters(TypeDefinition& definition, std::vector<Type> typeParameters) noexcept
    {
        auto& data = m_genericTypeData.emplace_back();
        data.typeParameters = std::move(typeParameters);
        definition.setGenericData(GenericKind::Template, static_cast<i32>(m_genericTypeData.size() - 1));
    }

    const GenericTypeData& SemanticContext::genericTypeData(const TypeDefinition& definition) const noexcept
    {
        static const auto notGeneric = GenericTypeData{};

        if (definition.genericDataIndex() < 0)
        {
            return notGeneric;
        }
        return m_genericTypeData[static_cast<size_t>(definition.genericDataIndex())];
    }

    void SemanticContext::setTemplateSignatures(const TypeDefinition& definition, std::vector<Parameter> constructorParameters) noexcept
    {
        const auto dataIndex = static_cast<size_t>(definition.genericDataIndex());
        m_genericTypeData[dataIndex].constructorParameters = std::move(constructorParameters);
        m_genericTypeData[dataIndex].hasSignatures = true;

        const auto specializations = m_genericTypeData[dataIndex].specializations;
        for (const auto specialization : specializations)
        {
            createTypeSpecializationStubs(specialization);
        }
    }

    void SemanticContext::setTemplateFields(const TypeDefinition& definition) noexcept
    {
        const auto dataIndex = static_cast<size_t>(definition.genericDataIndex());
        m_genericTypeData[dataIndex].hasFields = true;

        const auto specializations = m_genericTypeData[dataIndex].specializations;
        for (const auto specialization : specializations)
        {
            createTypeSpecializationFields(specialization);
        }
    }

    void SemanticContext::setSelfContainingMembers(const TypeDefinition& definition, std::vector<size_t> fieldPositions, std::vector<size_t> constructorParameterPositions) noexcept
    {
        auto& data = m_genericTypeData[static_cast<size_t>(definition.genericDataIndex())];
        data.selfContainingFields = std::move(fieldPositions);
        data.selfContainingConstructorParameters = std::move(constructorParameterPositions);
    }

    void SemanticContext::setNestingFields(const TypeDefinition& definition, std::vector<size_t> fieldPositions) noexcept
    {
        m_genericTypeData[static_cast<size_t>(definition.genericDataIndex())].nestingFields = std::move(fieldPositions);
    }

    void SemanticContext::addTemplateMethod(const TypeDefinition& definition, Type method) noexcept
    {
        m_genericTypeData[static_cast<size_t>(definition.genericDataIndex())].methods.push_back(method);
    }

    Type SemanticContext::tryGetTypeSpecialization(Type templateType, const std::vector<Type>& typeArguments) const noexcept
    {
        if (const auto existing = m_typeSpecializations.find(CreateGenericSpecialization(templateType, typeArguments)); existing != m_typeSpecializations.end())
        {
            return existing->second;
        }

        return Type::Undefined();
    }

    Type SemanticContext::createTypeSpecialization(Type templateType, std::vector<Type> typeArguments) noexcept
    {
        const auto& templateDefinition = getTypeDefinition(templateType);
        const auto definitionNode = templateDefinition.definitionNode();
        const auto templateDataIndex = static_cast<size_t>(templateDefinition.genericDataIndex());
        const auto name = specializationName(templateDefinition.name(), typeArguments);
        auto genericSpecialization = CreateGenericSpecialization(templateType, typeArguments);
        const auto typeArgumentsContainTypeParameter = containsAnyTypeParameter(typeArguments);

        auto& data = m_genericTypeData.emplace_back();
        data.templateType = templateType;
        data.typeArguments = std::move(typeArguments);

        auto& definition = createType(name);
        definition.setDefinitionNode(definitionNode);
        definition.setGenericData(GenericKind::Specialization, static_cast<i32>(m_genericTypeData.size() - 1));
        if (typeArgumentsContainTypeParameter)
        {
            definition.setContainsAnyTypeParameter();
        }
        const auto specialization = definition.type();
        m_typeSpecializations.emplace(std::move(genericSpecialization), specialization);
        m_genericTypeData[templateDataIndex].specializations.push_back(specialization);

        return specialization;
    }

    Type SemanticContext::getOrCreateTypeSpecialization(Type templateType, std::vector<Type> typeArguments) noexcept
    {
        const auto existing = tryGetTypeSpecialization(templateType, typeArguments);
        if (existing != Type::Undefined())
        {
            return existing;
        }

        const auto specialization = createTypeSpecialization(templateType, std::move(typeArguments));
        const auto& templateData = genericTypeData(getTypeDefinition(templateType));
        const auto hasSignatures = templateData.hasSignatures;
        if (templateData.hasFields)
        {
            createTypeSpecializationFields(specialization);
        }
        if (hasSignatures)
        {
            createTypeSpecializationStubs(specialization);
        }
        return specialization;
    }

    // Box'T with Undefined for T
    // a field of type T has the type Undefined
    Type SemanticContext::createCheckOnlySpecialization(Type templateType) noexcept
    {
        const auto& templateDefinition = getTypeDefinition(templateType);
        const auto definitionNode = templateDefinition.definitionNode();
        const auto typeParameters = genericTypeData(templateDefinition).typeParameters;
        const auto name = specializationName(templateDefinition.name(), typeParameters);

        auto& data = m_genericTypeData.emplace_back();
        data.templateType = templateType;
        data.typeArguments = std::vector<Type>(typeParameters.size(), Type::Undefined());

        auto& definition = createType(name);
        definition.setDefinitionNode(definitionNode);
        definition.setGenericData(GenericKind::Specialization, static_cast<i32>(m_genericTypeData.size() - 1));
        definition.setCheckOnly();
        const auto checkOnlySpecialization = definition.type();
        createTypeSpecializationFields(checkOnlySpecialization);
        createTypeSpecializationStubs(checkOnlySpecialization);
        return checkOnlySpecialization;
    }

    // T, [T; 2] and Box'T contain a type parameter
    // Box for Box'i32 and ref Box'i32, else Undefined
    Type SemanticContext::templateOf(Type type) const noexcept
    {
        const auto baseType = type.toBaseType();
        if (baseType.kind() != TypeKind::Type)
        {
            return Type::Undefined();
        }

        const auto& definition = getTypeDefinition(baseType);
        if (!definition.isSpecialization())
        {
            return Type::Undefined();
        }

        return genericTypeData(definition).templateType;
    }

    bool SemanticContext::containsAnyTypeParameter(Type type) const noexcept
    {
        const auto baseType = type.toBaseType();
        if (baseType.kind() == TypeKind::TypeParameter)
        {
            return true;
        }
        if (IsArrayKind(baseType.kind()))
        {
            return containsAnyTypeParameter(getArrayElementType(baseType));
        }
        if (baseType.kind() == TypeKind::Type)
        {
            return getTypeDefinition(baseType).containsAnyTypeParameter();
        }

        return false;
    }

    bool SemanticContext::containsAnyTypeParameter(std::span<const Type> types) const noexcept
    {
        for (const auto type : types)
        {
            if (containsAnyTypeParameter(type))
            {
                return true;
            }
        }

        return false;
    }

    // T, [T; 2] and Box'T contain T
    bool SemanticContext::containsTypeParameter(Type type, Type typeParameter) const noexcept
    {
        const auto baseType = type.toBaseType();
        if (baseType == typeParameter)
        {
            return true;
        }
        if (IsArrayKind(baseType.kind()))
        {
            return containsTypeParameter(getArrayElementType(baseType), typeParameter);
        }
        if (baseType.kind() != TypeKind::Type || !getTypeDefinition(baseType).isSpecialization())
        {
            return false;
        }

        for (const auto typeArgument : genericTypeData(getTypeDefinition(baseType)).typeArguments)
        {
            if (containsTypeParameter(typeArgument, typeParameter))
            {
                return true;
            }
        }
        return false;
    }

    std::vector<Type> SemanticContext::typeSpecializationsOf(Type templateType) const
    {
        return genericTypeData(getTypeDefinition(templateType)).specializations;
    }

    void SemanticContext::createTypeSpecializationFields(Type specialization) noexcept
    {
        const auto dataIndex = static_cast<size_t>(getTypeDefinition(specialization).genericDataIndex());
        if (m_genericTypeData[dataIndex].hasFields)
        {
            return;
        }

        const auto templateType = m_genericTypeData[dataIndex].templateType;
        const auto typeArguments = m_genericTypeData[dataIndex].typeArguments;
        const auto templateFields = getTypeDefinition(templateType).fields();
        const auto& templateData = genericTypeData(getTypeDefinition(templateType));
        const auto typeParameters = templateData.typeParameters;
        const auto selfContainingFields = templateData.selfContainingFields;
        const auto nestingFields = templateData.nestingFields;

        auto fieldTypes = std::vector<Type>{};
        for (size_t position = 0; position < templateFields.size(); ++position)
        {
            if (std::ranges::find(selfContainingFields, position) != selfContainingFields.end()
                || std::ranges::find(nestingFields, position) != nestingFields.end())
            {
                fieldTypes.push_back(Type::Undefined());
            }
            else
            {
                fieldTypes.push_back(specializeType(templateFields[position].type(), typeParameters, typeArguments));
            }
        }

        auto& definition = getTypeDefinition(specialization);
        for (size_t position = 0; position < templateFields.size(); ++position)
        {
            const auto& field = templateFields[position];
            definition.addField(fieldTypes[position], field.name(), field.index(), field.isConstant());
        }

        m_genericTypeData[dataIndex].hasFields = true;
    }

    void SemanticContext::createTypeSpecializationStubs(Type specialization) noexcept
    {
        const auto dataIndex = static_cast<size_t>(getTypeDefinition(specialization).genericDataIndex());
        if (m_genericTypeData[dataIndex].hasSignatures)
        {
            return;
        }

        const auto templateType = m_genericTypeData[dataIndex].templateType;
        const auto typeArguments = m_genericTypeData[dataIndex].typeArguments;
        const auto typeParameters = genericTypeData(getTypeDefinition(templateType)).typeParameters;

        // the constructor is a stub with no parameters until a lookup of new
        auto& constructor = createConstructor(getTypeDefinition(specialization), {});
        constructor.setReturnTypes(std::vector<Type>{});
        m_genericTypeData[dataIndex].constructorIsStub = true;

        // each method is a stub with no parameters and no return types until a lookup of its name
        const auto templateMethods = genericTypeData(getTypeDefinition(templateType)).methods;
        for (const auto templateMethodType : templateMethods)
        {
            const auto templateMethod = getFunctionDefinition(templateMethodType);
            const auto templateMethodTypeParameters = genericFunctionData(templateMethod).typeParameters;
            auto& method = createMethod(getTypeDefinition(specialization), ToMethodModifier(templateMethod.functionType()), templateMethod.name(), {}, {});
            method.setDefinitionNode(templateMethod.definitionNode());
            setSpecialization(method, templateMethodType, typeArguments);
            m_genericFunctionData.back().isStub = true;
            if (templateMethodTypeParameters.size() > typeParameters.size())
            {
                auto& stubData = m_genericFunctionData.back();
                stubData.typeParameters.assign(templateMethodTypeParameters.begin() + static_cast<std::ptrdiff_t>(typeParameters.size()), templateMethodTypeParameters.end());
                method.setGenericData(GenericKind::Template, method.genericDataIndex());
            }
        }

        m_genericTypeData[dataIndex].hasSignatures = true;
    }

    void SemanticContext::fillTypeSpecializationConstructorStub(Type specialization) noexcept
    {
        const auto dataIndex = static_cast<size_t>(getTypeDefinition(specialization).genericDataIndex());
        if (!m_genericTypeData[dataIndex].constructorIsStub)
        {
            return;
        }

        m_genericTypeData[dataIndex].constructorIsStub = false;
        const auto typeArguments = m_genericTypeData[dataIndex].typeArguments;
        const auto& templateData = genericTypeData(getTypeDefinition(m_genericTypeData[dataIndex].templateType));
        const auto typeParameters = templateData.typeParameters;
        auto templateConstructorParameters = templateData.constructorParameters;

        // next in Node'T(next: Node'Node'T) has the type Undefined in each specialization
        for (const auto position : templateData.selfContainingConstructorParameters)
        {
            const auto& parameter = templateConstructorParameters[position];
            auto undefinedParameter = Parameter{ parameter.name(), Type::Undefined(), parameter.defaultValue() };
            undefinedParameter.setDefaultValueNode(parameter.defaultValueNode());
            templateConstructorParameters[position] = std::move(undefinedParameter);
        }

        auto constructorParameters = std::vector<Parameter>{};
        constructorParameters.emplace_back(ImplicitThisName, specialization.toReference());
        appendSpecializedParameters(constructorParameters, templateConstructorParameters, typeParameters, typeArguments);

        const auto constructorType = getTypeDefinition(specialization).tryGetMethodOverloadSet("new")->overloads.front();
        getFunctionDefinition(constructorType).setParameters(std::move(constructorParameters));
    }

    void SemanticContext::fillTypeSpecializationMethodStubs(Type specialization, std::string_view methodName) noexcept
    {
        if (methodName == "new")
        {
            fillTypeSpecializationConstructorStub(specialization);
            return;
        }

        const auto* overloadSet = getTypeDefinition(specialization).tryGetMethodOverloadSet(methodName);
        if (overloadSet == nullptr)
        {
            return;
        }

        const auto overloads = overloadSet->overloads;
        const auto& specializationData = genericTypeData(getTypeDefinition(specialization));
        const auto typeArguments = specializationData.typeArguments;
        const auto typeParameters = genericTypeData(getTypeDefinition(specializationData.templateType)).typeParameters;
        for (const auto methodType : overloads)
        {
            const auto genericDataIndex = getFunctionDefinition(methodType).genericDataIndex();
            if (genericDataIndex < 0 || !m_genericFunctionData[static_cast<size_t>(genericDataIndex)].isStub)
            {
                continue;
            }

            m_genericFunctionData[static_cast<size_t>(genericDataIndex)].isStub = false;
            const auto templateMethod = getFunctionDefinition(m_genericFunctionData[static_cast<size_t>(genericDataIndex)].templateType);
            const auto isStatic = templateMethod.functionType() == FunctionType::StaticMethod;
            auto parameters = std::vector<Parameter>{};
            auto templateParameters = std::span<const Parameter>{ templateMethod.parameters() };
            if (!isStatic)
            {
                // ref Box'i32 replaces the implicit this ref Box of the template method
                parameters.emplace_back(ImplicitThisName, specialization.toReference());
                templateParameters = templateParameters.subspan(1);
            }
            appendSpecializedParameters(parameters, templateParameters, typeParameters, typeArguments);
            auto returnTypes = specializeTypes(templateMethod.returnTypes(), typeParameters, typeArguments);

            auto& method = getFunctionDefinition(methodType);
            method.setParameters(std::move(parameters));
            method.setReturnTypes(std::move(returnTypes));
        }
    }

    const OverloadSet* SemanticContext::tryGetMethodOverloadSet(const TypeDefinition& definition, std::string_view methodName) noexcept
    {
        const auto* overloadSet = definition.tryGetMethodOverloadSet(methodName);
        if (overloadSet == nullptr || !definition.isSpecialization())
        {
            return overloadSet;
        }

        const auto type = definition.type();
        fillTypeSpecializationMethodStubs(type, methodName);
        return getTypeDefinition(type).tryGetMethodOverloadSet(methodName);
    }

    TypeDefinition& SemanticContext::createBuiltinTypeFromDescription(std::string_view name, const BuiltinTypeDescription& description) noexcept
    {
        auto typeName = std::string(name);
        auto typeId = m_nextId += VariantCount;
        auto valueType = Type{ typeId, TypeKind::Builtin };
        m_typeNames.try_emplace(typeId, typeName);
        m_nameToTypes.try_emplace(typeName, valueType);
        m_builtinTypeDescriptionsById.try_emplace(typeId, description);
        m_typeDefinitions.emplace_back(valueType, typeName);
        m_typeDefinitionIndexById.try_emplace(typeId, m_typeDefinitions.size() - 1);

        return m_typeDefinitions.back();
    }

    const BuiltinTypeDescription* SemanticContext::tryGetBuiltinTypeDescription(Type type) const noexcept
    {
        const auto it = m_builtinTypeDescriptionsById.find(type.toBaseType().id());
        if (it == m_builtinTypeDescriptionsById.end())
        {
            return nullptr;
        }

        return &it->second;
    }

    void SemanticContext::refreshWellKnownTypes() noexcept
    {
        m_wellKnownTypes.boolean = tryGetTypeByName("bool");
        m_wellKnownTypes.u8 = tryGetTypeByName("u8");
        m_wellKnownTypes.u16 = tryGetTypeByName("u16");
        m_wellKnownTypes.u32 = tryGetTypeByName("u32");
        m_wellKnownTypes.u64 = tryGetTypeByName("u64");
        m_wellKnownTypes.i8 = tryGetTypeByName("i8");
        m_wellKnownTypes.i16 = tryGetTypeByName("i16");
        m_wellKnownTypes.i32 = tryGetTypeByName("i32");
        m_wellKnownTypes.i64 = tryGetTypeByName("i64");
        m_wellKnownTypes.f32 = tryGetTypeByName("f32");
        m_wellKnownTypes.f64 = tryGetTypeByName("f64");
        m_wellKnownTypes.cstring = tryGetTypeByName("cstring");
        m_wellKnownTypes.rawptr = tryGetTypeByName("rawptr");
        m_wellKnownTypes.string = tryGetTypeByName("string");
        m_wellKnownTypes.sourceLocation = tryGetTypeByName("SourceLocation");
    }

    TypeDefinition& SemanticContext::bindBuiltinTypeDefinition(Type type) noexcept
    {
        const auto typeId = type.id();
        m_typeDefinitions.emplace_back(type, m_typeNames.at(typeId));
        m_typeDefinitionIndexById.try_emplace(typeId, m_typeDefinitions.size() - 1);

        return m_typeDefinitions.back();
    }

    FunctionDefinition& SemanticContext::createFunction(
        std::string_view name,
        std::vector<Parameter> parameters,
        std::vector<Type> returnTypes) noexcept
    {
        auto functionName = std::string(name);
        auto functionId = m_nextId += VariantCount;
        auto functionType = Type{ functionId, TypeKind::Function };
        auto isVariadic = !parameters.empty() && parameters.back().type() == Type::CVariadic();
        m_functionDefinitions.emplace_back(functionType, Type::Undefined(), FunctionType::FreeFunction, functionName, functionName, isVariadic, std::move(parameters), std::move(returnTypes));
        m_functionDefinitionIndexById.try_emplace(functionId, m_functionDefinitions.size() - 1);
        m_overloadSetsByName[std::move(functionName)].overloads.push_back(functionType);

        return m_functionDefinitions.back();
    }

    void SemanticContext::removeOverload(std::string_view functionName, Type functionType) noexcept
    {
        if (const auto result = m_overloadSetsByName.find(functionName); result != m_overloadSetsByName.end())
        {
            std::erase(result->second.overloads, functionType);
        }
    }

    FunctionDefinition& SemanticContext::createMethod(
        TypeDefinition& typeDefinition,
        MethodModifier modifier,
        const std::string& methodName,
        std::vector<Parameter> parameters,
        std::vector<Type> returnTypes) noexcept
    {
        auto parentType = typeDefinition.type();
        auto fullMethodName = typeDefinition.name() + "." + methodName;
        auto methodId = m_nextId += VariantCount;
        auto methodType = Type{ methodId, TypeKind::Method };
        auto functionType = ToFunctionType(modifier);
        m_functionDefinitions.emplace_back(methodType, parentType, functionType, methodName, std::move(fullMethodName), false, std::move(parameters), std::move(returnTypes));
        m_functionDefinitionIndexById.try_emplace(methodId, m_functionDefinitions.size() - 1);
        typeDefinition.addMethod(methodType, methodName);

        return m_functionDefinitions.back();
    }

    FunctionDefinition& SemanticContext::createConstructor(
        TypeDefinition& typeDefinition,
        std::vector<Parameter> parameters) noexcept
    {
        auto parentType = typeDefinition.type();
        auto constructorName = std::string("new");
        auto fullConstructorName = typeDefinition.name() + "." + constructorName;
        auto constructorId = m_nextId += VariantCount;
        auto methodType = Type{ constructorId, TypeKind::Constructor };
        m_functionDefinitions.emplace_back(methodType, parentType, FunctionType::SynthesizedConstructor, constructorName, std::move(fullConstructorName), false, std::move(parameters), std::vector<Type>{ Type::Void() });
        m_functionDefinitionIndexById.try_emplace(constructorId, m_functionDefinitions.size() - 1);
        typeDefinition.addMethod(methodType, constructorName);

        return m_functionDefinitions.back();
    }

    const ConstantDefinition* SemanticContext::tryGetConstantDefinition(std::string_view name) const noexcept
    {
        if (const auto result = m_constantDefinitionIndexByName.find(name); result != m_constantDefinitionIndexByName.end())
            return &m_constantDefinitions.at(result->second);

        return nullptr;
    }

    ConstantDefinition& SemanticContext::createConstant(
        std::string_view name,
        Type type,
        NodeIndex initializer) noexcept
    {
        auto constantName = std::string(name);
        m_constantDefinitions.emplace_back(constantName, type, initializer);
        m_constantDefinitionIndexByName.try_emplace(constantName, m_constantDefinitions.size() - 1);

        return m_constantDefinitions.back();
    }

    ConstantDefinition& SemanticContext::createInitConstant(
        std::string_view name,
        Type type) noexcept
    {
        auto constantName = std::string(name);
        m_constantDefinitions.emplace_back(constantName, type);
        m_constantDefinitionIndexByName.try_emplace(constantName, m_constantDefinitions.size() - 1);

        return m_constantDefinitions.back();
    }

    void SemanticContext::createBuiltinType(Type type, std::string_view name, bool addVariants)
    {
        m_nameToTypes.try_emplace(std::string(name), type);
        m_typeNames.try_emplace(type.id(), std::string(name));

        if (addVariants)
        {
            m_nextId += VariantCount;
        }
    }
    
    UnitSemantics& SemanticContext::createUnitSemantics(u16 fileId, u32 nodeCount) noexcept
    {
        auto& semantics = m_unitSemanticsByFileId[fileId];
        semantics.nodeTypes.assign(nodeCount, Type::Undefined());
        return semantics;
    }

    Type SemanticContext::typeOfNode(NodeIndex reference) const noexcept
    {
        const auto found = m_unitSemanticsByFileId.find(reference.fileId);
        if (found == m_unitSemanticsByFileId.end() || reference.index >= found->second.nodeTypes.size())
        {
            return Type::Undefined();
        }

        return found->second.nodeTypes[reference.index];
    }

    void SemanticContext::setNodeType(NodeIndex reference, Type type) noexcept
    {
        const auto found = m_unitSemanticsByFileId.find(reference.fileId);
        if (found == m_unitSemanticsByFileId.end() || reference.index >= found->second.nodeTypes.size())
        {
            return;
        }

        found->second.nodeTypes[reference.index] = type;
    }

    void SemanticContext::setBodyNodeTypes(const FunctionDefinition& specialization, std::vector<Type> bodyNodeTypes) noexcept
    {
        m_genericFunctionData[static_cast<size_t>(specialization.genericDataIndex())].bodyNodeTypes = std::move(bodyNodeTypes);
    }

    void SemanticContext::setBodyNodeTypes(const TypeDefinition& specialization, std::vector<Type> bodyNodeTypes) noexcept
    {
        m_genericTypeData[static_cast<size_t>(specialization.genericDataIndex())].bodyNodeTypes = std::move(bodyNodeTypes);
    }
}
