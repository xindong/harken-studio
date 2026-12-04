#ifndef UNICODE
#define UNICODE
#endif

#include <windows.h>

#include <cwchar>
#include <string>
#include <thread>
#include <vector>

namespace {

std::wstring quoteArgument(const std::wstring& value)
{
    if (!value.empty() && value.find_first_of(L" \t\n\v\"") == std::wstring::npos)
        return value;

    std::wstring quoted = L"\"";
    for (auto it = value.begin();; ++it) {
        size_t backslashes = 0;
        while (it != value.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == value.end()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(*it);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

size_t completeUtf8PrefixLength(const std::string& bytes)
{
    if (bytes.empty())
        return 0;
    const size_t size = bytes.size();
    const size_t limit = size < 4 ? size : 4;
    for (size_t back = 1; back <= limit; ++back) {
        const unsigned char byte = static_cast<unsigned char>(bytes[size - back]);
        if ((byte & 0x80u) == 0u)
            return size;
        if ((byte & 0xC0u) == 0xC0u) {
            size_t expected = 1;
            if ((byte & 0xE0u) == 0xC0u)
                expected = 2;
            else if ((byte & 0xF0u) == 0xE0u)
                expected = 3;
            else if ((byte & 0xF8u) == 0xF0u)
                expected = 4;
            return back < expected ? size - back : size;
        }
    }
    return size;
}

void writeOutputBytes(HANDLE destination, bool isConsole, const char* data, size_t size)
{
    if (!destination || destination == INVALID_HANDLE_VALUE || size == 0)
        return;

    if (isConsole) {
        const int wideLength = MultiByteToWideChar(
            CP_UTF8, 0, data, static_cast<int>(size), nullptr, 0);
        if (wideLength > 0) {
            std::wstring wide(static_cast<size_t>(wideLength), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(size),
                                wide.data(), wideLength);
            DWORD written = 0;
            WriteConsoleW(destination, wide.data(),
                          static_cast<DWORD>(wide.size()), &written, nullptr);
            return;
        }
    }

    size_t offset = 0;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>(
            size - offset > 65536 ? 65536 : size - offset);
        DWORD written = 0;
        if (!WriteFile(destination, data + offset, chunk, &written, nullptr) ||
            written == 0)
            break;
        offset += written;
    }
}

void pumpPipe(HANDLE source, HANDLE destination)
{
    DWORD consoleMode = 0;
    const bool isConsole = destination && destination != INVALID_HANDLE_VALUE &&
                           GetConsoleMode(destination, &consoleMode) != 0;

    std::string pending;
    char buffer[4096];
    DWORD bytesRead = 0;
    while (ReadFile(source, buffer, sizeof(buffer), &bytesRead, nullptr) &&
           bytesRead > 0) {
        if (!isConsole) {
            writeOutputBytes(destination, false, buffer, bytesRead);
            continue;
        }
        pending.append(buffer, bytesRead);
        const size_t ready = completeUtf8PrefixLength(pending);
        if (ready > 0) {
            writeOutputBytes(destination, true, pending.data(), ready);
            pending.erase(0, ready);
        }
    }
    if (!pending.empty())
        writeOutputBytes(destination, isConsole, pending.data(), pending.size());
}

}

int wmain(int argc, wchar_t* argv[])
{
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size())
        return static_cast<int>(GetLastError());
    executable.resize(length);
    const auto separator = executable.find_last_of(L"\\/");
    if (separator == std::wstring::npos)
        return ERROR_BAD_PATHNAME;
    executable.resize(separator + 1);
    executable += L"HarkenHub.exe";

#ifdef HARKEN_HUB_TEST_OVERRIDES
    std::wstring overrideTarget(32768, L'\0');
    const DWORD overrideLen = GetEnvironmentVariableW(
        L"HARKEN_HUB_CLI_TARGET", overrideTarget.data(),
        static_cast<DWORD>(overrideTarget.size()));
    if (overrideLen > 0 && overrideLen < overrideTarget.size()) {
        overrideTarget.resize(overrideLen);
        executable = overrideTarget;
    }
#endif

    std::wstring commandLine = quoteArgument(executable);
    if (argc < 2 || std::wcscmp(argv[1], L"--cli") != 0)
        commandLine += L" --cli";
    for (int i = 1; i < argc; ++i) {
        commandLine.push_back(L' ');
        commandLine += quoteArgument(argv[i]);
    }

    SECURITY_ATTRIBUTES inheritAttributes{};
    inheritAttributes.nLength = sizeof(inheritAttributes);
    inheritAttributes.bInheritHandle = TRUE;

    HANDLE stdoutRead = nullptr;
    HANDLE stdoutWrite = nullptr;
    HANDLE stderrRead = nullptr;
    HANDLE stderrWrite = nullptr;
    if (!CreatePipe(&stdoutRead, &stdoutWrite, &inheritAttributes, 0))
        return static_cast<int>(GetLastError());
    if (!CreatePipe(&stderrRead, &stderrWrite, &inheritAttributes, 0)) {
        CloseHandle(stdoutRead);
        CloseHandle(stdoutWrite);
        return static_cast<int>(GetLastError());
    }
    SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderrRead, HANDLE_FLAG_INHERIT, 0);

    SIZE_T attributeListSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeListSize);
    std::vector<unsigned char> attributeStorage(attributeListSize);
    auto* attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
        attributeStorage.data());
    if (!InitializeProcThreadAttributeList(attributeList, 1, 0,
                                           &attributeListSize)) {
        CloseHandle(stdoutRead);
        CloseHandle(stdoutWrite);
        CloseHandle(stderrRead);
        CloseHandle(stderrWrite);
        return static_cast<int>(GetLastError());
    }

    HANDLE inheritedHandles[2] = {stdoutWrite, stderrWrite};
    if (!UpdateProcThreadAttribute(attributeList, 0,
                                   PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inheritedHandles, sizeof(inheritedHandles),
                                   nullptr, nullptr)) {
        DeleteProcThreadAttributeList(attributeList);
        CloseHandle(stdoutRead);
        CloseHandle(stdoutWrite);
        CloseHandle(stderrRead);
        CloseHandle(stderrWrite);
        return static_cast<int>(GetLastError());
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdInput = nullptr;
    startup.StartupInfo.hStdOutput = stdoutWrite;
    startup.StartupInfo.hStdError = stderrWrite;
    startup.lpAttributeList = attributeList;

    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(
        executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
        &startup.StartupInfo, &process);
    const DWORD launchError = started ? 0 : GetLastError();

    DeleteProcThreadAttributeList(attributeList);
    CloseHandle(stdoutWrite);
    CloseHandle(stderrWrite);

    if (!started) {
        CloseHandle(stdoutRead);
        CloseHandle(stderrRead);
        const std::string failure =
            "{\n  \"error\": {\n    \"code\": \"LaunchFailed\",\n"
            "    \"message\": \"Could not start HarkenHub.exe (winerror " +
            std::to_string(launchError) + ")\"\n  },\n  \"ok\": false,\n"
            "  \"schemaVersion\": 1\n}\n";
        const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        writeOutputBytes(out, out && GetConsoleMode(out, &mode) != 0,
                         failure.data(), failure.size());
        return 3;
    }

    std::thread stderrThread(pumpPipe, stderrRead, GetStdHandle(STD_ERROR_HANDLE));
    pumpPipe(stdoutRead, GetStdHandle(STD_OUTPUT_HANDLE));
    stderrThread.join();

    CloseHandle(stdoutRead);
    CloseHandle(stderrRead);

    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exitCode);
}
