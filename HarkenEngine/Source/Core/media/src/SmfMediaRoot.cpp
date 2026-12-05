#include "harken/media/SmfMediaRoot.h"
#include "harken/core/Utf8Path.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/SmfPlayback.h"
#include "harken/ObjectId.h"
#include <algorithm>

namespace harken {
namespace {
VnResult Components(VnObjectId id, std::string_view language, std::filesystem::path& directory,
                    std::filesystem::path& file) {
    if (IsNull(id)) return VN_INVALID_ARG;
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
    file = ObjectIdString(id) + ".smf";
    return VN_OK;
}
}

std::shared_ptr<SmfMediaRoot> SmfMediaRoot::FromSnapshot(Snapshot files, StreamLocators locators) {
    auto root = std::shared_ptr<SmfMediaRoot>(new SmfMediaRoot({}));
    root->streamLocators_ = std::move(locators);
    root->snapshot_ = std::make_unique<const Snapshot>(std::move(files));
    return root;
}

std::shared_ptr<SmfMediaRoot> SmfMediaRoot::FromResolver(Resolve resolve) {
    auto root = std::shared_ptr<SmfMediaRoot>(new SmfMediaRoot({}));
    root->resolve_ = std::move(resolve);
    return root;
}

VnResult SmfMediaRoot::Create(const char* directory, std::shared_ptr<SmfMediaRoot>& out) {
    std::filesystem::path path;
    if (!TryMakeUtf8Path(directory, &path) || !path.is_absolute()) return VN_INVALID_ARG;
    std::error_code ec;
    path = std::filesystem::weakly_canonical(path, ec);
    if (ec) return VN_INVALID_ARG;
    out = std::shared_ptr<SmfMediaRoot>(new SmfMediaRoot(std::move(path)));
    return VN_OK;
}

VnResult SmfMediaRoot::Open(VnObjectId id, std::string_view language,
                            std::shared_ptr<const StreamByteSource>& out) const {
    std::filesystem::path dir, file;
    const auto result = Components(id, language, dir, file);
    if (result != VN_OK) return result;
    if (resolve_) return resolve_(id, std::string(language).c_str(), &out);
    if (snapshot_) {
        const auto found = snapshot_->find({id, std::string(language)});
        if (found == snapshot_->end()) return VN_CONTENT_NOT_LOADED;
        if (const auto* failure = std::get_if<VnResult>(&found->second)) return *failure;
        out = std::get<std::shared_ptr<const StreamByteSource>>(found->second);
        return VN_OK;
    }
    auto opened = OpenContainedMediaSource(root_, dir, file);
    if (!opened) return VN_CONTENT_NOT_LOADED;
    out = std::move(opened);
    return VN_OK;
}

VnResult SmfMediaRoot::Locate(VnObjectId id, std::string_view language,
                              std::shared_ptr<const PackMediaRange>& out) {
    std::filesystem::path dir, file;
    const auto result = Components(id, language, dir, file);
    if (result != VN_OK) return result;
    const auto relative = dir / file;
    std::error_code ec;
    if (snapshot_) {
        const auto stream = streamLocators_.find({id, std::string(language)});
        if (stream != streamLocators_.end()) {
            if (const auto* failure = std::get_if<VnResult>(&stream->second)) return *failure;
            out = std::get<std::shared_ptr<const PackMediaRange>>(stream->second);
            return out ? VN_OK : VN_CONTENT_NOT_LOADED;
        }
        if (!snapshot_->contains({id, std::string(language)})) return VN_CONTENT_NOT_LOADED;
    } else if (resolve_) {
        const auto status = resolve_(id, std::string(language).c_str(), nullptr);
        if (status != VN_OK) return status;
    } else if ((!dir.empty() && !std::filesystem::is_directory(std::filesystem::symlink_status(root_ / dir, ec))) ||
               !std::filesystem::is_regular_file(std::filesystem::symlink_status(root_ / relative, ec)) || ec) {
        return VN_CONTENT_NOT_LOADED;
    }
    std::lock_guard lock(mutex_);
    if (++sweep_ == 256) {
        std::erase_if(locators_, [](const auto& row) { return row.second.expired(); });
        sweep_ = 0;
    }
    auto& weak = locators_[relative];
    if (auto existing = weak.lock()) { out = std::move(existing); return VN_OK; }
    auto locator = std::make_shared<PackMediaRange>();
    locator->external = std::make_shared<SmfExternalLocator>(shared_from_this(), id, language);
    weak = locator;
    out = std::move(locator);
    return VN_OK;
}
std::uint64_t SmfExternalLocator::Observe(const std::shared_ptr<Observer>& observer, std::uint64_t candidate) const {
    std::lock_guard lock(mutex_);
    if (observer_.lock() != observer) {
        observer_ = observer;
        traceToken_ = candidate;
    }
    return traceToken_;
}

VnResult SmfExternalLocator::Acquire(VorbisCodec* codec, std::size_t budget,
                                     std::shared_ptr<const PackMediaRange>& out) const try {
    std::lock_guard lock(mutex_);
    std::shared_ptr<const StreamByteSource> source;
    auto result = root_ ? root_->Open(id_, language_, source) : replayOpen_(source);
    const auto observer = observer_.lock();
    if (observer) observer->onOpen(traceToken_, result, source);
    if (result != VN_OK) return result;
    SmfMedia media;
    result = OpenSmfMedia(source, 0, source->ByteCount(), budget, media);
    if (result == VN_OK) result = PrepareSmfRange(codec, media, budget, out);
    if (result != VN_OK && observer) observer->onPrepareFailure(traceToken_, result);
    return result;
} catch (const std::bad_alloc&) {
    return VN_PACK_RESIDENT_CAPACITY;
} catch (const std::filesystem::filesystem_error&) {
    return VN_CONTENT_NOT_LOADED;
}
}
