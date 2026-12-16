#include <Caracal/Compilation.h>
#include <Caracal/Compilation/OptimizationLevel.h>
#include <Caracal/Defines.h>
#include <Caracal/Diagnostics/DiagnosticsBag.h>
#include <Caracal/Project/ProjectConstants.h>
#include <Caracal/Project/ProjectLoader.h>
#include <Caracal/Semantic/NumberLiteralParsing.h>
#include <Caracal/Syntax/TokenKind.h>
#include <Caracal/Text/File.h>
#include <Caracal/Text/SourceText.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Caracal
{
    namespace
    {
        class ParseErrorCollector final : public nlohmann::json_sax<nlohmann::json>
        {
        public:
            std::string message;

            bool null() override { return true; }
            bool boolean(bool) override { return true; }
            bool number_integer(number_integer_t) override { return true; }
            bool number_unsigned(number_unsigned_t) override { return true; }
            bool number_float(number_float_t, const string_t&) override { return true; }
            bool string(string_t&) override { return true; }
            bool binary(binary_t&) override { return true; }
            bool start_object(std::size_t) override { return true; }
            bool key(string_t&) override { return true; }
            bool end_object() override { return true; }
            bool start_array(std::size_t) override { return true; }
            bool end_array() override { return true; }

            bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception& exception) override
            {
                message = exception.what();
                return false;
            }
        };
    }

    static std::string ParseErrorMessage(std::string_view json)
    {
        ParseErrorCollector collector;
        nlohmann::json::sax_parse(json, &collector);

        std::string_view message = collector.message;
        const auto idEnd = message.find("] ");
        if (idEnd != std::string_view::npos)
            message.remove_prefix(idEnd + 2);

        return std::string(message);
    }

    static ProjectResult Failure(std::string error)
    {
        return { std::nullopt, std::move(error) };
    }

    std::optional<std::string> checkProjectName(std::string_view name)
    {
        if (name.empty())
            return "it is empty";

        for (const char character : name)
        {
            if (static_cast<u8>(character) < 32)
                return "it contains a control character";

            if (std::string_view("<>:\"/\\|?*").find(character) != std::string_view::npos)
                return std::string("it contains '") + character + "'";
        }

        if (name.back() == ' ' || name.back() == '.')
            return "it ends with a space or a dot";

        // Windows reserves these names with any extension, in any case https://learn.microsoft.com/en-us/windows/win32/fileio/naming-a-file
        constexpr std::array<std::string_view, 22> reservedNames{
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9" };
        const auto nameBeforeExtension = name.substr(0, name.find('.'));
        for (const auto reservedName : reservedNames)
        {
            if (nameBeforeExtension.size() != reservedName.size())
                continue;

            bool isReserved = true;
            for (size_t index = 0; index < reservedName.size(); ++index)
            {
                if (std::toupper(static_cast<u8>(nameBeforeExtension[index])) != reservedName[index])
                    isReserved = false;
            }

            if (isReserved)
                return "Windows reserves the name " + std::string(reservedName);
        }

        return std::nullopt;
    }

    static std::filesystem::path NormalizedFolder(const std::string& text)
    {
        auto folder = std::filesystem::path(text).lexically_normal();
        if (folder.has_parent_path() && folder.filename().empty())
            folder = folder.parent_path();

        return folder;
    }

    static bool IsInsideProjectFolder(const std::filesystem::path& folder)
    {
        if (folder.empty() || folder.has_root_path() || folder == ".")
            return false;

        return *folder.begin() != "..";
    }

    static std::string FolderComparisonText(const std::filesystem::path& folder)
    {
        auto text = folder.generic_string();
        for (auto& character : text)
            character = static_cast<char>(std::tolower(static_cast<u8>(character)));

        return text;
    }

    static bool IsFolderInside(const std::filesystem::path& folder, const std::filesystem::path& outerFolder)
    {
        return FolderComparisonText(folder).starts_with(FolderComparisonText(outerFolder) + "/");
    }

    static bool IsProjectDirectory(const std::filesystem::path& folder)
    {
        std::error_code errorCode;
        return std::filesystem::is_regular_file(folder / "caracal.json", errorCode);
    }

    static std::filesystem::path LibrariesFolder(const std::filesystem::path& projectDirectory)
    {
        const auto result = loadProject(projectDirectory / "caracal.json");
        if (!result.project.has_value())
            return ProjectFolders{}.libraries;

        return result.project.value().folders.libraries;
    }

    static std::optional<std::string> ReadFolders(const nlohmann::json& document, const std::string& fileName, ProjectFolders& folders)
    {
        const std::array<std::pair<std::string_view, std::filesystem::path*>, 3> fields{ {
            { "libraries", &folders.libraries },
            { "temp", &folders.temp },
            { "output", &folders.output } } };

        const auto foldersField = document.find("folders");
        if (foldersField != document.end())
        {
            if (!foldersField->is_object())
                return "\"folders\" in " + fileName + " has to be an object";

            for (const auto& [key, value] : foldersField->items())
            {
                const auto fieldName = "\"folders." + key + "\"";
                const auto field = std::ranges::find(fields, std::string_view(key), &std::pair<std::string_view, std::filesystem::path*>::first);
                if (field == fields.end())
                    return fieldName + " in " + fileName + " is not supported";

                if (!value.is_string())
                    return fieldName + " in " + fileName + " has to be a string";

                const auto folder = NormalizedFolder(value.get<std::string>());
                if (!IsInsideProjectFolder(folder))
                    return fieldName + " in " + fileName + " has to be a folder inside the project folder";

                *field->second = folder;
            }
        }

        for (size_t first = 0; first < fields.size(); ++first)
        {
            for (size_t second = first + 1; second < fields.size(); ++second)
            {
                const auto& [firstName, firstFolder] = fields[first];
                const auto& [secondName, secondFolder] = fields[second];
                const auto firstFieldName = "\"folders." + std::string(firstName) + "\"";
                const auto secondFieldName = "\"folders." + std::string(secondName) + "\"";

                if (FolderComparisonText(*firstFolder) == FolderComparisonText(*secondFolder))
                    return firstFieldName + " and " + secondFieldName + " in " + fileName + " are the same folder";

                if (IsFolderInside(*secondFolder, *firstFolder))
                    return secondFieldName + " in " + fileName + " is inside " + firstFieldName;

                if (IsFolderInside(*firstFolder, *secondFolder))
                    return firstFieldName + " in " + fileName + " is inside " + secondFieldName;
            }
        }

        return std::nullopt;
    }

    static std::string QuotedFieldName(const std::string& fieldPath)
    {
        return "\"" + fieldPath + "\"";
    }

    static std::optional<std::string> ReadDependency(
        const nlohmann::json& entry,
        const std::string& entryPath,
        const std::string& fileName,
        const std::filesystem::path& librariesFolder,
        const std::filesystem::path& rootDirectory,
        ProjectDependency& dependency)
    {
        if (!entry.is_object())
            return QuotedFieldName(entryPath) + " in " + fileName + " has to be an object";

        for (const auto& [key, value] : entry.items())
        {
            if (key != "path" && key != "prelude")
                return QuotedFieldName(entryPath + "." + key) + " in " + fileName + " is not supported";
        }

        const auto pathFieldName = QuotedFieldName(entryPath + ".path");
        const auto path = entry.find("path");
        if (path == entry.end())
            return QuotedFieldName(entryPath) + " in " + fileName + " has no \"path\"";

        if (!path->is_string())
            return pathFieldName + " in " + fileName + " has to be a string";

        const auto prelude = entry.find("prelude");
        if (prelude != entry.end())
        {
            if (!prelude->is_boolean())
                return QuotedFieldName(entryPath + ".prelude") + " in " + fileName + " has to be true or false";

            dependency.isPrelude = prelude->get<bool>();
        }

        const auto& pathText = path->get_ref<const std::string&>();
        dependency.path = NormalizedFolder(pathText);
        if (!IsInsideProjectFolder(dependency.path))
            return pathFieldName + " in " + fileName + " has to be a folder inside \"folders.libraries\"";

        if (!std::filesystem::is_directory(rootDirectory / librariesFolder / dependency.path))
            return pathFieldName + " in " + fileName + " is \"" + pathText + "\", but " + (librariesFolder / dependency.path).generic_string() + " does not exist";

        return std::nullopt;
    }

    static std::optional<std::string> ReadDependencies(
        const nlohmann::json& document,
        const std::string& fileName,
        const std::filesystem::path& librariesFolder,
        const std::filesystem::path& rootDirectory,
        std::vector<ProjectDependency>& dependencies)
    {
        const auto dependenciesField = document.find("dependencies");
        if (dependenciesField == document.end())
            return std::nullopt;

        if (!dependenciesField->is_array())
            return "\"dependencies\" in " + fileName + " has to be a list";

        std::optional<size_t> preludeIndex{};
        for (size_t index = 0; index < dependenciesField->size(); ++index)
        {
            const auto entryPath = "dependencies[" + std::to_string(index) + "]";
            ProjectDependency dependency{};
            if (const auto problem = ReadDependency(dependenciesField->at(index), entryPath, fileName, librariesFolder, rootDirectory, dependency))
                return problem;

            if (dependency.isPrelude && preludeIndex.has_value())
            {
                const auto preludePath = "dependencies[" + std::to_string(preludeIndex.value()) + "]";
                return QuotedFieldName(preludePath) + " and " + QuotedFieldName(entryPath) + " in " + fileName + " both have \"prelude\": true";
            }

            if (dependency.isPrelude)
                preludeIndex = index;

            dependencies.push_back(std::move(dependency));
        }

        return std::nullopt;
    }

    static bool IsAllowedName(const std::string& name)
    {
        DiagnosticsBag diagnostics;
        const auto tokens = lex(std::make_shared<SourceText>(name), diagnostics);
        if (diagnostics.hasErrors() || tokens.size() != 2)
            return false;

        const auto& token = tokens.getToken(0);
        if (token.kind != TokenKind::Identifier && token.kind != TokenKind::PrivateIdentifier)
            return false;

        return tokens.getLexeme(token) == name;
    }

    template <typename Number>
    static std::optional<Number> ParseInteger(std::string_view text)
    {
        const BuiltinTypeDescription description{ BuiltinTypeKind::Int, static_cast<i32>(sizeof(Number) * 8), std::is_signed_v<Number> };
        std::optional<NumberLiteralValue> literal{};
        if (text.starts_with('-'))
            literal = tryParseNegatedIntegerLiteral(text.substr(1), description);
        else
            literal = tryParseIntegerLiteral(text, description);

        if (!literal.has_value())
            return std::nullopt;

        return std::get<Number>(literal.value());
    }

    template <typename Number>
    static std::optional<std::string> ReadIntegerConstant(const nlohmann::json& value, const std::string& valueFieldName, ProjectConstant& constant)
    {
        std::optional<Number> number{};
        if (value.is_number_integer())
            number = ParseInteger<Number>(value.dump());

        if (!number.has_value())
            return valueFieldName + " has to be a number between " + std::to_string(std::numeric_limits<Number>::min()) + " and " + std::to_string(std::numeric_limits<Number>::max());

        constant.value = number.value();
        return std::nullopt;
    }

    template <typename Number>
    static std::optional<std::string> ReadFloatConstant(
        const nlohmann::json& value,
        std::optional<Number> (*parse)(std::string_view),
        std::string_view typeName,
        const std::string& valueFieldName,
        ProjectConstant& constant)
    {
        std::optional<Number> number{};
        if (value.is_number())
            number = parse(value.dump());

        if (!number.has_value())
            return valueFieldName + " has to be a number that fits in an " + std::string(typeName);

        constant.value = number.value();
        return std::nullopt;
    }

    static std::optional<std::string> ReadConstant(
        const std::string& entryPath,
        const std::string& name,
        const nlohmann::json& entry,
        const std::string& fileName,
        ProjectConstant& constant)
    {
        if (!IsAllowedName(name))
            return QuotedFieldName(entryPath) + " in " + fileName + " has to be a valid constant name";

        if (!entry.is_object())
            return QuotedFieldName(entryPath) + " in " + fileName + " has to be an object";

        for (const auto& [key, value] : entry.items())
        {
            if (key != "type" && key != "value")
                return QuotedFieldName(entryPath + "." + key) + " in " + fileName + " is not supported";
        }

        const auto type = entry.find("type");
        if (type == entry.end())
            return QuotedFieldName(entryPath) + " in " + fileName + " has no \"type\"";

        const auto value = entry.find("value");
        if (value == entry.end())
            return QuotedFieldName(entryPath) + " in " + fileName + " has no \"value\"";

        std::string typeName{};
        if (type->is_string())
            typeName = type->get<std::string>();

        constant.name = name;
        const auto valueFieldName = QuotedFieldName(entryPath + ".value") + " in " + fileName;
        if (typeName == "bool")
        {
            if (!value->is_boolean())
                return valueFieldName + " has to be true or false";

            constant.value = value->get<bool>();
            return std::nullopt;
        }

        if (typeName == "i8")
            return ReadIntegerConstant<i8>(*value, valueFieldName, constant);

        if (typeName == "i16")
            return ReadIntegerConstant<i16>(*value, valueFieldName, constant);

        if (typeName == "i32")
            return ReadIntegerConstant<i32>(*value, valueFieldName, constant);

        if (typeName == "i64")
            return ReadIntegerConstant<i64>(*value, valueFieldName, constant);

        if (typeName == "u8")
            return ReadIntegerConstant<u8>(*value, valueFieldName, constant);

        if (typeName == "u16")
            return ReadIntegerConstant<u16>(*value, valueFieldName, constant);

        if (typeName == "u32")
            return ReadIntegerConstant<u32>(*value, valueFieldName, constant);

        if (typeName == "u64")
            return ReadIntegerConstant<u64>(*value, valueFieldName, constant);

        if (typeName == "f32")
            return ReadFloatConstant(*value, &tryParseF32Literal, typeName, valueFieldName, constant);

        if (typeName == "f64")
            return ReadFloatConstant(*value, &tryParseF64Literal, typeName, valueFieldName, constant);

        if (typeName == "string")
        {
            if (!value->is_string())
                return valueFieldName + " has to be a string";

            const auto& text = value->get_ref<const std::string&>();
            // the lexer ends a string literal at a NUL
            if (text.find('\0') != std::string::npos)
                return valueFieldName + " has to be a string without a NUL";

            constant.value = text;
            return std::nullopt;
        }

        return QuotedFieldName(entryPath + ".type") + " in " + fileName + R"( has to be "bool", "f32", "f64", "i8", "i16", "i32", "i64", "string", "u8", "u16", "u32", "u64")";
    }

    static std::optional<std::string> ReadConstants(
        const nlohmann::json& constantsField,
        const std::string& fieldPath,
        const std::string& fileName,
        std::vector<ProjectConstant>& constants)
    {
        if (!constantsField.is_object())
            return QuotedFieldName(fieldPath) + " in " + fileName + " has to be an object";

        for (const auto& [name, entry] : constantsField.items())
        {
            ProjectConstant constant{};
            if (const auto problem = ReadConstant(fieldPath + "." + name, name, entry, fileName, constant))
                return problem;

            constants.push_back(std::move(constant));
        }

        return std::nullopt;
    }

    static std::optional<std::string> ReadMode(const std::string& modeName, const nlohmann::json& value, const std::string& fileName, ProjectMode& mode)
    {
        const auto fieldName = QuotedFieldName("modes." + modeName);
        if (const auto problem = checkProjectName(modeName))
            return fieldName + " in " + fileName + " has to be a valid folder name, " + problem.value();

        if (!value.is_object())
            return fieldName + " in " + fileName + " has to be an object";

        mode = { modeName, OptimizationLevel::None, modeName };
        for (const auto& [key, setting] : value.items())
        {
            const auto settingName = QuotedFieldName("modes." + modeName + "." + key);
            if (key == "optimize")
            {
                std::optional<OptimizationLevel> optimizationLevel{};
                if (setting.is_string())
                    optimizationLevel = optimizationLevelFromString(setting.get_ref<const std::string&>());

                if (!optimizationLevel.has_value())
                    return settingName + " in " + fileName + " has to be \"none\" or \"speed\"";

                mode.optimizationLevel = optimizationLevel.value();
            }
            else if (key == "debugInfo")
            {
                if (!setting.is_boolean())
                    return settingName + " in " + fileName + " has to be true or false";

                mode.debugInfo = setting.get<bool>();
            }
            else if (key == "default")
            {
                if (!setting.is_boolean())
                    return settingName + " in " + fileName + " has to be true or false";

                mode.isDefault = setting.get<bool>();
            }
            else if (key == "test")
            {
                if (!setting.is_boolean())
                    return settingName + " in " + fileName + " has to be true or false";

                mode.test = setting.get<bool>();
            }
            else if (key == "output")
            {
                if (!setting.is_string())
                    return settingName + " in " + fileName + " has to be a string";

                const auto& outputFolder = setting.get_ref<const std::string&>();
                if (const auto problem = checkProjectName(outputFolder))
                    return settingName + " in " + fileName + " has to be a valid folder name, " + problem.value();

                mode.outputFolder = outputFolder;
            }
            else if (key == "constants")
            {
                if (const auto problem = ReadConstants(setting, "modes." + modeName + ".constants", fileName, mode.constants))
                    return problem;
            }
            else
            {
                return settingName + " in " + fileName + " is not supported";
            }
        }

        return std::nullopt;
    }

    static std::optional<std::string> ReadModes(const nlohmann::json& document, const std::string& fileName, const ProjectFolders& folders, std::vector<ProjectMode>& modes)
    {
        const auto modesField = document.find("modes");
        if (modesField == document.end())
            return fileName + " has no \"modes\"";

        if (!modesField->is_object())
            return "\"modes\" in " + fileName + " has to be an object";

        if (modesField->empty())
            return "\"modes\" in " + fileName + " has to name at least one mode";

        for (const auto& [modeName, value] : modesField->items())
        {
            ProjectMode mode{};
            if (const auto problem = ReadMode(modeName, value, fileName, mode))
                return problem;

            modes.push_back(std::move(mode));
        }

        for (size_t first = 0; first < modes.size(); ++first)
        {
            for (size_t second = first + 1; second < modes.size(); ++second)
            {
                const auto& firstMode = modes[first];
                const auto& secondMode = modes[second];
                const auto bothModes = QuotedFieldName("modes." + firstMode.name) + " and " + QuotedFieldName("modes." + secondMode.name) + " in " + fileName;

                if (FolderComparisonText(firstMode.name) == FolderComparisonText(secondMode.name))
                    return bothModes + " both build into " + (folders.temp / firstMode.name).generic_string();

                if (FolderComparisonText(firstMode.outputFolder) == FolderComparisonText(secondMode.outputFolder))
                    return bothModes + " both build into " + (folders.output / firstMode.outputFolder).generic_string();

                if (firstMode.isDefault && secondMode.isDefault)
                    return bothModes + " both have \"default\": true";

                if (firstMode.test && secondMode.test)
                    return bothModes + " both have \"test\": true";
            }
        }

        return std::nullopt;
    }

    static const ProjectConstant* FindConstant(const std::vector<ProjectConstant>& constants, std::string_view name)
    {
        const auto constant = std::ranges::find(constants, name, &ProjectConstant::name);
        if (constant == constants.end())
            return nullptr;

        return &*constant;
    }

    // "an i32", "an f64", "a u8"
    static std::string ConstantTypeText(const ProjectConstant& constant)
    {
        const auto typeName = std::string(projectConstantTypeName(constant));
        if (typeName.starts_with('i') || typeName.starts_with('f'))
        {
            return "an " + typeName;
        }
        else
        {
            return "a " + typeName;
        }
    }

    static std::optional<std::string> CheckModeConstants(const Project& project, const std::string& fileName)
    {
        for (const auto& mode : project.modes)
        {
            const auto modePath = "modes." + mode.name;
            for (const auto& constant : mode.constants)
            {
                const auto constantPath = modePath + ".constants." + constant.name;
                if (const auto* projectConstant = FindConstant(project.constants, constant.name))
                {
                    if (constant.value.index() != projectConstant->value.index())
                        return QuotedFieldName(constantPath) + " in " + fileName + " has to be " + ConstantTypeText(*projectConstant) + " like " + QuotedFieldName("constants." + constant.name);

                    continue;
                }

                for (const auto& otherMode : project.modes)
                {
                    const auto otherModePath = "modes." + otherMode.name;
                    const auto* otherConstant = FindConstant(otherMode.constants, constant.name);
                    if (otherConstant == nullptr)
                        return QuotedFieldName(otherModePath) + " in " + fileName + " has no constant \"" + constant.name + "\", which " + QuotedFieldName(modePath) + " declares and \"constants\" does not";

                    if (otherConstant->value.index() != constant.value.index())
                        return QuotedFieldName(constantPath) + " and " + QuotedFieldName(otherModePath + ".constants." + constant.name) + " in " + fileName + " have different types";
                }
            }
        }

        return std::nullopt;
    }

    ProjectResult loadProject(const std::filesystem::path& projectFilePath)
    {
        const auto fileName = projectFilePath.filename().string();
        const auto json = File::readText(projectFilePath);
        if (!json.has_value())
            return Failure("Could not read " + projectFilePath.string());

        const auto document = nlohmann::json::parse(json.value(), nullptr, false);
        if (document.is_discarded())
            return Failure(fileName + " is not valid JSON, " + ParseErrorMessage(json.value()));

        if (!document.is_object())
            return Failure(fileName + " has to contain an object");

        for (const auto& [key, value] : document.items())
        {
            if (key != "name" && key != "type" && key != "version" && key != "folders" && key != "dependencies" && key != "modes" && key != "constants")
                return Failure("\"" + key + "\" in " + fileName + " is not supported");
        }

        const auto name = document.find("name");
        if (name == document.end())
            return Failure(fileName + " has no \"name\"");

        if (!name->is_string())
            return Failure("\"name\" in " + fileName + " has to be a string");

        const auto& nameText = name->get_ref<const std::string&>();
        if (const auto problem = checkProjectName(nameText))
            return Failure("\"name\" in " + fileName + " has to be a valid file name, " + problem.value());

        const auto type = document.find("type");
        if (type == document.end())
            return Failure(fileName + " has no \"type\"");

        if (!type->is_string())
            return Failure("\"type\" in " + fileName + " has to be a string");

        const auto& typeText = type->get_ref<const std::string&>();
        if (typeText != "exe")
            return Failure("\"type\" in " + fileName + " is \"" + typeText + "\" but only \"exe\" is supported");

        const auto version = document.find("version");
        if (version == document.end())
            return Failure(fileName + " has no \"version\"");

        if (!version->is_string())
            return Failure("\"version\" in " + fileName + " has to be a string");

        const auto& versionText = version->get_ref<const std::string&>();

        ProjectFolders folders{};
        if (const auto problem = ReadFolders(document, fileName, folders))
            return Failure(problem.value());

        const auto rootDirectory = projectFilePath.parent_path();
        std::vector<ProjectDependency> dependencies{};
        if (const auto problem = ReadDependencies(document, fileName, folders.libraries, rootDirectory, dependencies))
            return Failure(problem.value());

        Project project{ nameText, rootDirectory, ProjectType::Executable, versionText, folders, std::move(dependencies) };
        const auto constantsField = document.find("constants");
        if (constantsField != document.end())
        {
            if (const auto problem = ReadConstants(*constantsField, "constants", fileName, project.constants))
                return Failure(problem.value());
        }

        if (const auto problem = ReadModes(document, fileName, folders, project.modes))
            return Failure(problem.value());

        if (const auto problem = CheckModeConstants(project, fileName))
            return Failure(problem.value());

        return { std::move(project), {} };
    }

    ProjectResult findProject(
        const std::filesystem::path& workingDirectory,
        const std::optional<std::filesystem::path>& path)
    {
        auto projectPath = workingDirectory;
        if (path.has_value())
            projectPath = workingDirectory / path.value();

        if (std::filesystem::is_directory(projectPath))
        {
            const auto projectFilePath = projectPath / "caracal.json";
            if (!std::filesystem::exists(projectFilePath))
                return Failure("No caracal.json in " + projectPath.string());

            return loadProject(projectFilePath);
        }

        if (!std::filesystem::exists(projectPath))
            return Failure(projectPath.string() + " does not exist");

        if (projectPath.extension() != ".json")
            return Failure(projectPath.string() + " is neither a folder nor a .json file");

        return loadProject(projectPath);
    }

    std::optional<std::filesystem::path> findProjectDirectoryForFile(const std::filesystem::path& filePath)
    {
        std::optional<std::filesystem::path> project{};
        auto folder = filePath.parent_path();
        while (true)
        {
            if (IsProjectDirectory(folder))
            {
                if (!project.has_value())
                    project = folder;
                else if (IsFolderInside(project.value().lexically_relative(folder), LibrariesFolder(folder)))
                    project = folder;
            }

            const auto parentFolder = folder.parent_path();
            if (parentFolder == folder)
                break;

            folder = parentFolder;
        }

        return project;
    }
}
