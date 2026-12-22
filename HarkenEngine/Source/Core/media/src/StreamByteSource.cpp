#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif
#include "harken/media/StreamByteSource.h"
#include "harken/core/Utf8Path.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
static_assert(sizeof(off_t) >= 8, "Stream sources require 64-bit file offsets");
#endif

namespace harken {

StreamReadStatus ReadStreamBytes(const StreamByteSource& source,
    std::uint64_t offset, void* destination, std::size_t bytes,
    StreamReadCancellation cancellation) {
    const auto length = source.ByteCount();
    if (offset > length || bytes > length - offset || (bytes != 0 && !destination))
        return StreamReadStatus::IoError;
    auto* output = static_cast<std::uint8_t*>(destination);
    while (bytes != 0) {
        if (cancellation.IsCancelled()) return StreamReadStatus::Cancelled;
        const auto result = source.ReadAt(offset, output, bytes, cancellation);
        if (result.status != StreamReadStatus::Ok) return result.status;
        if (result.bytes == 0 || result.bytes > bytes) return StreamReadStatus::IoError;
        offset += result.bytes;
        output += result.bytes;
        bytes -= result.bytes;
    }
    return cancellation.IsCancelled() ? StreamReadStatus::Cancelled : StreamReadStatus::Ok;
}

namespace {
#ifdef _WIN32
struct ReadEvent {
    HANDLE handle = nullptr;
    ~ReadEvent() { if (handle != nullptr) CloseHandle(handle); }
};
#endif
class FileSource final : public StreamByteSource {
public:
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~FileSource() override { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
#else
    int handle = -1;
    ~FileSource() override { if (handle != -1) close(handle); }
#endif
    std::uint64_t length = 0;
    std::uint64_t ByteCount() const noexcept override { return length; }
    StreamReadResult ReadAt(std::uint64_t offset, void* destination,
        std::size_t bytes, StreamReadCancellation cancellation) const override {
        if (offset > length || bytes > length - offset) return {};
        if (cancellation.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
        if (bytes == 0) return {StreamReadStatus::Ok, 0};
#ifdef _WIN32
        // Each executing thread has only one synchronous operation at a time.
        // Its event is reusable only because completion is drained below.
        thread_local ReadEvent event;
        if (event.handle == nullptr) event.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (event.handle == nullptr) return {};
        OVERLAPPED operation{};
        operation.Offset = static_cast<DWORD>(offset);
        operation.OffsetHigh = static_cast<DWORD>(offset >> 32u);
        operation.hEvent = event.handle;
        DWORD read = 0;
        const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes, MAXDWORD));
        BOOL ok = ReadFile(handle, destination, count, &read, &operation);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            while (WaitForSingleObject(operation.hEvent, 2) == WAIT_TIMEOUT) {
                if (cancellation.IsCancelled()) {
                    CancelIoEx(handle, &operation);
                    break;
                }
            }
            // Cancellation is a request, not proof the kernel released the buffer.
            ok = GetOverlappedResult(handle, &operation, &read, TRUE);
        }
        if (cancellation.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
        return ok ? StreamReadResult{StreamReadStatus::Ok, read} : StreamReadResult{};
#else
        if (offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) return {};
        const auto count = std::min<std::size_t>(bytes, std::numeric_limits<ssize_t>::max());
        ssize_t read;
        do {
            if (cancellation.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
            read = pread(handle, destination, count, static_cast<off_t>(offset));
        } while (read < 0 && errno == EINTR);
        return read >= 0 ? StreamReadResult{StreamReadStatus::Ok, static_cast<std::size_t>(read)}
                         : StreamReadResult{};
#endif
    }
};
#ifdef _WIN32
class FileReadLease final : public StreamFileReadLease {
public:
    explicit FileReadLease(std::shared_ptr<FileSource> file) : file_(std::move(file)) {}
    bool Begin() noexcept {
        event_.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!event_.handle) return false;
        operation_.hEvent = event_.handle;
        DWORD ignored = 0;
        // Level 2 grants read caching only. A writer can break it without
        // waiting for acknowledgment, including a writer in this process.
        pending_ = !DeviceIoControl(file_->handle, FSCTL_REQUEST_OPLOCK_LEVEL_2,
            nullptr, 0, nullptr, 0, &ignored, &operation_) && GetLastError() == ERROR_IO_PENDING;
        return pending_;
    }
    bool Intact() const noexcept override {
        return pending_ && WaitForSingleObject(event_.handle, 0) == WAIT_TIMEOUT;
    }
    ~FileReadLease() override {
        if (!pending_) return;
        CancelIoEx(file_->handle, &operation_);
        DWORD ignored = 0;
        GetOverlappedResult(file_->handle, &operation_, &ignored, TRUE);
    }
private:
    std::shared_ptr<FileSource> file_;
    ReadEvent event_;
    OVERLAPPED operation_{};
    bool pending_ = false;
};
#endif
}

std::shared_ptr<const StreamByteSource> OpenStreamByteSource(const char* utf8Path) {
    return OpenStreamByteSource(utf8Path, nullptr);
}

std::shared_ptr<const StreamByteSource> OpenStreamByteSource(
    const char* utf8Path, std::unique_ptr<StreamFileReadLease>* lease) {
    if (lease) lease->reset();

    std::filesystem::path path;
    if (!TryMakeUtf8Path(utf8Path, &path)) return {};
    auto source = std::make_shared<FileSource>();
#ifdef _WIN32
    source->handle = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    LARGE_INTEGER length{};
    if (source->handle == INVALID_HANDLE_VALUE || !GetFileSizeEx(source->handle, &length) ||
        length.QuadPart < 0) return {};
    source->length = static_cast<std::uint64_t>(length.QuadPart);
    if (lease) {
        auto guard = std::make_unique<FileReadLease>(source);
        if (guard->Begin()) *lease = std::move(guard);
    }
#else
    source->handle = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat facts{};
    if (source->handle == -1 || fstat(source->handle, &facts) != 0 || facts.st_size < 0) return {};
    source->length = static_cast<std::uint64_t>(facts.st_size);
#endif
    return source;
}

std::shared_ptr<const StreamByteSource> OpenContainedMediaSource(const std::filesystem::path& root,
    const std::filesystem::path& language, const std::filesystem::path& filename) {
    if (!root.is_absolute() || filename.empty() || filename != filename.filename() ||
        language != language.filename() || language == "." || language == ".." ||
        filename == "." || filename == "..") return {};
    auto source = std::make_shared<FileSource>();
#ifdef _WIN32
    const auto expected = (root / language / filename).lexically_normal();
    source->handle = CreateFileW(expected.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, nullptr);
    if (source->handle == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(source->handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        GetFileType(source->handle) != FILE_TYPE_DISK) return {};
    const auto needed = GetFinalPathNameByHandleW(source->handle, nullptr, 0, FILE_NAME_NORMALIZED);
    if (!needed) return {};
    std::wstring actual(needed, L'\0');
    const auto written = GetFinalPathNameByHandleW(source->handle, actual.data(), needed, FILE_NAME_NORMALIZED);
    if (!written || written >= needed) return {};
    actual.resize(written);
    if (actual.starts_with(LR"(\\?\UNC\)")) actual = LR"(\\)" + actual.substr(8);
    else if (actual.starts_with(LR"(\\?\)")) actual.erase(0, 4);
    auto wanted = expected.native();
    std::replace(wanted.begin(), wanted.end(), L'/', L'\\');
    if (wanted.starts_with(LR"(\\?\UNC\)")) wanted = LR"(\\)" + wanted.substr(8);
    else if (wanted.starts_with(LR"(\\?\)")) wanted.erase(0, 4);
    if (actual != wanted) {
        if (CompareStringOrdinal(actual.c_str(), -1, wanted.c_str(), -1, TRUE) != CSTR_EQUAL) return {};
        const std::filesystem::path actualFile(actual);
        auto actualRoot = actualFile.parent_path();
        if (!language.empty()) actualRoot = actualRoot.parent_path();
        if (actualRoot / language / filename != actualFile) return {};
        // A registered root can acquire its on-disk casing after registration.
        // Accept that spelling only for the same directory, without redirection.
        for (auto path = root; path.has_relative_path(); path = path.parent_path()) {
            const auto attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        }
        std::error_code error;
        if (!std::filesystem::equivalent(root, actualRoot, error)) return {};
    }
    source->length = (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
#else
    struct Directory {
        int fd;
        ~Directory() { if (fd != -1) close(fd); }
    };
    Directory parent{open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (parent.fd == -1) return {};
    Directory sub{language.empty() ? -1 : openat(parent.fd, language.c_str(),
        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (!language.empty() && sub.fd == -1) return {};
    source->handle = openat(sub.fd != -1 ? sub.fd : parent.fd, filename.c_str(),
        O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat info{};
    if (source->handle == -1 || fstat(source->handle, &info) || !S_ISREG(info.st_mode) || info.st_size < 0) return {};
    source->length = static_cast<std::uint64_t>(info.st_size);
#endif
    return source;
}

} // namespace harken
