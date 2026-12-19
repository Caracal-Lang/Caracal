#include <CaraTest.h>
#include <Caracal/Lsp/FileUri.h>

#include <filesystem>
#include <string>

namespace
{
    static std::string Utf8Path(const std::filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return std::string(text.begin(), text.end());
    }

    static void FileUriHasTheFormOfVSCode()
    {
        const auto path = std::filesystem::path(u8"C:/Users/a b/\u00E4.cara");
        CaraTest::areEqual("file:///c%3A/Users/a%20b/%C3%A4.cara", Caracal::fileUriFromPath(path));
    }

    static void FileUriOfALinuxPathHasNoDriveLetter()
    {
        const auto path = std::filesystem::path(u8"/home/a b/\u00E4.cara");
        CaraTest::areEqual("file:///home/a%20b/%C3%A4.cara", Caracal::fileUriFromPath(path));
    }

    static void FileUriOfALinuxPathIsDecodedToThePath()
    {
        const auto path = Caracal::pathFromFileUri("file:///home/a%20b/%C3%A4.cara");
        CaraTest::isTrue(path.has_value());
        CaraTest::areEqual("/home/a b/\xC3\xA4.cara", Utf8Path(path.value()));
    }

    static void FileUriOfVSCodeIsDecodedToThePath()
    {
        const auto path = Caracal::pathFromFileUri("file:///c%3A/Users/a%20b/%C3%A4.cara");
        CaraTest::isTrue(path.has_value());
        CaraTest::areEqual("c:/Users/a b/\xC3\xA4.cara", Utf8Path(path.value()));
    }

    static void UriOfANewUnsavedFileHasNoPath()
    {
        CaraTest::isFalse(Caracal::pathFromFileUri("untitled:Untitled-1").has_value());
    }
}

static auto tests =
{
    CaraTest::addTest("FileUriHasTheFormOfVSCode", FileUriHasTheFormOfVSCode),
    CaraTest::addTest("FileUriOfVSCodeIsDecodedToThePath", FileUriOfVSCodeIsDecodedToThePath),
    CaraTest::addTest("FileUriOfALinuxPathHasNoDriveLetter", FileUriOfALinuxPathHasNoDriveLetter),
    CaraTest::addTest("FileUriOfALinuxPathIsDecodedToThePath", FileUriOfALinuxPathIsDecodedToThePath),
    CaraTest::addTest("UriOfANewUnsavedFileHasNoPath", UriOfANewUnsavedFileHasNoPath),
};
