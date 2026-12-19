#include <Caracal/Project/ProjectCheck.h>
#include <Caracal/Compilation.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Text/File.h>

#include <algorithm>
#include <optional>
#include <sstream>
#include <system_error>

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

    static std::filesystem::path ComparablePath(const std::filesystem::path& path)
    {
        std::error_code errorCode;
        auto canonicalPath = std::filesystem::weakly_canonical(path, errorCode);
        if (errorCode)
            return path.lexically_normal();

        return canonicalPath;
    }

    static std::vector<std::filesystem::path> ComparablePaths(const std::vector<SourceOverlay>& overlays)
    {
        std::vector<std::filesystem::path> paths{};
        for (const auto& overlay : overlays)
        {
            paths.push_back(ComparablePath(overlay.path));
        }

        return paths;
    }

    static std::optional<std::string> ReadSourceText(
        const std::filesystem::path& filePath,
        const std::vector<SourceOverlay>& overlays,
        const std::vector<std::filesystem::path>& overlayPaths)
    {
        if (!overlays.empty())
        {
            const auto comparableFilePath = ComparablePath(filePath);
            for (size_t index = 0; index < overlays.size(); ++index)
            {
                if (overlayPaths[index] == comparableFilePath)
                    return overlays[index].text;
            }
        }

        return File::readText(filePath);
    }

    ProjectCheckResult checkProject(
        const BuildCommand& buildCommand,
        const std::vector<SourceOverlay>& overlays,
        CompilationContext& compilationContext,
        DiagnosticsBag& diagnostics,
        Module& irModule)
    {
        ProjectCheckResult result;
        const auto overlayPaths = ComparablePaths(overlays);

        auto projectConstantsSource = createProjectConstantsSource(buildCommand.projectConstants);
        compilationContext.addSource(std::move(projectConstantsSource), buildCommand.projectConstantsPath, UnitOrigin::Project);

        for (const auto& libraryDirectory : buildCommand.libraryDirectories)
        {
            const auto& testedDirectories = buildCommand.testedLibraryDirectories;
            const auto runsItsTests = std::find(testedDirectories.begin(), testedDirectories.end(), libraryDirectory) != testedDirectories.end();
            for (const auto& caraFilePath : CollectCaraFiles(libraryDirectory))
            {
                auto content = ReadSourceText(caraFilePath, overlays, overlayPaths);
                if (!content.has_value())
                {
                    result.errors.push_back("Failed to read file: " + QuotedPath(caraFilePath));
                    continue;
                }

                compilationContext.addSource(std::move(content.value()), caraFilePath, UnitOrigin::Core, runsItsTests);
            }
        }

        for (const auto& sourceFilePath : buildCommand.sourceFiles)
        {
            auto fileContent = ReadSourceText(sourceFilePath, overlays, overlayPaths);
            if (!fileContent.has_value())
            {
                result.errors.push_back("Failed to read the file content.");
                return result;
            }

            compilationContext.addSource(std::move(fileContent.value()), sourceFilePath, UnitOrigin::User);
        }

        lexAndParse(compilationContext, diagnostics);
        if (diagnostics.hasErrors())
            return result;

        const auto preludeFilePaths = collectPreludeFiles(buildCommand.preludeDirectory);
        if (preludeFilePaths.empty())
            result.warnings.push_back("Warning: no prelude found!! operators will not type check!!");

        for (const auto& preludeFilePath : preludeFilePaths)
        {
            auto content = ReadSourceText(preludeFilePath, overlays, overlayPaths);
            if (content.has_value())
                compilationContext.addSource(std::move(content.value()), preludeFilePath, UnitOrigin::Prelude);
        }

        if (!loadPrelude(compilationContext, diagnostics))
            return result;

        if (!typeCheck(compilationContext, diagnostics, irModule))
        {
            if (!diagnostics.hasErrors())
                result.errors.push_back("internal error: this program type checks but the compiler could not lower it");

            return result;
        }

        result.succeeded = true;
        return result;
    }
}
