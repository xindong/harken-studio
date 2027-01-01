#ifndef HARKEN_MEDIA_VORBIS_DECODER_H
#define HARKEN_MEDIA_VORBIS_DECODER_H
#include "harken/media/VorbisMedia.h"
#include "harken/media/StreamByteSource.h"
#include "harken/core/MediaCodec.h"
#include "harken/core/PcmView.h"
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>

struct HvTables;
struct HvSetup;
struct HvState;
struct HvWorkspace;

namespace harken {
class VorbisResident;
class VorbisCodec;
enum class VorbisPrepareResult { Ok, Invalid, Unsupported, OutOfMemory };

VorbisPrepareResult InspectResidentVorbis(const VorbisMedia& media, std::size_t budget) noexcept;

class VorbisSettings {
public:
    ~VorbisSettings();
    VorbisSettings(const VorbisSettings&) = delete;
    VorbisSettings& operator=(const VorbisSettings&) = delete;
    unsigned Channels() const noexcept;
    unsigned LongBlock() const noexcept;
    std::size_t Bytes() const noexcept;
    std::size_t StateBytes() const noexcept;
    long PacketBlock(const std::uint8_t* packet, std::size_t bytes) const noexcept;
    bool ValidateResident(const VorbisMedia& media) const noexcept;
private:
    friend class VorbisStreamMedia;
    friend class VorbisSettingsCache;
    friend class VorbisStatePool;
    VorbisSettings() = default;
    std::shared_ptr<HvTables> tables_;
    HvSetup* setup_ = nullptr;
    std::vector<std::uint8_t> headers_;
};

// Logic-thread cache. Weak entries do not keep unused media alive. Identity
// includes identification and setup bytes; hashes only accelerate lookup.
class VorbisSettingsCache {
public:
    explicit VorbisSettingsCache(bool compactCodebooks = false) noexcept : compactCodebooks_(compactCodebooks) {}
    class CodebookScope {
    public:
        CodebookScope(VorbisSettingsCache& cache, bool compact) noexcept
            : cache_(cache), previous_(cache.compactCodebooks_) { cache_.compactCodebooks_ = compact; }
        ~CodebookScope() { cache_.compactCodebooks_ = previous_; }
        CodebookScope(const CodebookScope&) = delete;
        CodebookScope& operator=(const CodebookScope&) = delete;
    private:
        VorbisSettingsCache& cache_;
        bool previous_;
    };
    bool PrefersCompact() const noexcept { return compactCodebooks_; }
    std::uint64_t WideRequests() const noexcept { return wideRequests_; }
    bool Initialize(std::size_t tableBudget);
    std::shared_ptr<const VorbisSettings> Prepare(const VorbisMedia& media,
        std::size_t resourceBudget, VorbisPrepareResult& result);
    std::size_t TableBytes() const noexcept;
private:
    std::shared_ptr<HvTables> tables_;
    std::unordered_multimap<std::uint64_t, std::weak_ptr<const VorbisSettings>> settings_;
    bool compactCodebooks_;
    std::uint64_t wideRequests_ = 0;
};

class VorbisWorkspace {
public:
    bool Initialize();
    std::size_t Bytes() const noexcept { return count_ * sizeof(std::max_align_t); }
    std::size_t HighWater() const noexcept;
private:
    friend class VorbisStatePool;
    friend class VorbisCodec;
#if HARKEN_ENGINE_DEV
    std::uint64_t decodeTicks_ = 0;
#endif
    std::unique_ptr<std::max_align_t[]> storage_;
    std::size_t count_ = 0;
    HvWorkspace* workspace_ = nullptr;
};

// State ownership moves from logic preparation to one render voice. Render
// retirement only publishes a flag; logic reclaims settings and cached memory.
class VorbisStatePool {
public:
    struct State : MediaDecoder {
        bool Read(std::uint64_t frame, std::uint32_t frames,
                  std::uint32_t renderThread, PCMView& output) noexcept override;
        StreamDecodeResult ReadStream(StreamRing&, std::uint32_t, std::uint32_t, PCMView&) noexcept override;
        // Private prepared stream only. Preserve decoded PCM for the first
        // real render without borrowing a live mixer workspace.
        StreamDecodeResult PrimeStream(StreamRing&, VorbisWorkspace&, std::uint32_t& frames) noexcept;
        void Restart() noexcept;
        bool Decode(VorbisWorkspace& workspace, const std::uint8_t* packet, std::size_t bytes,
                    const float* (&pcm)[8], unsigned& frames, std::uint64_t generation = 0) noexcept;
        void Retire() noexcept override;
    private:
        friend class VorbisStatePool;
        friend class VorbisResident;
        friend class VorbisStreamMedia;
        StreamDecodeResult ReadPacket(StreamRing&, std::uint32_t, VorbisWorkspace&, PCMView&) noexcept;
        VorbisStatePool* pool = nullptr;
        VorbisCodec* codec = nullptr;
        const VorbisResident* resident = nullptr;
        std::uint64_t packetOffset = 0;
        std::uint64_t nextFrame = UINT64_MAX;
        std::uint32_t discard = 0, decodedFrames = 0, decodedOffset = 0;
        const float* planes[8]{};
        State* next = nullptr;
        State* nextFree = nullptr;
        std::unique_ptr<std::max_align_t[]> storage;
        std::shared_ptr<const VorbisSettings> settings;
        HvState* decoder = nullptr;
        std::size_t backingBytes = 0;
        unsigned key = 0;
        bool available = false;
        std::atomic<bool> retired{false};
    };
    VorbisStatePool() noexcept = default;
    ~VorbisStatePool();
    VorbisStatePool(const VorbisStatePool&) = delete;
    VorbisStatePool& operator=(const VorbisStatePool&) = delete;
    State* Acquire(std::shared_ptr<const VorbisSettings> settings);
    void Collect() noexcept;
    std::size_t Bytes() const noexcept { return bytes_; }
    std::size_t ActiveBytes() const noexcept { return activeBytes_.load(std::memory_order_relaxed); }
#if HARKEN_ENGINE_DEV
    std::uint32_t ActiveCount() const noexcept;
#endif
    std::size_t HighWater() const noexcept { return highWater_; }
    static std::size_t RequiredBytes(const VorbisSettings& settings) noexcept;
private:
    void TrimFree() noexcept;
    State* all_ = nullptr;
    // Legal channel counts and power-of-two blocks determine the key domain.
    std::array<State*, 64> free_{};
    std::size_t bytes_ = 0;
    std::atomic<std::size_t> activeBytes_{0};
    std::size_t highWater_ = 0;
    std::atomic<bool> retirementsPending_{false};
};

// Engine lifetime owns tables, reusable state and one workspace for
// each render thread. Resources own only compressed bytes and shared setup.
class VorbisCodec {
public:
    explicit VorbisCodec(unsigned renderWorkers, bool compactCodebooks = false);
#if HARKEN_ENGINE_DEV
    std::uint64_t TakeDecodeTicks() noexcept;
#endif
    bool PrepareWorkspaces();
    std::uint64_t nextGeneration = 1;
    VorbisSettingsCache settings;
    VorbisStatePool states;
    std::vector<std::unique_ptr<VorbisWorkspace>> workspaces;
};

struct RuntimeMedia;
class VorbisStreamMedia {
public:
    static std::shared_ptr<VorbisStreamMedia> PrepareRuntimeMedia(VorbisCodec& codec, const RuntimeMedia& runtimeMedia,
        std::size_t budget, VorbisPrepareResult& result);
    static std::shared_ptr<VorbisStreamMedia> Prepare(VorbisCodec& codec, const StreamByteSource& source,
        std::uint64_t offset, std::uint64_t bytes, std::uint64_t checksum, std::size_t budget, VorbisPrepareResult& result,
        std::uint64_t* artifactHash = nullptr);
    // Source I/O uses its own cache; only the logic thread prepares the render owner's workspaces.
    static std::shared_ptr<VorbisStreamMedia> PrepareWithSettings(VorbisCodec& owner, VorbisSettingsCache& cache,
        const StreamByteSource& source, std::uint64_t offset, std::uint64_t bytes, std::uint64_t checksum,
        std::size_t budget, VorbisPrepareResult& result, StreamReadCancellation cancellation,
        std::uint64_t* artifactHash = nullptr, const RuntimeMedia* runtimeMedia = nullptr);
    const VorbisMedia& Media() const noexcept { return media_; }
    const VorbisSettings& Settings() const noexcept { return *settings_; }
    MediaDecoder* Acquire() const noexcept;
    std::size_t MetadataBytes() const noexcept;
    std::uint64_t prefixBytes = 0;
    static constexpr std::size_t kMeasuredSegments = 7;
    std::size_t maxSegmentBytes = 0;
    std::uint32_t maxPacketBytes = 0;
    // A non-final segment needs the next packet's length and mode byte for its last overlap.
    std::size_t RuntimeMediaLookaheadBytes(std::uint32_t index) const noexcept {
        return std::size_t(index) + 1 < media_.seek.size() ? sizeof(std::uint32_t) + 1 : 0;
    }
    bool ValidateRuntimeMediaSegment(std::uint32_t index, const std::uint8_t* bytes, std::size_t count) const;
    std::size_t MaxWindowRecordBytes() const noexcept { return maxWindowRecordBytes_; }
private:
    VorbisCodec* codec_ = nullptr;
    VorbisMedia media_;
    std::shared_ptr<const VorbisSettings> settings_;
    std::size_t maxWindowRecordBytes_ = 0;
};

// Detached Pack staging only enters the codec owner's lock for shared state.
// Keep the decode mode and retry evidence local to this attempt.
struct VorbisPackPreparation {
    std::recursive_mutex& control;
    bool compact;
    bool wideRequested = false;
};

class VorbisResident final : public EncodedMedia {
public:
    static std::shared_ptr<VorbisResident> Prepare(VorbisCodec& codec,
        std::vector<std::uint8_t> bytes, std::size_t budget, VorbisPrepareResult& result, bool packFormat = false,
        const std::uint64_t* verifiedChecksum = nullptr, VorbisPackPreparation* preparation = nullptr);
    const VorbisSettings& Settings() const noexcept { return *settings_; }
    std::size_t TryWidenUnpublished(std::size_t budget) noexcept;
    MediaDecoder* Acquire() const noexcept override;
    std::size_t ResidentBytes() const noexcept override;
    std::span<const std::uint8_t> ContentBytes() const noexcept override { return bytes_; }
    PCMView View() const noexcept;
private:
    friend struct VorbisStatePool::State;
    std::uint64_t generation_ = 0;
    VorbisCodec* codec_ = nullptr;
    std::vector<std::uint8_t> bytes_;
    VorbisMedia media_;
    std::shared_ptr<const VorbisSettings> settings_;
};

}
#endif
