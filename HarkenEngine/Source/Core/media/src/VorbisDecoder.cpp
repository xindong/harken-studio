#include "harken/media/VorbisDecoder.h"
#include "harken/media/RuntimeMedia.h"
#include "harken/core/StreamRing.h"
#include "harken/media/VorbisSetupBatch.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackMediaRange.h"
#include "harken/core/CpuClock.h"
#include "../../../../ThirdParty/vorbis-decoder/decoder.h"
#include <algorithm>
#include <cstring>
#include <new>
#include <utility>

namespace harken {
VorbisCodec::VorbisCodec(unsigned workers, bool compactCodebooks) : settings(compactCodebooks) {
    for (unsigned i = 0; i <= workers; ++i)
        workspaces.push_back(std::make_unique<VorbisWorkspace>());
}

// Both registration paths finish decoder preparation on the logic thread
// before publishing any media that can be used by a render worker.
static bool PrepareCodec(VorbisCodec& codec) {
    return codec.settings.Initialize(256 * 1024) && codec.PrepareWorkspaces();
}
bool VorbisCodec::PrepareWorkspaces() {
    for (auto& workspace : workspaces)
        if (!workspace->Initialize()) return false;
    return true;
}

#if HARKEN_ENGINE_DEV
std::uint64_t VorbisCodec::TakeDecodeTicks() noexcept {
    std::uint64_t ticks = 0;
    for (const auto& workspace : workspaces)
        ticks += std::exchange(workspace->decodeTicks_, 0);
    return ticks;
}

std::uint32_t VorbisStatePool::ActiveCount() const noexcept {
    std::uint32_t count = 0;
    for (auto* state = all_; state; state = state->next)
        if (!state->available && !state->retired.load(std::memory_order_acquire)) ++count;
    return count;
}
#endif

std::shared_ptr<VorbisResident> VorbisResident::Prepare(VorbisCodec& codec,
    std::vector<std::uint8_t> bytes, std::size_t budget, VorbisPrepareResult& result, bool packFormat,
    const std::uint64_t* verifiedChecksum, VorbisPackPreparation* preparation) {
    result = VorbisPrepareResult::OutOfMemory;
    if (sizeof(VorbisResident) > budget || bytes.capacity() > budget - sizeof(VorbisResident)) return {};
    auto source = std::make_shared<VorbisResident>();
    source->bytes_ = std::move(bytes);
    result = VorbisPrepareResult::Invalid;
    try {
        const auto* data = source->bytes_.data();
        const auto size = source->bytes_.size();
        const bool valid = packFormat
            ? ParseResidentVorbis(data, size, source->media_, budget - sizeof(VorbisResident) - source->bytes_.capacity(), verifiedChecksum)
            : ParseVorbisTestMedia(data, size, source->media_);
        if (!valid) return {};
    } catch (const std::bad_alloc&) {
        result = VorbisPrepareResult::OutOfMemory;
        return {};
    }
    const auto overhead = source->ResidentBytes();
    result = VorbisPrepareResult::OutOfMemory;
    if (overhead > budget) return {};
    if (preparation) {
        std::lock_guard lock(preparation->control);
        if (!PrepareCodec(codec)) return {};
        VorbisSettingsCache::CodebookScope mode(codec.settings, preparation->compact);
        preparation->wideRequested |= !preparation->compact;
        source->settings_ = codec.settings.Prepare(source->media_, budget - overhead, result);
    } else {
        if (!PrepareCodec(codec)) return {};
        source->settings_ = codec.settings.Prepare(source->media_, budget - overhead, result);
    }
    if (!source->settings_) return {};
    result = VorbisPrepareResult::Invalid;
    if (!source->settings_->ValidateResident(source->media_)) return {};
    source->codec_ = &codec;
    std::unique_lock<std::recursive_mutex> lock;
    if (preparation) lock = std::unique_lock(preparation->control);
    if (codec.nextGeneration) source->generation_ = codec.nextGeneration++;
    result = VorbisPrepareResult::Ok;
    return source;
}
std::size_t VorbisResident::ResidentBytes() const noexcept {
    return sizeof(*this) + bytes_.capacity() + media_.seek.capacity() * sizeof(VorbisSeekPoint) +
        media_.segmentChecksums.capacity() * sizeof(std::uint64_t) + (settings_ ? settings_->Bytes() : 0);
}
std::size_t VorbisResident::TryWidenUnpublished(std::size_t budget) noexcept {
    if (budget <= settings_->Bytes()) return 0;
    VorbisPrepareResult status;
    auto candidate = codec_->settings.Prepare(media_, budget, status);
    if (!candidate || candidate->Bytes() <= settings_->Bytes()) return 0;
    settings_ = std::move(candidate);
    // The compact setup may still be shared by another resident. Keep its
    // admission and charge the entire replacement against remaining staging.
    return settings_->Bytes();
}
PCMView VorbisResident::View() const noexcept {
    PCMView view;
    view.encoded = this; view.frames = media_.frames; view.channelCount = media_.channels;
    view.sampleRate = media_.sampleRate; view.contentRevision = media_.revision;
    view.loop = {media_.loopStart, media_.loopEnd};
    return view;
}
MediaDecoder* VorbisResident::Acquire() const noexcept {
    auto* state = codec_->states.Acquire(settings_);
    if (state) {
        state->resident = this; state->nextFrame = UINT64_MAX;
        state->decodedFrames = state->decodedOffset = state->discard = 0;
    }
    return state;
}
bool VorbisStatePool::State::Read(std::uint64_t frame, std::uint32_t requested,
    std::uint32_t thread, PCMView& output) noexcept {
    if (!resident || thread >= resident->codec_->workspaces.size() || !requested) return false;
    const auto& media = resident->media_;
    if (frame >= media.frames) return false;
    if (frame != nextFrame) {
        const auto* point = media.Seek(frame);
        if (!point) return false;
        Restart(); decodedFrames = decodedOffset = 0;
        packetOffset = point->PacketOffset();
        const auto skip = frame % media.seekGranularity + point->discardFrames;
        if (skip > UINT32_MAX) return false;
        discard = static_cast<std::uint32_t>(skip);
        if (media.loopEnd && frame == media.loopStart) {
            packetOffset = media.loopStartPacket; discard = media.loopDiscard;
        }
        nextFrame = frame;
    }
    auto& workspace = *resident->codec_->workspaces[thread];
    // One or two reads remain in the current PCM block. Decode the next
    // packet's spectrum now; overlap and playback position advance on demand.
    const auto remaining = decodedFrames - decodedOffset;
    if (decodedOffset != 0 && remaining >= requested && remaining <= 2ull * requested &&
        packetOffset < media.packetBytes && media.frames - frame > remaining &&
        resident->codec_->states.ActiveBytes() == backingBytes + sizeof(State)) {
        const std::uint8_t* nextPacket = nullptr;
        std::uint32_t nextBytes = 0;
        if (media.Packet(packetOffset, nextPacket, nextBytes)) {
#if HARKEN_ENGINE_DEV
            const auto begin = CpuClockTicks();
            if (hv_predecode_next(decoder, workspace.workspace_, nextPacket, nextBytes, resident->generation_, packetOffset))
                workspace.decodeTicks_ += CpuClockTicks() - begin;
#else
            hv_predecode_next(decoder, workspace.workspace_, nextPacket, nextBytes, resident->generation_, packetOffset);
#endif
        }
    }
    while (decodedOffset == decodedFrames) {
        const std::uint8_t* packet = nullptr;
        std::uint32_t bytes = 0;
        if (!media.Packet(packetOffset, packet, bytes) || !Decode(workspace, packet, bytes, planes, decodedFrames, resident->generation_))
            return false;
        packetOffset += std::uint64_t(media.packetPrefixBytes) + bytes;
        decodedOffset = std::min(discard, decodedFrames);
        discard -= decodedOffset;
    }
    const auto count = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        std::min(requested, decodedFrames - decodedOffset), media.frames - frame));
    output = {};
    output.channelCount = media.channels; output.sampleRate = media.sampleRate; output.frames = count;
    for (unsigned ch = 0; ch < media.channels; ++ch) output.channels[ch] = planes[ch] + decodedOffset;
    decodedOffset += count; nextFrame += count;
    return true;
}

namespace {
HvMemory Memory() noexcept {
    return {nullptr, [](void*, std::size_t bytes) -> void* { return ::operator new(bytes, std::nothrow); },
        [](void*, void* p) { ::operator delete(p); }};
}
// This key selects a cache bucket. The complete identification and setup
// headers are compared before a table can be reused.
std::uint64_t SetupBucket(const VorbisMedia& media, bool compact) noexcept {
    auto hash = Fnv1a64(media.ident, media.identBytes);
    const std::uint8_t* data = media.setup;
    std::size_t remaining = media.setupBytes;
    while (remaining >= sizeof(std::uint64_t)) {
        std::uint64_t word;
        std::memcpy(&word, data, sizeof(word));
        hash = (hash ^ word) * UINT64_C(1099511628211);
        data += sizeof(word);
        remaining -= sizeof(word);
    }
    hash = Fnv1a64(data, remaining, hash);
    return (hash << 1) | static_cast<std::uint64_t>(compact);
}
std::size_t AlignCount(std::size_t bytes) noexcept {
    return (bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t);
}
template<class PacketReader>
bool ValidatePositions(const VorbisMedia& media, const HvSetup* setup, PacketReader&& read) {
    if (!media.packetBytes || !media.frames || !media.seekGranularity ||
        media.seek.size() != 1 + (media.frames - 1) / media.seekGranularity ||
        media.channels != hv_setup_channels(setup) || media.blockLong != hv_setup_blocksize(setup)) return false;
    std::uint64_t produced = 0, previousOffset = 0, lastStart = 0;
    long previousBlock = 0;
    std::size_t seek = 0;
    bool loopStart = media.loopEnd == 0, loopEnd = loopStart || media.packetPrefixBytes == 4;
    for (std::uint64_t at = 0; at < media.packetBytes;) {
        const std::uint8_t* packet; std::uint32_t bytes;
        if (!read(at, packet, bytes) || (packet[0] & 1)) return false;
        const auto block = hv_packet_blocksize(setup, packet, bytes);
        if (block <= 0) return false;
        if (previousBlock) {
            lastStart = produced;
            const auto frames = static_cast<std::uint64_t>(previousBlock / 4 + block / 4);
            if (frames > UINT64_MAX - produced) return false;
            produced += frames;
            while (seek < media.seek.size() && static_cast<std::uint64_t>(seek) * media.seekGranularity + media.prerollFrames < produced) {
                const auto rawFrame = static_cast<std::uint64_t>(seek) * media.seekGranularity + media.prerollFrames;
                const auto& point = media.seek[seek++];
                if (rawFrame < lastStart || point.PacketOffset() != previousOffset ||
                    point.discardFrames != rawFrame - lastStart) return false;
            }
            const auto rawLoopStart = media.loopStart + media.prerollFrames;
            if (!loopStart && rawLoopStart >= lastStart && rawLoopStart < produced) {
                if (media.loopStartPacket != previousOffset || media.loopDiscard != rawLoopStart - lastStart)
                    return false;
                loopStart = true;
            }
            if (!loopEnd && media.loopEnd > lastStart && media.loopEnd <= produced) {
                if (media.loopEndPacket != at || media.loopTrim != produced - media.loopEnd) return false;
                loopEnd = true;
            }
        }
        previousOffset = at; previousBlock = block; at += std::uint64_t(bytes) + media.packetPrefixBytes;
    }
    const bool lengthValid = media.packetPrefixBytes == 4
        ? produced == media.prerollFrames + media.frames + media.tailFrames
        : media.frames > lastStart && media.frames <= produced;
    return seek == media.seek.size() && loopStart && loopEnd && lengthValid;
}
bool ValidatePositions(const VorbisMedia& media, const HvSetup* setup) noexcept {
    return ValidatePositions(media, setup, [&](auto at, auto& data, auto& bytes) {
        return media.Packet(at, data, bytes);
    });
}

}
thread_local VorbisSetupBatch* VorbisSetupBatch::current = nullptr;
VorbisSetupBatch::Scope::Scope(VorbisSetupBatch* batch) noexcept : previous_(current) { current = batch; }
VorbisSetupBatch::Scope::~Scope() { current = previous_; }
VorbisSetupBatch::~VorbisSetupBatch() {
    for (auto& entry : entries_) hv_setup_destroy(entry.setup);
}
void VorbisSetupBatch::Prepare(std::span<const std::uint8_t> blob, detail::PackDecodeCharge& retained) {
    if (blob.size() < sizeof(HkPackVorbisHeader)) return;
    const auto ident = LoadLE32(blob.data() + offsetof(HkPackVorbisHeader, identificationBytes));
    const auto setup = LoadLE32(blob.data() + offsetof(HkPackVorbisHeader, setupBytes));
    if (ident != 30 || setup < 7 || setup > 65535 ||
        std::uint64_t(ident) + setup > blob.size() - sizeof(HkPackVorbisHeader)) return;
    const auto headers = blob.subspan(sizeof(HkPackVorbisHeader), ident + setup);
    Entry* reserved = nullptr;
    {
        std::lock_guard lock(mutex_);
        for (auto& entry : entries_) {
            if (entry.headers.empty()) { reserved = &entry; break; }
            if (entry.headers.size() == headers.size() &&
                std::memcmp(entry.headers.data(), headers.data(), headers.size()) == 0) return;
        }
        if (!reserved) return;
        reserved->headers = headers;
    }
    const auto& budget = retained.Budget();
    // Larger setups remain eligible for ordinary admission with the engine budget.
    constexpr std::uint64_t maxSpeculativeBytes = 1024 * 1024;
    const auto available = static_cast<size_t>(std::min(maxSpeculativeBytes, budget->limit - budget->live));
    reserved->setup = hv_setup_prepare_wide(Memory(), available, headers.data(), ident, headers.data() + ident, setup);
    if (reserved->setup) retained.Add(hv_setup_bytes(reserved->setup));
}
HvSetup* VorbisSetupBatch::Take(const VorbisMedia& media, size_t budget, const HvTables* tables) noexcept {
    for (auto& entry : entries_) {
        if (!entry.setup || hv_setup_peak_bytes(entry.setup) > budget ||
            entry.headers.size() != std::size_t(media.identBytes) + media.setupBytes ||
            std::memcmp(entry.headers.data(), media.ident, media.identBytes) ||
            std::memcmp(entry.headers.data() + media.identBytes, media.setup, media.setupBytes)) continue;
        hv_setup_bind_tables(entry.setup, tables);
        return std::exchange(entry.setup, nullptr);
    }
    return nullptr;
}
VorbisPrepareResult InspectResidentVorbis(const VorbisMedia& media, std::size_t budget) noexcept {
    const auto result = hv_inspect_packets(Memory(), budget, media.ident, media.identBytes,
        media.setup, media.setupBytes, [](const HvSetup* layout, const void* context) -> int {
            return ValidatePositions(*static_cast<const VorbisMedia*>(context), layout);
        }, &media);
    if (result == HV_MEMORY) return VorbisPrepareResult::OutOfMemory;
    if (result == HV_UNSUPPORTED) return VorbisPrepareResult::Unsupported;
    return result == HV_OK ? VorbisPrepareResult::Ok : VorbisPrepareResult::Invalid;
}
VorbisSettings::~VorbisSettings() { hv_setup_destroy(setup_); }
unsigned VorbisSettings::Channels() const noexcept { return hv_setup_channels(setup_); }
unsigned VorbisSettings::LongBlock() const noexcept { return hv_setup_blocksize(setup_); }
std::size_t VorbisSettings::Bytes() const noexcept {
    return sizeof(*this) + headers_.capacity() + hv_setup_bytes(setup_);
}
std::size_t VorbisSettings::StateBytes() const noexcept { return hv_state_bytes(setup_); }
bool VorbisSettings::ValidateResident(const VorbisMedia& media) const noexcept {
    return ValidatePositions(media, setup_);
}
bool VorbisSettingsCache::Initialize(std::size_t budget) {
    if (tables_) return true;
    auto* raw = hv_tables_create(Memory(), budget);
    if (!raw) return false;
    try { tables_ = std::shared_ptr<HvTables>(raw, hv_tables_destroy); }
    catch (const std::bad_alloc&) { return false; }
    return true;
}
std::size_t VorbisSettingsCache::TableBytes() const noexcept { return hv_tables_bytes(tables_.get()); }
std::shared_ptr<const VorbisSettings> VorbisSettingsCache::Prepare(const VorbisMedia& media,
    std::size_t budget, VorbisPrepareResult& result) {
    result = VorbisPrepareResult::Invalid;
    if (!tables_ || !media.ident || !media.setup || media.identBytes != 30 || !media.setupBytes) return {};
    for (auto i = settings_.begin(); i != settings_.end();)
        if (i->second.expired()) i = settings_.erase(i); else ++i;
    if (!compactCodebooks_) ++wideRequests_;
    const auto hash = SetupBucket(media, compactCodebooks_);
    const auto found = settings_.equal_range(hash);
    const std::size_t headerBytes = std::size_t(media.identBytes) + media.setupBytes;
    for (auto i = found.first; i != found.second; ++i) {
        auto existing = i->second.lock();
        if (existing && existing->headers_.size() == headerBytes &&
            std::memcmp(existing->headers_.data(), media.ident, media.identBytes) == 0 &&
            std::memcmp(existing->headers_.data() + media.identBytes, media.setup, media.setupBytes) == 0) {
            if (existing->Bytes() > budget) continue;
            result = VorbisPrepareResult::Ok; return existing;
        }
    }
    result = VorbisPrepareResult::OutOfMemory;
    if (budget < sizeof(VorbisSettings) || headerBytes > budget - sizeof(VorbisSettings)) return {};
    try {
        std::shared_ptr<VorbisSettings> settings(new VorbisSettings);
        settings->tables_ = tables_;
        settings->headers_.reserve(headerBytes);
        settings->headers_.insert(settings->headers_.end(), media.ident, media.ident + media.identBytes);
        settings->headers_.insert(settings->headers_.end(), media.setup, media.setup + media.setupBytes);
        HvResult status;
        const auto createSetup = compactCodebooks_ ? hv_setup_create_compact : hv_setup_create;
        const auto remaining = budget - sizeof(VorbisSettings) - headerBytes;
        if (!compactCodebooks_ && VorbisSetupBatch::current)
            settings->setup_ = VorbisSetupBatch::current->Take(media, remaining, tables_.get());
        if (!settings->setup_)
            settings->setup_ = createSetup(Memory(), remaining, tables_.get(),
                media.ident, media.identBytes, media.setup, media.setupBytes, &status);
        if (!settings->setup_) {
            result = status == HV_UNSUPPORTED ? VorbisPrepareResult::Unsupported :
                status == HV_MEMORY ? VorbisPrepareResult::OutOfMemory : VorbisPrepareResult::Invalid;
            return {};
        }
        settings_.emplace(hash, settings);
        result = VorbisPrepareResult::Ok; return settings;
    } catch (const std::bad_alloc&) { return {}; }
}
bool VorbisWorkspace::Initialize() {
    if (workspace_) return true;
    const auto count = AlignCount(hv_workspace_bytes());
    std::unique_ptr<std::max_align_t[]> storage(new (std::nothrow) std::max_align_t[count]);
    if (!storage) return false;
    workspace_ = hv_workspace_init(storage.get(), count * sizeof(std::max_align_t));
    if (!workspace_) return false;
    storage_ = std::move(storage); count_ = count; return true;
}
std::size_t VorbisWorkspace::HighWater() const noexcept { return hv_workspace_high_water(workspace_); }
StreamDecodeResult VorbisStatePool::State::ReadStream(StreamRing& ring,
    std::uint32_t requested, std::uint32_t thread, PCMView& output) noexcept {
    output = {};
    if (!codec || thread >= codec->workspaces.size() || !requested ||
        ring.channelCount != settings->Channels()) return StreamDecodeResult::Invalid;
    return ReadPacket(ring, requested, *codec->workspaces[thread], output);
}
StreamDecodeResult VorbisStatePool::State::PrimeStream(StreamRing& ring,
    VorbisWorkspace& workspace, std::uint32_t& frames) noexcept {
    frames = 0;
    if (ring.packetDecoder != this || !workspace.workspace_ || !codec ||
        ring.channelCount != settings->Channels()) return StreamDecodeResult::Invalid;
    PCMView view{};
    const auto result = ReadPacket(ring, UINT32_MAX, workspace, view);
    if (result == StreamDecodeResult::Ready) {
        // Synthesis PCM belongs to the decoder state. Packet bytes have been
        // consumed, but the consumer has not read any of these frames yet.
        frames = static_cast<std::uint32_t>(view.frames);
        decodedOffset -= frames;
    }
    return result;
}
StreamDecodeResult VorbisStatePool::State::ReadPacket(StreamRing& ring,
    std::uint32_t requested, VorbisWorkspace& workspace, PCMView& output) noexcept {
    // Positive output needs committed frame coverage. Zero-output preroll can
    // consume published bytes alone, allowing a small ring to make progress.
    const auto coverage = ring.ReadAvailable();
    while (decodedOffset == decodedFrames) {
        const auto available = ring.packetWrite.load(std::memory_order_acquire) - ring.packetRead.load(std::memory_order_relaxed);
        if (!available) return coverage ? StreamDecodeResult::Invalid : StreamDecodeResult::Dry;
        if (available < sizeof(StreamPacketHeader)) return StreamDecodeResult::Invalid;
        const auto at = ring.packetRead.load(std::memory_order_relaxed);
        StreamPacketHeader header;
        ring.CopyOut(at, &header, sizeof(header));
        if (!header.packetBytes || header.packetBytes > ring.packetScratch.size() ||
            header.restart > 1 || header.packetBytes > available - sizeof(header))
            return StreamDecodeResult::Invalid;
        if (header.frames > coverage) return StreamDecodeResult::Dry;
        if (header.restart) Restart();
        const auto offset = static_cast<std::size_t>((at + sizeof(header)) % ring.packetStorage.size());
        const auto* packet = ring.packetStorage.data() + offset;
        if (header.packetBytes > ring.packetStorage.size() - offset) {
            ring.CopyOut(at + sizeof(header), ring.packetScratch.data(), header.packetBytes);
            packet = ring.packetScratch.data();
        }
        unsigned decoded = 0;
        if (!Decode(workspace, packet, header.packetBytes, planes, decoded) ||
            header.discardFrames > decoded || header.frames > decoded - header.discardFrames)
            return StreamDecodeResult::Invalid;
        decodedOffset = header.discardFrames;
        decodedFrames = decodedOffset + header.frames;
        ring.packetRead.store(at + sizeof(header) + header.packetBytes, std::memory_order_release);
    }
    if (!coverage) return StreamDecodeResult::Dry;
    const auto count = std::min({requested, coverage, decodedFrames - decodedOffset});
    output.channelCount = settings->Channels(); output.frames = count;
    for (unsigned ch = 0; ch < output.channelCount; ++ch)
        output.channels[ch] = planes[ch] + decodedOffset;
    decodedOffset += count;
    return StreamDecodeResult::Ready;
}
MediaDecoder* VorbisStreamMedia::Acquire() const noexcept {
    auto* state = codec_->states.Acquire(settings_);
    if (state) state->codec = codec_;
    return state;
}
long VorbisSettings::PacketBlock(const std::uint8_t* packet, std::size_t bytes) const noexcept {
    return hv_packet_blocksize(setup_, packet, bytes);
}
std::size_t VorbisStreamMedia::MetadataBytes() const noexcept {
    return sizeof(*this) + media_.seek.capacity() * sizeof(VorbisSeekPoint) +
        media_.segmentChecksums.capacity() * sizeof(std::uint64_t) + settings_->Bytes();
}
std::shared_ptr<VorbisStreamMedia> VorbisStreamMedia::Prepare(VorbisCodec& codec, const StreamByteSource& source,
    std::uint64_t offset, std::uint64_t bytes, std::uint64_t checksum, std::size_t budget, VorbisPrepareResult& result,
    std::uint64_t* artifactHash) {
    auto stream = PrepareWithSettings(codec, codec.settings, source, offset, bytes, checksum, budget, result, {}, artifactHash);
    if (stream && !codec.PrepareWorkspaces()) { result = VorbisPrepareResult::OutOfMemory; return {}; }
    return stream;
}
std::shared_ptr<VorbisStreamMedia> VorbisStreamMedia::PrepareRuntimeMedia(VorbisCodec& codec, const RuntimeMedia& runtimeMedia,
    std::size_t budget, VorbisPrepareResult& result) {
    result = VorbisPrepareResult::Invalid;
    if (!runtimeMedia.payload || runtimeMedia.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) return {};
    auto stream = PrepareWithSettings(codec, codec.settings, *runtimeMedia.payload, 0, runtimeMedia.payload->ByteCount(),
        runtimeMedia.metadataHash, budget, result, {}, nullptr, &runtimeMedia);
    if (stream && !codec.PrepareWorkspaces()) { result = VorbisPrepareResult::OutOfMemory; return {}; }
    return stream;
}
std::shared_ptr<VorbisStreamMedia> VorbisStreamMedia::PrepareWithSettings(VorbisCodec& owner, VorbisSettingsCache& cache,
    const StreamByteSource& source, std::uint64_t offset, std::uint64_t bytes, std::uint64_t checksum,
    std::size_t budget, VorbisPrepareResult& result, StreamReadCancellation cancellation, std::uint64_t* artifactHash,
    const RuntimeMedia* runtimeMedia) {
    result = VorbisPrepareResult::Invalid;
    std::array<std::uint8_t, sizeof(HkPackVorbisHeader)> header{};
    if (offset > source.ByteCount() || bytes > source.ByteCount() - offset || bytes < header.size() ||
        ReadStreamBytes(source, offset, header.data(), header.size(), cancellation) != StreamReadStatus::Ok) return {};
    const std::uint64_t prefixSize = header.size() +
        std::uint64_t(LoadLE32(header.data() + offsetof(HkPackVorbisHeader, identificationBytes))) +
        LoadLE32(header.data() + offsetof(HkPackVorbisHeader, setupBytes)) +
        std::uint64_t(LoadLE32(header.data() + offsetof(HkPackVorbisHeader, seekCount))) * sizeof(HkPackVorbisSeek);
    if (prefixSize >= bytes) return {};
    if (prefixSize > budget) { result = VorbisPrepareResult::OutOfMemory; return {}; }
    auto stream = std::make_shared<VorbisStreamMedia>();
    std::vector<std::uint8_t> prefix(static_cast<std::size_t>(prefixSize));
    auto& media = stream->media_;
    if (ReadStreamBytes(source, offset, prefix.data(), prefix.size(), cancellation) != StreamReadStatus::Ok ||
        !ParsePackVorbisPrefix(prefix.data(), prefix.size(), bytes, media, budget - prefix.size()) ||
        media.seek.empty()) return {};
    stream->codec_ = &owner;
    stream->prefixBytes = prefix.size();
    media.revision = checksum ? checksum : 1;
    const auto rows = media.seek.size();
    const auto rowBytes = sizeof(VorbisSeekPoint) + (runtimeMedia ? 0 : sizeof(std::uint64_t));
    if (rows > (budget - prefix.size()) / rowBytes) {
        result = VorbisPrepareResult::OutOfMemory; return {};
    }
    const auto remaining = budget - prefix.size() - rows * rowBytes;
    result = VorbisPrepareResult::OutOfMemory;
    if (!cache.Initialize(256 * 1024)) return {};
    stream->settings_ = cache.Prepare(media, remaining, result);
    if (!stream->settings_) return {};
    result = VorbisPrepareResult::Invalid;
    if (runtimeMedia) {
        if (media.channels != runtimeMedia->info.channelCount || media.frames != runtimeMedia->info.frameCount ||
            media.sampleRate != runtimeMedia->info.sampleRate || media.loopStart != runtimeMedia->info.loopStartFrame ||
            media.loopEnd != runtimeMedia->info.loopEndFrame || stream->settings_->Channels() != media.channels ||
            stream->settings_->LongBlock() != media.blockLong) return {};
        for (std::size_t i = 0; i < rows; ++i) {
            const auto begin = i ? media.seek[i].PacketOffset() : 0;
            const auto end = i + 1 == rows ? media.packetBytes : media.seek[i + 1].PacketOffset();
            const auto raw = i * std::uint64_t(media.seekGranularity) + media.prerollFrames;
            if (media.seek[i].discardFrames > raw || end <= begin || end - begin <= 4 ||
                media.seek[i].PacketOffset() >= end) return {};
            if (end - begin > remaining - stream->settings_->Bytes()) {
                result = VorbisPrepareResult::OutOfMemory; return {};
            }
            stream->maxSegmentBytes = std::max(stream->maxSegmentBytes, static_cast<std::size_t>(end - begin));
        }
        // The codec accepts at most 65535 bytes per packet. No packet scan is needed for scratch sizing.
        stream->maxPacketBytes = static_cast<std::uint32_t>(std::min<std::size_t>(65535, stream->maxSegmentBytes - 4));
        stream->maxWindowRecordBytes_ = SIZE_MAX;
        media.ident = media.setup = nullptr;
        result = VorbisPrepareResult::Ok;
        return stream;
    }
    media.segmentChecksums.resize(rows);
    std::vector<std::uint8_t> segment;
    std::uint64_t hash = Fnv1a64(prefix.data(), prefix.size());
    if (artifactHash) *artifactHash = Fnv1a64(prefix.data(), prefix.size(), *artifactHash);
    std::uint64_t begin = 0, end = 0;
    std::size_t next = 0;
    // The seek table already divides the validated stream into contiguous segments.
    // Count each packet with its in-ring header instead of its on-disk length prefix.
    std::array<std::size_t, VorbisStreamMedia::kMeasuredSegments> recent{};
    std::size_t windowBytes = 0, packetsInSegment = 0;
    const auto finishSegment = [&] {
        if (stream->maxWindowRecordBytes_ == SIZE_MAX) return;
        constexpr auto extra = sizeof(StreamPacketHeader) - sizeof(std::uint32_t);
        const auto slot = (next - 1) % recent.size();
        // A disk record has a four-byte length prefix. Expansion is at most
        // fourfold including the ring header, even with one-byte packets.
        constexpr auto expansion = sizeof(StreamPacketHeader) / sizeof(std::uint32_t);
        if (segment.size() > SIZE_MAX / expansion / recent.size()) {
            stream->maxWindowRecordBytes_ = SIZE_MAX;
            return;
        }
        windowBytes -= recent[slot];
        recent[slot] = segment.size() + packetsInSegment * extra;
        windowBytes += recent[slot];
        stream->maxWindowRecordBytes_ = std::max(stream->maxWindowRecordBytes_, windowBytes);
        packetsInSegment = 0;
    };
    const bool valid = ValidatePositions(media, stream->settings_->setup_,
        [&](std::uint64_t at, const std::uint8_t*& packet, std::uint32_t& size) {
            if (cancellation.IsCancelled()) return false;
            if (at == end) {
                if (next >= rows || (next && media.seek[next].PacketOffset() != at)) return false;
                if (next != 0) finishSegment();
                begin = at;
                end = next + 1 == rows ? media.packetBytes : media.seek[next + 1].PacketOffset();
                if (end <= begin) return false;
                if (end - begin > remaining - stream->settings_->Bytes()) {
                    result = VorbisPrepareResult::OutOfMemory;
                    return false;
                }
                segment.resize(static_cast<std::size_t>(end - begin));
                if (ReadStreamBytes(source, offset + prefixSize + begin, segment.data(), segment.size(), cancellation) != StreamReadStatus::Ok)
                    return false;
                if (artifactHash) {
                    const auto hashes = Fnv1a64Pair(segment.data(), segment.size(), segment.data(), segment.size(),
                        hash, *artifactHash);
                    hash = hashes[0];
                    *artifactHash = hashes[1];
                } else {
                    hash = Fnv1a64(segment.data(), segment.size(), hash);
                }
                media.segmentChecksums[next++] = PackStreamSegmentFingerprint(segment.data(), segment.size());
                stream->maxSegmentBytes = std::max(stream->maxSegmentBytes, segment.size());
            }
            if (at > end || end - at < 4) return false;
            packet = segment.data() + (at - begin);
            size = LoadLE32(packet); packet += 4;
            ++packetsInSegment;
            stream->maxPacketBytes = std::max(stream->maxPacketBytes, size);
            return size > 0 && size <= end - at - 4;
        });
    if (!valid || hash != checksum || next != rows) return {};
    finishSegment();
    media.ident = media.setup = nullptr;
    result = VorbisPrepareResult::Ok;
    return stream;
}
bool VorbisStreamMedia::ValidateRuntimeMediaSegment(std::uint32_t index, const std::uint8_t* bytes, std::size_t count) const {
    const auto& m = media_;
    if (index >= m.seek.size()) return false;
    const auto& point = m.seek[index];
    const auto begin = index ? point.PacketOffset() : 0;
    const bool last = index + 1u == m.seek.size();
    const auto end = last ? m.packetBytes : m.seek[index + 1u].PacketOffset();
    const auto segmentBytes = static_cast<std::size_t>(end - begin);
    if (!bytes || count < segmentBytes || count - segmentBytes < RuntimeMediaLookaheadBytes(index)) return false;
    const auto raw = std::uint64_t(index) * m.seekGranularity + m.prerollFrames;
    const auto loop = m.loopStart + m.prerollFrames;
    auto produced = index ? raw - point.discardFrames : 0;
    std::uint64_t previousOffset = 0;
    long previousBlock = 0;
    bool sawSeek = false;
    const auto consume = [&](std::uint64_t offset, long block) {
        if (block <= 0) return false;
        if (previousBlock) {
            const auto frames = static_cast<unsigned>(previousBlock / 4 + block / 4);
            if (produced > UINT64_MAX - frames) return false;
            const auto positionMatches = [&](std::uint64_t frame, std::uint64_t warmup, unsigned discard) {
                const bool inside = frame >= produced && frame - produced < frames;
                return inside == (previousOffset == warmup) && (!inside || discard == frame - produced);
            };
            if (!positionMatches(raw, point.PacketOffset(), point.discardFrames) ||
                (m.loopEnd && !positionMatches(loop, m.loopStartPacket, m.loopDiscard))) return false;
            sawSeek |= previousOffset == point.PacketOffset();
            produced += frames;
        }
        previousBlock = block;
        previousOffset = offset;
        return true;
    };
    for (std::size_t at = 0; at < segmentBytes;) {
        if (segmentBytes - at <= 4) return false;
        const auto n = LoadLE32(bytes + at);
        if (!n || n > segmentBytes - at - 4 || !consume(begin + at, settings_->PacketBlock(bytes + at + 4, n))) return false;
        at += 4u + n;
    }
    if (last) return sawSeek && produced == m.prerollFrames + m.frames + m.tailFrames;
    // The next warmup packet completes the last overlap of this segment.
    // Its first byte contains the packet type and all six possible mode bits.
    const auto* next = bytes + segmentBytes;
    if (!LoadLE32(next) || !consume(end, settings_->PacketBlock(next + 4, 1))) return false;
    const auto nextRaw = raw + m.seekGranularity;
    return sawSeek && produced == nextRaw - m.seek[index + 1u].discardFrames;
}

void VorbisStatePool::State::Restart() noexcept {
    hv_state_restart(decoder);
    packetOffset = 0;
    nextFrame = UINT64_MAX;
    discard = decodedFrames = decodedOffset = 0;
    std::fill(std::begin(planes), std::end(planes), nullptr);
}
bool VorbisStatePool::State::Decode(VorbisWorkspace& workspace, const std::uint8_t* packet,
    std::size_t bytes, const float* (&pcm)[8], unsigned& frames, std::uint64_t generation) noexcept {
    float** decoded = nullptr;
#if HARKEN_ENGINE_DEV
    const auto begin = CpuClockTicks();
#endif
    const auto result = hv_decode_resident_packet(decoder, workspace.workspace_, packet, bytes, generation, packetOffset, &decoded, &frames);
#if HARKEN_ENGINE_DEV
    workspace.decodeTicks_ += CpuClockTicks() - begin;
#endif
    if (result != HV_OK) return false;
    static constexpr unsigned map6[] = {0, 2, 1, 5, 3, 4};
    static constexpr unsigned map8[] = {0, 2, 1, 7, 5, 6, 3, 4};
    const unsigned channels = settings->Channels();
    for (unsigned ch = 0; ch < channels; ++ch)
        pcm[ch] = frames ? decoded[channels == 6 ? map6[ch] : channels == 8 ? map8[ch] : ch] : nullptr;
    return true;
}
std::size_t VorbisStatePool::RequiredBytes(const VorbisSettings& settings) noexcept {
    return sizeof(State) + AlignCount(settings.StateBytes()) * sizeof(std::max_align_t);
}
VorbisStatePool::~VorbisStatePool() {
    while (all_) { auto* next = all_->next; delete all_; all_ = next; }
}
void VorbisStatePool::State::Retire() noexcept {
    // Collection may destroy this state as soon as it sees the release.
    // The pool outlives its render threads.
    auto* owner = pool;
    retired.store(true, std::memory_order_release);
    // RMWs from independent render workers form one release sequence. A
    // collector clearing the flag observes every retirement in that sequence.
    owner->retirementsPending_.exchange(true, std::memory_order_release);
}
void VorbisStatePool::Collect() noexcept {
    if (!retirementsPending_.load(std::memory_order_acquire)) return;
    retirementsPending_.exchange(false, std::memory_order_acquire);
    for (auto* state = all_; state; state = state->next) {
        // Leave live decoders read-only on the logic thread.
        if (!state->available && state->retired.load(std::memory_order_relaxed) &&
            state->retired.exchange(false, std::memory_order_acquire)) {
            activeBytes_.store(ActiveBytes() - (state->backingBytes + sizeof(State)), std::memory_order_relaxed);
            state->settings.reset(); state->decoder = nullptr; state->available = true;
            state->nextFree = free_[state->key]; free_[state->key] = state;
        }
    }
    const auto active = ActiveBytes();
    if (bytes_ - active > active) TrimFree();
}
void VorbisStatePool::TrimFree() noexcept {
    free_.fill(nullptr);
    auto** link = &all_;
    while (*link) {
        auto* state = *link;
        if (state->available) { *link = state->next; bytes_ -= state->backingBytes + sizeof(State); delete state; }
        else link = &state->next;
    }
}
VorbisStatePool::State* VorbisStatePool::Acquire(std::shared_ptr<const VorbisSettings> settings) {
    if (!settings) return nullptr;
    Collect();
    unsigned block = settings->LongBlock(), blockKey = 0;
    while (block > 64) { block >>= 1; ++blockKey; }
    const unsigned key = (settings->Channels() - 1) * 8 + blockKey;
    auto* state = free_[key];
    if (state) { free_[key] = state->nextFree; state->nextFree = nullptr; }
    else {
        const auto required = RequiredBytes(*settings);
        std::unique_ptr<State> created(new (std::nothrow) State);
        if (!created) return nullptr;
        const auto count = AlignCount(settings->StateBytes());
        created->storage.reset(new (std::nothrow) std::max_align_t[count]);
        if (!created->storage) return nullptr;
        created->pool = this;
        created->backingBytes = count * sizeof(std::max_align_t); created->key = key;
        state = created.release(); state->next = all_; all_ = state;
        bytes_ += required; highWater_ = std::max(highWater_, bytes_);
    }
    state->settings = std::move(settings); state->available = false;
    state->decoder = hv_state_init(state->storage.get(), state->backingBytes, state->settings->setup_);
    state->resident = nullptr;
    state->Restart();
    activeBytes_.store(ActiveBytes() + state->backingBytes + sizeof(State), std::memory_order_relaxed);
    return state;
}
}
