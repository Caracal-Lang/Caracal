#pragma once

#include <Caracal/API.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>

#include <optional>

namespace Caracal
{
    struct CompileTimeValue
    {
        bool value;
    };

    class CARACAL_API CompileTimeEvaluator
    {
    public:
        CompileTimeEvaluator(const CompilationContext& compilationContext, DiagnosticsBag& diagnostics);
        CARACAL_DELETE_COPY_DELETE_MOVE(CompileTimeEvaluator)

        [[nodiscard]] std::optional<CompileTimeValue> evaluate(const CompilationUnit& unit, u32 expressionNode);

    private:
        const CompilationContext& m_compilationContext;
        DiagnosticsBag& m_diagnostics;
    };
}
