#include <Caracal/CodeGen/NatvisWriter.h>

#include <Caracal/CodeGen/DebugTypeName.h>

#include <string_view>

namespace Caracal
{
    static std::string XmlEscaped(std::string_view text)
    {
        std::string result;
        result.reserve(text.size());
        for (const char character : text)
        {
            switch (character)
            {
                case '&': { result += "&amp;"; break; }
                case '<': { result += "&lt;"; break; }
                case '>': { result += "&gt;"; break; }
                case '"': { result += "&quot;"; break; }
                default: { result += character; break; }
            }
        }

        return result;
    }

    static std::string FieldValue(const Module& module, const TypeDeclaration::Field& field)
    {
        if (field.type == module.wellKnown().i8 || field.type == module.wellKnown().u8)
        {
            // without the cast cppvsdbg shows 2 '\x2' for 2
            return "{(int)" + field.name + "}";
        }

        return "{" + field.name + "}";
    }

    // Point {{x={x} y={y}}}
    static std::string DisplayString(const Module& module, const TypeDeclaration& typeDeclaration)
    {
        std::string result = XmlEscaped(typeDeclaration.name()) + " {{";
        for (size_t index = 0; index < typeDeclaration.fields().size(); ++index)
        {
            const auto& field = typeDeclaration.fields()[index];
            if (index > 0)
            {
                result += " ";
            }

            result += field.name + "=" + FieldValue(module, field);
        }

        return result + "}}";
    }

    std::string WriteStructNatvis(const Module& module)
    {
        std::string entries;
        for (const auto& typeDeclaration : module.types())
        {
            if (typeDeclaration.type() == module.wellKnown().string)
            {
                continue;
            }

            auto debugName = DebugTypeName(module, typeDeclaration.type());
            if (debugName.empty())
            {
                debugName = typeDeclaration.name();
            }

            entries += "  <Type Name=\"" + XmlEscaped(debugName) + "\">\n";
            entries += "    <DisplayString>" + DisplayString(module, typeDeclaration) +"</DisplayString>\n";
            entries += "  </Type>\n";
        }

        if (entries.empty())
        {
            return {};
        }

        return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<AutoVisualizer xmlns=\"http://schemas.microsoft.com/vstudio/debugger/natvis/2010\">\n"
            + entries
            + "</AutoVisualizer>\n";
    }
}
