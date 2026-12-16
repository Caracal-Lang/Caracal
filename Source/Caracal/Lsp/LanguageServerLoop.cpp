#include <Caracal/Lsp/LanguageServerLoop.h>
#include <Caracal/Lsp/LspMessage.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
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

    static void SendOutput(LanguageServer& server, const WriteFunction& write, const LogFunction& log)
    {
        for (const auto& message : server.takeMessagesToSend())
        {
            write(formatLspMessage(message));
        }

        for (const auto& line : server.takeLogLines())
        {
            log(line);
        }
    }

    static std::string TakeReceivedBytes(ReadQueue& queue)
    {
        std::lock_guard lock(queue.mutex);
        return std::exchange(queue.bytes, {});
    }

    static std::optional<int> HandleMessages(
        LspMessageReader& reader,
        LanguageServer& server,
        const ClockFunction& clock,
        const WriteFunction& write,
        const LogFunction& log)
    {
        while (true)
        {
            const auto result = reader.next();
            if (result.status == LspReadStatus::NeedMoreBytes)
                return std::nullopt;

            if (result.status == LspReadStatus::Error)
                return 1;

            server.handleMessage(result.content, clock());
            SendOutput(server, write, log);
            const auto exitCode = server.exitCode();
            if (exitCode.has_value())
                return exitCode;
        }
    }

    static std::optional<int> RunCheck(
        ReadQueue& queue,
        LspMessageReader& reader,
        LanguageServer& server,
        const ClockFunction& clock,
        const WriteFunction& write,
        const LogFunction& log)
    {
        server.runCheck();
        reader.append(TakeReceivedBytes(queue));
        const auto exitCode = HandleMessages(reader, server, clock, write, log);
        if (exitCode.has_value())
            return exitCode;

        server.publishCheckResult();
        SendOutput(server, write, log);
        return std::nullopt;
    }

    int runLanguageServer(
        ReadFunction read,
        const WriteFunction& write,
        const LogFunction& log,
        const ClockFunction& clock,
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
                const auto hasInput = [&queue] { return !queue->bytes.empty() || queue->ended; };
                const auto nextCheckTime = server.nextCheckTime();
                if (nextCheckTime.has_value())
                {
                    const auto waitTime = std::max(nextCheckTime.value() - clock(), std::chrono::milliseconds(0));
                    queue->changed.wait_for(lock, waitTime, hasInput);
                }
                else
                {
                    queue->changed.wait(lock, hasInput);
                }

                bytes = std::exchange(queue->bytes, {});
                ended = queue->ended;
            }

            reader.append(bytes);
            auto exitCode = HandleMessages(reader, server, clock, write, log);
            if (exitCode.has_value())
                return exitCode.value();

            if (server.isCheckDue(clock()))
            {
                exitCode = RunCheck(*queue, reader, server, clock, write, log);
                if (exitCode.has_value())
                    return exitCode.value();
            }

            if (ended)
                return 1;
        }
    }
}
