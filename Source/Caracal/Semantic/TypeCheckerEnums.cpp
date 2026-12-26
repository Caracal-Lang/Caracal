#include <Caracal/Semantic/TypeChecker.h>

#include <Caracal/Diagnostics/DiagnosticFormatting.h>
#include <Caracal/Profiling.h>
#include <Caracal/ScopedValue.h>
#include <Caracal/Semantic/EnumNumbering.h>
#include <Caracal/Semantic/TypeCheckerInternal.h>
#include <Caracal/Syntax/NodeLayout.h>
#include <Caracal/Syntax/NodeSpans.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Caracal
{
    [[nodiscard]] static bool IsIntegerType(const SemanticContext& module, Type type) noexcept
    {
        const auto* description = module.tryGetBuiltinTypeDescription(type);
        return description != nullptr && description->kind == BuiltinTypeKind::Int;
    }

    [[nodiscard]] static bool EnumValueFits(const SemanticContext& module, Type baseType, i64 value) noexcept
    {
        if (!IsIntegerType(module, baseType))
        {
            return true;
        }

        const auto& description = *module.tryGetBuiltinTypeDescription(baseType);
        return enumNumberFits(description.isSigned, description.bits, value);
    }

    [[nodiscard]] static bool EnumFlagFits(const SemanticContext& module, Type baseType, size_t flagIndex) noexcept
    {
        if (!IsIntegerType(module, baseType))
        {
            return true;
        }

        const auto& description = *module.tryGetBuiltinTypeDescription(baseType);
        return flagIndex < static_cast<size_t>(enumValueBits(description.isSigned, description.bits));
    }

    void TypeChecker::typeCheckEnumSignature(const CompilationUnit& unit, u32 index)
    {
        const auto enumType = m_module.tryGetTypeByName(nameOf(unit, index));
        const auto entry = m_enumIndexByTypeId.find(enumType.id());
        if (enumType == Type::Undefined() || entry == m_enumIndexByTypeId.end())
        {
            reportInternalError(unit, index, "this enum has no type");
            return;
        }

        auto stepValue = std::optional<i32>{};
        auto& numbering = m_enumNumberings[entry->second];
        std::vector<u32> annotations;
        NodeLayout::collectAnnotationsBefore(unit.nodeBuffer, index, annotations);
        validateEnumAnnotation(unit, index, annotations, numbering.isFlag, stepValue);
        numbering.step = stepValue.value_or(1);

        std::vector<u32> children;
        NodeLayout::collectChildren(unit.nodeBuffer, index, children);
        if (!children.empty() && unit.nodeBuffer.kind(children.front()) != NodeKind::EnumFieldDeclaration)
        {
            const auto baseType = typeCheckTypeNameNode(unit, children.front());
            m_module.getEnumDefinition(enumType).setBaseType(baseType);
            if (baseType != Type::Undefined() && !canBeEnumBaseType(baseType))
            {
                m_diagnostics.addEnumBaseTypeCannotBeBuiltError(
                    unit.source,
                    ExpressionSourceLocation(m_compilationContext, unit, children.front()),
                    formatTypeName(m_module, baseType));
            }
        }
    }

    void TypeChecker::typeCheckEnumValues()
    {
        CARACAL_ZONE_NAMED("check.enumValues");
        for (u32 index = 0; index < static_cast<u32>(m_enumDeclarations.size()); ++index)
        {
            requireEnumValues(index);
        }
    }

    void TypeChecker::requireEnumValues(u32 index)
    {
        if (m_enumValueStates[index] != TypeCheckState::NotChecked)
        {
            return;
        }

        const auto declaration = m_enumDeclarations[index];
        m_enumValueStates[index] = TypeCheckState::InProgress;
        m_demandChain.push_back(declaration);
        {
            const TopLevelCheckScope topLevelCheckScope{ *this };
            const ScopedValue<DeclarationContext> declarationContextScope{ m_bodyContext.declarationContext, DeclarationContext::EnumValue };
            const auto emissionPosition = m_emitter.suspendEmission();
            typeCheckEnumFieldValues(unitFor(declaration), declaration.index, m_enumNumberings[index]);
            m_emitter.resumeEmission(emissionPosition);
        }
        m_demandChain.pop_back();
        m_enumValueStates[index] = TypeCheckState::Checked;
    }

    bool TypeChecker::requireEnumValuesForAccess(const CompilationUnit& unit, u32 memberAccess, Type enumType)
    {
        const auto entry = m_enumIndexByTypeId.find(enumType.toBaseType().id());
        if (entry == m_enumIndexByTypeId.end())
        {
            return true;
        }

        const auto declaration = m_enumDeclarations[entry->second];
        if (m_enumValueStates[entry->second] == TypeCheckState::InProgress && m_demandChain.back() != declaration)
        {
            reportDependencyCycle(unit, ExpressionSourceLocation(m_compilationContext, unit, memberAccess), declaration);
            return false;
        }

        requireEnumValues(entry->second);
        return true;
    }

    void TypeChecker::typeCheckEnumFieldValues(const CompilationUnit& unit, u32 index, EnumNumbering numbering)
    {
        const auto defaultBaseType = m_defaultEnumBaseType;
        const auto enumType = m_module.tryGetTypeByName(nameOf(unit, index));
        auto& enumDefinition = m_module.getEnumDefinition(enumType);
        auto baseType = enumDefinition.baseType();
        const auto isFlag = numbering.isFlag;
        const auto step = numbering.step;
        auto currentFieldValue = std::optional<i64>{ 0 };
        auto flagIndex = size_t{ 0 };

        std::vector<u32> children;
        NodeLayout::collectChildren(unit.nodeBuffer, index, children);
        auto firstField = size_t{ 0 };
        if (!children.empty() && unit.nodeBuffer.kind(children.front()) != NodeKind::EnumFieldDeclaration)
        {
            firstField = 1;
        }

        const auto& tokens = m_compilationContext.tokenBuffer(unit.fileId);
        for (auto fieldPosition = firstField; fieldPosition < children.size(); ++fieldPosition)
        {
            const auto fieldNode = children[fieldPosition];
            const auto fieldName = nameOf(unit, fieldNode);
            if (const auto* otherField = enumDefinition.tryGetFieldByName(fieldName); otherField != nullptr)
            {
                m_diagnostics.addDuplicateEnumFieldDeclarationError(
                    unit.source,
                    nameLocation(unit, fieldNode),
                    std::string(fieldName),
                    otherField->location());
                continue;
            }

            const auto fieldLocation = nameLocation(unit, fieldNode);
            const auto valueExpression = NodeLayout::optionalChild(unit.nodeBuffer, fieldNode);
            if (isFlag)
            {
                if (valueExpression.hasChild)
                {
                    m_diagnostics.addFlagEnumExplicitValueError(
                        unit.source,
                        NodeSpans::expressionLocation(unit.nodeBuffer, tokens, valueExpression.child),
                        std::string(fieldName));
                }

                // EnumIntegerLiteral casts the value back to u64, so bit 63 is safe in an i64
                auto flagValue = i64{ 0 };
                if (flagIndex < 64)
                {
                    flagValue = static_cast<i64>(u64{ 1 } << flagIndex);
                }
                auto flagBaseType = baseType;
                if (flagBaseType == Type::Undefined())
                {
                    flagBaseType = defaultBaseType;
                }
                if (!EnumFlagFits(m_module, flagBaseType, flagIndex))
                {
                    auto flagValueText = "2^" + std::to_string(flagIndex);
                    if (flagIndex < 64)
                    {
                        flagValueText = std::to_string(u64{ 1 } << flagIndex);
                    }
                    m_diagnostics.addEnumValueDoesNotFitError(unit.source, fieldLocation, std::string(fieldName), flagValueText, formatTypeName(m_module, flagBaseType));
                }

                enumDefinition.addField(fieldName, flagValue, fieldLocation);
                ++flagIndex;
            }
            else if (valueExpression.hasChild)
            {
                const auto expression = valueExpression.child;
                auto contextualType = defaultBaseType;
                if (baseType != Type::Undefined())
                {
                    contextualType = baseType;
                }

                const auto diagnosticsBeforeValue = m_diagnostics.diagnostics().size();
                auto checkedFieldValue = CheckedValue{ Type::Undefined() };
                {
                    auto context = ExpressionContext{};
                    context.contextualNumberType = contextualType;
                    checkedFieldValue = typeCheckExpression(unit, expression, context);
                }
                const auto valueHasError = m_diagnostics.diagnostics().size() != diagnosticsBeforeValue;
                const auto fieldValueType = checkedFieldValue.type;
                if (baseType == Type::Undefined())
                {
                    baseType = fieldValueType;
                    enumDefinition.setBaseType(baseType);
                    if (baseType != Type::Undefined() && !canBeEnumBaseType(baseType))
                    {
                        m_diagnostics.addEnumBaseTypeCannotBeBuiltError(
                            unit.source,
                            NodeSpans::expressionLocation(unit.nodeBuffer, tokens, expression),
                            formatTypeName(m_module, baseType));
                    }
                }
                else if (fieldValueType != baseType)
                {
                    if (fieldValueType != Type::Undefined())
                    {
                        m_diagnostics.addEnumFieldValueTypeMismatchError(
                            unit.source,
                            NodeSpans::expressionLocation(unit.nodeBuffer, tokens, expression),
                            formatTypeName(m_module, baseType),
                            formatTypeName(m_module, fieldValueType));
                    }
                }

                auto integerValue = std::optional<i64>{};
                if (checkedFieldValue.folded.has_value())
                {
                    integerValue = enumIntegerOf(checkedFieldValue.folded.value());
                }

                if (checkedFieldValue.folded.has_value() && IsIntegerType(m_module, baseType))
                {
                    currentFieldValue = addEnumStep(integerValue, step);
                }

                if (integerValue.has_value() && unit.nodeBuffer.kind(expression) == NodeKind::NumberLiteral)
                {
                    enumDefinition.addField(fieldName, integerValue.value(), fieldLocation);
                }
                else
                {
                    enumDefinition.addField(fieldName, fieldLocation);
                    if (!tryRecordExpressionEnumFieldConstant(unit, enumType, fieldName, expression, checkedFieldValue)
                        && !valueHasError
                        && fieldValueType == baseType
                        && canBeEnumBaseType(baseType))
                    {
                        m_diagnostics.addNonConstantEnumValueError(
                            unit.source,
                            NodeSpans::expressionLocation(unit.nodeBuffer, tokens, expression),
                            ContainsRuntimeCall(m_module, unit, tokens, expression));
                    }
                }
            }
            else
            {
                auto fieldBaseType = baseType;
                if (fieldBaseType == Type::Undefined())
                {
                    fieldBaseType = defaultBaseType;
                }
                if (!currentFieldValue.has_value())
                {
                    // currentFieldValue is empty when the next value does not fit an i64
                    m_diagnostics.addEnumValueDoesNotFitError(unit.source, fieldLocation, std::string(fieldName), std::string{}, formatTypeName(m_module, fieldBaseType));
                }
                else if (!EnumValueFits(m_module, fieldBaseType, currentFieldValue.value()))
                {
                    m_diagnostics.addEnumValueDoesNotFitError(unit.source, fieldLocation, std::string(fieldName), std::to_string(currentFieldValue.value()), formatTypeName(m_module, fieldBaseType));
                }

                enumDefinition.addField(fieldName, currentFieldValue.value_or(0), fieldLocation);
                currentFieldValue = addEnumStep(currentFieldValue, step);
            }
        }

        if (enumDefinition.baseType() == Type::Undefined())
        {
            enumDefinition.setBaseType(defaultBaseType);
        }

        if (enumDefinition.baseType() == m_module.wellKnown().cstring || enumDefinition.baseType() == m_module.wellKnown().string)
        {
            for (const auto& field : enumDefinition.fields())
            {
                if (field.hasConstantValue())
                {
                    m_diagnostics.addEnumFieldWithoutValueError(unit.source, field.location(), std::string(field.name()), formatTypeName(m_module, enumDefinition.baseType()));
                }
            }
        }
    }

    bool TypeChecker::canBeEnumBaseType(Type type) const noexcept
    {
        if (type == m_module.wellKnown().cstring || type == m_module.wellKnown().string)
        {
            return true;
        }

        const auto* description = m_module.tryGetBuiltinTypeDescription(type);
        return type.isBaseType() && description != nullptr && description->kind != BuiltinTypeKind::Pointer;
    }

    bool TypeChecker::tryRecordExpressionEnumFieldConstant(const CompilationUnit& unit, Type enumType, std::string_view fieldName, u32 expressionIndex, const CheckedValue& checkedFieldValue)
    {
        if (checkedFieldValue.folded.has_value())
        {
            m_emitter.recordEnumFieldConstant(enumType.id(), std::string(fieldName), IREmitter::constantFromFold(checkedFieldValue.folded.value()), checkedFieldValue.folded);
            return true;
        }

        // string and cstring valued fields store their literal bytes
        const auto stripped = NodeLayout::stripGroupings(unit.nodeBuffer, expressionIndex);
        if (unit.nodeBuffer.kind(stripped) == NodeKind::StringLiteral
            && (checkedFieldValue.type == m_module.wellKnown().cstring || checkedFieldValue.type == m_module.wellKnown().string))
        {
            m_emitter.recordEnumFieldConstant(enumType.id(), std::string(fieldName), ConstantValue::FromString(escapedStringContent(unit, stripped)), std::nullopt);
            return true;
        }

        return false;
    }
}
