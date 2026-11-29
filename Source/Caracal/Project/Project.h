#pragma once

#include <Caracal/API.h>
#include <Caracal/Compilation/OptimizationLevel.h>
#include <Caracal/Defines.h>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <string_view>
#include <vector>

namespace Caracal
{
    inline constexpr std::string_view DebuggerDirectoryName = "Debugger";
    inline constexpr std::string_view LldbFormattersFileName = "caracal_lldb.py";
    inline constexpr std::string_view NatvisFileName = "Caracal.natvis";

    enum class ProjectType
    {
        Executable,
    };

    struct CARACAL_API ProjectFolders
    {
        std::filesystem::path libraries{ "Libraries" };
        std::filesystem::path temp{ "Temp" };
        std::filesystem::path output{ "Output" };
    };

    struct CARACAL_API ProjectDependency
    {
        std::filesystem::path path;
        bool isPrelude = false;
    };

    struct CARACAL_API ProjectConstant
    {
        std::string name;
        std::variant<bool, i8, i16, i32, i64, u8, u16, u32, u64, f32, f64, std::string> value;
    };

    struct CARACAL_API ProjectMode
    {
        std::string name;
        OptimizationLevel optimizationLevel = OptimizationLevel::None;
        std::string outputFolder;
        bool debugInfo = false;
        bool isDefault = false;
        bool test = false;
        std::vector<ProjectConstant> constants;
    };

    struct CARACAL_API Project
    {
        std::string name;
        std::filesystem::path rootDirectory;
        ProjectType type = ProjectType::Executable;
        std::string version;
        ProjectFolders folders;
        std::vector<ProjectDependency> dependencies;
        std::vector<ProjectMode> modes;
        std::vector<ProjectConstant> constants;
    };

    struct CARACAL_API ProjectResult
    {
        std::optional<Project> project;
        std::string error;
    };
}
