#pragma once

#include <chrono>
#include <cstddef>
#include <string_view>

std::chrono::year_month_day today();

// text mode changes the line ends of stdin and stdout
// then Content-Length does not match the bytes
void setStandardStreamsToBinary();
size_t readStandardInput(char* buffer, size_t size);
void writeStandardOutput(std::string_view bytes);
void writeStandardErrorLine(std::string_view line);
int processId();
