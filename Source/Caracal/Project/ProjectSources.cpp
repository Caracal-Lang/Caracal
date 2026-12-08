#include <Caracal/Project/ProjectSources.h>

#include <algorithm>
#include <array>
#include <system_error>

namespace Caracal
{
    static std::array<std::filesystem::path, 3> SkippedFolders(const Project& project)
    {
        const auto& folders = project.folders;
        return { folders.libraries, folders.temp, folders.output };
    }

    static bool IsSkippedDirectory(const Project& project, const std::filesystem::path& directory)
    {
        for (const auto& folder : SkippedFolders(project))
        {
            std::error_code errorCode;
            if (std::filesystem::equivalent(directory, project.rootDirectory / folder, errorCode))
                return true;
        }

        return std::filesystem::exists(directory / "caracal.json");
    }

    static bool IsSkippedPathDirectory(
        const Project& project,
        const std::filesystem::path& rootDirectory,
        const std::filesystem::path& directory)
    {
        for (const auto& folder : SkippedFolders(project))
        {
            std::error_code errorCode;
            if (std::filesystem::weakly_canonical(rootDirectory / folder, errorCode) == directory)
                return true;
        }

        return std::filesystem::exists(directory / "caracal.json");
    }

    ProjectSourcesResult collectProjectSources(const Project& project)
    {
        ProjectSourcesResult result{};

        std::error_code errorCode;
        auto iterator = std::filesystem::recursive_directory_iterator(project.rootDirectory, errorCode);
        for (; !errorCode && iterator != std::filesystem::recursive_directory_iterator(); iterator.increment(errorCode))
        {
            const auto& entry = *iterator;
            if (entry.is_directory())
            {
                if (IsSkippedDirectory(project, entry.path()))
                    iterator.disable_recursion_pending();

                continue;
            }

            if (entry.is_regular_file() && entry.path().extension() == ".cara")
                result.sourceFiles.push_back(entry.path());
        }

        if (errorCode)
        {
            result.sourceFiles.clear();
            result.error = "Could not search " + project.rootDirectory.string() + " for sources, " + errorCode.message();
            return result;
        }

        std::ranges::sort(result.sourceFiles);
        return result;
    }

    bool isProjectSourcePath(const Project& project, const std::filesystem::path& filePath)
    {
        if (filePath.extension() != ".cara")
            return false;

        std::error_code errorCode;
        const auto rootDirectory = std::filesystem::weakly_canonical(project.rootDirectory, errorCode);
        if (errorCode)
            return false;

        const auto canonicalFilePath = std::filesystem::weakly_canonical(filePath, errorCode);
        if (errorCode)
            return false;

        const auto relativePath = canonicalFilePath.lexically_relative(rootDirectory);
        if (relativePath.empty() || *relativePath.begin() == "..")
            return false;

        auto directory = rootDirectory;
        for (const auto& folder : relativePath.parent_path())
        {
            directory /= folder;
            if (IsSkippedPathDirectory(project, rootDirectory, directory))
                return false;
        }

        return true;
    }
}
