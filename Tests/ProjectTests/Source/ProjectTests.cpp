#include <CaraTest.h>
#include <Caracal/Compiler.h>
#include <Caracal/Project/Project.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Project/ProjectCreator.h>
#include <Caracal/Project/ProjectLoader.h>
#include <Caracal/Project/ProjectModes.h>
#include <Caracal/Project/ProjectRepository.h>
#include <Caracal/Project/ProjectSources.h>
#include <Caracal/Project/ProjectUpdater.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Text/File.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

static constexpr std::chrono::year_month_day CreationDay{ std::chrono::year(2026), std::chrono::month(10), std::chrono::day(20) };

static std::filesystem::path ProjectsDataDirectory()
{
    return std::filesystem::absolute(std::filesystem::path(__FILE__).parent_path() / "../../TestData/Projects").lexically_normal();
}

static std::filesystem::path RepositoryDirectory()
{
    return std::filesystem::absolute(std::filesystem::path(__FILE__).parent_path() / "../../..").lexically_normal();
}

static std::filesystem::path FixtureProjectFile(const std::string& fixtureName)
{
    return ProjectsDataDirectory() / fixtureName / "caracal.json";
}

static std::filesystem::path EmptyScratchDirectory(const std::string& name)
{
    const auto directory = std::filesystem::temp_directory_path() / "CaracalProjectTests" / name;
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    return directory;
}

static std::string ReadText(const std::filesystem::path& filePath)
{
    return Caracal::File::readText(filePath).value_or("<missing>");
}

static Caracal::Project ProjectWithDefaultModes(const std::string& name, const std::filesystem::path& rootDirectory)
{
    Caracal::Project project{ name, rootDirectory };
    project.modes = Caracal::defaultProjectModes();
    return project;
}

static const std::string DebugModeField = R"(, "modes": { "Debug": {} })";

static Caracal::ProjectResult LoadProjectText(const std::string& scratchName, const std::string& fields)
{
    const auto workingDirectory = EmptyScratchDirectory(scratchName);
    std::filesystem::create_directories(workingDirectory / "Libraries" / "Prelude");
    std::filesystem::create_directories(workingDirectory / "Libraries" / "Core");
    std::filesystem::create_directories(workingDirectory / "Libraries" / "Json");
    Caracal::File::writeText(
        workingDirectory / "caracal.json",
        "{ \"name\": \"Hello\", \"type\": \"exe\", \"version\": \"2026.10.20\"" + fields + " }\n");
    return Caracal::loadProject(workingDirectory / "caracal.json");
}

// sorted and separated by spaces, "a.cara b.exe"
static std::string FileNamesIn(const std::filesystem::path& directory)
{
    std::vector<std::string> fileNames{};
    for (const auto& entry : std::filesystem::directory_iterator(directory))
        fileNames.push_back(entry.path().filename().string());

    std::ranges::sort(fileNames);

    std::string joinedNames{};
    for (const auto& fileName : fileNames)
    {
        if (!joinedNames.empty())
            joinedNames += " ";

        joinedNames += fileName;
    }

    return joinedNames;
}

// relative to directory, sorted and separated by spaces, "Core/Entrypoint.cara Prelude/Bool.cara"
static std::string RelativeFilePathsIn(const std::filesystem::path& directory)
{
    std::vector<std::string> filePaths{};
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
    {
        if (entry.is_regular_file())
            filePaths.push_back(entry.path().lexically_relative(directory).generic_string());
    }

    std::ranges::sort(filePaths);

    std::string joinedPaths{};
    for (const auto& filePath : filePaths)
    {
        if (!joinedPaths.empty())
            joinedPaths += " ";

        joinedPaths += filePath;
    }

    return joinedPaths;
}

static void CreatingProjectWithNameUsesThatName()
{
    const auto workingDirectory = EmptyScratchDirectory("NamedProject");
    const auto result = Caracal::createProject(workingDirectory, std::string("Hello"), CreationDay, RepositoryDirectory());

    CaraTest::isTrue(result.project.has_value());
    const auto& project = result.project.value();
    CaraTest::areEqual(std::string("Hello"), project.name);
    CaraTest::areEqual(workingDirectory / "Hello", project.rootDirectory);
    CaraTest::areEqual(std::string(".editorconfig .gitattributes .gitignore .vscode Libraries README.md caracal.json main.cara"), FileNamesIn(workingDirectory / "Hello"));
    CaraTest::areEqual(std::string("caracal_lldb.py extensions.json launch.json tasks.json"), FileNamesIn(workingDirectory / "Hello" / ".vscode"));

    for (const auto& fileName : { ".editorconfig", ".gitattributes", ".gitignore", ".vscode/caracal_lldb.py", ".vscode/extensions.json", ".vscode/launch.json", ".vscode/tasks.json", "README.md", "caracal.json", "main.cara" })
    {
        const auto text = ReadText(workingDirectory / "Hello" / fileName);

        CaraTest::isTrue(text.find('\r') == std::string::npos);
        CaraTest::equalsFile(ProjectsDataDirectory() / "NewProject" / fileName, text);
    }
}

static void CreatingProjectCopiesCompilerCoreIntoLibraries()
{
    const auto workingDirectory = EmptyScratchDirectory("CopiedLibraries");
    const auto result = Caracal::createProject(workingDirectory, std::string("Hello"), CreationDay, RepositoryDirectory());

    CaraTest::areEqual(std::string(), result.error);
    const auto librariesDirectory = workingDirectory / "Hello" / "Libraries";
    CaraTest::isTrue(std::filesystem::is_directory(librariesDirectory));
    CaraTest::areEqual(std::string("Core"), FileNamesIn(librariesDirectory));

    const auto compilerCore = RepositoryDirectory() / "Core";
    const auto projectCore = librariesDirectory / "Core";
    CaraTest::areEqual(RelativeFilePathsIn(compilerCore), RelativeFilePathsIn(projectCore));

    for (const auto& entry : std::filesystem::recursive_directory_iterator(compilerCore))
    {
        if (entry.is_regular_file())
            CaraTest::areEqual(ReadText(entry.path()), ReadText(projectCore / entry.path().lexically_relative(compilerCore)));
    }
}

static void CreatingProjectInsideRepositoryOmitsEditorConfigRoot()
{
    const auto workingDirectory = EmptyScratchDirectory("EditorConfigInRepository");
    std::filesystem::create_directories(workingDirectory / ".git");

    const auto result = Caracal::createProject(workingDirectory, std::string("Hello"), CreationDay, RepositoryDirectory());

    CaraTest::areEqual(std::string(), result.error);
    const auto text = ReadText(workingDirectory / "Hello" / ".editorconfig");
    CaraTest::isTrue(text.find("root") == std::string::npos);
    CaraTest::isTrue(text.starts_with("[*.cara]\ncharset = utf-8\n"));
}

static void CreatingProjectWithoutCoreNextToCompilerCreatesNothing()
{
    const auto compilerDirectory = EmptyScratchDirectory("CompilerWithoutCore");
    std::filesystem::create_directories(compilerDirectory / "Prelude");
    const auto workingDirectory = EmptyScratchDirectory("NoCore");

    const auto result = Caracal::createProject(workingDirectory, std::string("Hello"), CreationDay, compilerDirectory);

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual("Couldn't create the project, the Core folder in " + compilerDirectory.string() + " is missing", result.error);
    CaraTest::isTrue(std::filesystem::is_empty(workingDirectory));
}

static void CreatingProjectWithoutNameUsesNameOfCurrentFolder()
{
    const auto workingDirectory = EmptyScratchDirectory("Greeter");
    const auto result = Caracal::createProject(workingDirectory, std::nullopt, CreationDay, RepositoryDirectory());

    CaraTest::isTrue(result.project.has_value());
    const auto& project = result.project.value();
    CaraTest::areEqual(std::string("Greeter"), project.name);
    CaraTest::areEqual(workingDirectory, project.rootDirectory);
    CaraTest::isTrue(ReadText(workingDirectory / "caracal.json").starts_with("{\n  \"name\": \"Greeter\",\n"));
}

static void CreatingProjectInFolderWithCaracalJsonChangesNothing()
{
    const auto workingDirectory = EmptyScratchDirectory("Occupied");
    Caracal::File::writeText(workingDirectory / "caracal.json", "{ \"name\": \"Old\" }\n");
    Caracal::File::writeText(workingDirectory / "main.cara", "old main\n");

    const auto result = Caracal::createProject(workingDirectory, std::nullopt, CreationDay, RepositoryDirectory());

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(workingDirectory.string() + " already has a caracal.json", result.error);
    CaraTest::areEqual(std::string("{ \"name\": \"Old\" }\n"), ReadText(workingDirectory / "caracal.json"));
    CaraTest::areEqual(std::string("old main\n"), ReadText(workingDirectory / "main.cara"));
    CaraTest::isFalse(std::filesystem::exists(workingDirectory / ".gitignore"));
    CaraTest::isFalse(std::filesystem::exists(workingDirectory / ".editorconfig"));
    CaraTest::isFalse(std::filesystem::exists(workingDirectory / ".gitattributes"));
    CaraTest::isFalse(std::filesystem::exists(workingDirectory / ".vscode"));
}

static void CreatingProjectKeepsTheFilesItFinds()
{
    const auto workingDirectory = EmptyScratchDirectory("Cloned");
    Caracal::File::writeText(workingDirectory / "README.md", "# Cloned\n");
    Caracal::File::writeText(workingDirectory / ".gitignore", "*.log\n");
    Caracal::File::writeText(workingDirectory / ".gitattributes", "*.png binary\n");
    Caracal::File::writeText(workingDirectory / ".editorconfig", "[*.md]\nindent_size = 2\n");
    Caracal::File::writeText(workingDirectory / "main.cara", "existing main\n");
    std::filesystem::create_directories(workingDirectory / ".vscode");
    Caracal::File::writeText(workingDirectory / ".vscode" / "tasks.json", "{}\n");

    const auto result = Caracal::createProject(workingDirectory, std::nullopt, CreationDay, RepositoryDirectory());

    CaraTest::isTrue(result.project.has_value());
    CaraTest::areEqual(std::string("{}\n"), ReadText(workingDirectory / ".vscode" / "tasks.json"));
    CaraTest::isTrue(std::filesystem::exists(workingDirectory / ".vscode" / "extensions.json"));
    CaraTest::areEqual(std::string("*.log\n"), ReadText(workingDirectory / ".gitignore"));
    CaraTest::areEqual(std::string("*.png binary\n"), ReadText(workingDirectory / ".gitattributes"));
    CaraTest::areEqual(std::string("[*.md]\nindent_size = 2\n"), ReadText(workingDirectory / ".editorconfig"));
    CaraTest::areEqual(std::string("existing main\n"), ReadText(workingDirectory / "main.cara"));
    CaraTest::areEqual(std::string("# Cloned\n"), ReadText(workingDirectory / "README.md"));
    CaraTest::isTrue(ReadText(workingDirectory / "caracal.json").starts_with("{\n  \"name\": \"Cloned\",\n"));
}

static void CreatingProjectWithNameThatCannotBeFileNameCreatesNoFolder()
{
    const auto workingDirectory = EmptyScratchDirectory("BadName");
    const auto result = Caracal::createProject(workingDirectory, std::string("Hello/World"), CreationDay, RepositoryDirectory());

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(std::string("\"Hello/World\" cannot be a project name because it contains '/'"), result.error);
    CaraTest::isTrue(std::filesystem::is_empty(workingDirectory));
}

#ifdef _WIN32
static constexpr char PathListSeparator = ';';
#else
static constexpr char PathListSeparator = ':';
#endif

static bool IsGitOnPath()
{
    const auto* path = std::getenv("PATH");
    if (path == nullptr)
        return false;

    std::string_view remaining{ path };
    while (!remaining.empty())
    {
        const auto separator = remaining.find(PathListSeparator);
        const auto folder = std::filesystem::path(remaining.substr(0, separator));
        if (std::filesystem::exists(folder / "git.exe") || std::filesystem::exists(folder / "git"))
            return true;

        if (separator == std::string_view::npos)
            break;

        remaining.remove_prefix(separator + 1);
    }

    return false;
}

static void FindingRepositoryFindsGitFolderInParentFolder()
{
    const auto workingDirectory = EmptyScratchDirectory("RepositoryParent");
    std::filesystem::create_directories(workingDirectory / "Outer" / ".git");
    std::filesystem::create_directories(workingDirectory / "Outer" / "Inner" / "Project");

    const auto repository = Caracal::findParentGitRepository(workingDirectory / "Outer" / "Inner" / "Project");

    CaraTest::isTrue(repository.has_value());
    CaraTest::areEqual((workingDirectory / "Outer").string(), repository.value().string());
}

static void FindingRepositoryFindsGitFile()
{
    const auto workingDirectory = EmptyScratchDirectory("RepositoryWorktree");
    Caracal::File::writeText(workingDirectory / ".git", "gitdir: C:/Elsewhere/.git/worktrees/Worktree\n");

    const auto repository = Caracal::findParentGitRepository(workingDirectory);

    CaraTest::isTrue(repository.has_value());
    CaraTest::areEqual(workingDirectory.string(), repository.value().string());
}

static void FindingRepositoryWithoutOneFindsNothing()
{
    const auto workingDirectory = EmptyScratchDirectory("RepositoryNone");

    CaraTest::isFalse(Caracal::findParentGitRepository(workingDirectory).has_value());
}

static void InitializingRepositoryInsideAnotherCreatesNoGit()
{
    const auto workingDirectory = EmptyScratchDirectory("RepositoryNested");
    std::filesystem::create_directories(workingDirectory / ".git");
    std::filesystem::create_directories(workingDirectory / "Project");

    CaraTest::isFalse(Caracal::initializeRepository(workingDirectory / "Project"));
    CaraTest::isFalse(std::filesystem::exists(workingDirectory / "Project" / ".git"));
}

static void InitializingRepositoryCreatesGitFolder()
{
    if (!IsGitOnPath())
        CaraTest::skip();

    const auto workingDirectory = EmptyScratchDirectory("RepositoryCreated");
    CaraTest::isFalse(Caracal::findParentGitRepository(workingDirectory).has_value());

    CaraTest::isTrue(Caracal::initializeRepository(workingDirectory));
    CaraTest::isTrue(std::filesystem::is_directory(workingDirectory / ".git"));
}

static void FindingProjectDoesNotLookInParentFolder()
{
    const auto workingDirectory = EmptyScratchDirectory("WithSubfolder");
    Caracal::File::writeText(workingDirectory / "caracal.json", "{ \"name\": \"Outer\" }\n");
    std::filesystem::create_directories(workingDirectory / "Sub");

    const auto result = Caracal::findProject(workingDirectory / "Sub", std::nullopt);

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual("No caracal.json in " + (workingDirectory / "Sub").string(), result.error);
}

static void FindingProjectFromPathToJsonFileLoadsThatFile()
{
    const auto workingDirectory = EmptyScratchDirectory("JsonFileGiven");
    Caracal::File::writeText(workingDirectory / "other.json", "{ \"name\": \"Other\", \"type\": \"exe\", \"version\": \"2026.10.20\"" + DebugModeField + " }\n");

    const auto result = Caracal::findProject(workingDirectory, std::filesystem::path("other.json"));

    CaraTest::isTrue(result.project.has_value());
    const auto& project = result.project.value();
    CaraTest::areEqual(std::string("Other"), project.name);
    CaraTest::areEqual(workingDirectory, project.rootDirectory);
}

static void WriteProjectFile(const std::filesystem::path& directory, const std::string& fields)
{
    std::filesystem::create_directories(directory);
    Caracal::File::writeText(directory / "caracal.json", "{ \"name\": \"Project\", \"type\": \"exe\", \"version\": \"2026.12.16\"" + fields + DebugModeField + " }\n");
}

static void FindingProjectDirectoryForFileInLibrariesUsesOuterProject()
{
    const auto workingDirectory = EmptyScratchDirectory("AboveLibrary");
    WriteProjectFile(workingDirectory, "");
    WriteProjectFile(workingDirectory / "Libraries" / "Dependency", "");

    const auto result = Caracal::findProjectDirectoryForFile(workingDirectory / "Libraries" / "Dependency" / "Source" / "main.cara");

    CaraTest::isTrue(result.has_value());
    CaraTest::areEqual(workingDirectory, result.value());
}

static void FindingProjectDirectoryForFileInLibraryOfLibraryUsesOutermostProject()
{
    const auto workingDirectory = EmptyScratchDirectory("AboveLibraryOfLibrary");
    WriteProjectFile(workingDirectory, "");
    WriteProjectFile(workingDirectory / "Libraries" / "First", "");
    WriteProjectFile(workingDirectory / "Libraries" / "First" / "Libraries" / "Second", "");

    const auto result = Caracal::findProjectDirectoryForFile(workingDirectory / "Libraries" / "First" / "Libraries" / "Second" / "main.cara");

    CaraTest::isTrue(result.has_value());
    CaraTest::areEqual(workingDirectory, result.value());
}

static void FindingProjectDirectoryForFileUsesLibrariesFolderOfOuterProject()
{
    const auto workingDirectory = EmptyScratchDirectory("AboveVendorFolder");
    WriteProjectFile(workingDirectory, R"(, "folders": { "libraries": "Vendor" })");
    WriteProjectFile(workingDirectory / "Vendor" / "Dependency", "");
    WriteProjectFile(workingDirectory / "Libraries" / "Other", "");

    const auto vendored = Caracal::findProjectDirectoryForFile(workingDirectory / "Vendor" / "Dependency" / "main.cara");
    const auto notVendored = Caracal::findProjectDirectoryForFile(workingDirectory / "Libraries" / "Other" / "main.cara");

    CaraTest::isTrue(vendored.has_value());
    CaraTest::areEqual(workingDirectory, vendored.value());
    CaraTest::isTrue(notVendored.has_value());
    CaraTest::areEqual(workingDirectory / "Libraries" / "Other", notVendored.value());
}

static void FindingProjectDirectoryForFileWithBrokenOuterProjectUsesDefaultLibrariesFolder()
{
    const auto workingDirectory = EmptyScratchDirectory("AboveBrokenOuter");
    Caracal::File::writeText(workingDirectory / "caracal.json", "{ \"name\": \"Outer\" }\n");
    WriteProjectFile(workingDirectory / "Libraries" / "Dependency", "");

    const auto result = Caracal::findProjectDirectoryForFile(workingDirectory / "Libraries" / "Dependency" / "main.cara");

    CaraTest::isTrue(result.has_value());
    CaraTest::areEqual(workingDirectory, result.value());
}

static void FindingProjectDirectoryForFileInNoProjectFindsNothing()
{
    const auto workingDirectory = EmptyScratchDirectory("AboveNoProject");

    CaraTest::isFalse(Caracal::findProjectDirectoryForFile(workingDirectory / "main.cara").has_value());
}

static void LoadingCaracalJsonWithNameThatCannotBeFileNameFails()
{
    const auto result = Caracal::loadProject(FixtureProjectFile("InvalidName"));

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(std::string("\"name\" in caracal.json has to be a valid file name, it contains '/'"), result.error);
}

static void LoadingCaracalJsonWithoutRequiredFieldFails(const std::string& /*testName*/, const std::string& fixtureName, const std::string& expectedError)
{
    const auto result = Caracal::loadProject(FixtureProjectFile(fixtureName));

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(expectedError, result.error);
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithoutRequiredFieldFails_Data()
{
    return {
        std::make_tuple("only a name", "NameOnly", "caracal.json has no \"type\""),
        std::make_tuple("no version", "NoVersion", "caracal.json has no \"version\""),
        std::make_tuple("no modes", "NoModes", "caracal.json has no \"modes\""),
    };
}

static void LoadingCaracalJsonWithVersionThatIsNotStringFails()
{
    const auto result = Caracal::loadProject(FixtureProjectFile("InvalidVersion"));

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(std::string("\"version\" in caracal.json has to be a string"), result.error);
}

static void LoadingCaracalJsonFillsInFoldersItLeavesOut()
{
    const auto result = LoadProjectText("PartialFolders", R"(, "folders": { "output": "Out" })" + DebugModeField);

    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    CaraTest::areEqual(std::filesystem::path("Libraries"), project.folders.libraries);
    CaraTest::areEqual(std::filesystem::path("Temp"), project.folders.temp);
    CaraTest::areEqual(std::filesystem::path("Out"), project.folders.output);
}

static void LoadingCaracalJsonThatCannotWorkFails(const std::string& /*testName*/, const std::string& fields, const std::string& expectedError)
{
    const auto result = LoadProjectText("BadFolders", fields);

    CaraTest::isFalse(result.project.has_value());
    CaraTest::areEqual(expectedError, result.error);
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithFolderOutsideProjectFails_Data()
{
    const std::string outside = "\"folders.output\" in caracal.json has to be a folder inside the project folder";
    return {
        std::make_tuple("parent folder", R"(, "folders": { "output": ".." })", outside),
        std::make_tuple("through the parent folder", R"(, "folders": { "output": "Out/../.." })", outside),
        std::make_tuple("absolute path", R"(, "folders": { "output": "/Out" })", outside),
        std::make_tuple("the project folder", R"(, "folders": { "output": "." })", outside),
        std::make_tuple("empty", R"(, "folders": { "output": "" })", outside),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithTwoFoldersThatAreTheSameFails_Data()
{
    const std::string same = "\"folders.temp\" and \"folders.output\" in caracal.json are the same folder";
    return {
        std::make_tuple("same name", R"(, "folders": { "temp": "Out", "output": "Out" })", same),
        std::make_tuple("different case", R"(, "folders": { "temp": "Out", "output": "out" })", same),
        std::make_tuple("trailing slash", R"(, "folders": { "temp": "Out", "output": "Out/" })", same),
        std::make_tuple("leading dot", R"(, "folders": { "temp": "Out", "output": "./Out" })", same),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithFolderInsideAnotherFails_Data()
{
    return {
        std::make_tuple("output inside the default temp", R"(, "folders": { "output": "Temp/Out" })", "\"folders.output\" in caracal.json is inside \"folders.temp\""),
        std::make_tuple("libraries inside output", R"(, "folders": { "libraries": "Output/Libraries" })", "\"folders.libraries\" in caracal.json is inside \"folders.output\""),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithFoldersOfWrongFormFails_Data()
{
    return {
        std::make_tuple("folders not an object", R"(, "folders": "Out")", "\"folders\" in caracal.json has to be an object"),
        std::make_tuple("folder not a string", R"(, "folders": { "output": 1 })", "\"folders.output\" in caracal.json has to be a string"),
        std::make_tuple("unsupported folder", R"(, "folders": { "cache": "Out" })", "\"folders.cache\" in caracal.json is not supported"),
    };
}

static void LoadingCaracalJsonReadsItsModes()
{
    const auto result = LoadProjectText("Modes", R"(, "modes": { "debug": { "optimize": "none", "output": "Debug" }, "profile": { "optimize": "speed" } })");

    CaraTest::areEqual(std::string(), result.error);
    const auto& modes = result.project.value().modes;
    CaraTest::areEqual(size_t(2), modes.size());
    CaraTest::areEqual(std::string("debug"), modes.at(0).name);
    CaraTest::isTrue(modes.at(0).optimizationLevel == Caracal::OptimizationLevel::None);
    CaraTest::areEqual(std::string("Debug"), modes.at(0).outputFolder);
    CaraTest::areEqual(std::string("profile"), modes.at(1).name);
    CaraTest::isTrue(modes.at(1).optimizationLevel == Caracal::OptimizationLevel::Speed);
    CaraTest::areEqual(std::string("profile"), modes.at(1).outputFolder);
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithModesOfWrongFormFails_Data()
{
    return {
        std::make_tuple("modes not an object", R"(, "modes": [])", "\"modes\" in caracal.json has to be an object"),
        std::make_tuple("no modes", R"(, "modes": {})", "\"modes\" in caracal.json has to name at least one mode"),
        std::make_tuple("mode not an object", R"(, "modes": { "debug": "none" })", "\"modes.debug\" in caracal.json has to be an object"),
        std::make_tuple("unknown optimization", R"(, "modes": { "debug": { "optimize": "fast" } })", "\"modes.debug.optimize\" in caracal.json has to be \"none\" or \"speed\""),
        std::make_tuple("size optimization", R"(, "modes": { "debug": { "optimize": "size" } })", "\"modes.debug.optimize\" in caracal.json has to be \"none\" or \"speed\""),
        std::make_tuple("output not a string", R"(, "modes": { "debug": { "output": 1 } })", "\"modes.debug.output\" in caracal.json has to be a string"),
        std::make_tuple("mode name not a folder name", R"(, "modes": { "de/bug": {} })", "\"modes.de/bug\" in caracal.json has to be a valid folder name, it contains '/'"),
    };
}

static void LoadingCaracalJsonReadsModesDebugInformation()
{
    const auto result = LoadProjectText("ModesDebugInformation", R"(, "modes": { "debug": { "debugInfo": true }, "release": { "debugInfo": false }, "profile": {} })");

    CaraTest::areEqual(std::string(), result.error);
    const auto& modes = result.project.value().modes;
    CaraTest::areEqual(size_t(3), modes.size());
    CaraTest::isTrue(modes.at(0).debugInfo);
    CaraTest::isFalse(modes.at(1).debugInfo);
    CaraTest::isFalse(modes.at(2).debugInfo);
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithDebugInformationThatIsNotTrueOrFalseFails_Data()
{
    const std::string field = "\"modes.debug.debugInfo\" in caracal.json has to be true or false";
    return {
        std::make_tuple("string", R"(, "modes": { "debug": { "debugInfo": "true" } })", field),
        std::make_tuple("number", R"(, "modes": { "debug": { "debugInfo": 1 } })", field),
        std::make_tuple("null", R"(, "modes": { "debug": { "debugInfo": null } })", field),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithTwoTestModesOrTestThatIsNotTrueOrFalseFails_Data()
{
    const std::string field = "\"modes.debug.test\" in caracal.json has to be true or false";
    return {
        std::make_tuple("two test modes", R"(, "modes": { "debug": { "test": true }, "release": { "test": true } })", "\"modes.debug\" and \"modes.release\" in caracal.json both have \"test\": true"),
        std::make_tuple("string", R"(, "modes": { "debug": { "test": "true" } })", field),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithOutputThatIsNotOneFolderFails_Data()
{
    const std::string field = "\"modes.debug.output\" in caracal.json has to be a valid folder name, ";
    return {
        std::make_tuple("slash", R"(, "modes": { "debug": { "output": "Out/Debug" } })", field + "it contains '/'"),
        std::make_tuple("backslash", R"(, "modes": { "debug": { "output": "Out\\Debug" } })", field + "it contains '\\'"),
        std::make_tuple("parent folder", R"(, "modes": { "debug": { "output": ".." } })", field + "it ends with a space or a dot"),
        std::make_tuple("empty", R"(, "modes": { "debug": { "output": "" } })", field + "it is empty"),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithTwoModesInOneFolderFails_Data()
{
    return {
        std::make_tuple("same output", R"(, "modes": { "debug": { "output": "Same" }, "release": { "output": "same" } })", "\"modes.debug\" and \"modes.release\" in caracal.json both build into Output/Same"),
        std::make_tuple("names that differ in case", R"(, "modes": { "Debug": { "output": "A" }, "debug": { "output": "B" } })", "\"modes.Debug\" and \"modes.debug\" in caracal.json both build into Temp/Debug"),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithTwoDefaultModesOrDefaultThatIsNotTrueOrFalseFails_Data()
{
    const std::string field = "\"modes.debug.default\" in caracal.json has to be true or false";
    return {
        std::make_tuple("string", R"(, "modes": { "debug": { "default": "true" } })", field),
        std::make_tuple("number", R"(, "modes": { "debug": { "default": 1 } })", field),
        std::make_tuple("two defaults", R"(, "modes": { "debug": { "default": true }, "release": { "default": true } })", "\"modes.debug\" and \"modes.release\" in caracal.json both have \"default\": true"),
    };
}

static std::string AnswerRangeMessage(const std::string& minimum, const std::string& maximum)
{
    return "\"constants.answer.value\" in caracal.json has to be a number between " + minimum + " and " + maximum;
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithConstantsThatCannotWorkFails_Data()
{
    const std::string range = AnswerRangeMessage("-2147483648", "2147483647");
    const std::string type = R"("constants.answer.type" in caracal.json has to be "bool", "f32", "f64", "i8", "i16", "i32", "i64", "string", "u8", "u16", "u32", "u64")";
    return {
        std::make_tuple("constants that are not an object", R"(, "constants": [])" + DebugModeField, "\"constants\" in caracal.json has to be an object"),
        std::make_tuple("a constant that is not an object", R"(, "constants": { "answer": 42 })" + DebugModeField, "\"constants.answer\" in caracal.json has to be an object"),
        std::make_tuple("an unknown key", R"(, "constants": { "answer": { "type": "i32", "value": 1, "default": 2 } })" + DebugModeField, "\"constants.answer.default\" in caracal.json is not supported"),
        std::make_tuple("no type", R"(, "constants": { "answer": { "value": 1 } })" + DebugModeField, "\"constants.answer\" in caracal.json has no \"type\""),
        std::make_tuple("no value", R"(, "constants": { "answer": { "type": "i32" } })" + DebugModeField, "\"constants.answer\" in caracal.json has no \"value\""),
        std::make_tuple("an unknown type", R"(, "constants": { "answer": { "type": "cstring", "value": "a" } })" + DebugModeField, type),
        std::make_tuple("a bool that is not true or false", R"(, "constants": { "answer": { "type": "bool", "value": 1 } })" + DebugModeField, "\"constants.answer.value\" in caracal.json has to be true or false"),
        std::make_tuple("an i32 that is not a whole number", R"(, "constants": { "answer": { "type": "i32", "value": 1.5 } })" + DebugModeField, range),
        std::make_tuple("an i32 above the range", R"(, "constants": { "answer": { "type": "i32", "value": 2147483648 } })" + DebugModeField, range),
        std::make_tuple("an i32 below the range", R"(, "constants": { "answer": { "type": "i32", "value": -2147483649 } })" + DebugModeField, range),
        std::make_tuple("an i8 below the range", R"(, "constants": { "answer": { "type": "i8", "value": -129 } })" + DebugModeField, AnswerRangeMessage("-128", "127")),
        std::make_tuple("an i16 below the range", R"(, "constants": { "answer": { "type": "i16", "value": -32769 } })" + DebugModeField, AnswerRangeMessage("-32768", "32767")),
        std::make_tuple("an i64 below the range", R"(, "constants": { "answer": { "type": "i64", "value": -9223372036854775809 } })" + DebugModeField, AnswerRangeMessage("-9223372036854775808", "9223372036854775807")),
        std::make_tuple("a u8 below the range", R"(, "constants": { "answer": { "type": "u8", "value": -1 } })" + DebugModeField, AnswerRangeMessage("0", "255")),
        std::make_tuple("a u16 above the range", R"(, "constants": { "answer": { "type": "u16", "value": 65536 } })" + DebugModeField, AnswerRangeMessage("0", "65535")),
        std::make_tuple("a u32 above the range", R"(, "constants": { "answer": { "type": "u32", "value": 4294967296 } })" + DebugModeField, AnswerRangeMessage("0", "4294967295")),
        std::make_tuple("a u64 above the range", R"(, "constants": { "answer": { "type": "u64", "value": 18446744073709551616 } })" + DebugModeField, AnswerRangeMessage("0", "18446744073709551615")),
        std::make_tuple("an f32 above the range", R"(, "constants": { "answer": { "type": "f32", "value": 3.5e38 } })" + DebugModeField, "\"constants.answer.value\" in caracal.json has to be a number that fits in an f32"),
        std::make_tuple("an f64 that is a string", R"(, "constants": { "answer": { "type": "f64", "value": "1.5" } })" + DebugModeField, "\"constants.answer.value\" in caracal.json has to be a number that fits in an f64"),
        std::make_tuple("a string that is not a string", R"(, "constants": { "answer": { "type": "string", "value": 1 } })" + DebugModeField, "\"constants.answer.value\" in caracal.json has to be a string"),
        std::make_tuple("a string with a NUL", R"(, "constants": { "answer": { "type": "string", "value": "a\u0000b" } })" + DebugModeField, "\"constants.answer.value\" in caracal.json has to be a string without a NUL"),
        std::make_tuple("a name that is a keyword", R"(, "constants": { "return": { "type": "i32", "value": 1 } })" + DebugModeField, "\"constants.return\" in caracal.json has to be a valid constant name"),
        std::make_tuple("a name with a leading digit", R"(, "constants": { "1answer": { "type": "i32", "value": 1 } })" + DebugModeField, "\"constants.1answer\" in caracal.json has to be a valid constant name"),
        std::make_tuple("a name that is only an underscore", R"(, "constants": { "_": { "type": "i32", "value": 1 } })" + DebugModeField, "\"constants._\" in caracal.json has to be a valid constant name"),
    };
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithModeConstantsThatCannotWorkFails_Data()
{
    return {
        std::make_tuple("mode constants that are not an object", R"(, "modes": { "Debug": { "constants": [] } })", "\"modes.Debug.constants\" in caracal.json has to be an object"),
        std::make_tuple("a mode constant with a wrong value", R"(, "modes": { "Debug": { "constants": { "logLevel": { "type": "i32", "value": 1.5 } } } })", "\"modes.Debug.constants.logLevel.value\" in caracal.json has to be a number between -2147483648 and 2147483647"),
        std::make_tuple("an overwrite with another type", R"(, "constants": { "logLevel": { "type": "i32", "value": 0 } }, "modes": { "Debug": { "constants": { "logLevel": { "type": "bool", "value": true } } } })", "\"modes.Debug.constants.logLevel\" in caracal.json has to be an i32 like \"constants.logLevel\""),
        std::make_tuple("an overwrite of a u8 with an i32", R"(, "constants": { "logLevel": { "type": "u8", "value": 0 } }, "modes": { "Debug": { "constants": { "logLevel": { "type": "i32", "value": 3 } } } })", "\"modes.Debug.constants.logLevel\" in caracal.json has to be a u8 like \"constants.logLevel\""),
        std::make_tuple("a mode constant another mode does not declare", R"(, "modes": { "Debug": { "constants": { "tracing": { "type": "bool", "value": true } } }, "Release": {} })", "\"modes.Release\" in caracal.json has no constant \"tracing\", which \"modes.Debug\" declares and \"constants\" does not"),
        std::make_tuple("mode constants with different types", R"(, "modes": { "Debug": { "constants": { "tracing": { "type": "bool", "value": true } } }, "Release": { "constants": { "tracing": { "type": "i32", "value": 1 } } } })", "\"modes.Debug.constants.tracing\" and \"modes.Release.constants.tracing\" in caracal.json have different types"),
    };
}

static void LoadingCaracalJsonKeepsDependencyOrderAndPreludeFlag()
{
    const auto result = LoadProjectText("Dependencies", R"(, "dependencies": [ { "path": "Prelude", "prelude": true }, { "path": "Core" } ])" + DebugModeField);

    CaraTest::areEqual(std::string(), result.error);
    const auto& dependencies = result.project.value().dependencies;
    CaraTest::areEqual(size_t(2), dependencies.size());
    CaraTest::areEqual(std::string("Prelude"), dependencies.at(0).path.generic_string());
    CaraTest::isTrue(dependencies.at(0).isPrelude);
    CaraTest::areEqual(std::string("Core"), dependencies.at(1).path.generic_string());
    CaraTest::isFalse(dependencies.at(1).isPrelude);
}

static void LoadingCaracalJsonWithDependenciesButNoPreludeSucceeds()
{
    const auto result = LoadProjectText("NoPreludeDependency", R"(, "dependencies": [ { "path": "Core" } ])" + DebugModeField);

    CaraTest::areEqual(std::string(), result.error);
    const auto& dependencies = result.project.value().dependencies;
    CaraTest::areEqual(size_t(1), dependencies.size());
    CaraTest::isFalse(dependencies.at(0).isPrelude);
}

static void LoadingCaracalJsonWithoutDependenciesUsesCompilerLibraries()
{
    const auto result = LoadProjectText("NoDependencies", DebugModeField);

    CaraTest::areEqual(std::string(), result.error);
    CaraTest::isTrue(result.project.value().dependencies.empty());
}

static std::vector<std::tuple<std::string, std::string, std::string>> LoadingCaracalJsonWithDependenciesThatCannotWorkFails_Data()
{
    return {
        std::make_tuple("not a list", R"(, "dependencies": { "path": "Prelude" })", "\"dependencies\" in caracal.json has to be a list"),
        std::make_tuple("entry not an object", R"(, "dependencies": [ "Prelude" ])", "\"dependencies[0]\" in caracal.json has to be an object"),
        std::make_tuple("entry without a path", R"(, "dependencies": [ { "prelude": true } ])", "\"dependencies[0]\" in caracal.json has no \"path\""),
        std::make_tuple("path not a string", R"(, "dependencies": [ { "path": 1, "prelude": true } ])", "\"dependencies[0].path\" in caracal.json has to be a string"),
        std::make_tuple("prelude not true or false", R"(, "dependencies": [ { "path": "Prelude", "prelude": "yes" } ])", "\"dependencies[0].prelude\" in caracal.json has to be true or false"),
        std::make_tuple("unsupported field", R"(, "dependencies": [ { "path": "Prelude", "prelude": true, "kind": "library" } ])", "\"dependencies[0].kind\" in caracal.json is not supported"),
        std::make_tuple("path outside the libraries folder", R"(, "dependencies": [ { "path": "../Prelude", "prelude": true } ])", "\"dependencies[0].path\" in caracal.json has to be a folder inside \"folders.libraries\""),
        std::make_tuple("path that does not exist", R"(, "dependencies": [ { "path": "Prelude", "prelude": true }, { "path": "Missing" } ])", "\"dependencies[1].path\" in caracal.json is \"Missing\", but Libraries/Missing does not exist"),
        std::make_tuple("two preludes", R"(, "dependencies": [ { "path": "Prelude", "prelude": true }, { "path": "Core", "prelude": true } ])", "\"dependencies[0]\" and \"dependencies[1]\" in caracal.json both have \"prelude\": true"),
    };
}

static void LoadingCaracalJsonThatIsNotValidJsonReportsLineAndColumn()
{
    const auto result = Caracal::loadProject(FixtureProjectFile("InvalidJson"));

    CaraTest::isFalse(result.project.has_value());
    CaraTest::isTrue(result.error.starts_with("caracal.json is not valid JSON, parse error at line 3, column 1"));
}

static std::vector<std::string> RelativeSourcePaths(const Caracal::Project& project)
{
    const auto sources = Caracal::collectProjectSources(project);
    CaraTest::areEqual(std::string(), sources.error);

    std::vector<std::string> relativePaths{};
    for (const auto& sourceFile : sources.sourceFiles)
        relativePaths.push_back(sourceFile.lexically_relative(project.rootDirectory).generic_string());

    return relativePaths;
}

static void CollectingSourcesSkipsNestedProject()
{
    const auto workingDirectory = EmptyScratchDirectory("Nested");
    Caracal::File::writeText(workingDirectory / "main.cara", "");
    std::filesystem::create_directories(workingDirectory / "Inner" / "Deeper");
    Caracal::File::writeText(workingDirectory / "Inner" / "caracal.json", "{ \"name\": \"Inner\" }\n");
    Caracal::File::writeText(workingDirectory / "Inner" / "inner.cara", "");
    Caracal::File::writeText(workingDirectory / "Inner" / "Deeper" / "deeper.cara", "");

    const auto relativePaths = RelativeSourcePaths(Caracal::Project{ "Nested", workingDirectory });

    CaraTest::areEqual(size_t(1), relativePaths.size());
    CaraTest::areEqual(std::string("main.cara"), relativePaths.at(0));
}

static void CollectingSourcesSkipsProjectTempAndOutputFolders()
{
    const auto workingDirectory = EmptyScratchDirectory("TempAndOutput");
    Caracal::File::writeText(workingDirectory / "main.cara", "");
    std::filesystem::create_directories(workingDirectory / "Temp");
    std::filesystem::create_directories(workingDirectory / "Output");
    std::filesystem::create_directories(workingDirectory / "Source" / "Output");
    Caracal::File::writeText(workingDirectory / "Temp" / "temp.cara", "");
    Caracal::File::writeText(workingDirectory / "Output" / "output.cara", "");
    Caracal::File::writeText(workingDirectory / "Source" / "Output" / "nested.cara", "");

    const auto relativePaths = RelativeSourcePaths(Caracal::Project{ "TempAndOutput", workingDirectory });

    CaraTest::areEqual(size_t(2), relativePaths.size());
    CaraTest::areEqual(std::string("Source/Output/nested.cara"), relativePaths.at(0));
    CaraTest::areEqual(std::string("main.cara"), relativePaths.at(1));
}

static void CollectingSourcesSortsThemByRelativePath()
{
    const auto workingDirectory = EmptyScratchDirectory("Ordered");
    std::filesystem::create_directories(workingDirectory / "a");
    Caracal::File::writeText(workingDirectory / "b.cara", "");
    Caracal::File::writeText(workingDirectory / "a.cara", "");
    Caracal::File::writeText(workingDirectory / "a-b.cara", "");
    Caracal::File::writeText(workingDirectory / "a" / "z.cara", "");
    Caracal::File::writeText(workingDirectory / "notes.txt", "");

    const auto relativePaths = RelativeSourcePaths(Caracal::Project{ "Ordered", workingDirectory });

    CaraTest::areEqual(size_t(4), relativePaths.size());
    CaraTest::areEqual(std::string("a/z.cara"), relativePaths.at(0));
    CaraTest::areEqual(std::string("a-b.cara"), relativePaths.at(1));
    CaraTest::areEqual(std::string("a.cara"), relativePaths.at(2));
    CaraTest::areEqual(std::string("b.cara"), relativePaths.at(3));
}

static void CollectingSourcesSkipsFoldersFromCaracalJson()
{
    const auto workingDirectory = EmptyScratchDirectory("MovedFolders");
    Caracal::File::writeText(workingDirectory / "main.cara", "");
    for (const auto* folder : { "Lib", "Obj", "Out", "Temp" })
    {
        std::filesystem::create_directories(workingDirectory / folder);
        Caracal::File::writeText(workingDirectory / folder / "inside.cara", "");
    }

    Caracal::Project project{ "MovedFolders", workingDirectory };
    project.folders = { "Lib", "Obj", "Out" };
    const auto relativePaths = RelativeSourcePaths(project);

    CaraTest::areEqual(size_t(2), relativePaths.size());
    CaraTest::areEqual(std::string("Temp/inside.cara"), relativePaths.at(0));
    CaraTest::areEqual(std::string("main.cara"), relativePaths.at(1));
}

static void CreatingBuildCommandUsesTempAndOutputFoldersFromCaracalJson()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandFolders");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    auto project = ProjectWithDefaultModes("Hello", workingDirectory);
    project.folders = { "Libraries", "Obj", "Out" };
    const auto buildCommand = Caracal::createProjectBuildCommand(project).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual(workingDirectory / "Obj" / "Debug" / "Hello.o", buildCommand->objectFilePath);
    CaraTest::areEqual(workingDirectory / "Out" / "Debug" / "Hello.exe", buildCommand->executablePath);
}

static void CreatingBuildCommandUsesProjectPreludeAndLibraries()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandLibraries");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    auto project = ProjectWithDefaultModes("Hello", workingDirectory);
    project.dependencies = { { "Prelude", true }, { "Core", false } };
    const auto buildCommand = Caracal::createProjectBuildCommand(project).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((workingDirectory / "Libraries" / "Prelude").string(), buildCommand->preludeDirectory.string());
    CaraTest::areEqual(size_t(1), buildCommand->libraryDirectories.size());
    CaraTest::areEqual((workingDirectory / "Libraries" / "Core").string(), buildCommand->libraryDirectories.at(0).string());
}

static void CreatingBuildCommandWithoutPreludeUsesCompilerPrelude()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandCompilerPrelude");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    auto project = ProjectWithDefaultModes("Hello", workingDirectory);
    project.dependencies = { { "Core", false } };
    const auto buildCommand = Caracal::createProjectBuildCommand(project).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((Caracal::compilerDirectory() / "Prelude").string(), buildCommand->preludeDirectory.string());
    CaraTest::areEqual(size_t(1), buildCommand->libraryDirectories.size());
    CaraTest::areEqual((workingDirectory / "Libraries" / "Core").string(), buildCommand->libraryDirectories.at(0).string());
}

static void CreatingBuildCommandWithoutDependenciesUsesCompilerLibraries()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandCompilerLibraries");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(ProjectWithDefaultModes("Hello", workingDirectory)).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((Caracal::compilerDirectory() / "Prelude").string(), buildCommand->preludeDirectory.string());
    CaraTest::areEqual(size_t(1), buildCommand->libraryDirectories.size());
    CaraTest::areEqual((Caracal::compilerDirectory() / "Core").string(), buildCommand->libraryDirectories.at(0).string());
}

// sorted and separated by spaces, "Libraries/Core/A.cara Libraries/Core/B.cara"
static std::string JoinedPaths(std::vector<std::filesystem::path> paths)
{
    std::ranges::sort(paths);

    std::string joinedPaths{};
    for (const auto& path : paths)
    {
        if (!joinedPaths.empty())
            joinedPaths += " ";

        joinedPaths += path.generic_string();
    }

    return joinedPaths;
}

static std::filesystem::path ScratchCompilerDirectory(const std::string& name)
{
    const auto compilerDirectory = EmptyScratchDirectory(name);
    std::filesystem::create_directories(compilerDirectory / "Core" / "Sub");
    Caracal::File::writeText(compilerDirectory / "Core" / "A.cara", "def a() i32\n{\n    return 1;\n}\n");
    Caracal::File::writeText(compilerDirectory / "Core" / "B.cara", "def b() i32\n{\n    return 2;\n}\n");
    Caracal::File::writeText(compilerDirectory / "Core" / "Sub" / "C.cara", "def c() i32\n{\n    return 3;\n}\n");
    return compilerDirectory;
}

static Caracal::Project ProjectWithCoreCopy(const std::filesystem::path& projectDirectory, const std::filesystem::path& compilerDirectory)
{
    std::filesystem::create_directories(projectDirectory / "Libraries");
    std::filesystem::copy(compilerDirectory / "Core", projectDirectory / "Libraries" / "Core", std::filesystem::copy_options::recursive);

    Caracal::Project project{ "Hello", projectDirectory };
    project.dependencies = { { "Core", false } };
    return project;
}

static void UpdatingProjectRestoresRemovesAndAddsCoreFiles()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateCompiler");
    const auto projectDirectory = EmptyScratchDirectory("UpdateProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    const auto projectCore = projectDirectory / "Libraries" / "Core";
    Caracal::File::writeText(projectCore / "A.cara", "changed\n");
    std::filesystem::remove(projectCore / "B.cara");
    std::filesystem::create_directories(projectCore / "Extra");
    Caracal::File::writeText(projectCore / "Extra" / "Old.cara", "old\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::areEqual(std::string("Libraries/Core"), update.coreCopy.generic_string());
    CaraTest::areEqual(std::string("Libraries/Core/B.cara"), JoinedPaths(update.addedFiles));
    CaraTest::areEqual(std::string("Libraries/Core/A.cara"), JoinedPaths(update.changedFiles));
    CaraTest::areEqual(std::string("Libraries/Core/Extra/Old.cara"), JoinedPaths(update.removedFiles));
    CaraTest::areEqual(RelativeFilePathsIn(compilerDirectory / "Core"), RelativeFilePathsIn(projectCore));
    CaraTest::areEqual(ReadText(compilerDirectory / "Core" / "A.cara"), ReadText(projectCore / "A.cara"));
    CaraTest::isFalse(std::filesystem::exists(projectCore / "Extra"));
}

static void UpdatingCurrentProjectChangesNothing()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateCurrentCompiler");
    const auto projectDirectory = EmptyScratchDirectory("UpdateCurrentProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::areEqual(std::string(), JoinedPaths(update.addedFiles));
    CaraTest::areEqual(std::string(), JoinedPaths(update.changedFiles));
    CaraTest::areEqual(std::string(), JoinedPaths(update.removedFiles));
}

static void UpdatingProjectWithDryListsChangesAndMakesNone()
{
    const auto compilerDirectory = ScratchCompilerDirectory("DryUpdateCompiler");
    const auto projectDirectory = EmptyScratchDirectory("DryUpdateProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    const auto projectCore = projectDirectory / "Libraries" / "Core";
    Caracal::File::writeText(projectCore / "A.cara", "changed\n");
    std::filesystem::remove(projectCore / "B.cara");
    Caracal::File::writeText(projectCore / "Old.cara", "old\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, true);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::areEqual(std::string("Libraries/Core/B.cara"), JoinedPaths(update.addedFiles));
    CaraTest::areEqual(std::string("Libraries/Core/A.cara"), JoinedPaths(update.changedFiles));
    CaraTest::areEqual(std::string("Libraries/Core/Old.cara"), JoinedPaths(update.removedFiles));
    CaraTest::areEqual(std::string("A.cara Old.cara Sub/C.cara"), RelativeFilePathsIn(projectCore));
    CaraTest::areEqual(std::string("changed\n"), ReadText(projectCore / "A.cara"));
}

static void UpdatingProjectLeavesItsOwnFilesAlone()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateOwnFilesCompiler");
    const auto projectDirectory = EmptyScratchDirectory("UpdateOwnFilesProject");
    auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    project.dependencies.push_back({ "Prelude", true });
    std::filesystem::create_directories(projectDirectory / "Libraries" / "Prelude");
    std::filesystem::create_directories(projectDirectory / "Temp");
    std::filesystem::create_directories(projectDirectory / "Output");
    Caracal::File::writeText(projectDirectory / "caracal.json", "{ \"name\": \"Hello\" }\n");
    Caracal::File::writeText(projectDirectory / "main.cara", "own main\n");
    Caracal::File::writeText(projectDirectory / "Libraries" / "Prelude" / "C.cara", "own prelude\n");
    Caracal::File::writeText(projectDirectory / "Temp" / "Hello.o", "object\n");
    Caracal::File::writeText(projectDirectory / "Output" / "Hello.exe", "program\n");
    Caracal::File::writeText(projectDirectory / "Libraries" / "Core" / "A.cara", "changed\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual(std::string("Libraries/Core/A.cara"), JoinedPaths(update.changedFiles));
    CaraTest::areEqual(std::string("{ \"name\": \"Hello\" }\n"), ReadText(projectDirectory / "caracal.json"));
    CaraTest::areEqual(std::string("own main\n"), ReadText(projectDirectory / "main.cara"));
    CaraTest::areEqual(std::string("own prelude\n"), ReadText(projectDirectory / "Libraries" / "Prelude" / "C.cara"));
    CaraTest::areEqual(std::string("object\n"), ReadText(projectDirectory / "Temp" / "Hello.o"));
    CaraTest::areEqual(std::string("program\n"), ReadText(projectDirectory / "Output" / "Hello.exe"));
}

static void UpdatingProjectWithoutCoreCopyChangesNothing()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateNoCopyCompiler");
    const auto projectDirectory = EmptyScratchDirectory("UpdateNoCopyProject");

    const auto update = Caracal::updateProject(Caracal::Project{ "Hello", projectDirectory }, compilerDirectory, false);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::areEqual(std::string(), update.coreCopy.generic_string());
    CaraTest::isTrue(std::filesystem::is_empty(projectDirectory));
}

static void UpdatingProjectWithoutCoreNextToCompilerFails()
{
    const auto compilerDirectory = EmptyScratchDirectory("UpdateCompilerWithoutCore");
    const auto projectDirectory = EmptyScratchDirectory("UpdateWithoutCoreProject");
    Caracal::Project project{ "Hello", projectDirectory };
    project.dependencies = { { "Core", false } };

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual("Couldn't update the project, there is no Core folder in " + compilerDirectory.string(), update.error);
    CaraTest::isTrue(std::filesystem::is_empty(projectDirectory));
}

static void WriteLldbFormatters(const std::filesystem::path& folder, std::string_view text)
{
    std::filesystem::create_directories(folder);
    Caracal::File::writeText(folder / "caracal_lldb.py", text);
}

static void UpdatingProjectRewritesOlderLldbFormatters()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateFormattersCompiler");
    WriteLldbFormatters(compilerDirectory / "Debugger", "new\n");
    const auto projectDirectory = EmptyScratchDirectory("UpdateFormattersProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    WriteLldbFormatters(projectDirectory / ".vscode", "old\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::isTrue(update.changesLldbFormatters);
    CaraTest::areEqual(std::string("new\n"), ReadText(projectDirectory / ".vscode" / "caracal_lldb.py"));
    CaraTest::areEqual(std::string(), JoinedPaths(update.changedFiles));
}

static void UpdatingProjectWithDryReportsOlderLldbFormattersAndKeepsThem()
{
    const auto compilerDirectory = ScratchCompilerDirectory("DryUpdateFormattersCompiler");
    WriteLldbFormatters(compilerDirectory / "Debugger", "new\n");
    const auto projectDirectory = EmptyScratchDirectory("DryUpdateFormattersProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    WriteLldbFormatters(projectDirectory / ".vscode", "old\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, true);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::isTrue(update.changesLldbFormatters);
    CaraTest::areEqual(std::string("old\n"), ReadText(projectDirectory / ".vscode" / "caracal_lldb.py"));
}

static void UpdatingProjectWithCurrentLldbFormattersChangesNothing()
{
    const auto compilerDirectory = ScratchCompilerDirectory("UpdateCurrentFormattersCompiler");
    WriteLldbFormatters(compilerDirectory / "Debugger", "current\n");
    const auto projectDirectory = EmptyScratchDirectory("UpdateCurrentFormattersProject");
    const auto project = ProjectWithCoreCopy(projectDirectory, compilerDirectory);
    WriteLldbFormatters(projectDirectory / ".vscode", "current\n");

    const auto update = Caracal::updateProject(project, compilerDirectory, false);

    CaraTest::areEqual(std::string(), update.error);
    CaraTest::isFalse(update.changesLldbFormatters);
    CaraTest::areEqual(std::string("current\n"), ReadText(projectDirectory / ".vscode" / "caracal_lldb.py"));
}

static void FindingModeTheProjectDoesNotHaveListsItsModes()
{
    auto project = ProjectWithDefaultModes("Hello", "C:/Hello");
    project.modes.push_back({ "Profile", Caracal::OptimizationLevel::Speed, "Profile" });

    const auto result = Caracal::findProjectMode(project, "fast");

    CaraTest::isFalse(result.mode.has_value());
    CaraTest::areEqual(std::string("There is no mode \"fast\" in caracal.json, the project has Debug, Release, Test and Profile"), result.error);
}

static void CreatingBuildCommandForDebugBuildsIntoTheModesFolders()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandDebug");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(ProjectWithDefaultModes("Hello", workingDirectory)).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((workingDirectory / "Temp" / "Debug" / "Hello.o").string(), buildCommand->objectFilePath.string());
    CaraTest::areEqual((workingDirectory / "Output" / "Debug" / "Hello.exe").string(), buildCommand->executablePath.string());
    CaraTest::isTrue(buildCommand->optimizationLevel == Caracal::OptimizationLevel::None);
}

static void CreatingBuildCommandForModeWithoutOutputUsesModesName()
{
    const auto result = LoadProjectText("BuildCommandRelease", R"(, "modes": { "release": { "optimize": "speed" } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "release").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((project.rootDirectory / "Temp" / "release" / "Hello.o").string(), buildCommand->objectFilePath.string());
    CaraTest::areEqual((project.rootDirectory / "Output" / "release" / "Hello.exe").string(), buildCommand->executablePath.string());
    CaraTest::isTrue(buildCommand->optimizationLevel == Caracal::OptimizationLevel::Speed);
}

static void CreatingBuildCommandWithoutModeUsesDefaultMode()
{
    const auto result = LoadProjectText("BuildCommandDefaultMode", R"(, "modes": { "fast": { "optimize": "speed", "default": false }, "slow": { "default": true } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project).buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::areEqual((project.rootDirectory / "Output" / "slow" / "Hello.exe").string(), buildCommand->executablePath.string());
    CaraTest::isTrue(buildCommand->optimizationLevel == Caracal::OptimizationLevel::None);
}

template<typename T>
static std::optional<T> ConstantValue(const std::vector<Caracal::ProjectConstant>& constants, std::string_view name)
{
    const auto constant = std::ranges::find(constants, name, &Caracal::ProjectConstant::name);
    if (constant == constants.end())
        return std::nullopt;

    const auto* value = std::get_if<T>(&constant->value);
    if (value == nullptr)
        return std::nullopt;

    return *value;
}

static void BuildCommandForModeUsesModesConstantValues()
{
    const auto result = LoadProjectText("BuildCommandModeConstants", R"(, "constants": { "logLevel": { "type": "i32", "value": 0 } }, "modes": { "Debug": { "constants": { "logLevel": { "type": "i32", "value": 3 }, "tracing": { "type": "bool", "value": true } } }, "Release": { "constants": { "tracing": { "type": "bool", "value": false } } } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto debugCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;
    const auto releaseCommand = Caracal::createProjectBuildCommand(project, "Release").buildCommand;

    CaraTest::isTrue(debugCommand.has_value());
    CaraTest::isTrue(releaseCommand.has_value());
    CaraTest::isTrue(ConstantValue<i32>(debugCommand->projectConstants, "logLevel") == 3);
    CaraTest::isTrue(ConstantValue<bool>(debugCommand->projectConstants, "tracing") == true);
    CaraTest::isTrue(ConstantValue<i32>(releaseCommand->projectConstants, "logLevel") == 0);
    CaraTest::isTrue(ConstantValue<bool>(releaseCommand->projectConstants, "tracing") == false);
}

static void BuildCommandForProjectAddsItsModeNameAsConstant()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandModeName");
    Caracal::File::writeText(workingDirectory / "main.cara", "");
    const auto project = ProjectWithDefaultModes("Hello", workingDirectory);

    const auto debugCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;
    const auto releaseCommand = Caracal::createProjectBuildCommand(project, "Release").buildCommand;

    CaraTest::isTrue(debugCommand.has_value());
    CaraTest::isTrue(releaseCommand.has_value());
    CaraTest::isTrue(ConstantValue<std::string>(debugCommand->projectConstants, "__caracal_build_mode_name") == "Debug");
    CaraTest::isTrue(ConstantValue<std::string>(releaseCommand->projectConstants, "__caracal_build_mode_name") == "Release");
}

static bool ProjectBuildDeclaresConstant(const std::string& scratchName, std::string_view constantName)
{
    const auto result = LoadProjectText(scratchName, DebugModeField);
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    const auto& constants = buildCommand->projectConstants;
    return std::ranges::find(constants, constantName, &Caracal::ProjectConstant::name) != constants.end();
}

static void BuildCommandForProjectAddsItsNameAsConstant()
{
    CaraTest::isTrue(ProjectBuildDeclaresConstant("BuildCommandProjectName", "__caracal_project_name"));
}

static void BuildCommandForProjectAddsItsConstants()
{
    const auto result = LoadProjectText("BuildCommandConstants", R"(, "constants": { "answer": { "type": "i32", "value": -42 }, "enabled": { "type": "bool", "value": true }, "greeting": { "type": "string", "value": "say \"hi\"" } })" + DebugModeField);
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    const auto text = Caracal::createProjectConstantsSource(buildCommand->projectConstants);
    CaraTest::isTrue(text.find("answer : i32 : -42;\n") != std::string::npos);
    CaraTest::isTrue(text.find("enabled : bool : true;\n") != std::string::npos);
    CaraTest::isTrue(text.find(R"(greeting : string : "say \"hi\"";)") != std::string::npos);
}

static void BuildCommandForProjectWritesEveryType(const std::string& /*testName*/, const std::string& constant, const std::string& expectedDeclaration)
{
    const auto result = LoadProjectText("BuildCommandEveryType", R"(, "constants": { "value": )" + constant + " }" + DebugModeField);
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    const auto text = Caracal::createProjectConstantsSource(buildCommand->projectConstants);
    CaraTest::isTrue(text.find(expectedDeclaration + "\n") != std::string::npos);
}

static std::vector<std::tuple<std::string, std::string, std::string>> BuildCommandForProjectWritesEveryType_Data()
{
    return {
        std::make_tuple("the lowest i8", R"({ "type": "i8", "value": -128 })", "value : i8 : -128;"),
        std::make_tuple("the highest i16", R"({ "type": "i16", "value": 32767 })", "value : i16 : 32767;"),
        std::make_tuple("the highest i64", R"({ "type": "i64", "value": 9223372036854775807 })", "value : i64 : 9223372036854775807;"),
        std::make_tuple("the highest u8", R"({ "type": "u8", "value": 255 })", "value : u8 : 255;"),
        std::make_tuple("the highest u16", R"({ "type": "u16", "value": 65535 })", "value : u16 : 65535;"),
        std::make_tuple("the highest u32", R"({ "type": "u32", "value": 4294967295 })", "value : u32 : 4294967295;"),
        std::make_tuple("the highest u64", R"({ "type": "u64", "value": 18446744073709551615 })", "value : u64 : 18446744073709551615;"),
        std::make_tuple("an f32", R"({ "type": "f32", "value": 0.5 })", "value : f32 : 0.5'f32;"),
        std::make_tuple("an f64 from a whole number", R"({ "type": "f64", "value": 1 })", "value : f64 : 1'f64;"),
    };
}

// the literal between "value : f32 : " and "'f32;"
static std::string GeneratedFloatLiteral(const Caracal::ProjectConstant& constant, const std::string& typeName)
{
    const auto text = Caracal::createProjectConstantsSource({ constant });

    const auto prefix = "value : " + typeName + " : ";
    const auto suffix = "'" + typeName + ";\n";
    const auto start = text.find(prefix);
    const auto end = text.find(suffix);
    CaraTest::isTrue(start != std::string::npos);
    CaraTest::isTrue(end != std::string::npos);
    return text.substr(start + prefix.size(), end - start - prefix.size());
}

static void F32ConstantsReadBackUnchanged(const std::string& /*testName*/, f32 value)
{
    const Caracal::ProjectConstant constant{ "value", value };

    const auto literal = GeneratedFloatLiteral(constant, "f32");

    CaraTest::isTrue(Caracal::tryParseF32Literal(literal) == value);
}

static std::vector<std::tuple<std::string, f32>> F32ConstantsReadBackUnchanged_Data()
{
    return {
        std::make_tuple("the largest f32", std::numeric_limits<f32>::max()),
        std::make_tuple("the smallest positive f32", std::numeric_limits<f32>::denorm_min()),
    };
}

static void F64ConstantsReadBackUnchanged(const std::string& /*testName*/, f64 value)
{
    const Caracal::ProjectConstant constant{ "value", value };

    const auto literal = GeneratedFloatLiteral(constant, "f64");

    CaraTest::isTrue(Caracal::tryParseF64Literal(literal) == value);
}

static std::vector<std::tuple<std::string, f64>> F64ConstantsReadBackUnchanged_Data()
{
    return {
        std::make_tuple("the largest f64", std::numeric_limits<f64>::max()),
        std::make_tuple("the smallest positive f64", std::numeric_limits<f64>::denorm_min()),
    };
}

static void BuildCommandForProjectAddsItsVersionAsConstant()
{
    CaraTest::isTrue(ProjectBuildDeclaresConstant("BuildCommandProjectVersion", "__caracal_project_version"));
}

static void FindingModeWithoutNameWhenNoModeIsDefaultListsTheModes()
{
    Caracal::Project project{ "Hello", "C:/Hello" };
    project.modes = { { "Debug", Caracal::OptimizationLevel::None, "Debug" }, { "Release", Caracal::OptimizationLevel::Speed, "Release" } };

    const auto result = Caracal::findProjectMode(project, std::nullopt);

    CaraTest::isFalse(result.mode.has_value());
    CaraTest::areEqual(std::string("No mode in caracal.json has \"default\": true, pass one with -mode, the project has Debug and Release"), result.error);
}

static void FindingTestModeUsesModeThatRunsTests()
{
    const auto project = ProjectWithDefaultModes("Hello", "C:/Hello");

    const auto result = Caracal::findProjectTestMode(project);

    CaraTest::areEqual(std::string(), result.error);
    CaraTest::areEqual(std::string("Test"), result.mode.value().name);
}

static void FindingTestModeWhenNoModeRunsTestsListsTheModes()
{
    Caracal::Project project{ "Hello", "C:/Hello" };
    project.modes = { { .name = "Debug", .outputFolder = "Debug", .isDefault = true }, { .name = "Release", .outputFolder = "Release" } };

    const auto result = Caracal::findProjectTestMode(project);

    CaraTest::isFalse(result.mode.has_value());
    CaraTest::areEqual(std::string("No mode in caracal.json has \"test\": true, add one, the project has Debug and Release"), result.error);
}

static void CreatingBuildCommandForUnknownModeFails()
{
    const auto workingDirectory = EmptyScratchDirectory("BuildCommandUnknownMode");
    Caracal::File::writeText(workingDirectory / "main.cara", "");

    CaraTest::isFalse(Caracal::createProjectBuildCommand(Caracal::Project{ "Hello", workingDirectory }, "fast").buildCommand.has_value());
}

static void CheckingProjectNameRejectsNamesWindowsCannotUseAsFileName(const std::string& /*testName*/, const std::string& name, const std::string& expectedProblem)
{
    const auto problem = Caracal::checkProjectName(name);

    CaraTest::isTrue(problem.has_value());
    CaraTest::areEqual(expectedProblem, problem.value());
}

static std::vector<std::tuple<std::string, std::string, std::string>> CheckingProjectNameRejectsNamesWindowsCannotUseAsFileName_Data()
{
    return {
        std::make_tuple("empty", "", "it is empty"),
        std::make_tuple("slash", "Hello/World", "it contains '/'"),
        std::make_tuple("backslash", "Hello\\World", "it contains '\\'"),
        std::make_tuple("colon", "C:Hello", "it contains ':'"),
        std::make_tuple("question mark", "Hello?", "it contains '?'"),
        std::make_tuple("control character", "Hello\tWorld", "it contains a control character"),
        std::make_tuple("trailing dot", "Hello.", "it ends with a space or a dot"),
        std::make_tuple("trailing space", "Hello ", "it ends with a space or a dot"),
        std::make_tuple("reserved name", "CON", "Windows reserves the name CON"),
        std::make_tuple("reserved name in lowercase with extension", "lpt1.txt", "Windows reserves the name LPT1"),
    };
}

static void CheckingProjectNameAcceptsNamesWindowsCanUseAsFileName(const std::string& /*testName*/, const std::string& name)
{
    CaraTest::isFalse(Caracal::checkProjectName(name).has_value());
}

static std::vector<std::tuple<std::string, std::string>> CheckingProjectNameAcceptsNamesWindowsCanUseAsFileName_Data()
{
    return {
        std::make_tuple("letters", "Hello"),
        std::make_tuple("space inside", "Hello World"),
        std::make_tuple("dot inside", "Hello.World"),
        std::make_tuple("reserved name as a prefix", "CONSOLE"),
        std::make_tuple("non-ASCII letters", "H\xC3\xA9llo"),
    };
}

static void ModeWithDebugInformationBuildsWithDebugInformation()
{
    const auto result = LoadProjectText("BuildCommandDebugInformation", R"(, "modes": { "debug": { "debugInfo": true } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::isTrue(buildCommand->debugInfo);
}

static void ModeWithDebugInformationRecordsSourceLocations()
{
    const auto result = LoadProjectText("BuildCommandSourceLocations", R"(, "modes": { "debug": { "debugInfo": true } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::isTrue(buildCommand->typeCheckerOptions.recordsSourceLocations);
}

static void ModeWithoutDebugInformationRecordsNoSourceLocations()
{
    const auto result = LoadProjectText("BuildCommandNoDebugInformation", R"(, "modes": { "debug": {} })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, "debug").buildCommand;

    CaraTest::isTrue(buildCommand.has_value());
    CaraTest::isFalse(buildCommand->debugInfo);
    CaraTest::isFalse(buildCommand->typeCheckerOptions.recordsSourceLocations);
}

static void BuildCommandForTestModeRunsTests()
{
    const auto result = LoadProjectText("BuildCommandRunsTests", R"(, "modes": { "Debug": {}, "Test": { "test": true } })");
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto debugCommand = Caracal::createProjectBuildCommand(project, "Debug").buildCommand;
    const auto testCommand = Caracal::createProjectBuildCommand(project, "Test").buildCommand;

    CaraTest::isTrue(debugCommand.has_value());
    CaraTest::isTrue(testCommand.has_value());
    CaraTest::isFalse(debugCommand->runsTests);
    CaraTest::isTrue(testCommand->runsTests);
    CaraTest::isFalse(debugCommand->typeCheckerOptions.emitsTests);
    CaraTest::isTrue(testCommand->typeCheckerOptions.emitsTests);
    CaraTest::isTrue(ConstantValue<bool>(debugCommand->projectConstants, "__caracal_run_tests") == false);
    CaraTest::isTrue(ConstantValue<bool>(testCommand->projectConstants, "__caracal_run_tests") == true);
}

static const std::string LibrariesAndTestModeFields = R"(, "dependencies": [ { "path": "Prelude", "prelude": true }, { "path": "Core" }, { "path": "Json" } ], "modes": { "Debug": {}, "Test": { "test": true } })";

// sorted file names of the tested library directories, "Core Json"
static std::string TestedLibraries(const std::string& scratchName, const std::string& modeName, const Caracal::TestSelection& testSelection)
{
    const auto result = LoadProjectText(scratchName, LibrariesAndTestModeFields);
    CaraTest::areEqual(std::string(), result.error);
    const auto& project = result.project.value();
    Caracal::File::writeText(project.rootDirectory / "main.cara", "");

    const auto buildCommand = Caracal::createProjectBuildCommand(project, modeName, {}, false, testSelection).buildCommand;
    CaraTest::isTrue(buildCommand.has_value());

    std::vector<std::string> names{};
    for (const auto& directory : buildCommand->testedLibraryDirectories)
    {
        names.push_back(directory.filename().string());
    }
    std::sort(names.begin(), names.end());

    std::string joined{};
    for (const auto& name : names)
    {
        if (!joined.empty())
        {
            joined += " ";
        }
        joined += name;
    }
    return joined;
}

static void TestModeSelectsNoLibrariesByDefault()
{
    CaraTest::areEqual(std::string(), TestedLibraries("TestedLibrariesDefault", "Test", {}));
}

static void TestModeWithAllSelectsEveryLibrary()
{
    CaraTest::areEqual(std::string("Core Json"), TestedLibraries("TestedLibrariesAll", "Test", { .allLibraries = true }));
}

static void TestModeWithListSelectsTheListedLibraries()
{
    CaraTest::areEqual(std::string("Json"), TestedLibraries("TestedLibrariesList", "Test", { .libraries = { "Json" } }));
}

static void ListedLibraryThatIsNotADependencyIsAnError()
{
    const auto result = LoadProjectText("ListedLibraryUnknown", LibrariesAndTestModeFields);
    const auto listed = Caracal::findListedLibraries(result.project.value(), { .libraries = { "Nope" } });
    CaraTest::areEqual(std::string("\"Nope\" is not a library in caracal.json, the project has Core and Json"), listed.error);
}

static void ListedPreludeIsAnError()
{
    const auto result = LoadProjectText("ListedLibraryPrelude", LibrariesAndTestModeFields);
    const auto listed = Caracal::findListedLibraries(result.project.value(), { .libraries = { "Prelude" } });
    CaraTest::areEqual(std::string("\"Prelude\" is not a library in caracal.json, the project has Core and Json"), listed.error);
}

static void AllAndListTogetherIsAnError()
{
    const auto result = LoadProjectText("ListedLibraryAndAll", LibrariesAndTestModeFields);
    const auto listed = Caracal::findListedLibraries(result.project.value(), { .allLibraries = true, .libraries = { "Core" } });
    CaraTest::areEqual(std::string("Use -all or -libs, not both"), listed.error);
}

static void BuildCommandForFileRunsNoTests()
{
    const auto workingDirectory = EmptyScratchDirectory("FileBuildCommandRunsNoTests");

    const auto buildCommand = Caracal::createFileBuildCommand(workingDirectory / "main.cara", CreationDay).buildCommand.value();

    CaraTest::isFalse(buildCommand.runsTests);
    CaraTest::isFalse(buildCommand.typeCheckerOptions.emitsTests);
    CaraTest::isTrue(ConstantValue<bool>(buildCommand.projectConstants, "__caracal_run_tests") == false);
}

static auto tests =
{
    CaraTest::addTest("CreatingProjectWithNameUsesThatName", CreatingProjectWithNameUsesThatName),
    CaraTest::addTest("CreatingProjectCopiesCompilerCoreIntoLibraries", CreatingProjectCopiesCompilerCoreIntoLibraries),
    CaraTest::addTest("CreatingProjectWithoutCoreNextToCompilerCreatesNothing", CreatingProjectWithoutCoreNextToCompilerCreatesNothing),
    CaraTest::addTest("CreatingProjectWithoutNameUsesNameOfCurrentFolder", CreatingProjectWithoutNameUsesNameOfCurrentFolder),
    CaraTest::addTest("CreatingProjectInFolderWithCaracalJsonChangesNothing", CreatingProjectInFolderWithCaracalJsonChangesNothing),
    CaraTest::addTest("CreatingProjectKeepsTheFilesItFinds", CreatingProjectKeepsTheFilesItFinds),
    CaraTest::addTest("CreatingProjectInsideRepositoryOmitsEditorConfigRoot", CreatingProjectInsideRepositoryOmitsEditorConfigRoot),
    CaraTest::addTest("CreatingProjectWithNameThatCannotBeFileNameCreatesNoFolder", CreatingProjectWithNameThatCannotBeFileNameCreatesNoFolder),
    CaraTest::addTest("FindingRepositoryFindsGitFolderInParentFolder", FindingRepositoryFindsGitFolderInParentFolder),
    CaraTest::addTest("FindingRepositoryFindsGitFile", FindingRepositoryFindsGitFile),
    CaraTest::addTest("FindingRepositoryWithoutOneFindsNothing", FindingRepositoryWithoutOneFindsNothing),
    CaraTest::addTest("InitializingRepositoryInsideAnotherCreatesNoGit", InitializingRepositoryInsideAnotherCreatesNoGit),
    CaraTest::addTest("InitializingRepositoryCreatesGitFolder", InitializingRepositoryCreatesGitFolder),
    CaraTest::addTest("FindingProjectDoesNotLookInParentFolder", FindingProjectDoesNotLookInParentFolder),
    CaraTest::addTest("FindingProjectFromPathToJsonFileLoadsThatFile", FindingProjectFromPathToJsonFileLoadsThatFile),
    CaraTest::addTest("FindingProjectDirectoryForFileInLibrariesUsesOuterProject", FindingProjectDirectoryForFileInLibrariesUsesOuterProject),
    CaraTest::addTest("FindingProjectDirectoryForFileInLibraryOfLibraryUsesOutermostProject", FindingProjectDirectoryForFileInLibraryOfLibraryUsesOutermostProject),
    CaraTest::addTest("FindingProjectDirectoryForFileUsesLibrariesFolderOfOuterProject", FindingProjectDirectoryForFileUsesLibrariesFolderOfOuterProject),
    CaraTest::addTest("FindingProjectDirectoryForFileWithBrokenOuterProjectUsesDefaultLibrariesFolder", FindingProjectDirectoryForFileWithBrokenOuterProjectUsesDefaultLibrariesFolder),
    CaraTest::addTest("FindingProjectDirectoryForFileInNoProjectFindsNothing", FindingProjectDirectoryForFileInNoProjectFindsNothing),
    CaraTest::addTest("LoadingCaracalJsonWithNameThatCannotBeFileNameFails", LoadingCaracalJsonWithNameThatCannotBeFileNameFails),
    CaraTest::addTest("LoadingCaracalJsonWithoutRequiredFieldFails", LoadingCaracalJsonWithoutRequiredFieldFails, LoadingCaracalJsonWithoutRequiredFieldFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithVersionThatIsNotStringFails", LoadingCaracalJsonWithVersionThatIsNotStringFails),
    CaraTest::addTest("LoadingCaracalJsonFillsInFoldersItLeavesOut", LoadingCaracalJsonFillsInFoldersItLeavesOut),
    CaraTest::addTest("LoadingCaracalJsonWithFolderOutsideProjectFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithFolderOutsideProjectFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithTwoFoldersThatAreTheSameFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithTwoFoldersThatAreTheSameFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithFolderInsideAnotherFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithFolderInsideAnotherFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithFoldersOfWrongFormFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithFoldersOfWrongFormFails_Data),
    CaraTest::addTest("LoadingCaracalJsonReadsItsModes", LoadingCaracalJsonReadsItsModes),
    CaraTest::addTest("LoadingCaracalJsonWithModesOfWrongFormFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithModesOfWrongFormFails_Data),
    CaraTest::addTest("LoadingCaracalJsonReadsModesDebugInformation", LoadingCaracalJsonReadsModesDebugInformation),
    CaraTest::addTest("LoadingCaracalJsonWithDebugInformationThatIsNotTrueOrFalseFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithDebugInformationThatIsNotTrueOrFalseFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithTwoTestModesOrTestThatIsNotTrueOrFalseFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithTwoTestModesOrTestThatIsNotTrueOrFalseFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithOutputThatIsNotOneFolderFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithOutputThatIsNotOneFolderFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithTwoModesInOneFolderFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithTwoModesInOneFolderFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithTwoDefaultModesOrDefaultThatIsNotTrueOrFalseFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithTwoDefaultModesOrDefaultThatIsNotTrueOrFalseFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithConstantsThatCannotWorkFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithConstantsThatCannotWorkFails_Data),
    CaraTest::addTest("LoadingCaracalJsonWithModeConstantsThatCannotWorkFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithModeConstantsThatCannotWorkFails_Data),
    CaraTest::addTest("LoadingCaracalJsonKeepsDependencyOrderAndPreludeFlag", LoadingCaracalJsonKeepsDependencyOrderAndPreludeFlag),
    CaraTest::addTest("LoadingCaracalJsonWithDependenciesButNoPreludeSucceeds", LoadingCaracalJsonWithDependenciesButNoPreludeSucceeds),
    CaraTest::addTest("LoadingCaracalJsonWithoutDependenciesUsesCompilerLibraries", LoadingCaracalJsonWithoutDependenciesUsesCompilerLibraries),
    CaraTest::addTest("LoadingCaracalJsonWithDependenciesThatCannotWorkFails", LoadingCaracalJsonThatCannotWorkFails, LoadingCaracalJsonWithDependenciesThatCannotWorkFails_Data),
    CaraTest::addTest("LoadingCaracalJsonThatIsNotValidJsonReportsLineAndColumn", LoadingCaracalJsonThatIsNotValidJsonReportsLineAndColumn),
    CaraTest::addTest("CollectingSourcesSkipsNestedProject", CollectingSourcesSkipsNestedProject),
    CaraTest::addTest("CollectingSourcesSkipsProjectTempAndOutputFolders", CollectingSourcesSkipsProjectTempAndOutputFolders),
    CaraTest::addTest("CollectingSourcesSortsThemByRelativePath", CollectingSourcesSortsThemByRelativePath),
    CaraTest::addTest("CollectingSourcesSkipsFoldersFromCaracalJson", CollectingSourcesSkipsFoldersFromCaracalJson),
    CaraTest::addTest("CreatingBuildCommandUsesTempAndOutputFoldersFromCaracalJson", CreatingBuildCommandUsesTempAndOutputFoldersFromCaracalJson),
    CaraTest::addTest("CreatingBuildCommandUsesProjectPreludeAndLibraries", CreatingBuildCommandUsesProjectPreludeAndLibraries),
    CaraTest::addTest("CreatingBuildCommandWithoutPreludeUsesCompilerPrelude", CreatingBuildCommandWithoutPreludeUsesCompilerPrelude),
    CaraTest::addTest("UpdatingProjectRestoresRemovesAndAddsCoreFiles", UpdatingProjectRestoresRemovesAndAddsCoreFiles),
    CaraTest::addTest("UpdatingCurrentProjectChangesNothing", UpdatingCurrentProjectChangesNothing),
    CaraTest::addTest("UpdatingProjectWithDryListsChangesAndMakesNone", UpdatingProjectWithDryListsChangesAndMakesNone),
    CaraTest::addTest("UpdatingProjectLeavesItsOwnFilesAlone", UpdatingProjectLeavesItsOwnFilesAlone),
    CaraTest::addTest("UpdatingProjectWithoutCoreCopyChangesNothing", UpdatingProjectWithoutCoreCopyChangesNothing),
    CaraTest::addTest("UpdatingProjectWithoutCoreNextToCompilerFails", UpdatingProjectWithoutCoreNextToCompilerFails),
    CaraTest::addTest("UpdatingProjectRewritesOlderLldbFormatters", UpdatingProjectRewritesOlderLldbFormatters),
    CaraTest::addTest("UpdatingProjectWithDryReportsOlderLldbFormattersAndKeepsThem", UpdatingProjectWithDryReportsOlderLldbFormattersAndKeepsThem),
    CaraTest::addTest("UpdatingProjectWithCurrentLldbFormattersChangesNothing", UpdatingProjectWithCurrentLldbFormattersChangesNothing),
    CaraTest::addTest("FindingModeTheProjectDoesNotHaveListsItsModes", FindingModeTheProjectDoesNotHaveListsItsModes),
    CaraTest::addTest("FindingModeWithoutNameWhenNoModeIsDefaultListsTheModes", FindingModeWithoutNameWhenNoModeIsDefaultListsTheModes),
    CaraTest::addTest("FindingTestModeUsesModeThatRunsTests", FindingTestModeUsesModeThatRunsTests),
    CaraTest::addTest("FindingTestModeWhenNoModeRunsTestsListsTheModes", FindingTestModeWhenNoModeRunsTestsListsTheModes),
    CaraTest::addTest("CreatingBuildCommandForDebugBuildsIntoTheModesFolders", CreatingBuildCommandForDebugBuildsIntoTheModesFolders),
    CaraTest::addTest("CreatingBuildCommandForModeWithoutOutputUsesModesName", CreatingBuildCommandForModeWithoutOutputUsesModesName),
    CaraTest::addTest("CreatingBuildCommandWithoutModeUsesDefaultMode", CreatingBuildCommandWithoutModeUsesDefaultMode),
    CaraTest::addTest("CreatingBuildCommandForUnknownModeFails", CreatingBuildCommandForUnknownModeFails),
    CaraTest::addTest("BuildCommandForProjectAddsItsNameAsConstant", BuildCommandForProjectAddsItsNameAsConstant),
    CaraTest::addTest("BuildCommandForProjectAddsItsVersionAsConstant", BuildCommandForProjectAddsItsVersionAsConstant),
    CaraTest::addTest("BuildCommandForProjectAddsItsConstants", BuildCommandForProjectAddsItsConstants),
    CaraTest::addTest("BuildCommandForProjectWritesEveryType", BuildCommandForProjectWritesEveryType, BuildCommandForProjectWritesEveryType_Data),
    CaraTest::addTest("F32ConstantsReadBackUnchanged", F32ConstantsReadBackUnchanged, F32ConstantsReadBackUnchanged_Data),
    CaraTest::addTest("F64ConstantsReadBackUnchanged", F64ConstantsReadBackUnchanged, F64ConstantsReadBackUnchanged_Data),
    CaraTest::addTest("BuildCommandForModeUsesModesConstantValues", BuildCommandForModeUsesModesConstantValues),
    CaraTest::addTest("BuildCommandForProjectAddsItsModeNameAsConstant", BuildCommandForProjectAddsItsModeNameAsConstant),
    CaraTest::addTest("BuildCommandForTestModeRunsTests", BuildCommandForTestModeRunsTests),
    CaraTest::addTest("BuildCommandForFileRunsNoTests", BuildCommandForFileRunsNoTests),
    CaraTest::addTest("TestModeSelectsNoLibrariesByDefault", TestModeSelectsNoLibrariesByDefault),
    CaraTest::addTest("TestModeWithAllSelectsEveryLibrary", TestModeWithAllSelectsEveryLibrary),
    CaraTest::addTest("TestModeWithListSelectsTheListedLibraries", TestModeWithListSelectsTheListedLibraries),
    CaraTest::addTest("ListedLibraryThatIsNotADependencyIsAnError", ListedLibraryThatIsNotADependencyIsAnError),
    CaraTest::addTest("ListedPreludeIsAnError", ListedPreludeIsAnError),
    CaraTest::addTest("AllAndListTogetherIsAnError", AllAndListTogetherIsAnError),
    CaraTest::addTest("CreatingBuildCommandWithoutDependenciesUsesCompilerLibraries", CreatingBuildCommandWithoutDependenciesUsesCompilerLibraries),
    CaraTest::addTest("CheckingProjectNameRejectsNamesWindowsCannotUseAsFileName", CheckingProjectNameRejectsNamesWindowsCannotUseAsFileName, CheckingProjectNameRejectsNamesWindowsCannotUseAsFileName_Data),
    CaraTest::addTest("CheckingProjectNameAcceptsNamesWindowsCanUseAsFileName", CheckingProjectNameAcceptsNamesWindowsCanUseAsFileName, CheckingProjectNameAcceptsNamesWindowsCanUseAsFileName_Data),
    CaraTest::addTest("ModeWithDebugInformationBuildsWithDebugInformation", ModeWithDebugInformationBuildsWithDebugInformation),
    CaraTest::addTest("ModeWithDebugInformationRecordsSourceLocations", ModeWithDebugInformationRecordsSourceLocations),
    CaraTest::addTest("ModeWithoutDebugInformationRecordsNoSourceLocations", ModeWithoutDebugInformationRecordsNoSourceLocations),
};
