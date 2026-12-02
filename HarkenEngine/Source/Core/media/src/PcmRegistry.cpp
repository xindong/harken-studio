#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/PcmRegistry.h"
#include "harken/media/SmfMedia.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/media/PackFormat.h"
#include "harken/media/ExternalMediaFile.h"
#include <array>
#include <bit>

#include "harken/core/MediaContentRevision.h"
#include "harken/core/detail/PackDecodeBudget.h"

#include <algorithm>
#include <cstdint>
#include <cassert>
#include <cstring>
#include <new>
#include <utility>
#if defined(_WIN32)
#include <windows.h>
#endif
#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define HARKEN_PCM_HAS_SSE2 1
#else
#define HARKEN_PCM_HAS_SSE2 0
#endif

namespace harken {

namespace detail {

void PcmSampleDeleter::operator()(void* p) noexcept {
    if (pages != nullptr) {
        assert(p == pages->Address());
        pages.reset();
    } else if (format == PcmSampleFormat::ExactInt16) {
        delete[] static_cast<std::int16_t*>(p);
    } else {
        delete[] static_cast<float*>(p);
    }
}

} // namespace detail

namespace {

PcmRegisterFault g_pcmRegisterFault = PcmRegisterFault::None;

std::size_t PackSampleReservationBytes(std::size_t bytes) noexcept {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto granularity = static_cast<std::size_t>(info.dwAllocationGranularity);
    if (granularity != 0) {
        const auto granules = bytes / granularity + (bytes % granularity != 0);
        // Spread equally sized planar sources across virtual-page index patterns.
        // The extra granule stays uncommitted and does not extend sample capacity.
        if (granules % 2 == 0 && granules < SIZE_MAX / granularity)
            return (granules + 1) * granularity;
    }
#endif
    return bytes;
}

VnResult ValidateDescShape(const VnPCMDesc* desc) {
    if (desc == nullptr || desc->structSize != sizeof(VnPCMDesc)) {
        return VN_INVALID_ARG;
    }
    if (desc->sampleRate == 0 || desc->frames == 0 ||
        desc->channels == 0 || desc->channels > kMaxChannels) {
        return VN_INVALID_ARG;
    }
    // Sizes whose float count or byte count would not fit size_t are
    // rejected outright: a wrapped multiplication would allocate backing
    // smaller than the view it must support, and every later read past the
    // wrapped size would be out of bounds.
    if (desc->frames > SIZE_MAX / desc->channels) {
        return VN_INVALID_ARG;
    }
    if (desc->frames * desc->channels > SIZE_MAX / sizeof(float)) {
        return VN_INVALID_ARG;
    }
    if (desc->layout != VN_PCM_LAYOUT_INTERLEAVED &&
        desc->layout != VN_PCM_LAYOUT_PLANAR) {
        return VN_INVALID_ARG;
    }
    if (desc->policy != VN_PCM_POLICY_COPY &&
        desc->policy != VN_PCM_POLICY_REFERENCE) {
        return VN_INVALID_ARG;
    }
    return VN_OK;
}

VnResult ValidateDesc(const VnPCMDesc* desc) {
    const VnResult valid = ValidateDescShape(desc);
    if (valid != VN_OK) return valid;
    if (desc->layout == VN_PCM_LAYOUT_INTERLEAVED) {
        if (desc->samplesInterleaved == nullptr) {
            return VN_INVALID_ARG;
        }
    } else {
        if (desc->samplesPlanar == nullptr) {
            return VN_INVALID_ARG;
        }
        for (std::uint32_t ch = 0; ch < desc->channels; ++ch) {
            if (desc->samplesPlanar[ch] == nullptr) {
                return VN_INVALID_ARG;
            }
        }
    }
    return VN_OK;
}

bool ComputeContentRevision(const VnPCMDesc& desc,
                            std::uint64_t* outRevision, PcmLoopRegion loop = {}) {
    const float* channels[kMaxChannels] = {};
    std::uint32_t stride = 1;
    if (desc.layout == VN_PCM_LAYOUT_INTERLEAVED) {
        stride = desc.channels;
        for (std::uint32_t channel = 0; channel < desc.channels; ++channel) {
            channels[channel] = desc.samplesInterleaved + channel;
        }
    } else {
        for (std::uint32_t channel = 0; channel < desc.channels; ++channel) {
            channels[channel] = desc.samplesPlanar[channel];
        }
    }
    return ComputeMediaPcmContentRevisionV1(
        desc.sampleRate, desc.channels, desc.frames, channels, stride,
        outRevision, loop.startFrame, loop.endFrame);
}

bool IsExactInt16Span(const float* samples, std::size_t count) noexcept {
    std::size_t i = 0;
#if HARKEN_PCM_HAS_SSE2
    for (; count - i >= 4; i += 4) {
        const __m128 values = _mm_loadu_ps(samples + i);
        const __m128 inRange = _mm_and_ps(_mm_cmpge_ps(values, _mm_set1_ps(-1.0f)),
                                        _mm_cmplt_ps(values, _mm_set1_ps(1.0f)));
        // Reject out-of-range values before any integer conversion.
        if (_mm_movemask_ps(inRange) != 15) return false;
        const __m128i compact = _mm_cvttps_epi32(_mm_mul_ps(values, _mm_set1_ps(0x1p15f)));
        const __m128 restored = _mm_mul_ps(_mm_cvtepi32_ps(compact), _mm_set1_ps(0x1p-15f));
        const __m128i sameBits = _mm_cmpeq_epi32(_mm_castps_si128(values),
                                               _mm_castps_si128(restored));
        if (_mm_movemask_epi8(sameBits) != 0xffff) return false;
    }
#endif
    for (; i < count; ++i) {
        const float sample = samples[i];
        if (!(sample >= -1.0f && sample < 1.0f)) return false;
        const auto compact = static_cast<std::int16_t>(sample * 0x1p15f);
        const float restored = static_cast<float>(compact) * 0x1p-15f;
        // Compare the original bytes even when DAZ/FTZ is enabled. Negative
        // zero and nonzero subnormals must not silently become positive zero.
        if (std::memcmp(samples + i, &restored, sizeof(float)) != 0) return false;
    }
    return true;
}

bool IsExactInt16(const VnPCMDesc& desc, std::size_t count) noexcept {
    if (desc.layout == VN_PCM_LAYOUT_INTERLEAVED)
        return IsExactInt16Span(desc.samplesInterleaved, count);
    for (std::uint32_t ch = 0; ch < desc.channels; ++ch) {
        if (!IsExactInt16Span(desc.samplesPlanar[ch],
                              static_cast<std::size_t>(desc.frames))) return false;
    }
    return true;
}

void CopySampleSpan(float* dst, const float* src, std::size_t count) noexcept {
    std::memcpy(dst, src, count * sizeof(float));
}

void CopySampleSpan(std::int16_t* dst, const float* src,
                    std::size_t count) noexcept {
    for (std::size_t i = 0; i < count; ++i)
        dst[i] = static_cast<std::int16_t>(src[i] * 0x1p15f);
}

template <class Sample>
detail::PcmSampleBuffer CopySamples(const VnPCMDesc& desc, std::size_t count,
                                    PcmSampleFormat format) {
    detail::PcmSampleBuffer stagedSamples;
    stagedSamples.get_deleter().format = format;
    const auto byteCount = count * sizeof(Sample);
    const auto pageBytes = detail::StablePageReservation::SystemPageBytes();
    // Bound committed tail padding below 1/16 of each large payload.
    if (pageBytes != 0 && pageBytes % alignof(Sample) == 0 &&
        byteCount / pageBytes >= 16) {
        auto& pages = stagedSamples.get_deleter().pages;
        pages = std::make_unique<detail::StablePageReservation>();
        if (!pages->Reserve(byteCount, alignof(Sample)) ||
            !pages->CommitThrough(byteCount)) {
            throw harken::detail::LogicPreparationFailure{};
        }
        // Start the typed array lifetime without initializing sample values.
        stagedSamples.reset(::new (pages->Address()) Sample[count]);
    } else {
        stagedSamples.reset(new Sample[count]);
    }
    auto* dst = static_cast<Sample*>(stagedSamples.get());
    if (desc.layout == VN_PCM_LAYOUT_INTERLEAVED) {
        CopySampleSpan(dst, desc.samplesInterleaved, count);
    } else {
        for (std::uint32_t channel = 0; channel < desc.channels; ++channel) {
            CopySampleSpan(dst + static_cast<std::size_t>(channel) * desc.frames,
                           desc.samplesPlanar[channel],
                           static_cast<std::size_t>(desc.frames));
        }
    }
    return stagedSamples;
}

bool CanStoreCompactSamples(std::size_t count, std::size_t pageBytes) noexcept {
    return pageBytes != 0 && pageBytes % alignof(float) == 0 &&
           count * sizeof(std::int16_t) / pageBytes >= 16;
}

detail::PcmSampleBuffer StageSamples(const VnPCMDesc& desc) {
    if (desc.policy != VN_PCM_POLICY_COPY) return {};
    if (PcmRegisterFaultForTests() == PcmRegisterFault::SampleBacking)
        throw std::bad_alloc{};
    const auto count = static_cast<std::size_t>(desc.frames) * desc.channels;
    const auto pageBytes = detail::StablePageReservation::SystemPageBytes();
    // Keep compact payloads on the existing page-backed allocation path too.
    // Smaller copies retain their original storage and allocation behavior.
    if (CanStoreCompactSamples(count, pageBytes) && IsExactInt16(desc, count))
        return CopySamples<std::int16_t>(desc, count, PcmSampleFormat::ExactInt16);
    return CopySamples<float>(desc, count, PcmSampleFormat::Float32);
}

void SetSamplePointers(PCMView& view, const VnPCMDesc& desc,
                       const detail::PcmSampleBuffer& owned) noexcept {
    view.stride = desc.layout == VN_PCM_LAYOUT_PLANAR ? 1 : desc.channels;
    view.sampleFormat = owned != nullptr
        ? owned.get_deleter().format : PcmSampleFormat::Float32;
    for (std::uint32_t ch = 0; ch < desc.channels; ++ch) {
        if (owned != nullptr) {
            const auto offset = desc.layout == VN_PCM_LAYOUT_PLANAR
                ? static_cast<std::size_t>(ch) * desc.frames : ch;
            if (view.sampleFormat == PcmSampleFormat::ExactInt16)
                view.channels[ch] = static_cast<const std::int16_t*>(owned.get()) + offset;
            else
                view.channels[ch] = static_cast<const float*>(owned.get()) + offset;
        } else {
            view.channels[ch] = desc.layout == VN_PCM_LAYOUT_PLANAR
                ? desc.samplesPlanar[ch] : desc.samplesInterleaved + ch;
        }
    }
}

} // namespace

void SetPcmRegisterFaultForTests(PcmRegisterFault fault) {
    g_pcmRegisterFault = fault;
}

PcmRegisterFault PcmRegisterFaultForTests() { return g_pcmRegisterFault; }

void PCMRegistry::PreparedPackMutation::PreferWideVorbisCodebooks(std::size_t budget) noexcept {
    for (auto& [soundId, entry] : m_staged) {
        if (entry->encoded) budget -= entry->encoded->TryWidenUnpublished(budget);
    }
}

std::uint64_t PCMRegistry::PreparedPackMutation::CookieOf(
    VnSoundId soundId) const noexcept {
    const auto it = m_staged.find(soundId);
    return it != m_staged.end() ? it->second->cookie : 0;
}

PCMRegistry::PackReference PCMRegistry::PreparedPackMutation::ReferenceOf(
    VnSoundId soundId) const noexcept {
    PackReference result;
    const auto it = m_staged.find(soundId);
    if (it != m_staged.end()) {
        result.entry_ = it->second;
    }
    return result;
}

VnResult PCMRegistry::RegisterResidentFile(VnSoundId soundId, const StreamByteSource& source, std::uint64_t budget) {
    if (CookieOf(soundId)) return VN_IN_USE;
    PackTocEntry media;
    const auto parsed = ReadExternalMediaHeader(source, soundId, media);
    if (parsed != VN_OK) return parsed;
    const PcmLoopRegion loop{media.loopStartFrame, (media.flags & HK_PACK_MEDIA_FLAG_LOOPABLE)
        ? (media.loopEndFrame ? media.loopEndFrame : media.frameCount) : 0};
    PreparedPackSamples samples;
    if (media.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
        std::vector<std::uint8_t> bytes;
        if (media.blobBytes > budget || media.blobBytes > bytes.max_size()) return VN_PACK_RESIDENT_CAPACITY;
        bytes.resize(static_cast<std::size_t>(media.blobBytes));
        if (ReadStreamBytes(source, media.blobOffset, bytes.data(), bytes.size(), {}) != StreamReadStatus::Ok ||
            Fnv1a64(bytes.data(), bytes.size()) != media.blobChecksum) return VN_BAD_STREAM_FILE;
        const auto result = PrepareResidentVorbis(soundId, std::move(bytes),
            static_cast<std::size_t>(std::min<std::uint64_t>(budget, SIZE_MAX)), &samples, &media.blobChecksum);
        if (result != VN_OK) return result == VN_BAD_PACK ? VN_BAD_STREAM_FILE : result;
        const auto view = samples.View();
        if (view.channelCount != media.channelCount || view.sampleRate != media.sampleRate ||
            view.frames != media.frameCount || view.loop.startFrame != loop.startFrame ||
            view.loop.endFrame != loop.endFrame) return VN_BAD_STREAM_FILE;
    } else {
        VnPCMDesc shape{};
        shape.structSize = sizeof(shape);
        shape.policy = VN_PCM_POLICY_COPY; shape.layout = VN_PCM_LAYOUT_PLANAR;
        shape.channels = media.channelCount; shape.frames = media.frameCount; shape.sampleRate = media.sampleRate;
        const auto count = media.blobBytes / sizeof(float);
        if (count > SIZE_MAX / sizeof(float)) return VN_PACK_RESIDENT_CAPACITY;
        detail::PackDecodeCharge charge(detail::MakePackDecodeBudget(budget));
        if (!CanStoreCompactSamples(static_cast<std::size_t>(count), detail::StablePageReservation::SystemPageBytes()))
            charge.Add(media.blobBytes);
        PackSampleBuilder builder;
        auto result = BeginPackSamples(soundId, &shape, &builder, loop);
        if (result != VN_OK) return result == VN_INVALID_ARG ? VN_BAD_STREAM_FILE : result;
        std::array<float, 4096> scratch;
        auto hash = kFnv1a64OffsetBasis;
        for (std::uint64_t offset = 0; offset < media.blobBytes;) {
            const auto bytes = static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(scratch), media.blobBytes - offset));
            if (ReadStreamBytes(source, media.blobOffset + offset, scratch.data(), bytes, {}) != StreamReadStatus::Ok)
                return VN_BAD_STREAM_FILE;
            hash = Fnv1a64(scratch.data(), bytes, hash);
            if constexpr (std::endian::native != std::endian::little) {
                for (std::size_t i = 0; i < bytes / sizeof(float); ++i)
                    scratch[i] = std::bit_cast<float>(LoadLE32(reinterpret_cast<const std::uint8_t*>(&scratch[i])));
            }
            result = builder.Append(scratch.data(), bytes / sizeof(float), &charge);
            if (result != VN_OK) return result == VN_INVALID_ARG ? VN_BAD_STREAM_FILE : result;
            offset += bytes;
        }
        if (hash != media.blobChecksum) return VN_BAD_STREAM_FILE;
        result = builder.Complete(&samples);
        if (result != VN_OK) return result;
    }
    PackReferenceRegistration registration{};
    registration.soundId = soundId;
    registration.samples = &samples;
    PreparedPackMutation mutation;
    const auto result = PreparePackMutation(&registration, 1, 0, &mutation);
    if (result == VN_OK) CommitPreparedPackMutation(&mutation);
    return result;
}

VnResult PCMRegistry::RegisterPCM(VnSoundId soundId, const VnPCMDesc* desc,
                                  std::uint64_t* outCookie, PcmLoopRegion loop) {
    const VnResult validation = ValidateDesc(desc);
    if (validation != VN_OK) {
        return validation;
    }
    std::uint64_t contentRevision = 0;
    if (!ComputeContentRevision(*desc, &contentRevision, loop)) {
        return VN_INVALID_ARG;
    }
    if (m_entries.find(soundId) != m_entries.end()) {
        // The id is occupied — a state conflict, same family as unregister
        // while playing. Re-registering under a live id is refused; the
        // caller unregisters first.
        return VN_IN_USE;
    }

    // Complete the fallible sample copy before committing the registry entry.
    auto stagedSamples = StageSamples(*desc);
    return CommitPCM(soundId, desc, std::move(stagedSamples),
                     contentRevision, outCookie, loop);
}

VnResult PCMRegistry::CommitPCM(VnSoundId soundId, const VnPCMDesc* desc,
                                detail::PcmSampleBuffer&& stagedSamples,
                                std::uint64_t contentRevision,
                                std::uint64_t* outCookie, PcmLoopRegion loop) {
    if (PcmRegisterFaultForTests() == PcmRegisterFault::MapCommit) {
        throw std::bad_alloc{};
    }
    auto [it, inserted] = m_entries.try_emplace(soundId, std::make_shared<Entry>());
    if (!inserted) {
        // The id occupied the map between the lookup above and this call —
        // defensive only; the registry has no concurrent registration path.
        // Never overwrite an entry already resolving voices.
        return VN_IN_USE;
    }
    Entry& entry = *it->second;

    // Past this point every operation is noexcept: pointer ownership transfer
    // and scalar/pointer fills. No further failure can leave the map in a
    // half-registered state.
    entry.ownedSamples = std::move(stagedSamples);

    // The provenance stamp is unique across the registry's whole life, so
    // an unregister/re-register under the same id is always observable to
    // a cookie-holding owner. 0 is reserved as the no-registration
    // sentinel, so the counter skips it on wraparound.
    if (m_nextCookie == 0) {
        m_nextCookie = 1;
    }
    entry.cookie = m_nextCookie++;

    PCMView& view = entry.view;
    view.channelCount = desc->channels;
    view.sampleRate = desc->sampleRate;
    view.frames = desc->frames;
    view.contentRevision = contentRevision;
    view.loop = loop;
    view.useCount = &entry.uses;

    SetSamplePointers(view, *desc, entry.ownedSamples);

    if (outCookie != nullptr) {
        *outCookie = entry.cookie;
    }

    return VN_OK;
}

VnResult PCMRegistry::UnregisterPCM(VnSoundId soundId) {
    auto it = m_entries.find(soundId);
    if (it == m_entries.end()) {
        return VN_UNKNOWN_ID;
    }
    if (it->second->view.useCount != nullptr &&
        it->second->view.useCount->load(std::memory_order_acquire) != 0) {
        return VN_IN_USE;
    }
    m_entries.erase(it);
    return VN_OK;
}

VnResult PCMRegistry::ReplacePCM(VnSoundId soundId, const VnPCMDesc* desc) {
    PreparedReplaceToken prepared;
    const VnResult result = PrepareReplacePCM(soundId, desc, &prepared);
    return result == VN_OK ? CommitPreparedReplacePCM(&prepared) : result;
}

VnResult PCMRegistry::PrepareReplacePCM(VnSoundId soundId,
                                        const VnPCMDesc* desc,
                                        PreparedReplaceToken* out,
                                        PcmLoopRegion loop) const {
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    *out = PreparedReplaceToken{};
    const VnResult validation = ValidateDesc(desc);
    if (validation != VN_OK) {
        return validation;
    }
    std::uint64_t contentRevision = 0;
    if (!ComputeContentRevision(*desc, &contentRevision, loop)) {
        return VN_INVALID_ARG;
    }
    auto it = m_entries.find(soundId);
    if (it == m_entries.end()) {
        return VN_UNKNOWN_ID; // replace never implicitly registers
    }
    // Structural generation bound: one retiring generation per asset. The
    // caller sweeps drained generations before calling, so this refusal
    // means voices are genuinely still draining the previous old content.
    if (HasRetired(soundId)) {
        return VN_IN_USE;
    }
    out->m_soundId = soundId;
    out->m_desc = desc;
    out->m_contentRevision = contentRevision;
    out->m_loop = loop;
    out->m_generation = it->second->view.useCount;
    out->m_registrationCookie = it->second->cookie;
    return VN_OK;
}

VnResult PCMRegistry::CommitPreparedReplacePCM(
    PreparedReplaceToken* token) {
    if (token == nullptr || !token->IsPrepared()) {
        return VN_INVALID_ARG;
    }
    auto it = m_entries.find(token->m_soundId);
    if (it == m_entries.end() || it->second->cookie != token->m_registrationCookie ||
        HasRetired(token->m_soundId)) {
        return VN_IN_USE;
    }
    const VnSoundId soundId = token->m_soundId;
    const VnPCMDesc* desc = token->m_desc;
    const std::uint64_t contentRevision = token->m_contentRevision;
    auto stagedSamples = StageSamples(*desc);
    // Every allocation that could fail is taken BEFORE the swap becomes
    // irreversible. The retired-list slot is reserved first: a bad_alloc
    // here propagates with the registry untouched (the registration
    // surface's posture), and the push at the end then cannot throw while
    // `old` is the only owner of memory draining voices still read.
    m_retired.reserve(m_retired.size() + 1);
    // Extract the old registration whole — the node keeps its address, so
    // every view and use-count pointer a consuming voice captured stays
    // valid — then register the new content under the now-vacant id through
    // the ordinary path (fresh provenance cookie included). The insert
    // cannot be refused: the descriptor validated above and the id is
    // vacant. Map growth CAN throw, so the
    // unwind restores the extracted node: erase any partial insert (a
    // u64-key erase never throws), then reinsert the node — the table held
    // this element before the extract and buckets never shrink, so the
    // reinsert triggers no rehash and no allocation. Old content stays
    // fully in force on every failure path.
    RetiredGeneration old;
    old.m_node = m_entries.extract(it);
    VnResult registered = VN_OK;
    try {
        registered = CommitPCM(soundId, desc, std::move(stagedSamples),
                               contentRevision, nullptr, token->m_loop);
    } catch (...) {
        m_entries.erase(soundId);
        m_entries.insert(std::move(old.m_node));
        throw;
    }
    if (registered != VN_OK) {
        m_entries.insert(std::move(old.m_node)); // defensive: restore intact
        return registered;
    }
    if (!old.Drained()) {
        m_retired.push_back(std::move(old)); // nothrow: reserved above
    }
    *token = PreparedReplaceToken{};
    // A drained old generation destroys here, on the logic thread, as `old`
    // goes out of scope — no pin, no snapshot presence.
    return VN_OK;
}

bool PCMRegistry::ExtractRetiring(VnSoundId soundId,
                                  std::uint64_t expectedCookie,
                                  RetiredGeneration* out) {
    auto it = m_entries.find(soundId);
    if (it == m_entries.end() || it->second->cookie != expectedCookie) {
        return false;
    }
    out->m_node = m_entries.extract(it);
    return true;
}

VnResult PCMRegistry::PreparePackSamples(
    VnSoundId soundId, const VnPCMDesc* desc, PreparedPackSamples* out,
    PcmLoopRegion loop, detail::PackDecodeCharge* staging) {
    if (out == nullptr) return VN_INVALID_ARG;
    if (out->IsPrepared()) return VN_IN_USE;
    const VnResult valid = ValidateDesc(desc);
    if (valid != VN_OK || desc->policy != VN_PCM_POLICY_COPY) return VN_INVALID_ARG;
    detail::PackDecodeCharge sampleCopy(staging ? staging->Budget() : nullptr);
    if (staging) {
        const auto count = static_cast<std::size_t>(desc->frames) * desc->channels;
        const auto pageBytes = detail::StablePageReservation::SystemPageBytes();
        // Small copies allocate immediately. Larger copies reserve address space
        // here and charge their actual representation as Store commits pages.
        if (!CanStoreCompactSamples(count, pageBytes)) sampleCopy.AddRows<float>(count);
    }
    PackSampleBuilder builder;
    auto result = BeginPackSamples(soundId, desc, &builder, loop);
    if (result != VN_OK) return result;
    auto* copyCharge = staging ? &sampleCopy : nullptr;
    if (desc->layout == VN_PCM_LAYOUT_INTERLEAVED) {
        result = builder.Append(desc->samplesInterleaved,
                                static_cast<std::size_t>(desc->frames) * desc->channels, copyCharge);
    } else {
        for (std::uint32_t ch = 0; ch < desc->channels && result == VN_OK; ++ch)
            result = builder.Append(desc->samplesPlanar[ch], static_cast<std::size_t>(desc->frames), copyCharge);
    }
    if (result == VN_OK) result = builder.Complete(out);
    if (result == VN_OK && staging) staging->Merge(std::move(sampleCopy));
    return result;
}

PcmMediaFacts PCMRegistry::Entry::Facts() const noexcept {
    if (view.Valid())
        return {view.sampleRate, view.channelCount, view.frames, view.loop, view.contentRevision};
    if (range != nullptr)
        return {range->sampleRate, range->channelCount, range->frameCount, range->loop,
                range->contentRevision};
    return {};
}

PCMRegistry::PackReference::ResidentCost PCMRegistry::PackReference::Cost() const noexcept {
    if (!entry_) return {};
    if (const auto& media = entry_->encoded) {
        const auto& settings = media->Settings();
        const auto shared = settings.Bytes();
        const auto& range = entry_->range;
        const auto rangeBytes = range && range->vorbis
            ? sizeof(PackMediaRange) + range->vorbis->MetadataBytes() -
                (&settings == &range->vorbis->Settings() ? shared : 0)
            : 0;
        return {media.get(), media->ResidentBytes() - shared + rangeBytes, &settings, shared};
    }
    if (const auto& range = entry_->range; range && range->vorbis) {
        const auto& settings = range->vorbis->Settings();
        return {range.get(), sizeof(PackMediaRange) + range->vorbis->MetadataBytes() - settings.Bytes(),
                &settings, settings.Bytes()};
    }
    // A new registration cookie can keep the original PCM allocation alive.
    const Entry* pcm = entry_->ownedSamples ? entry_.get() : entry_->contentOwner.get();
    if (pcm && pcm->ownedSamples) {
        const auto& memory = pcm->ownedSamples.get_deleter();
        const std::uint64_t bytes = memory.pages
            ? memory.pages->CommittedBytes() + memory.pages->DirectoryBytes()
            : pcm->view.frames * pcm->view.channelCount *
                (memory.format == PcmSampleFormat::ExactInt16 ? sizeof(std::int16_t) : sizeof(float));
        return {pcm->ownedSamples.get(), bytes, nullptr, 0};
    }
    return {};
}

VnResult PCMRegistry::PrepareStreamVorbis(VnSoundId id, std::shared_ptr<PackMediaRange> range,
    std::uint64_t bytes, std::uint64_t checksum, std::size_t budget, PreparedPackSamples* out,
    std::uint64_t* artifactHash) {
    if (!codec_) return VN_CAPABILITY_UNAVAILABLE;
    VorbisPrepareResult result;
    auto stream = VorbisStreamMedia::Prepare(*codec_, *range->source, range->blobOffset, bytes, checksum, budget, result, artifactHash);
    if (!stream) return result == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
    const auto& media = stream->Media();
    if (media.frames != range->frameCount || media.channels != range->channelCount ||
        media.sampleRate != range->sampleRate || media.loopStart != range->loop.startFrame ||
        media.loopEnd != range->loop.endFrame) return VN_BAD_PACK;
    range->chunkFrames = media.seekGranularity;
    range->contentRevision = media.revision;
    range->vorbis = std::move(stream);
    return PreparePackRangeSamples(id, std::move(range), out);
}

VnResult PCMRegistry::PrepareResidentVorbis(VnSoundId soundId, std::vector<std::uint8_t> bytes,
    std::size_t budget, PreparedPackSamples* out, const std::uint64_t* verifiedChecksum) {
    if (!codec_) return VN_CAPABILITY_UNAVAILABLE;
    return PrepareVorbisSamples(soundId, *codec_, std::move(bytes), budget, out, true, verifiedChecksum);
}

VnResult PCMRegistry::PrepareVorbisSamples(VnSoundId soundId, VorbisCodec& codec,
    std::vector<std::uint8_t> bytes, std::size_t budget, PreparedPackSamples* out, bool packFormat,
    const std::uint64_t* verifiedChecksum) {
    if (!out || out->IsPrepared()) return VN_INVALID_ARG;
    VorbisPrepareResult result;
    auto source = VorbisResident::Prepare(codec, std::move(bytes), budget, result, packFormat, verifiedChecksum);
    if (!source) return result == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY :
        result == VorbisPrepareResult::Unsupported && !packFormat ? VN_CAPABILITY_UNAVAILABLE : VN_BAD_PACK;
    auto entry = std::make_shared<Entry>();
    entry->view = source->View(); entry->view.useCount = &entry->uses;
    entry->encoded = std::move(source);
    out->m_soundId = soundId; out->m_entry = std::move(entry);
    return VN_OK;
}

#if HARKEN_ENGINE_DEV
VnResult PCMRegistry::PublishResidentVorbis(PreparedPackSamples& samples) {
    const auto soundId = samples.SoundId();
    const auto cookie = CookieOf(soundId);
    if (cookie && HasRetired(soundId)) return VN_IN_USE;
    PackReferenceRegistration registration{};
    registration.soundId = soundId;
    registration.samples = &samples;
    PreparedPackMutation mutation;
    const auto result = PreparePackMutation(&registration, 1, cookie ? 1 : 0, &mutation);
    if (result != VN_OK) return result;
    if (cookie) {
        m_retired.reserve(m_retired.size() + 1);
        RetiredGeneration old;
        if (!ExtractRetiring(soundId, cookie, &old)) return VN_IN_USE;
        if (!old.Drained()) m_retired.push_back(std::move(old));
    }
    CommitPreparedPackMutation(&mutation);
    return VN_OK;
}
#endif

VnResult PCMRegistry::PreparePackRangeSamples(VnSoundId soundId,
    std::shared_ptr<const PackMediaRange> range, PreparedPackSamples* out,
    const PreparedPackSamples* provenEqual) {
    if (!out || out->IsPrepared() || !range) return VN_INVALID_ARG;
    if (!range->external && (!range->source || !range->channelCount || range->channelCount > kMaxChannels ||
        !range->frameCount || !range->sampleRate || (!range->vorbis && !range->smf &&
        range->chunkChecksums.size() != PackMediaChunkCount(range->frameCount, range->chunkFrames))))
        return VN_INVALID_ARG;
    if (provenEqual != nullptr) {
        if (!provenEqual->IsPrepared() || provenEqual->m_soundId != soundId ||
            provenEqual->m_entry->cookie != 0)
            return VN_INVALID_ARG;
        out->m_soundId = soundId;
        out->m_entry = provenEqual->m_entry;
        return VN_OK;
    }
    auto entry = std::make_shared<Entry>();
    entry->view.useCount = &entry->uses;
    entry->range = std::move(range);
    out->m_soundId = soundId;
    out->m_entry = std::move(entry);
    return VN_OK;
}

VnResult PCMRegistry::PrepareResidentUpgrade(VnSoundId soundId, const PackReference& reference,
                                             PreparedResidentUpgrade* out, detail::PackDecodeCharge& charge) {
    if (out == nullptr || out->IsPrepared() || !reference.Valid()) return VN_INVALID_ARG;
    const auto& target = reference.entry_;
    const auto range = target->range;
    if (target->view.Valid() || range == nullptr || range->external) return VN_INVALID_ARG;
    if (range->vorbis || (range->smf && range->smf->info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT)) {
        const auto length = range->smf ? range->smf->payload->ByteCount()
                                       : range->vorbis->prefixBytes + range->vorbis->Media().packetBytes;
        const auto& budget = charge.Budget();
        const auto available = budget ? std::min<std::uint64_t>(SIZE_MAX, budget->limit - budget->live) : SIZE_MAX;
        if (length > available) return VN_PACK_RESIDENT_CAPACITY;
        std::vector<std::uint8_t> blob(static_cast<std::size_t>(length));
        const auto checksum = range->smf ? range->smf->payloadChecksum : range->contentRevision;
        if (ReadStreamBytes(*range->source, range->blobOffset, blob.data(), blob.size(), {}) != StreamReadStatus::Ok ||
            Fnv1a64(blob.data(), blob.size()) != checksum) return VN_BAD_PACK;
        PreparedPackSamples prepared;
        const auto result = PrepareResidentVorbis(soundId, std::move(blob), static_cast<std::size_t>(available),
                                                  &prepared, &checksum);
        if (result != VN_OK) return result;
        const auto& encoded = prepared.m_entry->encoded;
        const auto shared = range->vorbis && &encoded->Settings() == &range->vorbis->Settings() ? encoded->Settings().Bytes() : 0;
        charge.Add(encoded->ResidentBytes() - shared);
        out->m_encoded = std::move(prepared.m_entry->encoded);
        out->m_target = target;
        return VN_OK;
    }
    charge.Add(detail::DecodeBytes(range->frameCount, range->channelCount * sizeof(float)));
    const auto count = static_cast<std::size_t>(range->frameCount) * range->channelCount;
    if (PcmRegisterFaultForTests() == PcmRegisterFault::SampleBacking) throw std::bad_alloc{};
    detail::PcmSampleBuffer samples;
    samples.get_deleter().format = PcmSampleFormat::Float32;
    samples.reset(new float[count]);
    std::vector<float> staging;
    auto* destination = static_cast<float*>(samples.get());
    const auto chunks = PackMediaChunkCount(range->frameCount, range->chunkFrames);
    for (std::uint32_t chunk = 0; chunk < chunks; ++chunk) {
        if (!ReadVerifiedPackMediaChunk(*range, chunk, staging)) return VN_BAD_PACK;
        const std::uint64_t first = static_cast<std::uint64_t>(chunk) * range->chunkFrames;
        const auto valid = static_cast<std::size_t>(
            std::min<std::uint64_t>(range->chunkFrames, range->frameCount - first));
        for (std::uint32_t ch = 0; ch < range->channelCount; ++ch)
            std::memcpy(destination + static_cast<std::size_t>(ch) * range->frameCount + first,
                        staging.data() + static_cast<std::size_t>(ch) * range->chunkFrames,
                        valid * sizeof(float));
    }
    out->m_target = target;
    out->m_samples = std::move(samples);
    return VN_OK;
}

void PCMRegistry::CommitResidentUpgrade(PreparedResidentUpgrade* prepared) noexcept {
    assert(prepared != nullptr && prepared->IsPrepared());
    if (prepared == nullptr || !prepared->IsPrepared()) return;
    Entry& entry = *prepared->m_target;
    const PackMediaRange& range = *entry.range;
    if (prepared->m_encoded) {
        entry.encoded = std::move(prepared->m_encoded);
        entry.view = entry.encoded->View();
        entry.view.useCount = &entry.uses;
        *prepared = {};
        return;
    }
    entry.ownedSamples = std::move(prepared->m_samples);
    PCMView& view = entry.view;
    view.channelCount = range.channelCount;
    view.sampleRate = range.sampleRate;
    view.frames = range.frameCount;
    view.contentRevision = range.contentRevision;
    view.loop = range.loop;
    view.stride = 1;
    view.sampleFormat = PcmSampleFormat::Float32;
    for (std::uint32_t ch = 0; ch < range.channelCount; ++ch)
        view.channels[ch] = static_cast<const float*>(entry.ownedSamples.get()) +
                            static_cast<std::size_t>(ch) * range.frameCount;
    *prepared = PreparedResidentUpgrade{};
}

VnResult PCMRegistry::BeginChargedPackSamples(VnSoundId id, const VnPCMDesc& shape,
    PackSampleBuilder& builder, PcmLoopRegion loop, detail::PackDecodeCharge& storage) {
    const auto bytes = detail::DecodeBytes(shape.frames, shape.channels * sizeof(float));
    if (bytes > SIZE_MAX) return VN_PACK_RESIDENT_CAPACITY;
    if (!CanStoreCompactSamples(static_cast<std::size_t>(bytes) / sizeof(float),
                                detail::StablePageReservation::SystemPageBytes())) storage.Add(bytes);
    return BeginPackSamples(id, &shape, &builder, loop);
}

VnResult PCMRegistry::BeginPackSamples(
    VnSoundId soundId, const VnPCMDesc* shape, PackSampleBuilder* out,
    PcmLoopRegion loop, const PreparedPackSamples* equalCandidate) {
    if (out == nullptr || out->m_entry != nullptr) return VN_INVALID_ARG;
    const VnResult valid = ValidateDescShape(shape);
    if (valid != VN_OK || shape->policy != VN_PCM_POLICY_COPY ||
        ((loop.startFrame != 0 || loop.endFrame != 0) &&
         (loop.startFrame >= loop.endFrame || loop.endFrame > shape->frames)))
        return VN_INVALID_ARG;
    PackSampleBuilder builder;
    auto entry = std::make_shared<Entry>();
    entry->view.channelCount = shape->channels;
    entry->view.sampleRate = shape->sampleRate;
    entry->view.frames = shape->frames;
    entry->view.stride = shape->layout == VN_PCM_LAYOUT_PLANAR ? 1 : shape->channels;
    entry->view.loop = loop;
    entry->view.useCount = &entry->uses;
    builder.m_soundId = soundId;
    builder.m_count = static_cast<std::size_t>(shape->frames) * shape->channels;
    builder.m_entry = std::move(entry);
    if (equalCandidate != nullptr && equalCandidate->IsPrepared() &&
        equalCandidate->m_soundId == soundId && equalCandidate->m_entry->cookie == 0) {
        const auto& candidate = equalCandidate->m_entry->view;
        const auto& target = builder.m_entry->view;
        if (candidate.encoded == nullptr && candidate.sampleRate == target.sampleRate &&
            candidate.channelCount == target.channelCount &&
            candidate.frames == target.frames && candidate.stride == target.stride &&
            candidate.loop.startFrame == loop.startFrame && candidate.loop.endFrame == loop.endFrame)
            builder.m_equalCandidate = equalCandidate->m_entry;
    }
    if (builder.m_equalCandidate == nullptr) {
        const auto result = builder.PrepareStorage();
        if (result != VN_OK) return result;
    }
    *out = std::move(builder);
    return VN_OK;
}

VnResult PCMRegistry::PackSampleBuilder::PrepareStorage() {
    m_status = VN_BACKPRESSURE;
    if (PcmRegisterFaultForTests() == PcmRegisterFault::SampleBacking)
        throw std::bad_alloc{};
    auto& storage = m_entry->ownedSamples;
    const auto pageBytes = detail::StablePageReservation::SystemPageBytes();
    if (CanStoreCompactSamples(m_count, pageBytes)) {
        auto& pages = storage.get_deleter().pages;
        pages = std::make_unique<detail::StablePageReservation>();
        if (!pages->Reserve(PackSampleReservationBytes(m_count * sizeof(float)), alignof(float))) {
            m_reservationUnavailable = true;
            return m_status = VN_BACKPRESSURE;
        }
        storage.reset(pages->Address());
        m_entry->view.sampleFormat = PcmSampleFormat::ExactInt16;
    } else {
        storage.reset(new float[m_count]);
    }
    return m_status = VN_OK;
}

VnResult PCMRegistry::PackSampleBuilder::Append(const float* samples, std::size_t count) {
    return Append(samples, count, nullptr);
}

VnResult PCMRegistry::PackSampleBuilder::Append(const float* samples, std::size_t count,
                                                detail::PackDecodeCharge* staging) {
    if (m_entry == nullptr) return VN_INVALID_ARG;
    if (m_status != VN_OK) return m_status;
    if (count > m_count - m_written || (count != 0 && samples == nullptr))
        return m_status = VN_INVALID_ARG;
    if (count == 0) return VN_OK;
    std::size_t finiteIndex = 0;
#if HARKEN_PCM_HAS_SSE2
    const __m128i exponentMask = _mm_set1_epi32(0x7f800000);
    for (; count - finiteIndex >= 4; finiteIndex += 4) {
        const __m128i bits = _mm_castps_si128(_mm_loadu_ps(samples + finiteIndex));
        const __m128i invalid = _mm_cmpeq_epi32(_mm_and_si128(bits, exponentMask), exponentMask);
        if (_mm_movemask_epi8(invalid) != 0) return m_status = VN_INVALID_ARG;
    }
#endif
    for (; finiteIndex < count; ++finiteIndex) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, samples + finiteIndex, sizeof(bits));
        if ((bits & 0x7f800000u) == 0x7f800000u) return m_status = VN_INVALID_ARG;
    }
    if (m_equalCandidate != nullptr) {
        const auto readPhysical = [](const PCMView& view, std::size_t index) {
            const auto channel = static_cast<std::uint32_t>(view.stride == 1
                ? index / view.frames : index % view.channelCount);
            const auto frame = view.stride == 1 ? index % view.frames : index / view.channelCount;
            return view.ReadSample(channel, frame);
        };
        bool equal = true;
        for (std::size_t i = 0; i < count; ++i) {
            const float sample = readPhysical(m_equalCandidate->view, m_written + i);
            if (std::memcmp(&sample, samples + i, sizeof(sample)) != 0) {
                equal = false;
                break;
            }
        }
        if (equal) {
            m_written += count;
            return VN_OK;
        }
        const auto candidate = std::move(m_equalCandidate);
        const auto prefix = m_written;
        m_written = 0;
        const auto prepared = PrepareStorage();
        if (prepared != VN_OK) return prepared;
        float restored[256];
        while (m_written < prefix) {
            const auto remaining = prefix - m_written;
            const auto step = remaining < 256 ? remaining : 256;
            for (std::size_t i = 0; i < step; ++i)
                restored[i] = readPhysical(candidate->view, m_written + i);
            const auto result = Store(restored, step, staging);
            if (result != VN_OK) return result;
        }
    }
    return Store(samples, count, staging);
}

VnResult PCMRegistry::PackSampleBuilder::Store(const float* samples, std::size_t count,
                                               detail::PackDecodeCharge* staging) {
    auto& storage = m_entry->ownedSamples;
    auto& view = m_entry->view;
    const bool expand = view.sampleFormat == PcmSampleFormat::ExactInt16 &&
                        !IsExactInt16Span(samples, count);
    const bool compact = view.sampleFormat == PcmSampleFormat::ExactInt16 && !expand;
    // This owner must retain the complete final payload. Commit its current
    // representation once, as the ordinary COPY path does, rather than making
    // a system commitment for every bounded input window. Promotion still
    // commits only the additional Float32 pages before expanding the prefix.
    const auto bytes = m_count * (compact ? sizeof(std::int16_t) : sizeof(float));
    if (auto* pages = storage.get_deleter().pages.get()) {
        if (staging && bytes > pages->CommittedBytes()) {
            const auto pageBytes = detail::StablePageReservation::SystemPageBytes();
            const auto target = detail::DecodeBytes(1 + (bytes - 1) / pageBytes, pageBytes);
            staging->Add(target - pages->CommittedBytes());
        }
        if (!pages->CommitThrough(bytes)) return m_status = VN_BACKPRESSURE;
    }
    auto* destination = static_cast<std::uint8_t*>(storage.get());
    if (expand) {
        for (std::size_t i = m_written; i != 0; --i) {
            std::int16_t value = 0;
            std::memcpy(&value, destination + (i - 1) * sizeof(value), sizeof(value));
            const float restored = static_cast<float>(value) * 0x1p-15f;
            std::memcpy(destination + (i - 1) * sizeof(float), &restored, sizeof(restored));
        }
        view.sampleFormat = PcmSampleFormat::Float32;
    }
    if (compact) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto value = static_cast<std::int16_t>(samples[i] * 0x1p15f);
            std::memcpy(destination + (m_written + i) * sizeof(value), &value, sizeof(value));
        }
    } else {
        std::memcpy(destination + m_written * sizeof(float), samples, count * sizeof(float));
    }
    m_written += count;
    return VN_OK;
}

void PCMRegistry::PackSampleBuilder::PrepareSampleView() noexcept {
    auto& view = m_entry->view;
    auto& storage = m_entry->ownedSamples;
    storage.get_deleter().format = view.sampleFormat;
    if (storage.get_deleter().pages != nullptr) {
        if (view.sampleFormat == PcmSampleFormat::ExactInt16)
            ::new (storage.get()) std::int16_t[m_count];
        else
            ::new (storage.get()) float[m_count];
    }
    VnPCMDesc shape{};
    shape.channels = view.channelCount;
    shape.frames = view.frames;
    shape.layout = view.stride == 1 ? VN_PCM_LAYOUT_PLANAR : VN_PCM_LAYOUT_INTERLEAVED;
    SetSamplePointers(view, shape, storage);
}

void PCMRegistry::PackSampleBuilder::MoveCompleted(PreparedPackSamples* out) noexcept {
    out->m_soundId = m_soundId;
    out->m_entry = std::move(m_entry);
}

VnResult PCMRegistry::PackSampleBuilder::Complete(PreparedPackSamples* out) {
    if (out == nullptr || out->IsPrepared() || m_entry == nullptr || m_written != m_count)
        return VN_INVALID_ARG;
    if (m_status != VN_OK) return m_status;
    if (m_equalCandidate != nullptr) {
        out->m_soundId = m_soundId;
        out->m_entry = std::move(m_equalCandidate);
        m_entry.reset();
        return VN_OK;
    }
    PrepareSampleView();
    auto& view = m_entry->view;
    const MediaPcmContentRevisionInputV1 input{view.sampleRate, view.channelCount,
        view.frames, nullptr, view.stride, view.loop.startFrame, view.loop.endFrame};
    auto hash = detail::BeginMediaPcmRevisionV1(input);
    for (std::uint64_t frame = 0; frame < view.frames; ++frame) {
        for (std::uint32_t ch = 0; ch < view.channelCount; ++ch) {
            const float sample = view.ReadSample(ch, frame);
            std::uint32_t bits = 0;
            if (!detail::ReadMediaPcmRevisionBitsV1(&sample, 0, &bits))
                return m_status = VN_INVALID_ARG;
            hash.AddU32(bits);
        }
    }
    view.contentRevision = detail::FinishMediaPcmRevisionV1(hash, input);
    MoveCompleted(out);
    return VN_OK;
}

bool PCMRegistry::PackSampleBuilder::TryCompletePair(PackSampleBuilder& following,
    PreparedPackSamples* firstOut, PreparedPackSamples* followingOut,
    VnResult (&results)[2]) {
    if (this == &following || firstOut == nullptr || followingOut == nullptr ||
        firstOut == followingOut || firstOut->IsPrepared() || followingOut->IsPrepared() ||
        m_entry == nullptr || following.m_entry == nullptr ||
        m_equalCandidate != nullptr || following.m_equalCandidate != nullptr ||
        m_status != VN_OK || following.m_status != VN_OK ||
        m_written != m_count || following.m_written != following.m_count ||
        m_entry->view.frames != following.m_entry->view.frames ||
        m_entry->view.channelCount != following.m_entry->view.channelCount) return false;
    PrepareSampleView();
    following.PrepareSampleView();
    auto& first = m_entry->view;
    auto& second = following.m_entry->view;
    const MediaPcmContentRevisionInputV1 firstInput{first.sampleRate, first.channelCount,
        first.frames, nullptr, first.stride, first.loop.startFrame, first.loop.endFrame};
    const MediaPcmContentRevisionInputV1 secondInput{second.sampleRate, second.channelCount,
        second.frames, nullptr, second.stride, second.loop.startFrame, second.loop.endFrame};
    std::uint64_t revisions[2]{};
    bool valid[2]{};
    detail::ComputeMediaPcmRevisionPairV1(firstInput, secondInput,
        [&](std::uint32_t channel, std::uint64_t frame, std::uint32_t* bits) {
            const auto sample = first.ReadSample(channel, frame);
            return detail::ReadMediaPcmRevisionBitsV1(&sample, 0, bits);
        },
        [&](std::uint32_t channel, std::uint64_t frame, std::uint32_t* bits) {
            const auto sample = second.ReadSample(channel, frame);
            return detail::ReadMediaPcmRevisionBitsV1(&sample, 0, bits);
        }, revisions, valid);
    results[0] = valid[0] ? VN_OK : VN_INVALID_ARG;
    results[1] = valid[1] ? VN_OK : VN_INVALID_ARG;
    if (valid[0]) { first.contentRevision = revisions[0]; MoveCompleted(firstOut); }
    else m_status = results[0];
    if (valid[1]) { second.contentRevision = revisions[1]; following.MoveCompleted(followingOut); }
    else following.m_status = results[1];
    return true;
}

VnResult PCMRegistry::PreparePackMutation(
    const PackReferenceRegistration* registrations,
    std::size_t registrationCount, std::size_t retiringCount,
    PreparedPackMutation* out) {
    if (out == nullptr ||
        (registrationCount != 0 && registrations == nullptr) ||
        retiringCount > m_entries.size()) {
        return VN_INVALID_ARG;
    }
    *out = PreparedPackMutation{};

    PreparedPackMutation prepared;
    prepared.m_staged.reserve(registrationCount);
    prepared.m_references.reserve(registrationCount);
    const auto append = [&](const PackReferenceRegistration& registration, std::shared_ptr<Entry> entry) {
        if (registration.publishCurrent && !prepared.m_staged.emplace(registration.soundId, entry).second)
            return false;
        prepared.m_references.push_back(MakeReference(entry));
        return true;
    };
    std::uint64_t nextCookie = m_nextCookie;
    std::uint64_t followingRevision = 0;
    bool followingComputed = false;
    bool followingValid = false;
    for (std::size_t i = 0; i < registrationCount; ++i) {
        const PackReferenceRegistration& registration = registrations[i];
        if (registration.samples != nullptr) {
            auto& samples = *registration.samples;
            if (!samples.IsPrepared() || samples.m_soundId != registration.soundId ||
                samples.m_entry->cookie != 0)
                return VN_INVALID_ARG;
            if (PcmRegisterFaultForTests() == PcmRegisterFault::MapCommit)
                throw std::bad_alloc{};
            auto entry = std::move(samples.m_entry);
            if (registration.identity.Valid()) entry->cookie = registration.identity.Cookie();
            else {
                if (nextCookie == 0) nextCookie = 1;
                entry->cookie = nextCookie++;
            }
            if (!append(registration, std::move(entry))) return VN_IN_USE;
            continue;
        }
        if (registration.identity.Valid()) {
            if (!append(registration, registration.identity.entry_)) return VN_IN_USE;
            continue;
        }
        if (registration.content.Valid()) {
            auto entry = std::make_shared<Entry>();
            const auto& source = registration.content.entry_;
            entry->view = source->view;
            entry->range = source->range;
            entry->encoded = source->encoded;
            entry->contentOwner = source->contentOwner ? source->contentOwner : source;
            if (nextCookie == 0) nextCookie = 1;
            entry->cookie = nextCookie++;
            if (!append(registration, std::move(entry))) return VN_IN_USE;
            continue;
        }
        const VnResult valid = ValidateDesc(&registration.desc);
        if (valid != VN_OK) {
            return valid;
        }
        std::uint64_t contentRevision = 0;
        bool revisionComputed = false;
        bool revisionValid = false;
        if (followingComputed) {
            contentRevision = followingRevision;
            revisionValid = followingValid;
            followingComputed = false;
            revisionComputed = true;
        } else if (registrationCount - i > 1 &&
                   registration.desc.policy == VN_PCM_POLICY_COPY &&
                   registration.desc.layout == VN_PCM_LAYOUT_PLANAR &&
                   registration.desc.channels <= 2) {
            const auto& next = registrations[i + 1];
            if (next.samples == nullptr && next.desc.policy == VN_PCM_POLICY_COPY &&
                next.desc.layout == VN_PCM_LAYOUT_PLANAR &&
                next.desc.channels == registration.desc.channels &&
                next.desc.frames == registration.desc.frames &&
                ValidateDesc(&next.desc) == VN_OK) {
                const MediaPcmContentRevisionInputV1 first{
                    registration.desc.sampleRate, registration.desc.channels,
                    registration.desc.frames, registration.desc.samplesPlanar, 1,
                    registration.loop.startFrame, registration.loop.endFrame};
                const MediaPcmContentRevisionInputV1 second{
                    next.desc.sampleRate, next.desc.channels, next.desc.frames,
                    next.desc.samplesPlanar, 1, next.loop.startFrame, next.loop.endFrame};
                std::uint64_t revisions[2]{};
                bool validRevisions[2]{};
                if (TryComputeMediaPcmContentRevisionPairV1(
                        first, second, revisions, validRevisions)) {
                    contentRevision = revisions[0];
                    revisionValid = validRevisions[0];
                    revisionComputed = true;
                    followingRevision = revisions[1];
                    followingValid = validRevisions[1];
                    followingComputed = true;
                }
            }
        }
        if (!revisionComputed)
            revisionValid = ComputeContentRevision(
                registration.desc, &contentRevision, registration.loop);
        if (!revisionValid) return VN_INVALID_ARG;
        // Consume the following result only at its original validation point.
        // Current allocation, duplicate-id and publication order stay unchanged.
        if (PcmRegisterFaultForTests() == PcmRegisterFault::MapCommit) {
            throw std::bad_alloc{};
        }
        auto owned = std::make_shared<Entry>();
        if (nextCookie == 0) {
            nextCookie = 1;
        }
        Entry& entry = *owned;
        entry.ownedSamples = StageSamples(registration.desc);
        entry.cookie = nextCookie++;
        entry.view.channelCount = registration.desc.channels;
        entry.view.sampleRate = registration.desc.sampleRate;
        entry.view.frames = registration.desc.frames;
        entry.view.contentRevision = contentRevision;
        entry.view.loop = registration.loop;
        entry.view.useCount = &entry.uses;
        SetSamplePointers(entry.view, registration.desc, entry.ownedSamples);
        if (!append(registration, std::move(owned))) return VN_IN_USE;
    }

    const std::size_t successorCount =
        m_entries.size() - retiringCount + prepared.m_staged.size();
    m_entries.reserve(successorCount);
    prepared.m_owner = this;
    prepared.m_nextCookie = nextCookie;
    *out = std::move(prepared);
    return VN_OK;
}

void PCMRegistry::CommitPreparedPackMutation(
    PreparedPackMutation* prepared) noexcept {
    assert(prepared != nullptr && prepared->m_owner == this);
    if (prepared == nullptr || prepared->m_owner != this) {
        return;
    }
    for (auto it = prepared->m_staged.begin();
         it != prepared->m_staged.end();) {
        auto node = prepared->m_staged.extract(it++);
        const auto inserted = m_entries.insert(std::move(node));
        assert(inserted.inserted);
        (void)inserted;
    }
    m_nextCookie = prepared->m_nextCookie;
    prepared->m_owner = nullptr;
}

void PCMRegistry::ReinsertRetired(RetiredGeneration&& generation) {
    m_entries.insert(std::move(generation.m_node));
}

void PCMRegistry::SweepRetired() {
    std::erase_if(m_retired, [](const RetiredGeneration& generation) {
        return generation.Drained();
    });
}

bool PCMRegistry::HasRetired(VnSoundId soundId) const {
    for (const RetiredGeneration& g : m_retired) {
        if (g.SoundId() == soundId) {
            return true;
        }
    }
    return false;
}

PCMRegistry::PackReference PCMRegistry::ReferenceOf(
    VnSoundId soundId, std::uint64_t expectedCookie) const noexcept {
    PackReference result;
    const auto it = m_entries.find(soundId);
    if (it != m_entries.end() && it->second->cookie == expectedCookie) {
        result.entry_ = it->second;
    }
    return result;
}

std::uint64_t PCMRegistry::CookieOf(VnSoundId soundId) const {
    auto it = m_entries.find(soundId);
    return it != m_entries.end() ? it->second->cookie : 0;
}

PCMView PCMRegistry::Lookup(VnSoundId soundId) const {
    auto it = m_entries.find(soundId);
    if (it == m_entries.end()) {
        return PCMView{};
    }
    return it->second->view;
}

} // namespace harken
