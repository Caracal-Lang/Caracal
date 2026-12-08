#include <Caracal/Compiler.h>
#include <Caracal/Lsp/ChildProcessCheck.h>
#include <Caracal/Lsp/LanguageServerLoop.h>
#include <Caracal/Project/ProjectCreator.h>
#include <Caracal/Project/ProjectLoader.h>
#include <Caracal/Project/ProjectRepository.h>
#include <Caracal/Project/ProjectUpdater.h>
#include <Caracal/Version.h>
#include "Platform.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

void printHelp()
{
    std::cout << "Caracal " << CARA_VERSION << "\n";
    std::cout << "\n";
    std::cout << "Usage:\n";
    std::cout << "  caracal <file.cara> [-ast] [-ir] [-llvm]       builds and runs the resulting <file>.exe\n";
    std::cout << "  caracal new [name] [-no-git]                   creates a project in the current folder or in [name]\n";
    std::cout << "  caracal build [path] [-mode <name>]            builds the project in the current folder, or in [path]\n";
    std::cout << "  caracal run [path] [-mode <name>]              builds and runs the project in the current folder, or in [path]\n";
    std::cout << "  caracal test [path] [-all] [-libs <a>,<b>]     builds and runs the tests in the current folder, or in [path]\n";
    std::cout << "  caracal check [path] [-mode <name>] [-json]    checks the project in the current folder, or in [path]\n";
    std::cout << "  caracal update [path] [-dry]                   updates the libraries of the project in the current folder, or in [path]\n";
    std::cout << "  caracal lsp                                    starts the language server, for editors only\n";
    std::cout << "  caracal help\n";
}

static void PrintUnknownOption(std::string_view argument)
{
    std::cout << "Unknown option " << argument << ". Use \"caracal help\" to see the available options.\n";
}

static void PrintModeWithoutName()
{
    std::cout << "-mode has to be followed by a mode from caracal.json, for example -mode Release.\n";
}

static void PrintOverlaysWithoutFile()
{
    std::cout << "-overlays has to be followed by a JSON file, for example -overlays overlays.json.\n";
}

static void PrintSecondPath(std::string_view command, const std::filesystem::path& firstPath, std::string_view secondPath)
{
    std::cout << "\"caracal " << command << "\" takes one path but got " << firstPath.string() << " and " << secondPath << ".\n";
}

int createNewProject(int argc, char* argv[])
{
    auto shouldInitializeRepository = true;
    std::optional<std::string> name{};
    for (int argumentIndex = 2; argumentIndex < argc; ++argumentIndex)
    {
        const auto argument = std::string_view(argv[argumentIndex]);
        if (argument == "-no-git")
        {
            shouldInitializeRepository = false;
        }
        else if (argument.starts_with("-"))
        {
            PrintUnknownOption(argument);
            return 1;
        }
        else if (name.has_value())
        {
            std::cout << "\"caracal new\" takes one name but got " << name.value() << " and " << argument << ".\n";
            return 1;
        }
        else
        {
            name = std::string(argument);
        }
    }

    const auto result = Caracal::createProject(std::filesystem::current_path(), name, today(), Caracal::compilerDirectory());
    if (!result.project.has_value())
    {
        std::cout << result.error << "\n";
        return 1;
    }

    if (shouldInitializeRepository)
    {
        Caracal::initializeRepository(result.project->rootDirectory);
    }

    const auto& projectName = result.project->name;
    const auto projectDirectory = result.project->rootDirectory.string();
    std::cout << "Created the project " << projectName << " in " << projectDirectory << "\n";
    return 0;
}

struct ProjectArguments
{
    Caracal::Project project;
    std::optional<std::string> modeName;
    Caracal::TestSelection testSelection;
};

static std::vector<std::string> SplitLibraryNames(std::string_view list)
{
    std::vector<std::string> names{};
    size_t start = 0;
    while (true)
    {
        const auto comma = list.find(',', start);
        if (comma == std::string_view::npos)
        {
            names.emplace_back(list.substr(start));
            return names;
        }

        names.emplace_back(list.substr(start, comma - start));
        start = comma + 1;
    }
}

std::optional<ProjectArguments> findProjectFromArguments(int argc, char* argv[], bool takesMode = true, bool takesTestSelection = false)
{
    std::optional<std::string> modeName{};
    Caracal::TestSelection testSelection{};
    std::optional<std::filesystem::path> path{};
    for (int argumentIndex = 2; argumentIndex < argc; ++argumentIndex)
    {
        const auto argument = std::string_view(argv[argumentIndex]);
        if (argument == "-mode" && takesMode)
        {
            if (argumentIndex + 1 == argc)
            {
                PrintModeWithoutName();
                return std::nullopt;
            }

            modeName = argv[++argumentIndex];
        }
        else if (argument == "-all" && takesTestSelection)
        {
            testSelection.allLibraries = true;
        }
        else if (argument == "-libs" && takesTestSelection)
        {
            if (argumentIndex + 1 == argc)
            {
                std::cout << "-libs has to be followed by libraries from caracal.json, for example -libs Core,Json.\n";
                return std::nullopt;
            }

            testSelection.libraries = SplitLibraryNames(argv[++argumentIndex]);
        }
        else if (argument.starts_with("-"))
        {
            PrintUnknownOption(argument);
            return std::nullopt;
        }
        else if (path.has_value())
        {
            PrintSecondPath(argv[1], path.value(), argument);
            return std::nullopt;
        }
        else
        {
            path = argument;
        }
    }

    const auto result = Caracal::findProject(std::filesystem::current_path(), path);
    if (!result.project.has_value())
    {
        std::cout << result.error << "\n";
        return std::nullopt;
    }

    return ProjectArguments{ result.project.value(), modeName, std::move(testSelection) };
}

int buildProject(int argc, char* argv[])
{
    const auto projectArguments = findProjectFromArguments(argc, argv);
    if (!projectArguments.has_value())
    {
        return 1;
    }

    return Caracal::buildProject(projectArguments->project, projectArguments->modeName);
}

int runProject(int argc, char* argv[])
{
    const auto projectArguments = findProjectFromArguments(argc, argv);
    if (!projectArguments.has_value())
    {
        return 1;
    }

    return Caracal::runProject(projectArguments->project, projectArguments->modeName);
}

int testProject(int argc, char* argv[])
{
    const auto projectArguments = findProjectFromArguments(argc, argv, false, true);
    if (!projectArguments.has_value())
    {
        return 1;
    }

    return Caracal::testProject(projectArguments->project, projectArguments->testSelection);
}

int checkPath(int argc, char* argv[])
{
    Caracal::CheckRequest request{ .workingDirectory = std::filesystem::current_path(), .buildDate = today() };
    for (int argumentIndex = 2; argumentIndex < argc; ++argumentIndex)
    {
        const auto argument = std::string_view(argv[argumentIndex]);
        if (argument == "-json")
        {
            request.format = Caracal::CheckOutputFormat::Json;
        }
        else if (argument == "-mode")
        {
            if (argumentIndex + 1 == argc)
            {
                PrintModeWithoutName();
                return 1;
            }

            request.modeName = argv[++argumentIndex];
        }
        else if (argument == "-overlays")
        {
            if (argumentIndex + 1 == argc)
            {
                PrintOverlaysWithoutFile();
                return 1;
            }

            request.overlaysPath = argv[++argumentIndex];
        }
        else if (argument.starts_with("-"))
        {
            PrintUnknownOption(argument);
            return 1;
        }
        else if (request.path.has_value())
        {
            PrintSecondPath("check", request.path.value(), argument);
            return 1;
        }
        else
        {
            request.path = argument;
        }
    }

    const auto output = Caracal::checkPath(request);
    std::cout << output.text;
    if (output.hasErrors)
    {
        return 1;
    }

    return 0;
}

void printUpdatedFiles(std::string_view label, const std::vector<std::filesystem::path>& filePaths)
{
    for (const auto& filePath : filePaths)
    {
        std::cout << "  " << label << " " << filePath.generic_string() << "\n";
    }
}

int updateProject(int argc, char* argv[])
{
    auto isDryRun = false;
    std::optional<std::filesystem::path> path{};
    for (int argumentIndex = 2; argumentIndex < argc; ++argumentIndex)
    {
        const auto argument = std::string_view(argv[argumentIndex]);
        if (argument == "-dry")
        {
            isDryRun = true;
        }
        else if (argument.starts_with("-"))
        {
            PrintUnknownOption(argument);
            return 1;
        }
        else if (path.has_value())
        {
            PrintSecondPath("update", path.value(), argument);
            return 1;
        }
        else
        {
            path = argument;
        }
    }

    const auto result = Caracal::findProject(std::filesystem::current_path(), path);
    if (!result.project.has_value())
    {
        std::cout << result.error << "\n";
        return 1;
    }

    const auto& project = result.project.value();
    const auto update = Caracal::updateProject(project, Caracal::compilerDirectory(), isDryRun);
    if (!update.error.empty())
    {
        std::cout << update.error << "\n";
        return 1;
    }

    for (const auto& dependency : project.dependencies)
    {
        if (dependency.isPrelude)
        {
            std::cout << "Skipped " << (project.folders.libraries / dependency.path).generic_string() << ".\n";
        }
    }

    if (update.changesLldbFormatters)
    {
        const auto lldbFormattersCopy = (std::filesystem::path(".vscode") / Caracal::LldbFormattersFileName).generic_string();
        if (isDryRun)
        {
            std::cout << "Would update " << lldbFormattersCopy << ".\n";
        }
        else
        {
            std::cout << "Updated " << lldbFormattersCopy << ".\n";
        }
    }

    if (update.coreCopy.empty())
    {
        if (!update.changesLldbFormatters)
        {
            std::cout << "Nothing to update, \"dependencies\" in caracal.json has no Core.\n";
        }
        return 0;
    }

    const auto coreCopy = update.coreCopy.generic_string();
    if (update.addedFiles.empty() && update.changedFiles.empty() && update.removedFiles.empty())
    {
        std::cout << coreCopy << " is up to date.\n";
        return 0;
    }

    if (isDryRun)
    {
        std::cout << "Would update " << coreCopy << ":\n";
    }
    else
    {
        std::cout << "Updated " << coreCopy << ":\n";
    }

    printUpdatedFiles("added  ", update.addedFiles);
    printUpdatedFiles("changed", update.changedFiles);
    printUpdatedFiles("removed", update.removedFiles);
    return 0;
}

static std::chrono::milliseconds SteadyClockTime()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch());
}

int startLanguageServer()
{
    setStandardStreamsToBinary();

    std::error_code errorCode;
    const auto temporaryDirectory = std::filesystem::temp_directory_path(errorCode);
    const auto sessionDirectory = temporaryDirectory / "Caracal" / ("lsp-" + std::to_string(processId()));
    if (!temporaryDirectory.empty())
    {
        std::filesystem::create_directories(sessionDirectory, errorCode);
    }

    const auto executablePath = Caracal::compilerExecutablePath();
    auto check = [executablePath, sessionDirectory](
        const std::filesystem::path& projectDirectory,
        const std::vector<Caracal::SourceOverlay>& overlays)
    {
        return Caracal::checkInChildProcess(executablePath, projectDirectory, overlays, sessionDirectory);
    };

    const auto exitCode = Caracal::runLanguageServer(
        readStandardInput,
        writeStandardOutput,
        writeStandardErrorLine,
        SteadyClockTime,
        check);

    if (!temporaryDirectory.empty())
    {
        std::filesystem::remove_all(sessionDirectory, errorCode);
    }

    return exitCode;
}

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cout << "Caracal " << CARA_VERSION << "\n";
        std::cout << "Use \"caracal help\" to see the available commands.\n";
        return 1;
    }

    if (std::string_view(argv[1]) == "help")
    {
        printHelp();
        return 0;
    }

    if (std::string_view(argv[1]) == "new")
    {
        return createNewProject(argc, argv);
    }

    if (std::string_view(argv[1]) == "build")
    {
        return buildProject(argc, argv);
    }

    if (std::string_view(argv[1]) == "run")
    {
        return runProject(argc, argv);
    }

    if (std::string_view(argv[1]) == "test")
    {
        return testProject(argc, argv);
    }

    if (std::string_view(argv[1]) == "check")
    {
        return checkPath(argc, argv);
    }

    if (std::string_view(argv[1]) == "update")
    {
        return updateProject(argc, argv);
    }

    if (std::string_view(argv[1]) == "lsp")
    {
        return startLanguageServer();
    }

    std::filesystem::path parameterFilePath{};
    Caracal::PrintOptions printOptions{};
    for (int argumentIndex = 1; argumentIndex < argc; ++argumentIndex)
    {
        const auto argument = std::string_view(argv[argumentIndex]);
        if (argument == "-ast")
        {
            printOptions.printParseTree = true;
        }
        else if (argument == "-ir")
        {
            printOptions.printIR = true;
        }
        else if (argument == "-llvm")
        {
            printOptions.printLLVMIR = true;
        }
        else if (argument.starts_with("-"))
        {
            PrintUnknownOption(argument);
            return 1;
        }
        else if (!parameterFilePath.empty())
        {
            std::cout << "Only one file can be compiled at a time, got " << parameterFilePath.string() << " and " << argument << ".\n";
            return 1;
        }
        else
        {
            parameterFilePath = argument;
        }
    }

    if (parameterFilePath.empty())
    {
        std::cout << "No file to compile. Use \"caracal help\" to see the available commands.\n";
        return 1;
    }

    const auto absolutePath = std::filesystem::absolute(parameterFilePath);
    if (!std::filesystem::exists(absolutePath))
    {
        std::cout << "The parameter is not a valid file.\n";
        return 1;
    }

    return Caracal::compileFile(absolutePath, today(), Caracal::DiagnosticOptions{}, printOptions);
}
