#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/core/detail/PackDecodeBudget.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/VorbisDecoder.h"

namespace harken {
VnResult PrepareRuntimeMediaRange(VorbisCodec* codec, const RuntimeMedia& media, std::size_t budget,
                         std::shared_ptr<const PackMediaRange>& out, bool metadataOnly) {
    if (!media.payload) return VN_BAD_PACK;
    if (media.metadataBytes > budget) return VN_PACK_RESIDENT_CAPACITY;
    auto range = std::make_shared<PackMediaRange>();
    range->runtimeMedia = std::make_shared<RuntimeMedia>(media);
    range->source = media.payload;
    range->sampleRate = media.info.sampleRate;
    range->channelCount = media.info.channelCount;
    range->frameCount = media.info.frameCount;
    range->loop = {media.info.loopStartFrame, media.info.loopEndFrame};
    range->packFlags = range->loop.endFrame ? HK_PACK_MEDIA_FLAG_LOOPABLE : 0;
    range->contentRevision = media.metadataHash ? media.metadataHash : 1;
    range->chunkFrames = media.pcmChunkFrames;
    if (media.info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
        if (!codec) return VN_CAPABILITY_UNAVAILABLE;
        range->chunkFrames = HK_PACK_VORBIS_SEEK_GRAIN;
        if (!metadataOnly) {
            VorbisPrepareResult result;
            range->vorbis = VorbisStreamMedia::PrepareRuntimeMedia(*codec, media, budget - media.metadataBytes, result);
            if (!range->vorbis) return result == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
        }
    }
    out = std::move(range);
    return VN_OK;
}

VnResult PrepareRuntimeMediaResident(PCMRegistry& registry, VnSoundId id, const RuntimeMedia& media,
                            PCMRegistry::PreparedPackSamples& out, detail::PackDecodeCharge& staging) try {
    if (!media.payload || out.IsPrepared()) return VN_INVALID_ARG;
    const auto& info = media.info;
    const auto& budget = staging.Budget();
    const auto available = budget ? budget->limit - budget->live : UINT64_MAX;
    detail::PackDecodeCharge storage(budget);
    PCMRegistry::PreparedPackSamples prepared;
    if (info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
        const auto size = media.payload->ByteCount();
        if (size > available || size > SIZE_MAX) return VN_PACK_RESIDENT_CAPACITY;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        if (ReadStreamBytes(*media.payload, 0, bytes.data(), bytes.size(), {}) != StreamReadStatus::Ok ||
            Fnv1a64(bytes.data(), bytes.size()) != media.payloadChecksum) return VN_BAD_PACK;
        const auto status = registry.PrepareResidentVorbis(id, std::move(bytes),
            static_cast<std::size_t>(std::min<std::uint64_t>(available, SIZE_MAX)), &prepared, &media.payloadChecksum);
        if (status != VN_OK) return status;
        const auto view = prepared.View();
        if (view.frames != info.frameCount || view.sampleRate != info.sampleRate ||
            view.channelCount != info.channelCount || view.loop.startFrame != info.loopStartFrame ||
            view.loop.endFrame != info.loopEndFrame) return VN_BAD_PACK;
        storage.Add(view.encoded->ResidentBytes());
    } else {
        const auto bytes = detail::DecodeBytes(info.frameCount, info.channelCount * sizeof(float));
        const auto chunkSamples = std::size_t(media.pcmChunkFrames) * info.channelCount;
        if (bytes > SIZE_MAX || chunkSamples == 0) return VN_BAD_PACK;
        detail::PackDecodeCharge scratch(budget);
        scratch.Add(2 * chunkSamples * sizeof(float));
        VnPCMDesc shape{};
        shape.structSize = sizeof(shape);
        shape.policy = VN_PCM_POLICY_COPY;
        shape.layout = VN_PCM_LAYOUT_INTERLEAVED;
        shape.channels = info.channelCount;
        shape.sampleRate = info.sampleRate;
        shape.frames = info.frameCount;
        PCMRegistry::PackSampleBuilder builder;
        auto result = registry.BeginChargedPackSamples(id, shape, builder, {info.loopStartFrame, info.loopEndFrame}, storage);
        if (result != VN_OK) return result;
        std::vector<float> planes(chunkSamples), interleaved(chunkSamples);
        std::uint64_t hash = kFnv1a64OffsetBasis;
        for (std::uint64_t frame = 0; frame < info.frameCount; frame += media.pcmChunkFrames) {
            result = ReadRuntimeMediaPcmChunk(media, static_cast<std::uint32_t>(frame / media.pcmChunkFrames), planes);
            if (result != VN_OK) return result;
            if constexpr (std::endian::native == std::endian::little)
                hash = Fnv1a64(planes.data(), chunkSamples * sizeof(float), hash);
            else {
                std::uint8_t word[4];
                for (const float sample : planes) {
                    StoreLE32(word, std::bit_cast<std::uint32_t>(sample));
                    hash = Fnv1a64(word, sizeof(word), hash);
                }
            }
            const auto valid = std::min<std::uint64_t>(info.frameCount - frame, media.pcmChunkFrames);
            for (unsigned f = 0; f < valid; ++f)
                for (unsigned ch = 0; ch < info.channelCount; ++ch)
                    interleaved[f * info.channelCount + ch] = planes[ch * media.pcmChunkFrames + f];
            result = builder.Append(interleaved.data(), static_cast<std::size_t>(valid) * info.channelCount, &storage);
            if (result != VN_OK) return result;
        }
        if (hash != media.payloadChecksum) return VN_BAD_PACK;
        result = builder.Complete(&prepared);
        if (result != VN_OK) return result;
    }
    prepared.SetRuntimeMediaRevision(media.metadataHash ? media.metadataHash : 1);
    staging.Merge(std::move(storage));
    out = std::move(prepared);
    return VN_OK;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
} catch (const std::bad_alloc&) {
    return VN_OUT_OF_MEMORY;
}
}
