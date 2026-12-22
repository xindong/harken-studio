#include "harken/core/LogicAllocCheckpoint.h"
#include <harken/Harken.h>

#include "HarkenApiInternal.h"
#include "CallbackByteSource.h"
#include "schedule/TimelineWorker.h"

#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/Utf8Path.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/RuntimeMedia.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/param/VariableService.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using namespace harken;

// These readers use caller-owned inputs and local state only. A provider
// may run for many audio blocks and may even replace the engine. Keep its
// acquire, decode and release outside the timeline's critical section.
template<class Operation>
VnResult InvokeInspection(Operation&& operation) noexcept {
    std::unique_lock lock(harken::detail::TimelineControlMutex());
    harken::detail::ApiCallScope scope;
    lock.unlock();
    const auto result = harken::detail::CaptureApiResult(operation);
    lock.lock();
    return harken::detail::ResolveApiResult(result, scope.Failure());
}

std::filesystem::path PackDirectorySpelling(const std::filesystem::path& path) {
    auto directory = path.root_path();
    for (const auto& component : path.relative_path()) {
        if (!component.empty() && component != ".") directory /= component;
    }
    return directory.make_preferred();
}

#ifdef _WIN32
bool DiskSpelling(const std::filesystem::path& directory, std::filesystem::path& name) {
    if (name.empty()) return true;
    WIN32_FIND_DATAW data{};
    const auto found = FindFirstFileW((directory / name).c_str(), &data);
    if (found == INVALID_HANDLE_VALUE) return false;
    FindClose(found);
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        CompareStringOrdinal(name.c_str(), -1, data.cFileName, -1, TRUE) != CSTR_EQUAL) return false;
    name = data.cFileName;
    return true;
}

bool SamePackRoot(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    if (root == candidate) return true;
    if (CompareStringOrdinal(root.c_str(), -1, candidate.c_str(), -1, TRUE) != CSTR_EQUAL)
        return false;
    // Case-sensitive Windows directories can contain both spellings.
    std::error_code error;
    return std::filesystem::equivalent(root, candidate, error);
}
#endif

VnResult OpenDirectoryPack(const char* root, const char* path, std::shared_ptr<const StreamByteSource>& file) {
    std::filesystem::path directory, absolute;
    if (!TryMakeUtf8Path(root, &directory) || !directory.is_absolute() ||
        !TryMakeUtf8Path(path, &absolute) || !absolute.is_absolute()) return VN_INVALID_ARG;
    directory = PackDirectorySpelling(directory);
    absolute = PackDirectorySpelling(absolute.parent_path()) / absolute.filename();
#ifdef _WIN32
    auto parent = absolute.parent_path();
    if (!SamePackRoot(directory, parent)) {
        parent = parent.parent_path();
        if (!SamePackRoot(directory, parent)) return VN_PACK_PATH_ESCAPE;
    }
    const auto relative = absolute.lexically_relative(parent);
#else
    const auto relative = absolute.lexically_relative(directory);
#endif
    auto language = relative.parent_path();
    auto name = relative.filename();
    if (relative.empty() || name.empty() || name == "." || name == ".." || language == "." ||
        language == ".." || language != language.filename()) return VN_PACK_PATH_ESCAPE;
#ifdef _WIN32
    // The containment check compares the final handle path using the filesystem's spelling.
    directory = directory.lexically_normal();
    if (directory.has_relative_path() && !directory.has_filename()) directory = directory.parent_path();
    auto rootName = directory.filename();
    std::error_code error;
    directory = std::filesystem::canonical(directory.parent_path(), error);
    if (error || !DiskSpelling(directory, rootName)) return VN_PACK_PROVIDER_FAILED;
    directory /= rootName;
    if (!DiskSpelling(directory, language) || !DiskSpelling(directory / language, name))
        return VN_PACK_PROVIDER_FAILED;
#endif
    file = OpenContainedMediaSource(directory, language, name);
    return file ? VN_OK : VN_PACK_PROVIDER_FAILED;
}

VnResult ReadEmbeddedMediaFacts(const std::shared_ptr<const StreamByteSource>& source, PackCanonicalImage& image) {
    std::map<std::uint64_t, RuntimeMediaInfo> facts;
    for (auto& row : image.media) {
        if (row.blobBytes == 0) continue;
        auto [entry, first] = facts.try_emplace(row.blobOffset);
        if (first) {
            RuntimeMedia media;
            const auto result = OpenRuntimeMedia(source, row.blobOffset, row.blobBytes,
                static_cast<std::size_t>(source->ByteCount()), media);
            if (result != VN_OK) return result == VN_BAD_STREAM_FILE ? VN_BAD_PACK : result;
            if (media.metadataHash != row.blobChecksum) return VN_BAD_PACK;
            entry->second = media.info;
        }
        const auto& info = entry->second;
        row.frameCount = info.frameCount;
        row.sampleRate = info.sampleRate;
        row.channelCount = static_cast<std::uint16_t>(info.channelCount);
        row.loopStartFrame = info.loopStartFrame;
        row.loopEndFrame = info.loopEndFrame;
    }
    return VN_OK;
}

VnResult DecodeBody(const PackCanonicalImage& image, CurrentWorldBodyImage& body) {
    if (!image.hasPartition || image.requirement.storageModelVersion != 2) return VN_PACK_INCOMPATIBLE;
    const auto decoded = body.DecodeWithResult(image.partitionBody.data(), image.partitionBody.size(),
        image.partitionHeader.bodyVintage, CurrentWorldDecodeMode::StrictPackPartition);
    if (decoded == CurrentWorldBodyDecodeResult::Capacity) return VN_PACK_RESIDENT_CAPACITY;
    return decoded == CurrentWorldBodyDecodeResult::Ok && body.ProductionView() != nullptr
        ? VN_OK : VN_BAD_PACK;
}

VnResult Decode(const VnPackByteSpan& span, PackCanonicalImage& image,
                CurrentWorldBodyImage& body, std::uint64_t& hash) {
    const auto parsed = ParsePackCanonicalImage(span.bytes, span.byteCount, &image, &hash);
    return parsed == VN_OK ? DecodeBody(image, body) : parsed;
}

VnResult DecodeFile(const std::shared_ptr<const StreamByteSource>& file, PackCanonicalImage& image, CurrentWorldBodyImage& body, std::uint64_t& hash) {
    PCMRegistry registry;
    std::vector<PCMRegistry::PreparedPackSamples> unused;
    std::uint64_t size = 0;
    bool retryWithBytes = false;
    auto result = ReadPackCanonicalSource(file, registry, &image, &unused, &size,
        &hash, 0, {}, &retryWithBytes, {}, nullptr, true);
    if (result == VN_OK && !image.soundMediaReferences.empty()) return DecodeBody(image, body);
    if (result != VN_OK && !retryWithBytes) return result;
    // Legacy identity and integrity cover the whole artifact, including sample bytes.
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file->ByteCount()));
    if (ReadStreamBytes(*file, 0, bytes.data(), bytes.size(), {}) != StreamReadStatus::Ok) return VN_BAD_PACK;
    return Decode({sizeof(VnPackByteSpan), 0, bytes.data(), bytes.size()}, image, body, hash);
}

bool MainBusGain(const PackCanonicalImage& init, VnObjectId id, float& db) {
    if (id == VnObjectId{}) id = VN_BUS_MASTER;
    for (std::uint32_t visited = 0; visited < init.busDefinitionSnapshotHeader.busCount; ++visited) {
        const auto found = std::find_if(init.busDefinitionBusesV2.begin(), init.busDefinitionBusesV2.end(),
            [&](const auto& row) { return row.busId == id; });
        if (found == init.busDefinitionBusesV2.end()) return false;
        db += found->faderDb + found->outputBusVolumeDb;
        const VnObjectId parent = found->parentId;
        if (id == VN_BUS_MASTER) return parent == VnObjectId{} && std::isfinite(db);
        if (parent == VnObjectId{}) return false;
        id = parent;
    }
    return false;
}

bool HasPitchBinding(const PackCanonicalImage& pack,
    const ResolvedPlayablePropertyCutViewV1& cut) {
    for (const auto& attachment : pack.bindingAttachments) {
        if (attachment.scopeKind != VN_TARGET_SCOPE_VOICE) continue;
        bool inPath = false;
        for (std::uint32_t i = 0; i < cut.pathCount; ++i)
            inPath |= cut.path[i].stableId == attachment.objectId;
        if (!inPath) continue;
        for (const auto& binding : pack.bindingDefinitions)
            if (binding.id == attachment.bindingId && binding.desc.targetId == VN_TARGET_VOICE_PITCH)
                return true;
    }
    return false;
}

void PreviewFacts(const ContainerWorldInstallViewV1& view, const PackCanonicalImage& pack,
    const PackCanonicalImage& init, VnObjectId actionId,
    std::uint32_t& kind, std::vector<VnPackOccurrenceFactV1>& facts) {
    const ActionProgramViewV1* action = nullptr;
    for (std::uint32_t i = 0; i < view.actionCount; ++i)
        if (view.actions[i].actionStableId == actionId) action = &view.actions[i];
    if (action == nullptr || action->stepCount != 1) return;
    const auto& step = action->steps[0];
    if (step.opcode != ActionOpcodeV1::Play) return;
    PlayableRefV1 root{};
    root.stableId = step.target.stableId;
    root.expectedProgramSemanticFingerprint = step.target.expectedProgramSemanticFingerprint;
    const ContainerProgramViewV3* container = nullptr;
    if (step.target.kind == ActionTargetKindV1::Sound) root.kind = PlayableKindV1::Sound;
    else if (step.target.kind == ActionTargetKindV1::Container) {
        root.kind = PlayableKindV1::Container;
        for (std::uint32_t i = 0; i < view.containerCount; ++i)
            if (view.containers[i].containerStableId == root.stableId) container = &view.containers[i];
        if (container == nullptr || container->mode != ContainerModeV1::Random || container->childCount == 0) return;
        for (std::uint32_t i = 0; i < container->childCount; ++i)
            if (container->children[i].playable.kind != PlayableKindV1::Sound) return;
    } else return;
    const auto property = std::find_if(view.playableProperties, view.playableProperties + view.playablePropertyCount,
        [&](const auto& row) { return row.stableId == root.stableId &&
            row.programSemanticFingerprint == root.expectedProgramSemanticFingerprint; });
    if (property == view.playableProperties + view.playablePropertyCount) return;
    root.contentRevision = property->contentRevision;
    root.routeStableId = property->routeStableId;
    root.compatibilityFingerprint = property->compatibilityFingerprint;

    PlayableWorldViewV1 world{};
    // Local fold context only; no installed-world identity leaves inspection.
    world.generation = 1;
    world.identity = view.identity;
    world.properties = view.playableProperties;
    world.propertyCount = view.playablePropertyCount;
    world.occurrences = view.playableOccurrences;
    world.occurrenceCount = view.playableOccurrenceCount;
    world.containers = view.containers;
    world.containerCount = view.containerCount;
    ResolvedPlayablePropertyCutStorageV1 storage;
    ResolvedPlayablePropertyCutConfigV1 capacity{1, 1, 1, 1, 1};
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const auto& property = view.playableProperties[i];
        const auto ancestors = std::max(property.structuralAncestorCount, property.organizationLayerAncestorCount);
        if (ancestors > UINT32_MAX - 3u) return;
        capacity.maxPathRows = std::max(capacity.maxPathRows, ancestors + 3u);
        const auto& payload = property.payload;
        capacity.maxSends = std::max(capacity.maxSends, payload.sendCount);
        capacity.maxEffectNodes = std::max(capacity.maxEffectNodes, payload.effectNodeCount);
        capacity.maxEffectEdges = std::max(capacity.maxEffectEdges, payload.effectEdgeCount);
        std::uint64_t params = 0;
        for (std::uint32_t j = 0; j < payload.effectNodeCount; ++j) params += payload.effectNodes[j].paramCount;
        if (params > UINT32_MAX) return;
        capacity.maxEffectParams = std::max(capacity.maxEffectParams, static_cast<std::uint32_t>(params));
    }
    if (!storage.Reset(capacity)) throw harken::detail::LogicPreparationFailure{};
    const auto count = container == nullptr ? 1u : container->childCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto ordinal = container == nullptr ? UINT32_MAX : container->children[i].stableChildOrdinal;
        if (storage.Resolve(world, root, container == nullptr ? nullptr : &ordinal,
                container == nullptr ? 0 : 1) != ResolvedPlayablePropertyCutStatusV1::Ok) {
            facts.clear();
            return;
        }
        const auto& cut = storage.View();
        const auto media = std::find_if(pack.media.begin(), pack.media.end(),
            [&](const auto& row) { return row.soundId == cut.leaf.stableId; });
        if (media == pack.media.end()) { facts.clear(); return; }
        VnPackOccurrenceFactV1 row{};
        row.rootPlayableId = root.stableId;
        row.soundId = cut.leaf.stableId;
        row.rootPlayableKind = static_cast<std::uint32_t>(root.kind);
        row.childOrdinal = ordinal;
        row.rootProgramFingerprint = root.expectedProgramSemanticFingerprint;
        row.soundProgramFingerprint = cut.leaf.expectedProgramSemanticFingerprint;
        for (std::uint32_t j = 0; j < view.playableOccurrenceCount; ++j) {
            const auto& occurrence = view.playableOccurrences[j];
            if (occurrence.parentStableId == root.stableId && occurrence.stableOccurrenceOrdinal == ordinal)
                row.occurrenceFingerprint = occurrence.occurrenceSemanticFingerprint;
        }
        row.mediaChecksum = media->blobChecksum;
        row.mediaFrameCount = media->frameCount;
        row.sampleRate = media->sampleRate;
        row.channelCount = media->channelCount;
        float gain = cut.volumeDb + cut.outputBusVolumeDb;
        if (MainBusGain(init, cut.outputBusRef, gain)) {
            const float linear = std::pow(10.0f, gain / 20.0f);
            if (std::isfinite(linear)) {
                row.flags |= VN_PACK_OCCURRENCE_FIXED_GAIN;
                row.fixedGainDb = gain;
                row.fixedGainLinear = linear;
            }
        }
        const bool simpleTiming = step.delay.numerator == 0 &&
            step.quantizeTiming == ActionQuantizeTimingV1::Immediate &&
            (container == nullptr || container->children[i].timingHint.kind == ChildTimingHintKindV2::Unknown) &&
            !HasPitchBinding(pack, cut) && !HasPitchBinding(init, cut);
        if (simpleTiming && cut.loopCount != 0 && media->sampleRate != 0 && std::isfinite(cut.pitchCents)) {
            const auto loopEnd = media->loopEndFrame == 0 ? media->frameCount : media->loopEndFrame;
            const auto loopFrames = loopEnd - media->loopStartFrame;
            const double frames = static_cast<double>(media->frameCount) +
                static_cast<double>(loopFrames) * (cut.loopCount - 1u);
            const double duration = frames / media->sampleRate / std::exp2(cut.pitchCents / 1200.0);
            if (std::isfinite(duration)) {
                row.flags |= VN_PACK_OCCURRENCE_DURATION;
                row.durationSeconds = duration;
            }
        }
        facts.push_back(row);
    }
    kind = container == nullptr ? VN_PACK_PREVIEW_SOUND : VN_PACK_PREVIEW_RANDOM_SOUNDS;
}
} // namespace

VnResult Vn_InspectMediaFileRevisionV1(const char* utf8Path, uint64_t maxMetadataBytes,
                                      uint64_t* outRevision) {
    return InvokeInspection([&]() -> VnResult {
        if (!utf8Path || !*utf8Path || !maxMetadataBytes || !outRevision) return VN_INVALID_ARG;
        auto source = OpenStreamByteSource(utf8Path);
        if (!source) return VN_CONTENT_NOT_LOADED;
        RuntimeMedia media;
        const auto result = OpenRuntimeMedia(source, 0, source->ByteCount(),
            static_cast<std::size_t>(std::min<uint64_t>(maxMetadataBytes, SIZE_MAX)), media);
        if (result == VN_OK) *outRevision = media.metadataHash;
        return result;
    });
}

VnResult Vn_InspectPackExternalMediaV1(const VnPackExternalMediaInspectDescV1* desc,
                                      VnPackExternalMediaInspectReportV1* report) {
    return InvokeInspection([&]() -> VnResult {
        if (!desc || !report || desc->structSize != sizeof(*desc) || report->structSize != sizeof(*report) ||
            desc->flags || !desc->maxMetadataBytes || (desc->rowCapacity && !desc->rows) ||
            (desc->languageCapacity && !desc->languages)) return VN_INVALID_ARG;
        const auto& pack = desc->pack;
        if (desc->utf8Path) {
            if (!*desc->utf8Path || pack.bytes || pack.byteCount || pack.reserved0 ||
                (pack.structSize && pack.structSize != sizeof(pack))) return VN_INVALID_ARG;
        } else if (pack.structSize != sizeof(pack) || pack.reserved0 || !pack.bytes ||
                   !pack.byteCount || pack.byteCount > SIZE_MAX) return VN_INVALID_ARG;
        try {
            const auto budget = detail::MakePackDecodeBudget(desc->maxMetadataBytes);
            PackCanonicalImage image;
            const auto status = ReadPackInspectionMetadata(desc->utf8Path,
                {pack.bytes, static_cast<std::size_t>(pack.byteCount)}, budget, image);
            if (status != VN_OK) return status;
            auto& refs = image.soundMediaReferences;
            std::erase_if(refs, [](const auto& row) { return row.location != HK_PACK_MEDIA_LOCATION_EXTERNAL; });
            const auto key = [](const auto& row) { return std::tie(row.mediaId, row.language); };
            std::sort(refs.begin(), refs.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
            refs.erase(std::unique(refs.begin(), refs.end(), [&](const auto& a, const auto& b) {
                return key(a) == key(b);
            }), refs.end());
            if (refs.size() > UINT32_MAX) return VN_PACK_RESIDENT_CAPACITY;
            VnPackExternalMediaInspectReportV1 counts{sizeof(*report), static_cast<std::uint32_t>(refs.size())};
            for (const auto& row : refs) {
                if (row.language.size() >= UINT32_MAX - counts.languageBytes) return VN_PACK_RESIDENT_CAPACITY;
                counts.languageBytes += static_cast<std::uint32_t>(row.language.size()) + 1;
            }
            *report = counts;
            if (!desc->rowCapacity && !desc->languageCapacity && !desc->rows && !desc->languages) return VN_OK;
            if (desc->rowCapacity < counts.rowCount || desc->languageCapacity < counts.languageBytes)
                return VN_PACK_RESIDENT_CAPACITY;
            std::uint32_t offset = 0;
            for (std::size_t i = 0; i < refs.size(); ++i) {
                const auto& row = refs[i];
                const auto length = static_cast<std::uint32_t>(row.language.size());
                desc->rows[i] = {row.mediaId, offset, length};
                std::memcpy(desc->languages + offset, row.language.c_str(), length + 1);
                offset += length + 1;
            }
            return VN_OK;
        } catch (const std::bad_alloc&) { return VN_PACK_RESIDENT_CAPACITY; }
    });
}

static VnResult InspectCanonicalPack(const char* path, const VnPackInspectDescV1* desc,
                                    VnPackInspectReportV1* report, const VnByteSourceDescV1* source = nullptr) {
    return InvokeInspection([&]() -> VnResult {
    if (desc == nullptr || report == nullptr ||
        (desc->structSize != sizeof(*desc) && desc->structSize != offsetof(VnPackInspectDescV1, utf8ContainmentRoot)) ||
        report->structSize != sizeof(*report) || desc->flags != 0 ||
        desc->maxInputBytes == 0 ||
        (desc->variableCapacity != 0 && desc->variables == nullptr) ||
        (desc->labelCapacity != 0 && desc->labels == nullptr) ||
        (desc->occurrenceCapacity != 0 && desc->occurrences == nullptr) ||
        (desc->mediaCapacity != 0 && desc->media == nullptr)) return VN_INVALID_ARG;
    try {
        const auto valid = [](const VnPackByteSpan& span) {
            return span.structSize == sizeof(span) && span.reserved0 == 0 &&
                span.bytes != nullptr && span.byteCount != 0 && span.byteCount <= SIZE_MAX;
        };
        std::shared_ptr<const StreamByteSource> file;
        auto packBytes = desc->pack.byteCount;
        const auto* root = desc->structSize == sizeof(*desc) ? desc->utf8ContainmentRoot : nullptr;
        const auto expectedSize = desc->structSize == sizeof(*desc) ? desc->expectedFileBytes : 0;
        if ((root == nullptr) != (expectedSize == 0) || (root && !path)) return VN_INVALID_ARG;
        if (source) {
            if (source->structSize != sizeof(*source) || source->flags || !source->readAt ||
                !source->byteLength || source->byteLength > SIZE_MAX || desc->pack.bytes || packBytes ||
                desc->pack.structSize || desc->pack.reserved0) return VN_INVALID_ARG;
            file = std::make_shared<harken::detail::CallbackByteSource>(*source);
            packBytes = source->byteLength;
        } else if (path) {
            if (!*path || desc->pack.bytes || packBytes || desc->pack.reserved0 ||
                (desc->pack.structSize && desc->pack.structSize != sizeof(desc->pack))) return VN_INVALID_ARG;
            if (root) {
                const auto opened = OpenDirectoryPack(root, path, file);
                if (opened != VN_OK) return opened;
                if (file->ByteCount() != expectedSize) return VN_PACK_STALE_REVISION;
            } else {
                file = OpenStreamByteSource(path);
            }
            if (!file) return VN_BAD_PACK;
            packBytes = file->ByteCount();
            if (!packBytes || packBytes > SIZE_MAX) return VN_BAD_PACK;
        } else if (!valid(desc->pack)) return VN_INVALID_ARG;
        auto budget = desc->maxInputBytes;
        if (packBytes > budget) return VN_PACK_RESIDENT_CAPACITY;
        budget -= packBytes;
        PackCanonicalImage pack, initImage;
        CurrentWorldBodyImage body, initBody;
        std::uint64_t packHash = 0, initHash = 0;
        auto result = file ? DecodeFile(file, pack, body, packHash) : Decode(desc->pack, pack, body, packHash);
        if (result != VN_OK) return result;
        const bool isInit = pack.packKind == HK_PACK_KIND_INIT;
        if (!isInit && pack.packKind != HK_PACK_KIND_CANONICAL_CONTENT) return VN_BAD_PACK;
        if (!isInit) {
            if (!valid(desc->init)) return VN_INVALID_ARG;
            if (desc->init.byteCount > budget) return VN_PACK_RESIDENT_CAPACITY;
            budget -= desc->init.byteCount;
            result = Decode(desc->init, initImage, initBody, initHash);
            if (result != VN_OK) return result;
            if (initImage.packKind != HK_PACK_KIND_INIT ||
                initBody.ProductionView()->identity.projectId != body.ProductionView()->identity.projectId)
                return VN_BAD_PACK;
        }
        const auto& init = isInit ? pack : initImage;
        if (!init.hasBusDefinitionSnapshot) return VN_BAD_PACK;
        if (!isInit) {
            bool initEdge = false;
            for (const auto& edge : pack.dependencyEdges) {
                if (!edge.required01) continue;
                if (edge.edgeKind != HK_PACK_DEPENDENCY_EDGE_KIND_INIT ||
                    edge.prerequisitePackStableId != init.packStableId) return VN_CONTENT_NOT_LOADED;
                initEdge = true;
                const auto& bus = init.busDefinitionSnapshotHeader;
                if ((edge.expectedPrerequisiteContentRevision != 0 &&
                     edge.expectedPrerequisiteContentRevision != init.requirement.packContentRevision) ||
                    (edge.expectedBusContentGeneration != 0 && edge.expectedBusContentGeneration != bus.contentGeneration) ||
                    (edge.expectedPublishedBusFingerprint != 0 && edge.expectedPublishedBusFingerprint != bus.publishedBusFingerprint) ||
                    (edge.expectedCompileTargetProfileFingerprint != 0 &&
                     edge.expectedCompileTargetProfileFingerprint != bus.compileTargetProfileFingerprint)) return VN_PACK_STALE_REVISION;
            }
            if (!initEdge) return VN_BAD_PACK;
        }
        const auto& view = *body.ProductionView();
        if (isInit != (desc->rootActionId == VnObjectId{})) return VN_INVALID_ARG;
        if (!isInit) {
            bool rooted = false;
            for (std::uint32_t i = 0; i < view.actionCount; ++i)
                rooted |= view.actions[i].actionStableId == desc->rootActionId;
            if (!rooted) return VN_BAD_PACK;
        }
        if (!pack.embeddedMedia.empty()) {
            if (!file) file = MakePackSpanSource({desc->pack.bytes, static_cast<std::size_t>(packBytes)});
            result = ReadEmbeddedMediaFacts(file, pack);
            if (result != VN_OK) return result;
        }
        std::vector<VnPackVariableFactV1> variables;
        std::vector<VnPackLabelFactV1> labels;
        std::vector<VnPackOccurrenceFactV1> occurrences;
        std::vector<VnPackMediaFactV1> media;
        for (const auto& row : pack.media)
            media.push_back({row.soundId, row.blobChecksum, row.frameCount, row.sampleRate, row.channelCount});
        for (std::uint32_t i = 0; i < view.variableCount; ++i) {
            const auto& variable = view.variables[i];
            VnPackVariableFactV1 row{};
            row.variableId = variable.variableId;
            row.kind = static_cast<std::uint32_t>(variable.kind);
            row.rangeMin = variable.rangeMin;
            row.rangeMax = variable.rangeMax;
            row.defaultValue = variable.defaultValue;
            for (const auto& overlay : pack.variablePolicyOverlays) {
                if (overlay.variableId != row.variableId) continue;
                row.writers = overlay.writers;
                row.executionFingerprint = overlay.executionFingerprint;
                row.labelMappingFingerprint = overlay.labelMappingFingerprint;
                for (const auto& label : overlay.labels)
                    labels.push_back({row.variableId, label.labelId, label.anchor, 0});
            }
            variables.push_back(row);
        }
        VnPackInspectReportV1 output{};
        output.structSize = sizeof(output);
        output.packKind = pack.packKind;
        output.projectId = view.identity.projectId;
        output.rootActionId = desc->rootActionId;
        output.packStableId = pack.packStableId;
        output.initPackStableId = init.packStableId;
        output.contentRevision = pack.requirement.packContentRevision;
        output.contentHash = packHash;
        output.initContentHash = isInit ? packHash : initHash;
        output.executionFingerprint = view.identity.runtimeSemanticFingerprint;
        if (!isInit) PreviewFacts(view, pack, init, desc->rootActionId, output.previewKind, occurrences);
        output.variableCount = static_cast<std::uint32_t>(variables.size());
        output.labelCount = static_cast<std::uint32_t>(labels.size());
        output.occurrenceCount = static_cast<std::uint32_t>(occurrences.size());
        output.mediaCount = static_cast<std::uint32_t>(media.size());
        *report = output;
        if (desc->variableCapacity == 0 && desc->labelCapacity == 0 && desc->occurrenceCapacity == 0 &&
            desc->mediaCapacity == 0 && desc->variables == nullptr && desc->labels == nullptr &&
            desc->occurrences == nullptr && desc->media == nullptr) return VN_OK;
        if (desc->variableCapacity < variables.size() || desc->labelCapacity < labels.size() ||
            desc->occurrenceCapacity < occurrences.size() || desc->mediaCapacity < media.size())
            return VN_PACK_RESIDENT_CAPACITY;
        if (!variables.empty()) std::copy(variables.begin(), variables.end(), desc->variables);
        if (!labels.empty()) std::copy(labels.begin(), labels.end(), desc->labels);
        if (!occurrences.empty()) std::copy(occurrences.begin(), occurrences.end(), desc->occurrences);
        if (!media.empty()) std::copy(media.begin(), media.end(), desc->media);
        return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry); return VN_PACK_RESIDENT_CAPACITY; }
    catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::PackStorage); return VN_BAD_PACK; }
    });
}

VnResult Vn_InspectCanonicalPackV1(const VnPackInspectDescV1* desc, VnPackInspectReportV1* report) {
    return InspectCanonicalPack(nullptr, desc, report);
}

VnResult Vn_InspectCanonicalPackSourceV1(const VnByteSourceDescV1* source, const VnPackInspectDescV1* desc,
                                         VnPackInspectReportV1* report) {
    return source ? InspectCanonicalPack(nullptr, desc, report, source) : VN_INVALID_ARG;
}

extern "C" VnResult Vn_InspectCanonicalPackFileV1(const char* utf8PackPath, const VnPackInspectDescV1* desc,
                                                  VnPackInspectReportV1* report) {
    if (!utf8PackPath) return VN_INVALID_ARG;
    return InspectCanonicalPack(utf8PackPath, desc, report);
}

extern "C" VnResult Vn_InspectInitPack(const VnPackLoadDesc* desc,
                            VnInitPackInspectReport* outReport) {
    const auto result = InvokeInspection([&]() -> VnResult {
        if (outReport == nullptr ||
            outReport->structSize != sizeof(VnInitPackInspectReport)) {
            return VN_INVALID_ARG;
        }
        const std::uint32_t structSize = outReport->structSize;
        std::memset(outReport, 0, sizeof(*outReport));
        outReport->structSize = structSize;
        if (desc == nullptr || desc->structSize != sizeof(VnPackLoadDesc) ||
            (desc->flags & ~(VN_PACK_LOAD_FLAG_PROVIDER |
                             VN_PACK_LOAD_FLAG_ROOT)) != 0 ||
            ((desc->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0 &&
             (desc->flags & VN_PACK_LOAD_FLAG_ROOT) != 0)) {
            return VN_INVALID_ARG;
        }
        harken::PackTable::AlignedBuffer owned;
        harken::CanonicalByteSpanGuard bytes{*desc};
        if ((desc->flags & VN_PACK_LOAD_FLAG_PROVIDER) == 0 &&
            desc->utf8Path == nullptr) {
            return VN_INVALID_ARG;
        }
        const VnResult acquired = harken::AcquireCanonicalBytes(
            *desc, &owned, &bytes.span, &bytes.release);
        if (acquired != VN_OK) {
            return acquired;
        }
        harken::PackCanonicalImage image;
        const VnResult parsed = harken::ParsePackCanonicalImage(
            bytes.span.bytes, bytes.span.byteCount, &image);
        if (parsed != VN_OK) {
            return parsed;
        }
        if (image.packKind != HK_PACK_KIND_INIT || !image.hasRequirement ||
            (image.requirement.storageModelVersion == 2 && !image.hasBusDefinitionSnapshot)) {
            return VN_BAD_PACK;
        }
        outReport->status = 0;
        outReport->packStableId = image.packStableId;
        outReport->catalogEntries = 0;
        outReport->catalogBytes = 0;
        outReport->recommendedMaxCatalogEntries = 0;
        outReport->recommendedMaxActions = 0;
        outReport->recommendedCatalogBytes = 0;
        outReport->recommendedResidentDefinitionBytes =
            image.requirement.installedDefinitionBytes;
        outReport->requiredCapabilityMask =
            image.requirement.requiredCapabilityMask;
        outReport->semanticFingerprint = image.requirement.semanticFingerprint;
        return VN_OK;
    });
    if (outReport && outReport->structSize == sizeof(*outReport)) outReport->result = result;
    return result;
}
