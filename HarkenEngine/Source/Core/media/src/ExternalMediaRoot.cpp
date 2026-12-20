#include "harken/media/ExternalMediaRoot.h"
#include "harken/core/Utf8Path.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/ObjectId.h"
#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#endif

namespace harken {
namespace {
VnResult LanguageDirectory(std::string_view language, std::filesystem::path& directory) {
    if (!language.empty()) {
        if (language.back() == '.' || language.back() == ' ' ||
            language.find_first_of("<>:\"/\\|?*") != language.npos ||
            std::any_of(language.begin(), language.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
            !TryMakeUtf8Path(std::string(language).c_str(), &directory) ||
            directory != directory.filename()) return VN_BAD_PACK;
        std::string stem(language.substr(0, language.find('.')));
        for (char& c : stem) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
            (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
             stem[3] >= '1' && stem[3] <= '9')) return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult ScanMediaDirectory(const std::filesystem::path& path, const VnObjectId* only,
                            ExternalMediaRoot::DirectoryIndex::mapped_type& files) {
    std::filesystem::path stem;
    if (only) stem = ObjectIdString(*only);
#ifdef _WIN32
    if (only) {
        const auto pattern = path / (stem.wstring() + L"*");
        WIN32_FIND_DATAW entry{};
        struct Search {
            HANDLE handle;
            ~Search() { if (handle != INVALID_HANDLE_VALUE) FindClose(handle); }
        } search{FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr, 0)};
        if (search.handle == INVALID_HANDLE_VALUE) return VN_CONTENT_NOT_LOADED;
        do {
            const std::filesystem::path name(entry.cFileName);
            if ((entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
                || name.stem() != stem) continue;
            files.emplace(*only, name);
        } while (FindNextFileW(search.handle, &entry));
        return GetLastError() == ERROR_NO_MORE_FILES ? VN_OK : VN_CONTENT_NOT_LOADED;
    }
#endif
    std::error_code error;
    for (std::filesystem::directory_iterator it(path, error), end; it != end && !error; it.increment(error)) {
        const auto name = it->path().filename();
        const auto candidateStem = name.stem();
        if (candidateStem.native().size() != 36 || (only && candidateStem != stem)) continue;
        const auto text = Utf8PathString(candidateStem);
        VnObjectId candidate{};
        if (!ParseObjectId(text, &candidate) || ObjectIdString(candidate) != text) continue;
        std::error_code statusError;
        if (!std::filesystem::is_regular_file(it->symlink_status(statusError))) continue;
        files.emplace(candidate, name);
    }
    return error ? VN_CONTENT_NOT_LOADED : VN_OK;
}
}

std::shared_ptr<ExternalMediaRoot> ExternalMediaRoot::FromSnapshot(Snapshot files, StreamLocators locators) {
    auto root = std::shared_ptr<ExternalMediaRoot>(new ExternalMediaRoot({}));
    root->streamLocators_ = std::move(locators);
    root->snapshot_ = std::make_unique<const Snapshot>(std::move(files));
    return root;
}

std::shared_ptr<ExternalMediaRoot> ExternalMediaRoot::FromResolver(Resolve resolve) {
    auto root = std::shared_ptr<ExternalMediaRoot>(new ExternalMediaRoot({}));
    root->resolve_ = std::move(resolve);
    return root;
}

VnResult ExternalMediaRoot::Create(const char* directory, std::shared_ptr<ExternalMediaRoot>& out) {
    std::filesystem::path path;
    if (!TryMakeUtf8Path(directory, &path) || !path.is_absolute()) return VN_INVALID_ARG;
    std::error_code ec;
    path = std::filesystem::weakly_canonical(path, ec);
    if (ec) return VN_INVALID_ARG;
    out = std::shared_ptr<ExternalMediaRoot>(new ExternalMediaRoot(std::move(path)));
    return VN_OK;
}

VnResult ExternalMediaRoot::ResolveFile(VnObjectId id, std::string_view language, DirectoryIndex* batch,
                                   std::shared_ptr<const StreamByteSource>* out) const {
    std::filesystem::path directory;
    const auto valid = LanguageDirectory(language, directory);
    if (valid != VN_OK) return valid;
    const auto path = directory.empty() ? root_ : root_ / directory;
    std::error_code error;
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(path, error))) return VN_CONTENT_NOT_LOADED;
    DirectoryIndex local;
    auto& index = batch ? *batch : local;
    auto [entry, added] = index.try_emplace(path);
    if (added) {
        const auto result = ScanMediaDirectory(path, batch ? nullptr : &id, entry->second);
        if (result != VN_OK) {
            index.erase(entry);
            return result;
        }
    }
    auto [it, end] = entry->second.equal_range(id);
    if (it == end) return VN_CONTENT_NOT_LOADED;
    if (std::next(it) == end) {
        if (!out) return VN_OK;
        auto source = OpenContainedMediaSource(root_, directory, it->second);
        if (!source) return VN_CONTENT_NOT_LOADED;
        *out = std::move(source);
        return VN_OK;
    }
    std::shared_ptr<const StreamByteSource> selected;
    for (; it != end; ++it) {
        auto source = OpenContainedMediaSource(root_, directory, it->second);
        if (!source) return VN_BAD_PACK;
        char signature[sizeof(HkRuntimeMediaHeader::magic)];
        if (source->ByteCount() < sizeof(signature)) continue;
        if (ReadStreamBytes(*source, 0, signature, sizeof(signature), {}) != StreamReadStatus::Ok) return VN_BAD_PACK;
        if (std::memcmp(signature, HK_RUNTIME_MEDIA_MAGIC, sizeof(signature)) != 0) continue;
        if (selected) return VN_BAD_PACK;
        selected = std::move(source);
    }
    if (!selected) return VN_BAD_PACK;
    if (out) *out = std::move(selected);
    return VN_OK;
}

VnResult ExternalMediaRoot::Open(VnObjectId id, std::string_view language,
                            std::shared_ptr<const StreamByteSource>& out, DirectoryIndex* batch) const {
    if (IsNull(id)) return VN_INVALID_ARG;
    if (resolve_) return resolve_(id, std::string(language).c_str(), &out);
    if (snapshot_) {
        const auto found = snapshot_->find({id, std::string(language)});
        if (found == snapshot_->end()) return VN_CONTENT_NOT_LOADED;
        if (const auto* failure = std::get_if<VnResult>(&found->second)) return *failure;
        out = std::get<std::shared_ptr<const StreamByteSource>>(found->second);
        return VN_OK;
    }
    return ResolveFile(id, language, batch, &out);
}

VnResult ExternalMediaRoot::Locate(VnObjectId id, std::string_view language,
                              std::shared_ptr<const PackMediaRange>& out, DirectoryIndex* batch) {
    if (IsNull(id)) return VN_INVALID_ARG;
    const Snapshot::key_type key{id, std::string(language)};
    if (snapshot_) {
        const auto stream = streamLocators_.find(key);
        if (stream != streamLocators_.end()) {
            if (const auto* failure = std::get_if<VnResult>(&stream->second)) return *failure;
            out = std::get<std::shared_ptr<const PackMediaRange>>(stream->second);
            return out ? VN_OK : VN_CONTENT_NOT_LOADED;
        }
        if (!snapshot_->contains(key)) return VN_CONTENT_NOT_LOADED;
    } else if (resolve_) {
        const auto status = resolve_(id, key.second.c_str(), nullptr);
        if (status != VN_OK) return status;
    } else {
        const auto status = ResolveFile(id, language, batch, nullptr);
        if (status != VN_OK) return status;
    }
    std::lock_guard lock(mutex_);
    if (++sweep_ == 256) {
        std::erase_if(locators_, [](const auto& row) { return row.second.expired(); });
        sweep_ = 0;
    }
    auto& weak = locators_[key];
    if (auto existing = weak.lock()) { out = std::move(existing); return VN_OK; }
    auto locator = std::make_shared<PackMediaRange>();
    locator->external = std::make_shared<ExternalMediaLocator>(shared_from_this(), id, language);
    weak = locator;
    out = std::move(locator);
    return VN_OK;
}
std::uint64_t ExternalMediaLocator::Observe(const std::shared_ptr<Observer>& observer, std::uint64_t candidate) const {
    std::lock_guard lock(mutex_);
    if (observer_.lock() != observer) {
        observer_ = observer;
        traceToken_ = candidate;
    }
    return traceToken_;
}

std::shared_ptr<ExternalMediaLocator::Observer> ExternalMediaLocator::BeginBackgroundObservation() const {
    std::lock_guard lock(mutex_);
    const auto current = observer_.lock();
    return current && current->beginBackground ? current->beginBackground(traceToken_) : nullptr;
}

VnResult ExternalMediaLocator::Acquire(VorbisCodec* codec, std::size_t budget,
                                      std::shared_ptr<const PackMediaRange>& out,
                                      StreamReadCancellation cancellation, std::shared_ptr<Observer> observer) const try {
    const bool background = cancellation.requested != nullptr;
    std::uint64_t token = 0;
    if (!background) {
        std::lock_guard lock(mutex_);
        observer = observer_.lock();
        token = traceToken_;
    }
    if (cancellation.IsCancelled()) return VN_CONTENT_NOT_LOADED;
    std::shared_ptr<const StreamByteSource> source;
    auto result = root_ ? root_->Open(id_, language_, source) : replayOpen_(source);
    if (observer) observer->onOpen(token, result, source);
    if (result != VN_OK) return result;
    if (cancellation.IsCancelled()) return VN_CONTENT_NOT_LOADED;
    RuntimeMedia media;
    result = OpenRuntimeMedia(source, 0, source->ByteCount(), budget, media, cancellation);
    if (result == VN_OK) result = PrepareRuntimeMediaRange(codec, media, budget, out, background);
    if (result != VN_OK && observer) observer->onPrepareFailure(token, result);
    return result;
} catch (const std::bad_alloc&) {
    return VN_PACK_RESIDENT_CAPACITY;
} catch (const std::filesystem::filesystem_error&) {
    return VN_CONTENT_NOT_LOADED;
}
}
