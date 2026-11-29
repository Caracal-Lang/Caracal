#include <Caracal/Compiler.h>
#include <Caracal/Compilation.h>
#include <Caracal/Compilation/BuildCommand.h>
#include <Caracal/CompilationContext.h>
#include <Caracal/Debug/IRPrinter.h>
#include <Caracal/Debug/ParseTreePrinter.h>
#include <Caracal/Profiling.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Project/ProjectCreator.h>
#include <Caracal/Project/ProjectModes.h>
#include <Caracal/Project/ProjectSources.h>
#include <Caracal/Semantic/TypeCheckerOptions.h>
#include <Caracal/Text/File.h>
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

    std::filesystem::path compilerDirectory()
    {
        const auto executablePath = llvm::sys::fs::getMainExecutable(nullptr, nullptr);
        if (executablePath.empty())
            return {};

        return std::filesystem::path(executablePath).parent_path();
    }

    static std::filesystem::path ResolveCoreDirectory()
    {
        const auto directory = compilerDirectory();
        if (directory.empty())
        {
            std::cout << "Warning: could not determine the compiler location, compiling without the Core directory\n";
            return {};
        }

        auto coreDirectory = directory / "Core";
        if (!std::filesystem::exists(coreDirectory))
        {
            std::cout << "Warning: no Core directory found next to the compiler, compiling without it\n";
        }

        return coreDirectory;
    }

    static std::filesystem::path ResolvePreludeDirectory()
    {
        const auto directory = compilerDirectory();
        if (directory.empty())
        {
            std::cout << "Warning: could not determine the compiler location, compiling without the Prelude directory\n";
            return {};
        }

        auto preludeDirectory = directory / "Prelude";
        if (!std::filesystem::exists(preludeDirectory))
        {
            std::cout << "Warning: no Prelude directory found next to the compiler, compiling without it\n";
        }

        return preludeDirectory;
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
        auto projectConstantsSource = createProjectConstantsSource(buildCommand.projectConstants);
        if (!Caracal::File::writeText(projectConstantsPath, projectConstantsSource))
        {
            std::cout << "Could not write " << projectConstantsPath.string() << "\n";
            return false;
        }

        compilationContext.addSource(std::move(projectConstantsSource), projectConstantsPath, Caracal::UnitOrigin::Project);

        Caracal::DiagnosticsBag diagnostics;
        for (const auto& libraryDirectory : buildCommand.libraryDirectories)
        {
            const auto& testedDirectories = buildCommand.testedLibraryDirectories;
            const auto runsItsTests = std::find(testedDirectories.begin(), testedDirectories.end(), libraryDirectory) != testedDirectories.end();
            for (const auto& caraFilePath : CollectCaraFiles(libraryDirectory))
            {
                auto content = Caracal::File::readText(caraFilePath);
                if (!content.has_value())
                {
                    std::cout << "Failed to read file: " << caraFilePath << "\n";
                    continue;
                }

                compilationContext.addSource(std::move(content.value()), caraFilePath, Caracal::UnitOrigin::Core, runsItsTests);
            }
        }

        for (const auto& sourceFilePath : buildCommand.sourceFiles)
        {
            auto fileContent = Caracal::File::readText(sourceFilePath);
            if (!fileContent.has_value())
            {
                std::cout << "Failed to read the file content.\n";
                return false;
            }

            compilationContext.addSource(std::move(fileContent.value()), sourceFilePath, Caracal::UnitOrigin::User);
        }

        Caracal::lexAndParse(compilationContext, diagnostics);

        if (diagnostics.hasErrors())
        {
            Caracal::writeDiagnostics(std::cout, diagnostics, buildCommand.diagnosticOptions);
            return false;
        }

        auto preludeSources = Caracal::collectPreludeSources(buildCommand.preludeDirectory);
        if (preludeSources.empty())
            std::cout << "Warning: no prelude found!! operators will not type check!!\n";

        if (!Caracal::loadPrelude(compilationContext, preludeSources, diagnostics))
        {
            Caracal::writeDiagnostics(std::cout, diagnostics, buildCommand.diagnosticOptions);
            return false;
        }

        auto wasSuccessful = typeCheck(compilationContext, diagnostics, irModule);
        if (!wasSuccessful)
        {
            if (!diagnostics.hasErrors())
            {
                std::cout << "internal error: this program type checks but the compiler could not lower it\n";
            }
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

    static std::filesystem::path ResolveTemporaryDirectory(const std::filesystem::path& filePath)
    {
        std::error_code errorCode;
        const auto temporaryDirectory = std::filesystem::temp_directory_path(errorCode);
        if (errorCode)
        {
            std::cout << "Warning: could not find the temp folder, writing the object file to the current folder\n";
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

    BuildCommand createFileBuildCommand(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDay,
        const DiagnosticOptions& diagnosticOptions,
        const PrintOptions& printOptions)
    {
        const auto inputFileName = filePath.stem().string();
        const auto temporaryDirectory = ResolveTemporaryDirectory(filePath);
        return CreateBuildCommand(
            { filePath },
            CompilerConstants(inputFileName, projectVersion(buildDay), "File", false),
            temporaryDirectory / "ProjectConstants.cara",
            ResolvePreludeDirectory(),
            { ResolveCoreDirectory() },
            {},
            temporaryDirectory / (inputFileName + ".o"),
            inputFileName + ".exe",
            OptimizationLevel::None,
            false,
            false,
            diagnosticOptions,
            printOptions,
            true);
    }

    int compileFile(
        const std::filesystem::path& filePath,
        std::chrono::year_month_day buildDay,
        const DiagnosticOptions& diagnosticOptions,
        const PrintOptions& printOptions)
    {
        CARACAL_ZONE_NAMED("compileFile");
        return Build(createFileBuildCommand(filePath, buildDay, diagnosticOptions, printOptions));
    }

    std::optional<BuildCommand> createProjectBuildCommand(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions,
        bool shouldRunAfterBuild,
        const TestSelection& testSelection)
    {
        const auto modeResult = findProjectMode(project, modeName);
        if (!modeResult.mode.has_value())
        {
            std::cout << modeResult.error << "\n";
            return std::nullopt;
        }

        auto sources = collectProjectSources(project);
        if (!sources.error.empty())
        {
            std::cout << sources.error << "\n";
            return std::nullopt;
        }

        if (sources.sourceFiles.empty())
        {
            std::cout << "No .cara files in " << project.rootDirectory.string() << "\n";
            return std::nullopt;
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
            libraryDirectories.push_back(ResolveCoreDirectory());

        if (preludeDirectory.empty())
            preludeDirectory = ResolvePreludeDirectory();

        std::vector<std::filesystem::path> testedLibraryDirectories{};
        if (mode.test)
        {
            const auto listedLibraries = findListedLibraries(project, testSelection);
            if (!listedLibraries.error.empty())
            {
                std::cout << listedLibraries.error << "\n";
                return std::nullopt;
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

        return CreateBuildCommand(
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
    }

    int buildProject(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions)
    {
        CARACAL_ZONE_NAMED("buildProject");
        const auto buildCommand = createProjectBuildCommand(project, modeName, diagnosticOptions);
        if (!buildCommand.has_value())
            return 1;

        return Build(buildCommand.value());
    }

    int runProject(
        const Project& project,
        std::optional<std::string_view> modeName,
        const DiagnosticOptions& diagnosticOptions)
    {
        CARACAL_ZONE_NAMED("runProject");
        const auto buildCommand = createProjectBuildCommand(project, modeName, diagnosticOptions, true);
        if (!buildCommand.has_value())
            return 1;

        return Build(buildCommand.value());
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

        const auto buildCommand = createProjectBuildCommand(project, modeResult.mode->name, diagnosticOptions, true, testSelection);
        if (!buildCommand.has_value())
            return 1;

        return Build(buildCommand.value());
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
