// Copyright 2026 Jens A. Koch.
// SPDX-License-Identifier: MIT
// This file is part of jakoch/pinghq.

#include "core/os/Process.h"

#ifdef _WIN32
    #include <windows.h>
#else
    #include <spawn.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <iterator>
#include <string>
#include <vector>

#include "core/os/WaitShims.h"

namespace
{

#ifdef _WIN32

    // Quotes one argument for the MSVCRT command-line parser: wrap in double
    // quotes when needed, double the backslashes before a quote and before the
    // closing quote.
    std::string quote_windows_argument(std::string const & argument)
    {
        if (!argument.empty() && argument.find_first_of(" \t\"") == std::string::npos) {
            return argument;
        }
        std::string quoted      = "\"";
        std::size_t backslashes = 0;
        for (char const ch : argument) {
            if (ch == '\\') {
                ++backslashes;
                continue;
            }
            if (ch == '"') {
                quoted.append(backslashes * 2 + 1, '\\');
                quoted.push_back('"');
                backslashes = 0;
                continue;
            }
            quoted.append(backslashes, '\\');
            backslashes = 0;
            quoted.push_back(ch);
        }
        quoted.append(backslashes * 2, '\\');
        quoted.push_back('"');
        return quoted;
    }

#endif

} // namespace

ProcessResult run_process(std::vector<std::string> const & argv)
{
    if (argv.empty()) {
        return {};
    }
#ifdef _WIN32
    std::string command_line;
    for (auto const & argument : argv) {
        if (!command_line.empty()) {
            command_line.push_back(' ');
        }
        command_line += quote_windows_argument(argument);
    }

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    // CreateProcessA needs a writable command line buffer.
    std::vector<char> mutable_command_line(command_line.begin(), command_line.end());
    mutable_command_line.push_back('\0');
    if (CreateProcessA(
            nullptr, mutable_command_line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) ==
        0) {
        return {};
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {.started = true, .exit_code = static_cast<int>(exit_code)};
#else
    // posix_spawn needs a mutable argv; keep owned copies alive for the call.
    std::vector<std::string> owned_arguments = argv;
    std::vector<char*> arguments;
    arguments.reserve(owned_arguments.size() + 1);
    std::ranges::transform(owned_arguments, std::back_inserter(arguments), [](auto& argument) {
        return argument.data();
    });
    arguments.push_back(nullptr);

    pid_t pid    = 0;
    int const rc = posix_spawnp(&pid, arguments.front(), nullptr, nullptr, arguments.data(), environ);
    if (rc != 0) {
        return {};
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return {};
        }
    }
    return {.started = true, .exit_code = pinghq_wait_exit_code(status)};
#endif
}

ProcessResult run_shell(std::string const & command)
{
#ifdef _WIN32
    return run_process({"cmd.exe", "/d", "/s", "/c", command});
#else
    return run_process({"/bin/sh", "-c", command});
#endif
}
