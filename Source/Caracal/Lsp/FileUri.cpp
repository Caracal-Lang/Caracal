#include <Caracal/Lsp/FileUri.h>

namespace Caracal
{
    static constexpr std::string_view FileScheme = "file://";
    static constexpr std::string_view HexDigits = "0123456789ABCDEF";

    // https://datatracker.ietf.org/doc/html/rfc3986#section-2.3
    // unreserved = ALPHA / DIGIT / "-" / "." / "_" / "~"
    static bool IsUnreserved(char character)
    {
        return (character >= 'A' && character <= 'Z')
            || (character >= 'a' && character <= 'z')
            || (character >= '0' && character <= '9')
            || character == '-' || character == '.' || character == '_' || character == '~';
    }

    static bool StartsWithDriveLetter(std::string_view path)
    {
        if (path.size() < 2 || path[1] != ':')
            return false;

        const auto letter = path[0];
        return (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z');
    }

    static int HexDigitValue(char character)
    {
        if (character >= '0' && character <= '9')
            return character - '0';

        if (character >= 'A' && character <= 'F')
            return character - 'A' + 10;

        if (character >= 'a' && character <= 'f')
            return character - 'a' + 10;

        return -1;
    }

    static std::optional<std::string> PercentDecoded(std::string_view text)
    {
        std::string decoded;
        for (size_t index = 0; index < text.size(); index++)
        {
            if (text[index] != '%')
            {
                decoded += text[index];
                continue;
            }

            if (index + 2 >= text.size())
                return std::nullopt;

            const auto high = HexDigitValue(text[index + 1]);
            const auto low = HexDigitValue(text[index + 2]);
            if (high < 0 || low < 0)
                return std::nullopt;

            decoded += static_cast<char>(high * 16 + low);
            index += 2;
        }

        return decoded;
    }

    std::string fileUriFromPath(const std::filesystem::path& path)
    {
        const auto utf8Path = path.generic_u8string();
        auto text = std::string(utf8Path.begin(), utf8Path.end());
        if (StartsWithDriveLetter(text))
        {
            if (text[0] >= 'A' && text[0] <= 'Z')
            {
                text[0] = static_cast<char>(text[0] - 'A' + 'a');
            }

            text.insert(0, "/");
        }

        auto uri = std::string(FileScheme);
        for (const auto character : text)
        {
            if (IsUnreserved(character) || character == '/')
            {
                uri += character;
                continue;
            }

            const auto byte = static_cast<unsigned char>(character);
            uri += '%';
            uri += HexDigits[byte / 16];
            uri += HexDigits[byte % 16];
        }

        return uri;
    }

    // URI with host like file://server/share returns no path
    std::optional<std::filesystem::path> pathFromFileUri(std::string_view uri)
    {
        if (!uri.starts_with(FileScheme))
            return std::nullopt;

        const auto encodedPath = uri.substr(FileScheme.size());
        if (!encodedPath.starts_with('/'))
            return std::nullopt;

        auto decoded = PercentDecoded(encodedPath);
        if (!decoded.has_value())
            return std::nullopt;

        auto& text = decoded.value();
        if (StartsWithDriveLetter(std::string_view(text).substr(1)))
        {
            text.erase(0, 1);
        }

        return std::filesystem::path(std::u8string(text.begin(), text.end()));
    }
}
