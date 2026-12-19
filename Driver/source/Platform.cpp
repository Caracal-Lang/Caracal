#include "Platform.h"

#include <cstdio>
#include <ctime>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

std::chrono::year_month_day today()
{
    const auto now = std::time(nullptr);
    std::tm localTime{};
#ifdef _WIN32
    localtime_s(&localTime, &now);
#else
    localtime_r(&now, &localTime);
#endif
    return std::chrono::year(localTime.tm_year + 1900) / (localTime.tm_mon + 1) / localTime.tm_mday;
}

void setStandardStreamsToBinary()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

size_t readStandardInput(char* buffer, size_t size)
{
#ifdef _WIN32
    const auto count = _read(_fileno(stdin), buffer, static_cast<unsigned int>(size));
#else
    const auto count = read(STDIN_FILENO, buffer, size);
#endif
    if (count <= 0)
        return 0;

    return static_cast<size_t>(count);
}

void writeStandardOutput(std::string_view bytes)
{
    std::fwrite(bytes.data(), 1, bytes.size(), stdout);
    std::fflush(stdout);
}

void writeStandardErrorLine(std::string_view line)
{
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

int processId()
{
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}
