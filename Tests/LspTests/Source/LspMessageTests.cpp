#include <CaraTest.h>
#include <Caracal/Lsp/LspMessage.h>

#include <string>

namespace
{
    static std::string ResultText(const Caracal::LspReadResult& result)
    {
        switch (result.status)
        {
            case Caracal::LspReadStatus::Message:
            {
                return "Message " + result.content;
            }
            case Caracal::LspReadStatus::NeedMoreBytes:
            {
                return "NeedMoreBytes";
            }
            case Caracal::LspReadStatus::Error:
            {
                return "Error " + result.error;
            }
        }

        return "?";
    }

    static void MessageSplitAcrossTwoReadsIsReadWhole()
    {
        Caracal::LspMessageReader reader;
        reader.append("Content-Length: 14\r\n\r\n{\"a\":\"\xC3\xA4");
        CaraTest::areEqual("NeedMoreBytes", ResultText(reader.next()));

        reader.append("\xC3\xB6\xC3\xBC\"}");
        CaraTest::areEqual("Message {\"a\":\"\xC3\xA4\xC3\xB6\xC3\xBC\"}", ResultText(reader.next()));
        CaraTest::areEqual("NeedMoreBytes", ResultText(reader.next()));
    }

    static void TwoMessagesInOneReadAreTwoMessages()
    {
        Caracal::LspMessageReader reader;
        reader.append("Content-Length: 2\r\n\r\n{}Content-Length: 7\r\n\r\n{\"a\":1}");
        CaraTest::areEqual("Message {}", ResultText(reader.next()));
        CaraTest::areEqual("Message {\"a\":1}", ResultText(reader.next()));
        CaraTest::areEqual("NeedMoreBytes", ResultText(reader.next()));
    }

    static void HeaderWithoutContentLengthIsAnError()
    {
        Caracal::LspMessageReader reader;
        reader.append("Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n{}");
        CaraTest::areEqual("Error The LSP message header has no Content-Length", ResultText(reader.next()));
        CaraTest::areEqual("Error The LSP message header has no Content-Length", ResultText(reader.next()));
    }

    static void ContentLengthThatIsNotANumberIsAnError()
    {
        Caracal::LspMessageReader reader;
        reader.append("Content-Length: 2a\r\n\r\n{}");
        CaraTest::areEqual(
            "Error The Content-Length \"2a\" of the LSP message header is not a number",
            ResultText(reader.next()));
    }

    static void WrittenContentLengthCountsBytes()
    {
        CaraTest::areEqual(
            "Content-Length: 6\r\n\r\n\"\xC3\xA4\xC3\xB6\"",
            Caracal::formatLspMessage("\"\xC3\xA4\xC3\xB6\""));
    }
}

static auto tests =
{
    CaraTest::addTest("MessageSplitAcrossTwoReadsIsReadWhole", MessageSplitAcrossTwoReadsIsReadWhole),
    CaraTest::addTest("TwoMessagesInOneReadAreTwoMessages", TwoMessagesInOneReadAreTwoMessages),
    CaraTest::addTest("HeaderWithoutContentLengthIsAnError", HeaderWithoutContentLengthIsAnError),
    CaraTest::addTest("ContentLengthThatIsNotANumberIsAnError", ContentLengthThatIsNotANumberIsAnError),
    CaraTest::addTest("WrittenContentLengthCountsBytes", WrittenContentLengthCountsBytes),
};
