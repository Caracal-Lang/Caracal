#include <Caracal/Lsp/LanguageServerLoop.h>
#include <Caracal/Lsp/LspMessage.h>

#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace Caracal
{
    struct ReadQueue
    {
        std::mutex mutex;
        std::condition_variable changed;
        std::string bytes;
        bool ended = false;
    };

    static void ReadUntilEnd(const ReadFunction& read, const std::shared_ptr<ReadQueue>& queue)
    {
        std::array<char, 65536> buffer{};
        while (true)
        {
            const auto count = read(buffer.data(), buffer.size());
            std::lock_guard lock(queue->mutex);
            if (count == 0)
            {
                queue->ended = true;
                queue->changed.notify_one();
                return;
            }

            queue->bytes.append(buffer.data(), count);
            queue->changed.notify_one();
        }
    }

    int runLanguageServer(
        ReadFunction read,
        const WriteFunction& write,
        const LogFunction& log,
        CheckFunction checkFunction)
    {
        auto queue = std::make_shared<ReadQueue>();
        std::thread(ReadUntilEnd, std::move(read), queue).detach();

        LanguageServer server(std::move(checkFunction));
        LspMessageReader reader;
        while (true)
        {
            std::string bytes;
            bool ended = false;
            {
                std::unique_lock lock(queue->mutex);
                queue->changed.wait(lock, [&queue] { return !queue->bytes.empty() || queue->ended; });
                bytes = std::exchange(queue->bytes, {});
                ended = queue->ended;
            }

            reader.append(bytes);
            while (true)
            {
                const auto result = reader.next();
                if (result.status == LspReadStatus::NeedMoreBytes)
                    break;

                if (result.status == LspReadStatus::Error)
                    return 1;

                server.handleMessage(result.content);
                if (server.isCheckDue())
                {
                    server.runCheck();
                }

                for (const auto& message : server.takeMessagesToSend())
                {
                    write(formatLspMessage(message));
                }

                for (const auto& line : server.takeLogLines())
                {
                    log(line);
                }

                const auto exitCode = server.exitCode();
                if (exitCode.has_value())
                    return exitCode.value();
            }

            if (ended)
                return 1;
        }
    }
}
