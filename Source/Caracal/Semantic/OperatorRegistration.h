#pragma once

#include <Caracal/CompilationContext.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Semantic/SemanticContext.h>
#include <Caracal/Syntax/BinaryOperatorKind.h>

#include <string_view>

namespace Caracal
{
    void validateBuiltinMethod(
        const CompilationContext& context,
        const CompilationUnit& unit,
        u32 methodIndex,
        TypeDefinition& typeDefinition,
        Type typeType,
        SemanticContext& module,
        DiagnosticsBag& diagnostics);

    void registerOperatorMethod(
        const CompilationContext& context,
        const CompilationUnit& unit,
        u32 methodIndex,
        TypeDefinition& typeDefinition,
        Type typeType,
        SemanticContext& module);

    [[nodiscard]] BinaryOperatorKind operatorOfMethodName(std::string_view methodName) noexcept;
    [[nodiscard]] std::string_view methodNameOfOperator(BinaryOperatorKind operation) noexcept;
    bool tryAddOperatorMethod(TypeDefinition& typeDefinition, Type typeType, Type methodType, BinaryOperatorKind operation, SemanticContext& module);
}
