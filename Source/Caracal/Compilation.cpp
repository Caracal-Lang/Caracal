#include <Caracal/Compilation.h>
#include <Caracal/Optimization/DeadCodeElimination.h>
#include <Caracal/Profiling.h>
#include <Caracal/Semantic/TypeChecker.h>
#include <Caracal/Syntax/Parser.h>
#include <Caracal/Text/File.h>
#include <Caracal/Text/SourceEncoding.h>

#include <algorithm>

namespace Caracal
{
    static void LexAndParseUnit(CompilationContext& compilationContext, CompilationUnit& unit, DiagnosticsBag& diagnostics)
    {
        unit.wasProcessed = true;
        if (!validateSourceEncoding(unit.source, diagnostics))
        {
            return;
        }

        const auto errorCount = diagnostics.errorCount();
        unit.tokenBuffer = lex(unit.source, diagnostics, unit.fileId);
        if (diagnostics.errorCount() != errorCount)
        {
            // skip parsing when lexing reported errors
            return;
        }

        unit.nodeBuffer = parse(unit.tokenBuffer.value(), diagnostics);
    }

    std::vector<std::filesystem::path> collectPreludeFiles(const std::filesystem::path& preludeDirectory) noexcept
    {
        std::vector<std::filesystem::path> caraFilePaths{};
        if (std::filesystem::exists(preludeDirectory) && std::filesystem::is_directory(preludeDirectory))
        {
            for (const auto& file : std::filesystem::directory_iterator(preludeDirectory))
            {
                if (file.is_regular_file() && file.path().extension() == ".cara")
                {
                    caraFilePaths.push_back(file.path());
                }
            }
        }
        std::sort(caraFilePaths.begin(), caraFilePaths.end());

        return caraFilePaths;
    }

    bool loadPrelude(CompilationContext& compilationContext, DiagnosticsBag& diagnostics)
    {
        if (compilationContext.hasTooManyFiles())
        {
            diagnostics.addTooManyFilesError(MaximumFileCount);
            return false;
        }
        if (compilationContext.preludeWasLoaded())
        {
            diagnostics.addInternalCompilerError("the prelude was loaded 2 times");
            return false;
        }
        compilationContext.markPreludeLoaded();

        const auto diagnosticCount = diagnostics.diagnostics().size();
        const auto errorCount = diagnostics.errorCount();
        bool hasPreludeUnits = false;
        for (auto& unit : compilationContext.units())
        {
            if (unit.origin != UnitOrigin::Prelude)
                continue;

            hasPreludeUnits = true;
            if (!unit.wasProcessed)
                LexAndParseUnit(compilationContext, unit, diagnostics);
        }

        if (diagnostics.errorCount() == errorCount && hasPreludeUnits)
        {
            Module preludeModule{};
            constexpr bool isPreludePass = true;
            TypeChecker preludeChecker{ compilationContext, isPreludePass, diagnostics, preludeModule };
            if (!preludeChecker.typeCheck() && diagnostics.diagnostics().size() == diagnosticCount)
            {
                diagnostics.addInternalCompilerError("the prelude has no errors but the compiler could not lower it");
            }
            compilationContext.semanticContext().preludeFunctionPool().setPools(preludeModule.constants(), preludeModule.names());
        }

        // warnings or errors in the prelude stop the compilation
        if (diagnostics.diagnostics().size() != diagnosticCount)
        {
            return false;
        }

        return compilationContext.semanticContext().finalizePrelude(hasPreludeUnits, diagnostics);
    }

    bool loadPrelude(CompilationContext& compilationContext, const std::filesystem::path& preludeDirectory, DiagnosticsBag& diagnostics)
    {
        for (const auto& preludeFilePath : collectPreludeFiles(preludeDirectory))
        {
            auto content = File::readText(preludeFilePath);
            if (content.has_value())
                compilationContext.addSource(std::move(content.value()), preludeFilePath, UnitOrigin::Prelude);
        }

        return loadPrelude(compilationContext, diagnostics);
    }

    NodeBuffer parse(const TokenBuffer& tokens, DiagnosticsBag& diagnostics) noexcept
    {
        CARACAL_ZONE_NAMED("parse");
        Parser parser{ tokens, diagnostics };
        return parser.parse();
    }

    void lexAndParse(CompilationContext& compilationContext, DiagnosticsBag& diagnostics)
    {
        if (compilationContext.hasTooManyFiles())
        {
            diagnostics.addTooManyFilesError(MaximumFileCount);
            return;
        }

        for (auto& unit : compilationContext.units())
        {
            if (unit.wasProcessed)
            {
                continue;
            }

            LexAndParseUnit(compilationContext, unit, diagnostics);
        }
    }

    static void RecordSourceFileNames(const CompilationContext& compilationContext, Module& irModule)
    {
        for (const auto& unit : compilationContext.units())
        {
            if (unit.origin == UnitOrigin::Prelude)
            {
                continue;
            }

            irModule.setSourceFileName(unit.fileId, unit.source->filePath.generic_string());
            if (unit.origin == UnitOrigin::User && !irModule.firstUserSourceFileId().has_value())
            {
                irModule.setFirstUserSourceFileId(unit.fileId);
            }
        }
    }

    bool typeCheck(CompilationContext& compilationContext, DiagnosticsBag& diagnostics, Module& irModule) noexcept
    {
        CARACAL_ZONE_NAMED("typeCheck");
        if (compilationContext.options().recordsSourceLocations)
        {
            RecordSourceFileNames(compilationContext, irModule);
        }

        TypeChecker typeChecker{ compilationContext, false, diagnostics, irModule };
        return typeChecker.typeCheck();
    }

    void optimize(Module& irModule)
    {
        CARACAL_ZONE_NAMED("optimize");
        eliminateDeadCode(irModule);
    }
}
