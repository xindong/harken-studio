#ifndef HARKEN_TEST_MEMGUARD_CONTROL_H
#define HARKEN_TEST_MEMGUARD_CONTROL_H

#include <cstdlib>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <csignal>
#include <crtdbg.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace harkentest {

// Only constructed in a death-test child. Prepare realloc's input outside
// the tagged region so an alloc hit cannot satisfy the realloc control.
struct MemguardControl {
#if defined(_MSC_VER) && defined(_DEBUG)
    static constexpr int kViolationExit = 0x4847;
    static constexpr char kAllocReport[] =
        "harken memguard: heap allocation of 137 bytes on an audio-tagged thread status=hit event=crt_alloc\n";
    static constexpr char kReallocReport[] =
        "harken memguard: heap allocation of 137 bytes on an audio-tagged thread status=hit event=crt_realloc\n";
#endif

    explicit MemguardControl(bool resize) : input(resize ? std::malloc(31) : nullptr) {
#if defined(_MSC_VER) && defined(_DEBUG)
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        // ReportViolation raises SIGABRT after writing the report and stack.
        // The CRT heap lock is still held. Normal ExitProcess can wait for
        // a starting thread that needs that lock. Exit only this test child.
        if (std::signal(SIGABRT, [](int) noexcept {
                ::TerminateProcess(::GetCurrentProcess(), kViolationExit);
            }) == SIG_ERR) {
            ::TerminateProcess(::GetCurrentProcess(), EXIT_FAILURE);
        }
#endif
    }

    void Fire() const noexcept {
        void* volatile result = input ? std::realloc(input, 137) : std::malloc(137);
        std::free(result);
    }

    void* input;
};

} // namespace harkentest

#endif
