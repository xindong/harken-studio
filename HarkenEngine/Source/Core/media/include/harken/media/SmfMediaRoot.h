#pragma once

#include "harken/Harken.h"
#include "harken/ObjectId.h"
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <variant>

namespace harken {
class StreamByteSource;
struct PackMediaRange;
class VorbisCodec;

class SmfMediaRoot : public std::enable_shared_from_this<SmfMediaRoot> {
public:
    virtual ~SmfMediaRoot() = default;
    template<class T>
    using SnapshotEntry = std::variant<std::shared_ptr<const T>, VnResult>;
    using Snapshot = std::map<std::pair<VnObjectId, std::string>, SnapshotEntry<StreamByteSource>>;
    using StreamLocators = std::map<Snapshot::key_type, SnapshotEntry<PackMediaRange>>;
    static std::shared_ptr<SmfMediaRoot> FromSnapshot(Snapshot files, StreamLocators locators = {});
    using Resolve = std::function<VnResult(VnObjectId, const char*, std::shared_ptr<const StreamByteSource>*)>;
    static std::shared_ptr<SmfMediaRoot> FromResolver(Resolve resolve);
    static VnResult Create(const char* mediaDirectory, std::shared_ptr<SmfMediaRoot>& out);
    const std::filesystem::path& Directory() const noexcept { return root_; }
    virtual VnResult Open(VnObjectId id, std::string_view language, std::shared_ptr<const StreamByteSource>& out) const;
    virtual VnResult Locate(VnObjectId id, std::string_view language, std::shared_ptr<const PackMediaRange>& out);
protected:
    explicit SmfMediaRoot(std::filesystem::path root) : root_(std::move(root)) {}
private:
    std::filesystem::path root_;
    std::unique_ptr<const Snapshot> snapshot_;
    StreamLocators streamLocators_;
    Resolve resolve_;
    std::mutex mutex_;
    std::map<std::filesystem::path, std::weak_ptr<const PackMediaRange>> locators_;
    unsigned sweep_ = 0;
};

// Pack activation owns this locator. Only playback preparations and active
// voices keep the resolved file and its checked metadata alive.
class SmfExternalLocator {
public:
    SmfExternalLocator(std::shared_ptr<const SmfMediaRoot> root, VnObjectId id, std::string_view language)
        : root_(std::move(root)), id_(id), language_(language) {}
    struct Observer {
        std::function<void(std::uint64_t, VnResult, std::shared_ptr<const StreamByteSource>&)> onOpen;
        std::function<void(std::uint64_t, VnResult)> onPrepareFailure;
    };
    using ReplayOpen = std::function<VnResult(std::shared_ptr<const StreamByteSource>&)>;
    explicit SmfExternalLocator(ReplayOpen replayOpen) : replayOpen_(std::move(replayOpen)) {}
    std::uint64_t Observe(const std::shared_ptr<Observer>& observer, std::uint64_t candidate) const;
    VnResult Acquire(VorbisCodec* codec, std::size_t budget, std::shared_ptr<const PackMediaRange>& out) const;
private:
    std::shared_ptr<const SmfMediaRoot> root_;
    VnObjectId id_{};
    ReplayOpen replayOpen_;
    mutable std::weak_ptr<Observer> observer_;
    mutable std::uint64_t traceToken_ = 0;
    std::string language_;
    mutable std::mutex mutex_;
};
}
