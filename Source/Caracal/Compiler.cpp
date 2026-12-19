#include <Caracal/Compiler.h>
#include <Caracal/Compilation.h>
#include <Caracal/Compilation/BuildCommand.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Debug/IRPrinter.h>
#include <Caracal/Debug/ParseTreePrinter.h>
#include <Caracal/Profiling.h>
#include <Caracal/Project/ProjectCheck.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Project/ProjectCreator.h>
#include <Caracal/Project/ProjectLoader.h>
#include <Caracal/Project/ProjectModes.h>
#include <Caracal/Project/ProjectSources.h>
#include <Caracal/Project/SourceOverlays.h>
#include <Caracal/Semantic/TypeCheckerOptions.h>
#include <Caracal/Text/File.h>
#include <Caracal/Diagnostics/DiagnosticJson.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Diagnostics/DiagnosticPrinter.h>
#include <Caracal/CodeGen/LLVMCodeGenerator.h>
#include <Caracal/CodeGen/NatvisWriter.h>

#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/OptimizationLevel.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/xxhash.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <algorithm>
#include <format>
#include <iostream>

namespace Caracal
{
    static int RunExecutable(const std::filesystem::path& executablePath)
    {
        const auto absolutePath = std::filesystem::absolute(executablePath).string();

        llvm::outs().flush();
        std::cout.flush();

        std::string runError;
        const auto exitCode = llvm::sys::ExecuteAndWait(absolutePath, { absolutePath }, std::nullopt, {}, 0, 0, &runError);
        if (!runError.empty())
        {
            std::cout << "Could not run " << absolutePath << ", " << runError << "\n";
            return 1;
        }

        return exitCode;
    }

    std::filesystem::path compilerExecutablePath()
    {
        return std::filesystem::path(llvm::sys::fs::getMainExecutable(nullptr, nullptr));
    }

    std::filesystem::path compilerDirectory()
    {
        const auto executablePath = compilerExecutablePath();
        if (executablePath.empty())
            return {};

        return executablePath.parent_path();
    }

    static std::filesystem::path ResolveCoreDirectory(std::vector<std::string>& warnings)
    {
        const auto directory = compilerDirectory();
        if (directory.empty())
        {
            warnings.push_back("Warning: could not determine the compiler location, compiling without the Core directory");
            return {};
        }

        auto coreDirectory = directory / "Core";
        if (!std::filesystem::exists(coreDirectory))
        {
            warnings.push_back("Warning: no Core directory found next to the compiler, compiling without it");
        }

        return coreDirectory;
    }

    static std::filesystem::path ResolvePreludeDirectory(std::vector<std::string>& warnings)
    {
        const auto directory = compilerDirectory();
        if (directory.empty())
        {
            warnings.push_back("Warning: could not determine the compiler location, compiling without the Prelude directory");
            return {};
        }

        auto preludeDirectory = directory / "Prelude";
        if (!std::filesystem::exists(preludeDirectory))
        {
            warnings.push_back("Warning: no Prelude directory found next to the compiler, compiling without it");
        }

        return preludeDirectory;
    }

    static void PrintLines(const std::vector<std::string>& lines)
    {
        for (const auto& line : lines)
        {
            std::cout << line << "\n";
        }
    }

    static void AppendLines(std::string& text, const std::vector<std::string>& lines)
    {
        for (const auto& line : lines)
        {
            text += line + "\n";
        }
    }

    static BuildCommandResult FailedBuildCommand(std::string error)
    {
        BuildCommandResult result{};
        result.error = std::move(error);
        return result;
    }

    static void AddOverlaysNotOnDisk(
        const Project& project,
        const std::vector<SourceOverlay>& overlays,
        std::vector<std::filesystem::path>& sourceFiles)
    {
        for (const auto& overlay : overlays)
        {
            if (!std::filesystem::exists(overlay.path) && isProjectSourcePath(project, overlay.path))
                sourceFiles.push_back(overlay.path);
        }

        std::ranges::sort(sourceFiles);
    }

    static BuildCommandResult CreateCheckBuildCommand(const CheckRequest& request, const std::vector<SourceOverlay>& overlays)
    {
        const auto& path = request.path;
        if (path.has_value() && path->extension() == ".cara")
        {
            const auto filePath = request.workingDirectory / path.value();
            if (!std::filesystem::is_regular_file(filePath))
                return FailedBuildCommand(filePath.string() + " does not exist");

            return createFileBuildCommand(filePath, request.buildDate, request.diagnosticOptions);
        }

        const auto projectResult = findProject(request.workingDirectory, path);
        if (!projectResult.project.has_value())
            return FailedBuildCommand(projectResult.error);

        std::optional<std::string_view> modeName{};
        if (request.modeName.has_value())
            modeName = request.modeName.value();

        auto result = createProjectBuildCommand(projectResult.project.value(), modeName, request.diagnosticOptions);
        if (result.buildCommand.has_value())
            AddOverlaysNotOnDisk(projectResult.project.value(), overlays, result.buildCommand->sourceFiles);

        return result;
    }

    static std::optional<std::filesystem::path> FindCheckedProjectFile(const CheckRequest& request)
    {
        const auto& path = request.path;
        if (path.has_value() && path->extension() == ".cara")
            return std::nullopt;

        auto projectFilePath = request.workingDirectory;
        if (path.has_value())
            projectFilePath = request.workingDirectory / path.value();

        if (std::filesystem::is_directory(projectFilePath))
            projectFilePath = projectFilePath / "caracal.json";

        if (projectFilePath.extension() != ".json" || !std::filesystem::is_regular_file(projectFilePath))
            return std::nullopt;

        return projectFilePath;
    }

    static SourceOverlaysResult ReadCheckOverlays(const CheckRequest& request)
    {
        if (!request.overlaysPath.has_value())
            return {};

        return readSourceOverlays(request.workingDirectory / request.overlaysPath.value(), request.workingDirectory);
    }

    // catches malformed IR before it is emitted, verifyModule returns true when broken
    static bool VerifyModule(llvm::Module& llvmModule)
    {
        CARACAL_ZONE_NAMED("verify");
        return !llvm::verifyModule(llvmModule, &llvm::errs());
    }

    static bool GenerateModule(Module& irModule, llvm::Module& llvmModule, bool debugInfo)
    {
        LLVMCodeGenerator codeGenerator{ irModule, llvmModule, debugInfo };
        if (!codeGenerator.generate())
            return false;

        return VerifyModule(llvmModule);
    }

    static bool RunFrontEnd(
        const BuildCommand& buildCommand,
        CompilationContext& compilationContext,
        Module& irModule)
    {
        const auto& projectConstantsPath = buildCommand.projectConstantsPath;
        if (!Caracal::File::writeText(projectConstantsPath, createProjectConstantsSource(buildCommand.projectConstants)))
        {
            std::cout << "Could not write " << projectConstantsPath.string() << "\n";
            return false;
        }

        Caracal::DiagnosticsBag diagnostics;
        const auto checkResult = checkProject(buildCommand, {}, compilationContext, diagnostics, irModule);
        PrintLines(checkResult.warnings);
        PrintLines(checkResult.errors);

        if (!checkResult.succeeded)
        {
            Caracal::writeDiagnostics(std::cout, diagnostics, buildCommand.diagnosticOptions);
            return false;
        }

        optimize(irModule);

        if (!diagnostics.diagnostics().empty())
        {
            Caracal::writeDiagnostics(std::cout, diagnostics, buildCommand.diagnosticOptions);
        }

        return true;
    }

    static llvm::CodeGenOptLevel CodeGenOptLevelFor(OptimizationLevel optimizationLevel)
    {
        switch (optimizationLevel)
        {
            case OptimizationLevel::None:
            {
                return llvm::CodeGenOptLevel::None;
            }
            case OptimizationLevel::Speed:
            {
                return llvm::CodeGenOptLevel::Aggressive;
            }
        }

        return llvm::CodeGenOptLevel::None;
    }

    static std::unique_ptr<llvm::TargetMachine> CreateTargetMachine(const std::string& targetTriple, OptimizationLevel optimizationLevel)
    {
        std::string targetError;
        auto target = llvm::TargetRegistry::lookupTarget(targetTriple, targetError);
        auto triple = llvm::Triple(targetTriple);
        if (!target)
        {
            llvm::errs() << "Error: " << targetError << "\n";
            return nullptr;
        }

        auto CPU = "generic";
        auto features = "";
        llvm::TargetOptions targetOptions{};
        auto relocModel = std::optional<llvm::Reloc::Model>();
        return std::unique_ptr<llvm::TargetMachine>(
            target->createTargetMachine(triple, CPU, features, targetOptions, relocModel, std::nullopt, CodeGenOptLevelFor(optimizationLevel)));
    }

    static void OptimizeLLVMModule(llvm::TargetMachine& targetMachine, llvm::Module& llvmModule, OptimizationLevel optimizationLevel)
    {
        if (optimizationLevel == OptimizationLevel::None)
        {
            return;
        }

        CARACAL_ZONE_NAMED("optimizeLLVM");
        llvm::LoopAnalysisManager loopAnalyses;
        llvm::FunctionAnalysisManager functionAnalyses;
        llvm::CGSCCAnalysisManager callGraphAnalyses;
        llvm::ModuleAnalysisManager moduleAnalyses;

        llvm::PipelineTuningOptions tuningOptions;
        tuningOptions.SLPVectorization = true;
        llvm::PassBuilder passBuilder{ &targetMachine, tuningOptions };
        passBuilder.registerModuleAnalyses(moduleAnalyses);
        passBuilder.registerCGSCCAnalyses(callGraphAnalyses);
        passBuilder.registerFunctionAnalyses(functionAnalyses);
        passBuilder.registerLoopAnalyses(loopAnalyses);
        passBuilder.crossRegisterProxies(loopAnalyses, functionAnalyses, callGraphAnalyses, moduleAnalyses);

        auto modulePasses = passBuilder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O3);
        modulePasses.run(llvmModule, moduleAnalyses);
    }

    static bool GenerateLLVMModule(Module& irModule, const llvm::TargetMachine& targetMachine, llvm::Module& llvmModule, bool debugInfo)
    {
        llvmModule.setDataLayout(targetMachine.createDataLayout());
        llvmModule.setTargetTriple(targetMachine.getTargetTriple());

        if (!GenerateModule(irModule, llvmModule, debugInfo))
        {
            std::cout << "Module not generated!";
            return false;
        }

        return true;
    }

    static void PrintParseTrees(CompilationContext& compilationContext)
    {
        for (const auto& unit : compilationContext.units())
        {
            if (unit.origin != UnitOrigin::User)
                continue;

            std::cout << prettyPrint(
                unit.nodeBuffer,
                compilationContext.tokenBuffer(unit.fileId),
                &compilationContext.semanticContext(),
                unit.fileId);
        }
    }

    static void PrintLLVMModule(const llvm::Module& llvmModule)
    {
        std::string llvmIR;
        llvm::raw_string_ostream llvmIRStream(llvmIR);
        llvmModule.print(llvmIRStream, nullptr);
        llvmIRStream.flush();
        std::cout << llvmIR;
    }

    static bool EmitObjectFile(const BuildCommand& buildCommand, llvm::TargetMachine& targetMachine, llvm::Module& llvmModule)
    {
        std::error_code errorCode;
        llvm::raw_fd_ostream objectFile(buildCommand.objectFilePath.string(), errorCode, llvm::sys::fs::OF_None);
        if (errorCode)
        {
            llvm::errs() << "Couldnt create object file: " << errorCode.message() << "\n";
            return false;
        }

        llvm::legacy::PassManager passManager;
        if (targetMachine.addPassesToEmitFile(passManager, objectFile, nullptr, llvm::CodeGenFileType::ObjectFile))
        {
            llvm::errs() << "TargetMachine cant emit a file of this type\n";
            return false;
        }
        {
            CARACAL_ZONE_NAMED("emitObject");
            passManager.run(llvmModule);
        }
        objectFile.flush();
        return true;
    }

    static llvm::ErrorOr<std::string> FindLinker()
    {
        const auto executablePath = llvm::sys::fs::getMainExecutable(nullptr, nullptr);
        if (!executablePath.empty())
        {
            const auto compilerDirectory = std::filesystem::path(executablePath).parent_path().string();
            auto bundledLinker = llvm::sys::findProgramByName("lld-link", { compilerDirectory });
            if (bundledLinker)
                return bundledLinker;
        }

        return llvm::sys::findProgramByName("lld-link");
    }

    // <temp>/<name>.natvis next to the object files
    static void AddStructNatvis(const BuildCommand& buildCommand, const Module& irModule, std::vector<std::string>& linkerArguments)
    {
        auto natvisPath = buildCommand.objectFilePath;
        natvisPath.replace_extension(".natvis");
        const auto natvis = WriteStructNatvis(irModule);
        if (natvis.empty())
        {
            std::error_code ignored;
            std::filesystem::remove(natvisPath, ignored);
            return;
        }

        if (!File::writeText(natvisPath, natvis))
        {
            std::cout << "Warning: could not write " << natvisPath.string() << ", linking without it\n";
            return;
        }

        linkerArguments.push_back("/natvis:" + natvisPath.string());
    }

    static bool LinkExecutable(const BuildCommand& buildCommand, const Module& irModule)
    {
        const auto lldPathOrError = FindLinker();
        if (!lldPathOrError)
        {
            llvm::errs() << "Error: lld-link not found next to the compiler or in PATH.\n";
            return false;
        }
        const auto& lldPath = lldPathOrError.get();

        // TODO support linux
        std::string linkError;
        const auto exeFileName = buildCommand.executablePath.string();
        const auto objectFileName = buildCommand.objectFilePath.string();
        std::vector<std::string> linkerArguments{ "lld-link", "/out:" + exeFileName, objectFileName, "/defaultlib:msvcrt.lib", "/defaultlib:legacy_stdio_definitions.lib", "/defaultlib:ucrt.lib" };
        if (buildCommand.debugInfo)
        {
            auto pdbPath = buildCommand.executablePath;
            pdbPath.replace_extension(".pdb");
            linkerArguments.push_back("/debug");
            linkerArguments.push_back("/debug:dwarf");
            linkerArguments.push_back("/pdb:" + pdbPath.string());

            // Visual Studio and cppvsdbg read the Natvis entries from the PDB
            const auto natvisPath = compilerDirectory() / DebuggerDirectoryName / NatvisFileName;
            if (std::filesystem::exists(natvisPath))
            {
                linkerArguments.push_back("/natvis:" + natvisPath.string());
            }
            else
            {
                std::cout << "Warning: " << natvisPath.string() << " not found, linking without it\n";
            }

            AddStructNatvis(buildCommand, irModule, linkerArguments);
        }

        const std::vector<llvm::StringRef> linkerArgumentReferences{ linkerArguments.begin(), linkerArguments.end() };
        CARACAL_ZONE_NAMED_VAR(linkZone, "link");
        const auto linkingResult = llvm::sys::ExecuteAndWait(
            lldPath,
            linkerArgumentReferences,
            std::nullopt,
            {},
            0,
            0,
            &linkError
        );

        if (linkingResult != 0)
        {
            llvm::errs() << "Linking failed with error code: " << linkingResult << "\n";
            llvm::errs() << "Error message: " << linkError << "\n";
            return false;
        }
        else
        {
            llvm::outs() << "Executable generated: " << exeFileName << "\n\n";
        }

        return true;
    }

    static bool CreateBuildDirectories(const BuildCommand& buildCommand)
    {
        for (const auto& filePath : { buildCommand.objectFilePath, buildCommand.executablePath, buildCommand.projectConstantsPath })
        {
            const auto directory = filePath.parent_path();
            if (directory.empty())
                continue;

            std::error_code errorCode;
            std::filesystem::create_directories(directory, errorCode);
            if (errorCode)
            {
                std::cout << "Could not create " << directory.string() << ", " << errorCode.message() << "\n";
                return false;
            }
        }

        return true;
    }

    static int Build(const BuildCommand& buildCommand)
    {
        if (!CreateBuildDirectories(buildCommand))
            return 1;

        Caracal::CompilationContext compilationContext{ buildCommand.typeCheckerOptions };
        Module irModule{};
        if (!RunFrontEnd(buildCommand, compilationContext, irModule))
            return 1;

        const auto& printOptions = buildCommand.printOptions;
        if (printOptions.printParseTree)
            PrintParseTrees(compilationContext);

        if (printOptions.printIR)
        {
            IRPrinter printer{ irModule };
            std::cout << printer.prettyPrint();
        }

        const auto isPrintOnly = printOptions.printParseTree || printOptions.printIR || printOptions.printLLVMIR;
        if (isPrintOnly && !printOptions.printLLVMIR)
            return 0;

        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();

        llvm::LLVMContext context;
        auto llvmModule = std::make_unique<llvm::Module>("CaracalModule", context);

        const auto targetTriple = llvm::sys::getDefaultTargetTriple();
        if (isPrintOnly)
            llvm::outs() << "TargetTriple: " << targetTriple << '\n';

        const auto targetMachine = CreateTargetMachine(targetTriple, buildCommand.optimizationLevel);
        if (!targetMachine)
            return 1;

        if (!GenerateLLVMModule(irModule, *targetMachine, *llvmModule, buildCommand.debugInfo))
            return 1;

        OptimizeLLVMModule(*targetMachine, *llvmModule, buildCommand.optimizationLevel);

        if (printOptions.printLLVMIR)
        {
            PrintLLVMModule(*llvmModule);
            return 0;
        }

        if (!EmitObjectFile(buildCommand, *targetMachine, *llvmModule))
            return 1;

        if (!LinkExecutable(buildCommand, irModule))
            return 1;

        if (!buildCommand.shouldRunAfterBuild)
            return 0;

        return RunExecutable(buildCommand.executablePath);
    }

    static BuildCommand CreateBuildCommand(
        std::vector<std::filesystem::path> sourceFiles,
        std::vector<ProjectConstant> projectConstants,
        std::filesystem::path projectConstantsPath,
        std::filesystem::path preludeDirectory,
        std::vector<std::filesystem::path> libraryDirectories,
        std::vector<std::filesystem::path> testedLibraryDirectories,
        std::filesystem::path objectFilePath,
        std::filesystem::path executablePath,
        OptimizationLevel optimizationLevel,
        bool debugInfo,
        bool runsTests,
        const DiagnosticOptions& diagnosticOptions,
        const PrintOptions& printOptions,
        bool shouldRunAfterBuild)
    {
        return BuildCommand{
            .sourceFiles = std::move(sourceFiles),
            .projectConstants = std::move(projectConstants),
            .projectConstantsPath = std::move(projectConstantsPath),
            .preludeDirectory = std::move(preludeDirectory),
            .libraryDirectories = std::move(libraryDirectories),
            .testedLibraryDirectories = std::move(testedLibraryDirectories),
            .typeCheckerOptions = TypeCheckerOptions{ .recordsSourceLocations = debugInfo, .emitsTests = runsTests },
            .optimizationLevel = optimizationLevel,
            .debugInfo = debugInfo,
            .runsTests = runsTests,
            .diagnosticOptions = diagnosticOptions,
            .printOptions = printOptions,
            .objectFilePath = std::move(objectFilePath),
            .executablePath = std::move(executablePath),
            .shouldRunAfterBuild = shouldRunAfterBuild,
        };
    }

    static std::filesystem::path ResolveTemporaryDirectory(const std::filesystem::path& filePath, std::vector<std::string>& warnings)
    {
        std::error_code errorCode;
        const auto temporaryDirectory = std::filesystem::temp_directory_path(errorCode);
        if (errorCode)
        {
            warnings.push_back("Warning: could not find the temp folder, writing the object file to the current folder");
            return {};
        }

        const auto absolutePath = std::filesystem::absolute(filePath).generic_string();
        const auto pathHash = llvm::xxh3_64bits(llvm::StringRef(absolutePath));
        return temporaryDirectory / "Caracal" / std::format("{}-{:016x}", filePath.stem().string(), pathHash);
    }

    static std::vector<ProjectConstant> CompilerConstants(std::string name, std::string version, std::string modeName, bool runsTests)
    {
        return {
            { "__caracal_project_name", std::move(name) },
            { "__caracal_project_version", std::move(version) },
            { "__caracal_build_mode_name", std::move(modeName) },
            { "__caracal_run_tests", runsTests } };
    }

    BuildCommandResult createFileBuildCommand(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDate,
        const DiagnosticOptions& diagnosticOptions,
        const PrintOptions& printOptions)
    {
        BuildCommandResult result{};
        const auto inputFileName = filePath.stem().string();
        const auto temporaryDirectory = ResolveTemporaryDirectory(filePath, result.warnings);
        auto preludeDirectory = ResolvePreludeDirectory(result.warnings);
        auto coreDirectory = ResolveCoreDirectory(result.warnings);
        result.buildCommand = CreateBuildCommand(
            { filePath },
            CompilerConstants(inputFileName, projectVersion(buildDate), "File", false),
            temporaryDirectory / "ProjectConstants.cara",
            std::move(preludeDirectory),
            { std::move(coreDirectory) },
            {},
            temporaryDirectory / (inputFileName + ".o"),
            inputFileName + ".exe",
            OptimizationLevel::None,
            false,
            false,
            diagnosticOptions,
            printOptions,
            true);
        return result;
    }

    static int BuildWithResult(const BuildCommandResult& result)
    {
        PrintLines(result.warnings);
        if (!result.buildCommand.has_value())
        {
            std::cout << result.error << "\n";
            return 1;
        }

        return Build(result.buildCommand.value());
    }

    int compileFile(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDate,
        const DiagnosticOptions& diagnosticOptions,
        const PrintOptions& printOptions)
    {
        CARACAL_ZONE_NAMED("compileFile");
        return BuildWithResult(createFileBuildCommand(filePath, buildDate, diagnosticOptions, printOptions));
    }

    BuildCommandResult createProjectBuildCommand(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions,
        bool shouldRunAfterBuild,
        const TestSelection& testSelection)
    {
        BuildCommandResult result{};
        const auto modeResult = findProjectMode(project, modeName);
        if (!modeResult.mode.has_value())
        {
            result.error = modeResult.error;
            return result;
        }

        auto sources = collectProjectSources(project);
        if (!sources.error.empty())
        {
            result.error = sources.error;
            return result;
        }

        if (sources.sourceFiles.empty())
        {
            result.error = "No .cara files in " + project.rootDirectory.string();
            return result;
        }

        const auto& mode = modeResult.mode.value();
        const auto& folders = project.folders;
        auto objectFilePath = project.rootDirectory / folders.temp / mode.name / (project.name + ".o");
        auto executablePath = project.rootDirectory / folders.output / mode.outputFolder / (project.name + ".exe");
        auto projectConstantsPath = project.rootDirectory / folders.temp / mode.name / "ProjectConstants.cara";
        auto projectConstants = CompilerConstants(project.name, project.version, mode.name, mode.test);
        const auto modeConstants = projectConstantsForMode(project, mode);
        projectConstants.insert(projectConstants.end(), modeConstants.begin(), modeConstants.end());

        const auto librariesDirectory = project.rootDirectory / folders.libraries;
        std::filesystem::path preludeDirectory{};
        std::vector<std::filesystem::path> libraryDirectories{};
        for (const auto& dependency : project.dependencies)
        {
            if (dependency.isPrelude)
            {
                preludeDirectory = librariesDirectory / dependency.path;
                continue;
            }

            libraryDirectories.push_back(librariesDirectory / dependency.path);
        }

        if (project.dependencies.empty())
            libraryDirectories.push_back(ResolveCoreDirectory(result.warnings));

        if (preludeDirectory.empty())
            preludeDirectory = ResolvePreludeDirectory(result.warnings);

        std::vector<std::filesystem::path> testedLibraryDirectories{};
        if (mode.test)
        {
            const auto listedLibraries = findListedLibraries(project, testSelection);
            if (!listedLibraries.error.empty())
            {
                result.error = listedLibraries.error;
                return result;
            }

            if (testSelection.allLibraries)
            {
                testedLibraryDirectories = libraryDirectories;
            }

            for (const auto& dependencyPath : listedLibraries.dependencyPaths)
            {
                testedLibraryDirectories.push_back(librariesDirectory / dependencyPath);
            }
        }

        result.buildCommand = CreateBuildCommand(
            std::move(sources.sourceFiles),
            std::move(projectConstants),
            std::move(projectConstantsPath),
            std::move(preludeDirectory),
            std::move(libraryDirectories),
            std::move(testedLibraryDirectories),
            std::move(objectFilePath),
            std::move(executablePath),
            mode.optimizationLevel,
            mode.debugInfo,
            mode.test,
            diagnosticOptions,
            {},
            shouldRunAfterBuild);
        return result;
    }

    int buildProject(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions)
    {
        CARACAL_ZONE_NAMED("buildProject");
        return BuildWithResult(createProjectBuildCommand(project, modeName, diagnosticOptions));
    }

    int runProject(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions)
    {
        CARACAL_ZONE_NAMED("runProject");
        return BuildWithResult(createProjectBuildCommand(project, modeName, diagnosticOptions, true));
    }

    int testProject(
        const Project& project,
        const TestSelection& testSelection,
        const DiagnosticOptions& diagnosticOptions)
    {
        CARACAL_ZONE_NAMED("testProject");
        const auto modeResult = findProjectTestMode(project);
        if (!modeResult.mode.has_value())
        {
            std::cout << modeResult.error << "\n";
            return 1;
        }

        return BuildWithResult(createProjectBuildCommand(project, modeResult.mode->name, diagnosticOptions, true, testSelection));
    }

    CheckOutput checkPath(const CheckRequest& request)
    {
        const auto overlaysResult = ReadCheckOverlays(request);
        BuildCommandResult buildCommandResult{};
        if (overlaysResult.error.empty())
        {
            buildCommandResult = CreateCheckBuildCommand(request, overlaysResult.overlays);
        }
        else
        {
            buildCommandResult.error = overlaysResult.error;
        }

        const auto& buildCommand = buildCommandResult.buildCommand;

        std::vector<std::string> buildCommandErrors{};
        if (!buildCommandResult.error.empty())
            buildCommandErrors.push_back(buildCommandResult.error);

        TypeCheckerOptions typeCheckerOptions{};
        if (buildCommand.has_value())
            typeCheckerOptions = buildCommand->typeCheckerOptions;

        CompilationContext compilationContext{ typeCheckerOptions };
        DiagnosticsBag diagnostics;
        Module irModule{};
        ProjectCheckResult checkResult{};
        if (buildCommand.has_value())
            checkResult = checkProject(buildCommand.value(), overlaysResult.overlays, compilationContext, diagnostics, irModule);

        CheckOutput output{};
        output.hasErrors = !checkResult.succeeded || !checkResult.errors.empty() || diagnostics.hasErrors();
        if (request.format == CheckOutputFormat::Json)
        {
            std::vector<FileError> fileErrors{};
            std::vector<std::string> errors{};
            const auto projectFilePath = FindCheckedProjectFile(request);
            if (overlaysResult.error.empty() && !buildCommandResult.error.empty() && projectFilePath.has_value())
            {
                fileErrors.push_back({ .path = projectFilePath.value(), .code = "project", .message = buildCommandResult.error });
            }
            else
            {
                errors = buildCommandErrors;
            }

            errors.insert(errors.end(), checkResult.errors.begin(), checkResult.errors.end());
            auto warnings = buildCommandResult.warnings;
            warnings.insert(warnings.end(), checkResult.warnings.begin(), checkResult.warnings.end());
            output.text = formatDiagnosticsJson(compilationContext, diagnostics, errors, warnings, fileErrors, projectFilePath, request.baseDirectory);
            return output;
        }

        // the order of BuildWithResult and RunFrontEnd
        AppendLines(output.text, buildCommandResult.warnings);
        AppendLines(output.text, buildCommandErrors);
        AppendLines(output.text, checkResult.warnings);
        AppendLines(output.text, checkResult.errors);
        output.text += formatDiagnostics(diagnostics, request.diagnosticOptions);
        return output;
    }

    std::pair<bool, std::string> generateLLVMIRFromModule(Module& irModule, std::string targetTriple, OptimizationLevel optimizationLevel, bool debugInfo)
    {
        llvm::InitializeNativeTarget();
        const auto targetMachine = CreateTargetMachine(targetTriple, optimizationLevel);
        if (!targetMachine)
            return std::make_pair(false, std::string{});

        llvm::LLVMContext context;
        auto llvmModule = std::make_unique<llvm::Module>("CaracalModule", context);
        if (!GenerateLLVMModule(irModule, *targetMachine, *llvmModule, debugInfo))
            return std::make_pair(false, std::string{});

        OptimizeLLVMModule(*targetMachine, *llvmModule, optimizationLevel);

        std::string irOutput;
        llvm::raw_string_ostream irStream(irOutput);
        llvmModule->print(irStream, nullptr, false, true);
        irStream.flush();

        return std::make_pair(true, irOutput);
    }
}
