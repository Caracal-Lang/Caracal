#include <Caracal/Compilation/ProjectCheck.h>
#include <Caracal/Compilation.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Text/File.h>

#include <algorithm>
#include <sstream>

namespace Caracal
{
    static std::vector<std::filesystem::path> CollectCaraFiles(
        const std::filesystem::path& directoryPath) noexcept
    {
        std::vector<std::filesystem::path> caraFilePaths{};

        if (!std::filesystem::exists(directoryPath) || !std::filesystem::is_directory(directoryPath))
            return caraFilePaths;

        for (const auto& file : std::filesystem::recursive_directory_iterator(directoryPath))
        {
            if (!file.is_regular_file() || file.path().extension() != ".cara")
                continue;

            // the prelude is loaded separately through loadPrelude
            if (file.path().parent_path().filename() == "Prelude")
                continue;

            caraFilePaths.push_back(file.path());
        }

        std::ranges::sort(caraFilePaths);
        return caraFilePaths;
    }

    static std::string QuotedPath(const std::filesystem::path& path)
    {
        std::ostringstream stream;
        stream << path;
        return stream.str();
    }

    ProjectCheckResult checkProject(
        const BuildCommand& buildCommand,
        CompilationContext& compilationContext,
        DiagnosticsBag& diagnostics,
        Module& irModule)
    {
        ProjectCheckResult result;

        auto projectConstantsSource = createProjectConstantsSource(buildCommand.projectConstants);
        compilationContext.addSource(std::move(projectConstantsSource), buildCommand.projectConstantsPath, UnitOrigin::Project);

        for (const auto& libraryDirectory : buildCommand.libraryDirectories)
        {
            const auto& testedDirectories = buildCommand.testedLibraryDirectories;
            const auto runsItsTests = std::find(testedDirectories.begin(), testedDirectories.end(), libraryDirectory) != testedDirectories.end();
            for (const auto& caraFilePath : CollectCaraFiles(libraryDirectory))
            {
                auto content = File::readText(caraFilePath);
                if (!content.has_value())
                {
                    result.messages.push_back("Failed to read file: " + QuotedPath(caraFilePath));
                    continue;
                }

                compilationContext.addSource(std::move(content.value()), caraFilePath, UnitOrigin::Core, runsItsTests);
            }
        }

        for (const auto& sourceFilePath : buildCommand.sourceFiles)
        {
            auto fileContent = File::readText(sourceFilePath);
            if (!fileContent.has_value())
            {
                result.messages.push_back("Failed to read the file content.");
                return result;
            }

            compilationContext.addSource(std::move(fileContent.value()), sourceFilePath, UnitOrigin::User);
        }

        lexAndParse(compilationContext, diagnostics);
        if (diagnostics.hasErrors())
            return result;

        auto preludeSources = collectPreludeSources(buildCommand.preludeDirectory);
        if (preludeSources.empty())
            result.messages.push_back("Warning: no prelude found!! operators will not type check!!");

        if (!loadPrelude(compilationContext, preludeSources, diagnostics))
            return result;

        if (!typeCheck(compilationContext, diagnostics, irModule))
        {
            if (!diagnostics.hasErrors())
                result.messages.push_back("internal error: this program type checks but the compiler could not lower it");

            return result;
        }

        result.succeeded = true;
        return result;
    }
}
