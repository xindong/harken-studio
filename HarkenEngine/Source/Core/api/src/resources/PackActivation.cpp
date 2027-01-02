#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PackVariablePublication.h"
#include "../PlayableRuntime.h"
#include "../ResidentPackDirectory.h"
#include "../schedule/TimelineWorker.h"
#include "../TopologySlotPlan.h"
#include "../TraceRuntimeMediaSource.h"
#include "../action/StopControl.h"
#include "../control/BindingDescriptors.h"
#include "../control/BindingPublication.h"
#include "../control/DiagnosticsSupport.h"
#include "../playback/VoiceInstallPlan.h"
#include "../topology/BusEffectConflict.h"
#include "../topology/BusAudibility.h"
#include "../topology/TopologyPlan.h"
#include "PackAdmission.h"
#include "PackStaging.h"
#include "PackValidation.h"

#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/detail/MusicProgramInstall.h"
#include "harken/dsp/GainRamp.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/EffectRegistry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken {
const PackComposition::PublishedOwner* FindPublishedOwner(
    const PackComposition::PublishedView* published, VnPackHandle handle) noexcept {
    if (published == nullptr) {
        return nullptr;
    }
    for (const auto& owner : published->owners) {
        if (owner.handle == handle) {
            return &owner;
        }
    }
    return nullptr;
}

namespace {

#if defined(HARKEN_TEST_CORE_INJECTION)
bool PackFault(PackStagingFault fault) {
    return PackFaultHit(fault);
}
#endif

bool CatalogLocatorLegal(const char* locator) {
    if (locator == nullptr || locator[0] == '\0' || locator[0] == '/' ||
        locator[0] == '\\') {
        return false;
    }
    if (std::strncmp(locator, "\\\\", 2) == 0) {
        return false;
    }
    const std::size_t n = std::strlen(locator);
    if (n >= 2 && ((locator[0] >= 'A' && locator[0] <= 'Z') ||
                   (locator[0] >= 'a' && locator[0] <= 'z')) &&
        locator[1] == ':') {
        return false;
    }
    std::size_t segmentStart = 0;
    for (std::size_t i = 0; i <= n; ++i) {
        if (i < n && locator[i] == '\\') {
            return false;
        }
        if (i == n || locator[i] == '/') {
            const std::size_t segmentLen = i - segmentStart;
            if (segmentLen == 0) {
                return false;
            }
            if (segmentLen == 2 && locator[segmentStart] == '.' &&
                locator[segmentStart + 1] == '.') {
                return false;
            }
            segmentStart = i + 1;
        }
    }
    return true;
}

VnResult ResolveUnderContainmentRoot(const char* rootUtf8, const char* locator,
                                     std::string* outResolved) {
    if (rootUtf8 == nullptr || locator == nullptr || outResolved == nullptr ||
        !CatalogLocatorLegal(locator)) {
        return VN_PACK_PATH_ESCAPE;
    }
    std::filesystem::path root;
    if (!TryMakeUtf8Path(rootUtf8, &root)) {
        return VN_PACK_PATH_ESCAPE;
    }
    std::error_code ec;
    const std::filesystem::path canonicalRoot =
        std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        return VN_PACK_PATH_ESCAPE;
    }
    std::filesystem::path relative;
    const char* segment = locator;
    while (*segment != '\0') {
        const char* slash = std::strchr(segment, '/');
        const std::size_t len =
            slash == nullptr ? std::strlen(segment)
                             : static_cast<std::size_t>(slash - segment);
        relative /= std::string(segment, len);
        segment = slash == nullptr ? segment + len : slash + 1;
    }
    const std::filesystem::path resolved =
        std::filesystem::weakly_canonical(canonicalRoot / relative, ec);
    if (ec) {
        return VN_PACK_PATH_ESCAPE;
    }
    const std::string resolvedText = harken::Utf8PathString(resolved);
    std::string rootText = harken::Utf8PathString(canonicalRoot);
    if (!rootText.empty() && rootText.back() == '/') {
        rootText.pop_back();
    }
    if (resolvedText != rootText &&
        (resolvedText.size() <= rootText.size() ||
         resolvedText.compare(0, rootText.size(), rootText) != 0 ||
         resolvedText[rootText.size()] != '/')) {
        return VN_PACK_PATH_ESCAPE;
    }
    *outResolved = resolvedText;
    return VN_OK;
}

constexpr std::uint32_t kPackLoadFlagByteSource = 0x80000000u;

struct PackByteSourceCall {
    using Source = std::shared_ptr<detail::CallbackByteSource>;
    std::vector<std::pair<const VnByteSourceDescV1*, Source>> sources;

    Source Find(const void* key) const noexcept {
        for (const auto& entry : sources)
            if (entry.first == key) return entry.second;
        return {};
    }

    void Prepare(const VnCanonicalPackSetMemberV1& member) {
        if (!(member.flags & VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE) || Find(member.providerUserData)) return;
        const auto* key = static_cast<const VnByteSourceDescV1*>(member.providerUserData);
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::PackStorage);
        auto source = std::make_shared<detail::CallbackByteSource>(*key);
        detail::CheckedGrow(sources, sources.size() + 1, detail::LogicAllocSite::PackStorage);
        sources.emplace_back(key, std::move(source));
    }

    bool Adopt(StreamManager& streams) const {
        if (sources.empty()) return true;
        std::vector<std::shared_ptr<const StreamByteSource>> batch;
        batch.reserve(sources.size());
        for (const auto& entry : sources) batch.push_back(entry.second);
        if (!streams.AdoptNewByteSources(batch)) return false;
        // Both lists pin every wrapper until the entire batch is armed.
        for (const auto& entry : sources) entry.second->armed.store(true, std::memory_order_release);
        return true;
    }
};

VnResult ResolveRootUtf8Path(const VnPackLoadDesc& desc, std::string* outResolved) {
    if (outResolved == nullptr || desc.utf8ContainmentRoot == nullptr ||
        desc.utf8Path == nullptr) {
        return VN_INVALID_ARG;
    }
    if (CatalogLocatorLegal(desc.utf8Path)) {
        return ResolveUnderContainmentRoot(desc.utf8ContainmentRoot, desc.utf8Path,
                                           outResolved);
    }
    std::filesystem::path root;
    std::filesystem::path raw;
    if (!TryMakeUtf8Path(desc.utf8ContainmentRoot, &root) ||
        !TryMakeUtf8Path(desc.utf8Path, &raw)) {
        return VN_PACK_PATH_ESCAPE;
    }
    std::error_code ec;
    const std::filesystem::path canonicalRoot =
        std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        return VN_PACK_PATH_ESCAPE;
    }
    const std::filesystem::path canonicalFile =
        std::filesystem::weakly_canonical(raw, ec);
    if (ec) {
        return VN_PACK_PATH_ESCAPE;
    }
    const std::string fileText = harken::Utf8PathString(canonicalFile);
    std::string rootText = harken::Utf8PathString(canonicalRoot);
    if (!rootText.empty() && rootText.back() == '/') {
        rootText.pop_back();
    }
    if (fileText != rootText &&
        (fileText.size() <= rootText.size() ||
         fileText.compare(0, rootText.size(), rootText) != 0 ||
         fileText[rootText.size()] != '/')) {
        return VN_PACK_PATH_ESCAPE;
    }
    *outResolved = fileText;
    return VN_OK;
}

const char* CanonicalPackJournalPath(const VnPackLoadDesc& load,
                                     std::string* storage) {
    if (storage == nullptr ||
        (load.flags & (VN_PACK_LOAD_FLAG_PROVIDER | kPackLoadFlagByteSource)) != 0) {
        return nullptr;
    }
    if (load.utf8Path != nullptr && load.utf8Path[0] != '\0') {
        if ((load.flags & VN_PACK_LOAD_FLAG_ROOT) != 0 &&
            load.utf8ContainmentRoot != nullptr) {
            if (ResolveRootUtf8Path(load, storage) == VN_OK &&
                !storage->empty()) {
                return storage->c_str();
            }
            return nullptr;
        }
        return load.utf8Path;
    }
    return nullptr;
}

VnResult ResolveCanonicalFilePath(const VnPackLoadDesc& desc, std::string* resolved) {
    if ((desc.flags & VN_PACK_LOAD_FLAG_ROOT) != 0) {
        if (desc.utf8ContainmentRoot == nullptr) return VN_INVALID_ARG;
        if (desc.utf8Path != nullptr) return ResolveRootUtf8Path(desc, resolved);
        return VN_UNKNOWN_ID;
    }
    if (desc.utf8Path == nullptr) return VN_INVALID_ARG;
    *resolved = desc.utf8Path;
    return VN_OK;
}

} // namespace

VnResult AcquireCanonicalBytes(const VnPackLoadDesc& desc,
                               PackTable::AlignedBuffer* owned,
                               VnPackByteSpan* span, bool* releaseSpan,
                               std::uint64_t maxBytes, const StreamByteSource* source) {
    *releaseSpan = false;
    span->structSize = sizeof(VnPackByteSpan);
    span->reserved0 = 0;
    span->bytes = nullptr;
    span->byteCount = 0;

    if ((desc.flags & kPackLoadFlagByteSource) != 0) {
        if (source == nullptr) return VN_INVALID_ARG;
        const std::uint64_t byteCount = source->ByteCount();
        if (byteCount == 0 || byteCount > SIZE_MAX) return VN_PACK_PROVIDER_FAILED;
        if (byteCount > maxBytes) return VN_PACK_RESIDENT_CAPACITY;
        std::uint8_t* buffer = static_cast<std::uint8_t*>(::operator new[](
            static_cast<std::size_t>(byteCount),
            std::align_val_t{HK_PACK_BLOB_ALIGN}, std::nothrow));
        if (buffer == nullptr) return VN_DEVICE_ERROR;
        owned->reset(buffer);
        if (ReadStreamBytes(*source, 0, buffer, static_cast<std::size_t>(byteCount), {}) !=
            StreamReadStatus::Ok) {
            return VN_PACK_PROVIDER_FAILED;
        }
        span->bytes = buffer;
        span->byteCount = byteCount;
        return VN_OK;
    }

    if ((desc.flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0) {
        if (desc.provide == nullptr) {
            return VN_INVALID_ARG;
        }
        const VnResult provided = desc.provide(
            desc.providerUserData, desc.packStableId, desc.utf8Path, 0, 0, span);
        if (provided != VN_OK) {
            return provided == VN_INVALID_ARG ? VN_INVALID_ARG
                                              : VN_PACK_PROVIDER_FAILED;
        }
        if (span->bytes == nullptr || span->byteCount == 0) {
            if (desc.release != nullptr) {
                desc.release(desc.providerUserData, desc.packStableId, *span);
            }
            return VN_PACK_PROVIDER_FAILED;
        }
        *releaseSpan = true;
        return span->byteCount > maxBytes ? VN_PACK_RESIDENT_CAPACITY : VN_OK;
    }
    std::string resolved;
    const auto rooted = ResolveCanonicalFilePath(desc, &resolved);
    if (rooted != VN_OK) return rooted;
    std::uint64_t fileBytes = 0;
    *owned = ReadPackFileAligned(resolved.c_str(), &fileBytes, maxBytes);
    if (fileBytes > maxBytes) return VN_PACK_RESIDENT_CAPACITY;
    if (*owned == nullptr) {
        return VN_BAD_PACK;
    }
    span->bytes = owned->get();
    span->byteCount = fileBytes;
    return VN_OK;
}

void ReleaseCanonicalBytes(const VnPackLoadDesc& desc, VnPackByteSpan span,
                           bool releaseSpan) {
    if (releaseSpan && desc.release != nullptr) {
        desc.release(desc.providerUserData, desc.packStableId, span);
    }
}
namespace {

bool RequiredCycle(const PackComposition::PublishedView* published,
                   const std::vector<PackDependencyEdge>& incoming,
                   std::uint64_t selfId) {
    if (selfId == 0) {
        return false;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> edges;
    for (const PackDependencyEdge& edge : incoming) {
        if (edge.required01 != 0 && edge.prerequisitePackStableId != 0) {
            edges.emplace_back(selfId, edge.prerequisitePackStableId);
        }
    }
    if (published) {
        for (const auto& owner : published->owners) {
            if (owner.readiness != PackOwnerReadiness::Active ||
                owner.packStableId == selfId) {
                continue;
            }
            for (const PackDependencyEdge& edge : owner.dependencyEdges) {
                if (edge.prerequisitePackStableId != 0) {
                    edges.emplace_back(owner.packStableId,
                                       edge.prerequisitePackStableId);
                }
            }
        }
    }
    std::vector<std::uint64_t> stack;
    std::vector<std::uint64_t> path;
    stack.push_back(selfId);
    while (!stack.empty()) {
        const std::uint64_t current = stack.back();
        stack.pop_back();
        if (current == 0) {
            if (!path.empty()) {
                path.pop_back();
            }
            continue;
        }
        bool onPath = false;
        for (std::uint64_t seen : path) {
            if (seen == current) {
                onPath = true;
                break;
            }
        }
        if (onPath) {
            return true;
        }
        path.push_back(current);
        stack.push_back(0);
        for (const auto& edge : edges) {
            if (edge.first == current) {
                if (edge.second == current) {
                    return true;
                }
                stack.push_back(edge.second);
            }
        }
    }
    return false;
}

struct PreparedCanonicalPublication {
    PackComposition::PreparedCommit composition;
    VariableServiceV1::PreparedPackDefinitions variables;
    PreparedSignalPublication signals;
    std::unique_ptr<VoiceLimitProgram> voiceLimits;
    std::unique_ptr<PrivateSignalTopology> signalTopology;
    bool signalsReady = false;
};

void ReportCanonicalConflict(Engine& engine, VnObjectId objectId,
                             std::uint64_t packId, VnObjectId projectId) noexcept {
    engine.logicLogRing.Push({VN_LOG_ERROR, kLogCodePackContentConflict, 0, packId, 0, objectId, projectId});
}

void ReportCanonicalMediaConflict(Engine& engine, const PackCanonicalImage& candidate) {
    const VnSoundId sound = engine.packs.ConflictingSoundId();
    if (sound == VnObjectId{}) return;
    VnObjectId candidateProject{};
    if (candidate.hasPartition) {
        CurrentWorldBodyImage body;
        if (body.DecodeWithBudget(candidate.partitionBody.data(), candidate.partitionBody.size(),
                candidate.partitionHeader.bodyVintage, CurrentWorldDecodeMode::StrictPackPartition, candidate.staging.Budget()) ==
                CurrentWorldBodyDecodeResult::Ok && body.ProductionView() != nullptr)
            candidateProject = body.ProductionView()->identity.projectId;
    }
    ReportCanonicalConflict(engine, sound, candidate.packStableId, candidateProject);
    if (const auto* published = engine.packComposition.Published()) {
        for (const auto& owner : published->owners) {
            if (owner.packStableId == candidate.packStableId) continue;
            const auto* entries = engine.packs.Entries(owner.handle);
            if (entries != nullptr && std::any_of(entries->begin(), entries->end(),
                [sound](const auto& entry) { return entry.soundId == sound; })) {
                ReportCanonicalConflict(engine, sound, owner.packStableId, owner.view.identity.projectId);
            }
        }
    }
}

VnResult ValidateCanonicalSetReferences(const PackComposition::PublishedView& next,
    const PackComposition::PublishedView* previous) noexcept;

VnResult PrepareCanonicalOwners(
    Engine& engine, std::vector<PackComposition::CandidateOwner> owners,
    const PackCanonicalImage* catalog, VnPackHandle initHandle,
    PackVariablePublicationReason reason,
    PreparedCanonicalPublication* out,
    const PackAttenuationBindingMapV1* attenuationBindings = nullptr,
    const PackComposition::CanonicalPackSetLedgerV1* ledger = nullptr,
    detail::PackDecodeBudget budget = {}) {
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    if (!budget && catalog != nullptr) budget = catalog->staging.Budget();
    if (!budget) for (const auto& owner : owners) {
        if (owner.staging.Budget()) { budget = owner.staging.Budget(); break; }
    }
    *out = PreparedCanonicalPublication{};
    PreparedCanonicalPublication prepared;
    VnResult prepare = VN_OK;
    try {
        if (!budget) budget = detail::MakePackDecodeBudget(engine.config.maxPackDecodeStagingBytes);
        prepare = [&]() -> VnResult {
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (PackFault(PackStagingFault::CompositeReserve) ||
            PackFault(PackStagingFault::CompositionPublish)) {
            return VN_PACK_RESIDENT_CAPACITY;
        }
#endif
        std::uint64_t definitionBytes = 0;
        for (const auto& owner : owners) {
            if (!CheckedAddU64(definitionBytes, owner.definitionBytes, &definitionBytes)) {
                return VN_PACK_RESIDENT_CAPACITY;
            }
            if (engine.config.maxResidentDefinitionBytes != 0 &&
                definitionBytes > engine.config.maxResidentDefinitionBytes) {
                engine.packComposition.NoteRefusal(
                    definitionBytes, engine.config.maxResidentDefinitionBytes,
                    VN_PACK_RESIDENT_CAPACITY);
                return VN_PACK_RESIDENT_CAPACITY;
            }
        }
        const VnResult composed = engine.packComposition.PrepareCommit(
            std::move(owners), catalog, initHandle, engine.config.maxActions,
            engine.serviceFrameClock, &prepared.composition, attenuationBindings, ledger,
            reason == PackVariablePublicationReason::InitUnload, budget);
        if (composed != VN_OK) {
            const auto& facts = engine.packComposition.Facts();
            if (composed != VN_PACK_RESIDENT_CAPACITY && facts.conflictingStableId != VnObjectId{}) {
                ReportCanonicalConflict(engine, facts.conflictingStableId, facts.conflictingPackA, facts.conflictingProjectId);
                ReportCanonicalConflict(engine, facts.conflictingStableId, facts.conflictingPackB, facts.conflictingProjectId);
            }
            return composed;
        }
        const auto* next = prepared.composition.Published();
        if (next == nullptr) {
            return VN_OK;
        }
        if (next->initHandle != 0) {
            const auto references = ValidateCanonicalSetReferences(*next, engine.packComposition.Published());
            if (references != VN_OK) return references;
        }
        const auto timing = music::ValidateMusicTiming(*next, engine.config.mixRate.SampleRate());
        if (timing != VN_OK) return timing;
        for (const auto& owner : next->owners) {
            if (!engine.PrepareQueueSelectionStorage(owner.view)) return VN_BACKPRESSURE;
        }
        std::uint64_t indexBytes = 0;
        const auto addIndexRows = [&](const auto& rows) {
            std::uint64_t bytes = 0;
            return CheckedMulU64(rows.size(), sizeof(rows[0]), &bytes) &&
                   CheckedAddU64(indexBytes, bytes, &indexBytes);
        };
        if (!addIndexRows(next->index) || !addIndexRows(next->signalRelations) ||
            !addIndexRows(next->signalReceivers)) {
            return VN_PACK_RESIDENT_CAPACITY;
        }
        detail::PackDecodeCharge limitCharge(budget);
        const auto* platform = next->catalog.voiceLimits.get();
        std::vector<const VoiceLimitImage*> sources;
        if (platform) detail::DecodeReserve(sources, next->owners.size(), limitCharge);
        for (const auto& owner : next->owners) {
            if (!owner.voiceLimits) {
                // A limited Init selects the same contract for the entire
                // canonical set, including owners with no parameter curves.
                if (platform && owner.handle != next->initHandle) return VN_BAD_PACK;
                continue;
            }
            if (!platform || owner.voiceLimits->platform != platform->platform) return VN_BAD_PACK;
            if (owner.handle != next->initHandle) sources.push_back(owner.voiceLimits.get());
        }
        if (platform) {
            const auto status = VoiceLimitProgram::Prepare(*platform, sources,
                engine.voices.AuthoredLimitCapacity(), engine.voices.BackingCapacity(),
                limitCharge, prepared.voiceLimits, engine.voices.Limits().Bindings());
            if (status != VN_OK) return status;
            if (!CheckedAddU64(indexBytes, prepared.voiceLimits->IndexBytes(), &indexBytes))
                return VN_PACK_RESIDENT_CAPACITY;
        }
        if (engine.config.maxCompositeIndexBytes != 0 &&
            indexBytes > engine.config.maxCompositeIndexBytes) {
            engine.packComposition.NoteRefusal(
                indexBytes, engine.config.maxCompositeIndexBytes,
                VN_PACK_RESIDENT_CAPACITY);
            return VN_PACK_RESIDENT_CAPACITY;
        }
        const VnResult variables =
            PreparePackVariables(engine, *next, reason, &prepared.variables);
        if (variables != VN_OK) {
            return variables;
        }
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (PackFault(PackStagingFault::AfterAllPreparedBeforeCommit)) {
            return VN_PACK_RESIDENT_CAPACITY;
        }
#endif
        return VN_OK;
        }();
    } catch (const detail::PackDecodeCapacity&) {
        prepare = VN_PACK_RESIDENT_CAPACITY;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        prepare = VN_BACKPRESSURE;
    }
    if (prepare != VN_OK) {
        return prepare;
    }
    *out = std::move(prepared);
    return VN_OK;
}

VnResult PrepareCanonicalSignals(Engine& engine, PreparedCanonicalPublication& prepared,
    std::uint32_t planIndex = kInvalidTopologyPlanIndex) {
    const auto topology = engine.topologyPlans.View(planIndex);
    const auto result = PreparePackSignals(engine, prepared.composition.Published(),
        planIndex == kInvalidTopologyPlanIndex ? nullptr : &topology, prepared.signals);
    if (result != WorldInstallStatus::Ok)
        return result == WorldInstallStatus::Capacity ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
    if (planIndex != kInvalidTopologyPlanIndex) {
        AttachPreparedSignals(engine.topologyPlans, planIndex, prepared.signals);
    } else if (prepared.signals.changed) {
        prepared.signalTopology.reset(new (std::nothrow) PrivateSignalTopology(engine));
        if (!prepared.signalTopology) detail::RecordLogicAllocFailure(detail::LogicAllocSite::PackStorage);
        if (!prepared.signalTopology || !prepared.signalTopology->Prepare(prepared.signals)) return VN_BACKPRESSURE;
    }
    prepared.signalsReady = true;
    return VN_OK;
}

void CommitCanonicalOwners(Engine& engine,
                           PreparedCanonicalPublication* prepared) noexcept {
    assert(prepared != nullptr);
    if (prepared == nullptr || !prepared->composition.IsPrepared()) {
        return;
    }
    assert(prepared->signalsReady && CanCommitSignals(engine, prepared->signals));
    CommitPackVariables(engine, &prepared->variables);
    engine.packComposition.CommitPrepared(&prepared->composition);
    engine.voices.Limits().Publish(std::move(prepared->voiceLimits));
    CommitSignals(engine, prepared->signals);
    if (prepared->signalTopology) prepared->signalTopology->Commit();
}

std::vector<PackEntry> MakeCanonicalMediaEntries(
    const std::vector<PackTocEntry>& media) {
    std::vector<PackEntry> entries;
    entries.reserve(media.size());
    for (const PackTocEntry& item : media) {
        PackEntry entry;
        entry.soundId = item.soundId;
        entry.flags = item.flags;
        entry.explicitMediaReference = item.explicitMediaReference;
        entry.frameCount = item.frameCount;
        entry.loopStartFrame = item.loopStartFrame;
        entry.loopEndFrame = item.loopEndFrame;
        entries.push_back(entry);
    }
    return entries;
}

PackRevisionKey MakeCanonicalRevisionKey(
    VnPackHandle handle, const PackCanonicalImage& image) noexcept {
    PackRevisionKey key;
    key.handle = handle;
    key.packStableId = image.packStableId;
    key.slotGeneration = static_cast<std::uint32_t>(handle >> 32);
    key.contentRevision = image.requirement.packContentRevision;
    key.partitionRevision =
        image.requirement.definitionPartitionRevision;
    key.resourceRevision = image.requirement.resourceClosureRevision;
    return key;
}

VnResult AdoptOwnedPackBytes(const VnPackByteSpan& span,
                             PackTable::AlignedBuffer* owned) {
    if (owned == nullptr) {
        return VN_INVALID_ARG;
    }
    if (*owned != nullptr) {
        return VN_OK;
    }
    if (span.bytes == nullptr || span.byteCount == 0) {
        return VN_BAD_PACK;
    }
    std::uint8_t* buffer = static_cast<std::uint8_t*>(::operator new[](
        static_cast<std::size_t>(span.byteCount),
        std::align_val_t{HK_PACK_BLOB_ALIGN}, std::nothrow));
    if (buffer == nullptr) {
        detail::RecordLogicAllocFailure(detail::LogicAllocSite::PackStorage);
        return VN_DEVICE_ERROR;
    }
    std::memcpy(buffer, span.bytes, static_cast<std::size_t>(span.byteCount));
    owned->reset(buffer);
    return VN_OK;
}

bool CanonicalAttenuationGenerationIsLiveV1(
    const Engine& engine, VnAttenuationId id, std::uint64_t generation) noexcept {
    if (id == VnObjectId{} || generation == 0) {
        return false;
    }
    if (engine.packComposition.HasLiveAttenuationGeneration(id, generation)) {
        return true;
    }
    for (const auto& pending : engine.pendingStarts) {
        if (pending.active && pending.hasAttenuation && pending.attenuationId == id &&
            pending.attenuationGeneration == generation) {
            return true;
        }
    }
    for (const auto& park : engine.parkRecords) {
        if (park.active && park.spatial.attenuationId == id &&
            park.spatial.attenuationGeneration == generation) {
            return true;
        }
    }
    Spatializer::SpatialVoiceState state{};
    bool live = false;
    const auto inspect = [&](VnVoiceHandle handle) {
        if (!live && engine.spatial.CaptureVoice(handle, &state) &&
            state.attenuationId == id && state.attenuationGeneration == generation) {
            live = true;
        }
    };
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle handle, std::uint32_t, std::uint32_t, bool) { inspect(handle); });
    engine.ledger.ForEachPlayableOwnedLive(
        [&](VnVoiceHandle handle, const VoiceLedger::PlayableParentRef&) { inspect(handle); });
    return live;
}

bool CanonicalPackSetUtf8Legal(const char* text) {
    if (text == nullptr) {
        return false;
    }
    std::size_t n = 0;
    while (text[n] != '\0') {
        ++n;
        if (n >= 32768) {
            return false;
        }
    }
    if (n == 0 || n + 1 > 32768) {
        return false;
    }
    std::filesystem::path unused;
    return TryMakeUtf8Path(text, &unused);
}

std::uint64_t HashCanonicalPackSetSemanticKey(
    const VnCanonicalPackSetActivationDescV1& desc, bool includeSource = true) noexcept {
    std::uint64_t hash = Fnv1a64(nullptr, 0);
    const std::uint64_t words[] = {
        desc.expectedCurrentInitHandle,
        desc.baseSetRevision,
        desc.setRevision,
        desc.memberCount,
    };
    hash = Fnv1a64(words, sizeof(words), hash);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        const auto& member = desc.members[i];
        const std::uint64_t memberWords[] = {
            member.packStableId,
            member.expectedHandle,
            member.packKind,
            includeSource ? member.flags : 0,
        };
        hash = Fnv1a64(memberWords, sizeof(memberWords), hash);
        if (!includeSource) continue;
        const std::uintptr_t providerWords[] = {
            reinterpret_cast<std::uintptr_t>(member.providerUserData),
            reinterpret_cast<std::uintptr_t>(
                reinterpret_cast<const void*>(member.provide)),
            reinterpret_cast<std::uintptr_t>(
                reinterpret_cast<const void*>(member.release)),
        };
        hash = Fnv1a64(providerWords, sizeof(providerWords), hash);
        if (member.utf8Path != nullptr) {
            const auto size = static_cast<std::uint64_t>(std::strlen(member.utf8Path));
            hash = Fnv1a64(&size, sizeof(size), hash);
            hash = Fnv1a64(member.utf8Path, static_cast<std::size_t>(size), hash);
        }
        if (member.utf8ContainmentRoot != nullptr) {
            const auto size = static_cast<std::uint64_t>(std::strlen(member.utf8ContainmentRoot));
            hash = Fnv1a64(&size, sizeof(size), hash);
            hash = Fnv1a64(member.utf8ContainmentRoot, static_cast<std::size_t>(size), hash);
        }
    }
    return hash;
}

VnResult ValidateCanonicalPackSetMember(
    const VnCanonicalPackSetMemberV1& member, bool initRow) {
    if (member.structSize != sizeof(VnCanonicalPackSetMemberV1) ||
        member.reserved0 != 0 || member.packStableId == 0) {
        return VN_INVALID_ARG;
    }
    const bool provider =
        (member.flags & VN_CANONICAL_PACK_SET_MEMBER_PROVIDER) != 0;
    const bool root = (member.flags & VN_CANONICAL_PACK_SET_MEMBER_ROOT) != 0;
    const bool byteSource =
        (member.flags & VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE) != 0;
    if ((member.flags &
         ~(VN_CANONICAL_PACK_SET_MEMBER_PROVIDER |
           VN_CANONICAL_PACK_SET_MEMBER_ROOT |
           VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE)) != 0 ||
        (provider && root) || (byteSource && (provider || root))) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t expectedKind =
        initRow ? VN_CANONICAL_PACK_SET_MEMBER_INIT
                : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    if (member.packKind != expectedKind) {
        return VN_INVALID_ARG;
    }
    if (provider) {
        if (member.utf8Path != nullptr || member.utf8ContainmentRoot != nullptr ||
            member.provide == nullptr || member.release == nullptr) {
            return VN_INVALID_ARG;
        }
        return VN_OK;
    }
    if (byteSource) {
        const auto* source =
            static_cast<const VnByteSourceDescV1*>(member.providerUserData);
        if (member.utf8Path != nullptr || member.utf8ContainmentRoot != nullptr ||
            member.provide != nullptr || member.release != nullptr ||
            source == nullptr || source->structSize != sizeof(VnByteSourceDescV1) ||
            source->flags != 0 || source->byteLength == 0 ||
            source->readAt == nullptr || source->release == nullptr) {
            return VN_INVALID_ARG;
        }
        return VN_OK;
    }
    if (member.provide != nullptr || member.release != nullptr ||
        member.providerUserData != nullptr) {
        return VN_INVALID_ARG;
    }
    if (!CanonicalPackSetUtf8Legal(member.utf8Path)) {
        return VN_INVALID_ARG;
    }
    if (root) {
        if (!CanonicalPackSetUtf8Legal(member.utf8ContainmentRoot)) {
            return VN_INVALID_ARG;
        }
    } else if (member.utf8ContainmentRoot != nullptr) {
        return VN_INVALID_ARG;
    }
    return VN_OK;
}

VnPackLoadDesc MemberToLoadDesc(const VnCanonicalPackSetMemberV1& member) {
    VnPackLoadDesc load{};
    load.structSize = sizeof(VnPackLoadDesc);
    load.packStableId = member.packStableId;
    load.utf8Path = member.utf8Path;
    load.utf8ContainmentRoot = member.utf8ContainmentRoot;
    load.providerUserData = member.providerUserData;
    load.provide = member.provide;
    load.release = member.release;
    if ((member.flags & VN_CANONICAL_PACK_SET_MEMBER_PROVIDER) != 0) {
        load.flags = VN_PACK_LOAD_FLAG_PROVIDER;
    } else if ((member.flags & VN_CANONICAL_PACK_SET_MEMBER_ROOT) != 0) {
        load.flags = VN_PACK_LOAD_FLAG_ROOT;
    } else if ((member.flags & VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE) != 0) {
        load.flags = kPackLoadFlagByteSource;
    }
    return load;
}

void WriteActivationOutputs(
    const PackComposition::CanonicalPackSetLedgerV1& ledger,
    const std::vector<PackComposition::PublishedOwner>& owners,
    const VnCanonicalPackSetActivationDescV1& desc,
    VnCanonicalPackSetActivationReportV1* outReport) noexcept {
    if (ledger.lastReport.size() == sizeof(*outReport) &&
        ledger.lastMemberResults.size() == static_cast<std::size_t>(desc.memberCount) *
            sizeof(VnCanonicalPackSetMemberResultV1)) {
        std::memcpy(outReport, ledger.lastReport.data(), ledger.lastReport.size());
        std::memcpy(desc.outputMembers, ledger.lastMemberResults.data(), ledger.lastMemberResults.size());
        return;
    }
    if (outReport != nullptr) {
        *outReport = {};
        outReport->structSize = sizeof(VnCanonicalPackSetActivationReportV1);
        outReport->initHandle = ledger.initHandle;
        outReport->priorSetRevision = desc.baseSetRevision;
        outReport->resultSetRevision = ledger.setRevision;
        outReport->activationGeneration = ledger.activationGeneration;
        outReport->busContentGeneration = ledger.busContentGeneration;
        outReport->publishedBusFingerprint = ledger.publishedBusFingerprint;
        outReport->compileTargetProfileFingerprint =
            ledger.compileTargetProfileFingerprint;
        outReport->memberCount = ledger.memberCount;
    }
    if (desc.outputMembers == nullptr) {
        return;
    }
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        auto& row = desc.outputMembers[i];
        row = {};
        row.structSize = sizeof(VnCanonicalPackSetMemberResultV1);
        row.packStableId = desc.members[i].packStableId;
        row.handle = 0;
        for (const auto& owner : owners) {
            if (owner.packStableId == row.packStableId) {
                row.handle = owner.handle;
                break;
            }
        }
        if (i == 0) {
            row.flags = VN_CANONICAL_PACK_SET_MEMBER_RESULT_INIT |
                        VN_CANONICAL_PACK_SET_MEMBER_RESULT_ADDED;
            if (desc.members[i].expectedHandle != 0) {
                row.flags = VN_CANONICAL_PACK_SET_MEMBER_RESULT_INIT |
                            VN_CANONICAL_PACK_SET_MEMBER_RESULT_RETAINED;
            }
        } else if (desc.members[i].expectedHandle != 0) {
            row.flags = VN_CANONICAL_PACK_SET_MEMBER_RESULT_RETAINED;
        } else {
            row.flags = VN_CANONICAL_PACK_SET_MEMBER_RESULT_ADDED;
        }
    }
}

struct AcquiredCanonicalSetMember {
    detail::PackDecodeCharge encodedStaging;
    detail::PackDecodeCharge sampleStaging;
    PackTable::AlignedBuffer bytes;
    std::vector<PCMRegistry::PreparedPackSamples> samples;
    bool boundedFile = false;
    PackCanonicalImage image;
    std::uint64_t hash = 0;
    std::uint64_t byteCount = 0;
    VnPackHandle handle = 0;
    PackResourceRevisionToken resourceToken = 0;
    const PackComposition::PublishedOwner* keptOwner = nullptr;
};

VnResult ValidateCanonicalSetClosure(
    const std::vector<AcquiredCanonicalSetMember>& members) {
    detail::PackDecodeCharge scratch(members.empty() ? detail::PackDecodeBudget{} : members.front().image.staging.Budget());
    std::vector<std::uint32_t> pending;
    std::vector<std::uint8_t> emitted;
    detail::DecodeResize(pending, members.size(), scratch);
    detail::DecodeResize(emitted, members.size(), scratch);
    for (std::size_t i = 0; i < members.size(); ++i) {
        for (const auto& edge : members[i].image.dependencyEdges) {
            if (edge.required01 == 0) { continue; }
            const auto provider = std::find_if(members.begin(), members.end(),
                [&](const auto& row) { return row.image.packStableId == edge.prerequisitePackStableId; });
            if (provider == members.end()) { return VN_CONTENT_NOT_LOADED; }
            if (edge.expectedPrerequisiteContentRevision != 0 &&
                provider->image.requirement.packContentRevision != edge.expectedPrerequisiteContentRevision) {
                return VN_PACK_STALE_REVISION;
            }
            if (provider->image.packKind == HK_PACK_KIND_INIT &&
                provider->image.hasBusDefinitionSnapshot &&
                !MeetsBusExpectation(edge, provider->image.busDefinitionSnapshotHeader)) {
                return VN_PACK_STALE_REVISION;
            }
            ++pending[i];
        }
    }
    for (std::size_t count = 0; count < members.size(); ++count) {
        std::size_t next = 0;
        while (next < members.size() && (emitted[next] != 0 || pending[next] != 0)) { ++next; }
        if (next == members.size()) { return VN_PACK_CYCLE; }
        emitted[next] = 1;
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (emitted[i] != 0) { continue; }
            for (const auto& edge : members[i].image.dependencyEdges) {
                if (edge.required01 != 0 &&
                    edge.prerequisitePackStableId == members[next].image.packStableId) {
                    --pending[i];
                }
            }
        }
    }
    return VN_OK;
}

VnResult ValidateCanonicalPackSetVoiceRecipes(
    const std::vector<AcquiredCanonicalSetMember>& members,
    const PackComposition::PublishedView* previous) noexcept {
    if (members.empty() || members.front().image.packKind != HK_PACK_KIND_INIT) {
        return VN_PACK_INIT_LIFECYCLE;
    }
    detail::PackDecodeCharge scratch(members.front().image.staging.Budget());
    std::vector<VnAttenuationId> ids;
    try { detail::DecodeResize(ids, members.front().image.attenuations.size(), scratch); }
    catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_PACK_RESIDENT_CAPACITY; }
    std::size_t indexCount = 0;
    const auto& init = members.front().image;
    for (const auto& attenuation : init.attenuations) {
        if (attenuation.id == VnObjectId{} || indexCount >= ids.size()) {
            return VN_BAD_PACK;
        }
        const auto digest = CanonicalAttenuationDefinitionRevisionV1(attenuation);
        if (digest == 0) { return VN_BAD_PACK; }
        for (std::size_t i = 0; i < indexCount; ++i) {
            if (ids[i] == attenuation.id) {
                return VN_BAD_PACK;
            }
        }
        ids[indexCount] = attenuation.id;
        ++indexCount;
    }
    for (std::size_t memberIndex = 1; memberIndex < members.size(); ++memberIndex) {
        if (!members[memberIndex].image.attenuations.empty()) {
            return VN_BAD_PACK;
        }
    }
    const auto contains = [&](VnAttenuationId id) {
        for (std::size_t i = 0; i < indexCount; ++i) {
            if (ids[i] == id) { return true; }
        }
        return false;
    };
    constexpr auto attenuationSlot = static_cast<std::size_t>(
        playableproperties::PlayablePropertyIdV1::SpatialAttenuationRef) - 1;
    const auto validatePayload = [&](const PlayablePropertyPayloadViewV1& payload) {
        if ((payload.presentMask & (UINT64_C(1) << attenuationSlot)) == 0) {
            return VN_OK;
        }
        const VnAttenuationId id = payload.values[attenuationSlot].objectId;
        if (id == VnObjectId{} || contains(id)) { return VN_OK; }
        if (previous != nullptr && previous->attenuationBindings.GenerationFor(id) != 0) {
            return VN_IN_USE;
        }
        return VN_UNKNOWN_ID;
    };
    for (const auto& member : members) {
        const auto& image = member.image;
        if (!image.hasPartition && member.keptOwner == nullptr) { continue; }
        CurrentWorldBodyImage body;
        const auto* viewPtr = member.keptOwner != nullptr ? &member.keptOwner->view : nullptr;
        if (viewPtr == nullptr) {
            const auto decoded = body.DecodeWithBudget(
                image.partitionBody.data(), image.partitionBody.size(),
                image.partitionHeader.bodyVintage,
                CurrentWorldDecodeMode::StrictPackPartition, image.staging.Budget());
            if (decoded != CurrentWorldBodyDecodeResult::Ok || body.ProductionView() == nullptr)
                return decoded == CurrentWorldBodyDecodeResult::Capacity
                    ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
            viewPtr = body.ProductionView();
        }
        const auto& view = *viewPtr;
        for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
            const auto& row = view.playableProperties[i];
            auto result = validatePayload(row.payload);
            if (result != VN_OK) { return result; }
            for (std::uint32_t j = 0; j < row.structuralAncestorCount; ++j) {
                result = validatePayload(row.structuralAncestors[j].payload);
                if (result != VN_OK) { return result; }
            }
        }
        for (std::uint32_t i = 0; i < view.playableOccurrenceCount; ++i) {
            const auto result = validatePayload(view.playableOccurrences[i].payload);
            if (result != VN_OK) { return result; }
        }
    }
    return VN_OK;
}

struct CanonicalBindingPlanV1 {
    std::vector<BindingTable::PreparedAttachmentToken> attachmentRemovals;
    std::vector<PackBindingAttachmentEntry> attachmentRemovalEntries;
    std::vector<BindingTable::PreparedDefinitionToken> definitionRemovals;
    std::vector<BindingTable::PreparedDefinitionToken> definitionAdds;
    std::vector<BindingTable::PreparedDefinitionToken> definitionRevisions;
    std::vector<BindingTable::PreparedAttachmentToken> attachmentAdds;
    std::vector<BusPublicationTarget> publicationTargets;
    std::uint64_t busTargetsBefore = 0;
    std::vector<VnBindingId> purgeDefinitionIds;
    std::vector<ParamSystem::PreparedPurgeExit> purgeExits;
    ParamSystem::PreparedPurgeToken purge;
    std::vector<std::uint8_t> definitionOccupancy;
    std::vector<std::uint8_t> attachmentOccupancy;
    std::uint32_t grownAttachments = 0;
    std::uint32_t shrinkAttachments = 0;
};

void CancelCanonicalBindingPlan(Engine& engine, CanonicalBindingPlanV1& plan) noexcept {
    for (auto& token : plan.attachmentAdds) {
        engine.bindings.CancelPreparedAttachment(&token);
    }
    for (auto& token : plan.attachmentRemovals) {
        engine.bindings.CancelPreparedAttachment(&token);
    }
    for (auto& token : plan.definitionAdds) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    for (auto& token : plan.definitionRevisions) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    for (auto& token : plan.definitionRemovals) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    engine.params.CancelPreparedPurgeInstances(&plan.purge);
    if (plan.grownAttachments > 0) {
        engine.propertyPublisher.ShrinkWorstCase(plan.grownAttachments);
        plan.grownAttachments = 0;
    }
    plan.attachmentRemovalEntries.clear();
}

VnResult ScreenCanonicalBindingRemoval(
    Engine& engine, VnPackHandle owner, VnBindingId id,
    const PackBindingManifestV1& ownManifest,
    const CanonicalBindingPlanV1* plan) {
    (void)ownManifest;
    (void)plan;
    std::uint32_t ownedLive = 0;
    engine.bindings.ForEachAttachment(
        [id, owner, &ownedLive](const BindingTable::Attachment& attachment,
                                const BindingTable::Definition&) {
            if (attachment.bindingId == id && attachment.ownerCookie == owner) {
                ++ownedLive;
            }
        });
    const std::uint32_t liveCount = engine.bindings.AttachmentCountOf(id);
    if (liveCount > ownedLive) {
        return VN_IN_USE;
    }
    bool foreignRecipeReferenced = false;
    engine.logicPacks.ForEachRecord(
        [owner, id, &foreignRecipeReferenced](const PackLogicRecord& candidate) {
            if (candidate.handle == owner) {
                return;
            }
            for (const PackLogicImage::VoiceRecipe& recipe : candidate.voiceRecipes) {
                for (VnBindingId recipeBinding : recipe.Bindings()) {
                    if (recipeBinding == id) {
                        foreignRecipeReferenced = true;
                        return;
                    }
                }
            }
        });
    if (foreignRecipeReferenced) {
        return VN_IN_USE;
    }
    const BindingTable::Definition* live = engine.bindings.Find(id);
    if (live != nullptr && live->scopeKind == VN_TARGET_SCOPE_VOICE) {
        bool referenced = false;
        engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
            if (engine.voices.IsAlive(render)) {
                referenced = true;
            }
        });
        if (referenced) {
            return VN_IN_USE;
        }
        for (const ParkRecord& rec : engine.parkRecords) {
            if (!rec.active) {
                continue;
            }
            for (const ParamSystem::InstanceState& inst : rec.bindingInstances) {
                if (inst.definitionId == id) {
                    return VN_IN_USE;
                }
            }
        }
        for (const PendingStartRecord& rec : engine.pendingStarts) {
            if (!rec.active) {
                continue;
            }
            for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
                if (rec.pinnedBindings[i].bindingId == id) {
                    return VN_IN_USE;
                }
            }
        }
    }
    if (live != nullptr &&
        live->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        bool referenced = false;
        engine.bindings.ForEachVoiceEffectInstanceOf(
            id, [&](VnVoiceHandle, bool) { referenced = true; });
        if (referenced) {
            return VN_IN_USE;
        }
    }
    return VN_OK;
}

bool CanonicalVoiceScope(std::uint32_t scopeKind) {
    return scopeKind == VN_TARGET_SCOPE_VOICE ||
           scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM;
}

bool CanonicalBusTableScope(std::uint32_t scopeKind) {
    return scopeKind == VN_TARGET_SCOPE_BUS ||
           scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
}

VnResult ScreenCanonicalBindingScope(const PackCanonicalImage& image, std::uint32_t scopeKind,
                                     bool attachment) {
    if (attachment && scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        return VN_BAD_PACK;
    }
    if (CanonicalVoiceScope(scopeKind) && !image.AllowsVoiceBinding(scopeKind)) {
        return VN_BAD_PACK;
    }
    if (!CanonicalVoiceScope(scopeKind) && !CanonicalBusTableScope(scopeKind)) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

bool CanonicalBindingEntersTable(std::uint32_t packKind, std::uint32_t scopeKind) {
    return packKind == HK_PACK_KIND_INIT && CanonicalBusTableScope(scopeKind);
}

PackBindingManifestV1 MakeBindingManifest(const PackCanonicalImage& image) {
    PackBindingManifestV1 manifest;
    manifest.definitionIds.reserve(image.bindingDefinitions.size());
    for (const auto& definition : image.bindingDefinitions) {
        if (!CanonicalBindingEntersTable(image.packKind,
                                         definition.desc.targetScopeKind)) {
            continue;
        }
        manifest.definitionIds.push_back(definition.id);
    }
    for (const auto& attachment : image.bindingAttachments) {
        if (!CanonicalBindingEntersTable(image.packKind, attachment.scopeKind)) {
            continue;
        }
        manifest.attachments.push_back(attachment);
    }
    return manifest;
}

const PackLogicImage::BindingDefinition* FindImageBindingDefinition(
    const PackCanonicalImage& image, VnBindingId id) {
    for (const auto& definition : image.bindingDefinitions) {
        if (definition.id == id) {
            return &definition;
        }
    }
    return nullptr;
}

bool SameBindingIdentity(const BindingTable::Definition& live,
                         const PackLogicImage::BindingDefinition& next) {
    return live.variableId == next.desc.variableId &&
           live.scopeKind == next.desc.targetScopeKind &&
           live.targetId == next.desc.targetId;
}

bool BindingCurvesEqual(const UnpackedBindingCurve& unpacked,
                        const BindingTable::Definition& live) {
    if (unpacked.pointCount != live.curve.pointCount) {
        return false;
    }
    for (std::uint32_t i = 0; i < unpacked.pointCount; ++i) {
        if (unpacked.points[i].x != live.curve.points[i].x ||
            unpacked.points[i].y != live.curve.points[i].y) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i + 1 < unpacked.pointCount; ++i) {
        const auto& handle = live.curve.handles[i];
        if (unpacked.handles[i].h1x != handle.h1x ||
            unpacked.handles[i].h1y != handle.h1y ||
            unpacked.handles[i].h2x != handle.h2x ||
            unpacked.handles[i].h2y != handle.h2y) {
            return false;
        }
    }
    return true;
}

std::uint32_t FirstVacantOccupancy(const std::vector<std::uint8_t>& occupancy) {
    for (std::uint32_t i = 0; i < occupancy.size(); ++i) {
        if (occupancy[i] == 0) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

VnResult ResolveCanonicalBindingBusIndex(
    Engine& engine, const SlotPlanV1* slotPlan, std::uint32_t scopeKind,
    VnObjectId objectId, std::uint32_t* outIndex) {
    if (outIndex == nullptr) {
        return VN_INVALID_ARG;
    }
    *outIndex = 0;
    if (scopeKind != kTargetScopeBus &&
        scopeKind != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        return VN_OK;
    }
    if (slotPlan != nullptr) {
        const std::uint32_t index = FindAssignedSlot(*slotPlan, objectId);
        if (index == kInvalidBusIndex) {
            return VN_UNKNOWN_ID;
        }
        *outIndex = index;
        return VN_OK;
    }
    const std::uint32_t live = engine.buses.FindIndex(objectId);
    if (live == kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    *outIndex = live;
    return VN_OK;
}

VnResult PrepareCanonicalBindingDiff(
    Engine& engine, VnPackHandle handle, const PackBindingManifestV1& previous,
    const PackCanonicalImage* nextImage, const SlotPlanV1* slotPlan,
    CanonicalBindingPlanV1& plan) {
    const PackBindingManifestV1 next =
        nextImage != nullptr ? MakeBindingManifest(*nextImage) : PackBindingManifestV1{};
    if (next.attachments.size() >
        plan.attachmentAdds.max_size() - plan.attachmentAdds.size()) {
        return VN_BACKPRESSURE;
    }
    // Own every prepared dependency before another allocation can fail.
    plan.attachmentAdds.reserve(plan.attachmentAdds.size() + next.attachments.size());
    auto ownedPrevious = [&](VnBindingId id) {
        return engine.bindings.DefinitionOwnerOf(id) == handle;
    };
    auto busTargetStillAssigned = [&](VnObjectId objectId) {
        if (slotPlan == nullptr) {
            return engine.buses.FindIndex(objectId) != kInvalidBusIndex;
        }
        return FindAssignedSlot(*slotPlan, objectId) != kInvalidBusIndex;
    };
    std::vector<VnBindingId> identityChanged;
    if (nextImage != nullptr) {
        for (VnBindingId id : previous.definitionIds) {
            if (!ownedPrevious(id)) {
                continue;
            }
            const BindingTable::Definition* live = engine.bindings.Find(id);
            const PackLogicImage::BindingDefinition* incoming =
                FindImageBindingDefinition(*nextImage, id);
            if (live == nullptr || incoming == nullptr) {
                continue;
            }
            if (!SameBindingIdentity(*live, *incoming)) {
                identityChanged.push_back(id);
            }
        }
    }
    auto identityWillChange = [&](VnBindingId id) {
        for (VnBindingId changed : identityChanged) {
            if (changed == id) {
                return true;
            }
        }
        return false;
    };
    auto tripleEqual = [](const PackBindingAttachmentEntry& a,
                          const PackBindingAttachmentEntry& b) {
        return a.bindingId == b.bindingId && a.scopeKind == b.scopeKind &&
               a.objectId == b.objectId;
    };
    for (const auto& attachment : previous.attachments) {
        if (!engine.bindings.HasOwnedAttachment(attachment.bindingId,
                                                attachment.scopeKind,
                                                attachment.objectId, handle)) {
            continue;
        }
        bool keep = false;
        if (nextImage != nullptr) {
            for (const auto& candidate : next.attachments) {
                if (tripleEqual(candidate, attachment)) {
                    keep = true;
                    break;
                }
            }
        }
        if (keep && identityWillChange(attachment.bindingId)) {
            keep = false;
        }
        if (keep && nextImage != nullptr) {
            const PackLogicImage::BindingDefinition* incomingDef =
                FindImageBindingDefinition(*nextImage, attachment.bindingId);
            if (incomingDef == nullptr) {
                keep = false;
            }
        }
        if (keep && CanonicalBusTableScope(attachment.scopeKind) &&
            !busTargetStillAssigned(attachment.objectId)) {
            keep = false;
        }
        if (keep) {
            continue;
        }
        BindingTable::PreparedAttachmentToken token;
        const VnResult result = engine.bindings.PrepareDetach(
            attachment.bindingId, attachment.scopeKind, attachment.objectId,
            &token);
        if (result != VN_OK) {
            return result;
        }
        plan.attachmentOccupancy[token.SlotIndex()] = 0;
        plan.attachmentRemovalEntries.push_back(attachment);
        plan.attachmentRemovals.push_back(std::move(token));
    }
    for (VnBindingId id : previous.definitionIds) {
        if (!ownedPrevious(id)) {
            continue;
        }
        const BindingTable::Definition* live = engine.bindings.Find(id);
        if (live == nullptr) {
            continue;
        }
        const PackLogicImage::BindingDefinition* incoming =
            nextImage != nullptr ? FindImageBindingDefinition(*nextImage, id)
                                 : nullptr;
        bool remove = incoming == nullptr || identityWillChange(id);
        if (!remove) {
            continue;
        }
        VnResult extraDetach = VN_OK;
        engine.bindings.ForEachAttachment(
            [&](const BindingTable::Attachment& attachment,
                const BindingTable::Definition&) {
                if (extraDetach != VN_OK || attachment.bindingId != id ||
                    attachment.ownerCookie != handle) {
                    return;
                }
                bool already = false;
                for (const auto& previousAttachment : previous.attachments) {
                    if (previousAttachment.bindingId == attachment.bindingId &&
                        previousAttachment.scopeKind == attachment.scopeKind &&
                        previousAttachment.objectId == attachment.objectId) {
                        already = true;
                        break;
                    }
                }
                if (already) {
                    return;
                }
                BindingTable::PreparedAttachmentToken token;
                extraDetach = engine.bindings.PrepareDetach(
                    attachment.bindingId, attachment.scopeKind, attachment.objectId,
                    &token);
                if (extraDetach != VN_OK) {
                    return;
                }
                plan.attachmentOccupancy[token.SlotIndex()] = 0;
                PackBindingAttachmentEntry removed{};
                removed.bindingId = attachment.bindingId;
                removed.scopeKind = attachment.scopeKind;
                removed.objectId = attachment.objectId;
                plan.attachmentRemovalEntries.push_back(removed);
                plan.attachmentRemovals.push_back(std::move(token));
            });
        if (extraDetach != VN_OK) {
            return extraDetach;
        }
        const VnResult screened =
            ScreenCanonicalBindingRemoval(engine, handle, id, previous, &plan);
        if (screened != VN_OK) {
            return screened;
        }
        BindingTable::PreparedDefinitionToken token;
        const VnResult result =
            engine.bindings.PrepareRemoveDefinition(id, &token, true);
        if (result != VN_OK) {
            return result;
        }
        plan.definitionOccupancy[token.SlotIndex()] = 0;
        plan.purgeDefinitionIds.push_back(id);
        plan.definitionRemovals.push_back(std::move(token));
    }
    if (nextImage == nullptr) {
        return VN_OK;
    }
    std::vector<UnpackedBindingCurve> curves(nextImage->bindingDefinitions.size());
    std::vector<std::size_t> addDefinitionIndices;
    for (std::size_t i = 0; i < nextImage->bindingDefinitions.size(); ++i) {
        if (!UnpackBindingDesc(&nextImage->bindingDefinitions[i].desc, &curves[i])) {
            return VN_INVALID_ARG;
        }
    }
    for (std::size_t i = 0; i < nextImage->bindingDefinitions.size(); ++i) {
        const auto& definition = nextImage->bindingDefinitions[i];
        const VnResult scoped =
            ScreenCanonicalBindingScope(*nextImage,
                                        definition.desc.targetScopeKind, false);
        if (scoped != VN_OK) {
            return scoped;
        }
        if (!CanonicalBindingEntersTable(nextImage->packKind,
                                         definition.desc.targetScopeKind)) {
            continue;
        }
        const BindingTable::Definition* live = engine.bindings.Find(definition.id);
        const std::uint64_t liveOwner =
            engine.bindings.DefinitionOwnerOf(definition.id);
        bool removed = false;
        for (const auto& token : plan.definitionRemovals) {
            if (token.IsPrepared() &&
                engine.bindings.DefinitionSlotOf(definition.id) == token.SlotIndex()) {
                removed = true;
                break;
            }
        }
        if (live != nullptr && liveOwner != handle && !removed) {
            continue;
        }
        if (live != nullptr && liveOwner == handle &&
            SameBindingIdentity(*live, definition) && !removed) {
            const std::uint32_t stagedTransitionMs =
                live->pendingInstall ? live->pendingTransitionMs
                                     : live->transitionMs;
            BindingTable::Definition staged = *live;
            if (live->pendingInstall) {
                staged.curve = live->pendingCurve;
            }
            if (stagedTransitionMs == definition.desc.transitionMs &&
                BindingCurvesEqual(curves[i], staged)) {
                continue;
            }
            BindingTable::PreparedDefinitionToken token;
            const VnResult result = engine.bindings.PrepareReplaceDefinition(
                definition.id, definition.desc.variableId,
                definition.desc.targetScopeKind, definition.desc.targetId,
                curves[i].points, curves[i].handles, curves[i].pointCount,
                definition.desc.transitionMs, &token);
            if (result != VN_OK) {
                return result;
            }
            plan.definitionRevisions.push_back(std::move(token));
            continue;
        }
        if (live != nullptr && !removed) {
            return VN_IN_USE;
        }
        std::uint32_t slot = FirstVacantOccupancy(plan.definitionOccupancy);
        if (slot == UINT32_MAX) {
            if (plan.definitionOccupancy.size() >= UINT32_MAX) return VN_OUT_OF_MEMORY;
            slot = static_cast<std::uint32_t>(plan.definitionOccupancy.size());
            if (!engine.bindings.PrepareCapacity(std::uint64_t{slot} + 1u, engine.bindings.AttachmentCapacity())) return VN_OUT_OF_MEMORY;
            plan.definitionOccupancy.resize(engine.bindings.DefinitionCapacity(), 0);
        }
        BindingTable::PreparedDefinitionToken token;
        const VnResult result = engine.bindings.PrepareRegisterDefinition(
            definition.id, definition.desc.variableId,
            definition.desc.targetScopeKind, definition.desc.targetId,
            curves[i].points, curves[i].handles, curves[i].pointCount,
            definition.desc.transitionMs, slot, handle, &token,
            engine.bindings.DefinitionUsedAt(slot), removed);
        if (result != VN_OK) {
            return result;
        }
        plan.definitionOccupancy[slot] = 1;
        addDefinitionIndices.push_back(i);
        plan.definitionAdds.push_back(std::move(token));
    }
    for (const auto& attachment : nextImage->bindingAttachments) {
        const VnResult scoped =
            ScreenCanonicalBindingScope(*nextImage, attachment.scopeKind,
                                        true);
        if (scoped != VN_OK) {
            return scoped;
        }
        if (!CanonicalBindingEntersTable(nextImage->packKind, attachment.scopeKind)) {
            continue;
        }
        if (engine.bindings.HasAttachment(attachment.bindingId, attachment.scopeKind,
                                          attachment.objectId) &&
            !engine.bindings.HasOwnedAttachment(attachment.bindingId,
                                                attachment.scopeKind,
                                                attachment.objectId, handle)) {
            continue;
        }
        bool alreadyOwned = engine.bindings.HasOwnedAttachment(
            attachment.bindingId, attachment.scopeKind, attachment.objectId,
            handle);
        bool detachingOwned = false;
        for (const auto& removed : plan.attachmentRemovalEntries) {
            if (tripleEqual(removed, attachment)) {
                detachingOwned = true;
                break;
            }
        }
        if (attachment.scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
            const auto* definition =
                FindImageBindingDefinition(*nextImage, attachment.bindingId);
            const BindingTable::Definition* live =
                engine.bindings.Find(attachment.bindingId);
            const std::uint32_t targetId =
                definition != nullptr ? definition->desc.targetId
                                      : (live != nullptr ? live->targetId : 0);
            std::uint32_t busIndex = 0;
            const VnResult bus =
                ResolveCanonicalBindingBusIndex(engine, slotPlan, attachment.scopeKind,
                                                attachment.objectId, &busIndex);
            if (bus != VN_OK) {
                return bus;
            }
            if (engine.buses.PreviewEffectOwned(engine.buses.RefAt(busIndex))) return VN_IN_USE;
            const auto locator = UnpackEffectParamLocator(targetId);
            if (slotPlan != nullptr && busIndex < slotPlan->neutralSlots.size() &&
                slotPlan->neutralSlots[busIndex] != 0) {
                const auto matches = [&](const auto& row) {
                    return row.busId == attachment.objectId && row.slot == locator.slot &&
                        row.effectType == locator.effectType;
                };
                bool present = false;
                if (nextImage->busDefinitionSnapshotHeader.publicationCapabilityVintage == 5) {
                    const auto effect = std::find_if(nextImage->busDefinitionEffects.begin(),
                        nextImage->busDefinitionEffects.end(), matches);
                    present = effect != nextImage->busDefinitionEffects.end() &&
                        locator.paramIndex < effect->parameterCount;
                } else {
                    const auto effect = std::find_if(nextImage->busEffects.begin(),
                        nextImage->busEffects.end(), matches);
                    present = effect != nextImage->busEffects.end() && locator.paramIndex < effect->paramCount;
                }
                const auto* meta = FindEffectParamMeta(locator.effectType, locator.paramIndex);
                if (!present || meta == nullptr || meta->combine == EffectParamCombine::None)
                    return VN_INVALID_ARG;
            } else if (!engine.effectParamTargets.CanBind(
                    EffectParamTargetStore::Scope::Bus, busIndex, locator)) {
                return VN_INVALID_ARG;
            }
        }
        if (alreadyOwned && !detachingOwned &&
            !identityWillChange(attachment.bindingId)) {
            continue;
        }
        std::uint32_t busIndex = 0;
        const VnResult bus =
            ResolveCanonicalBindingBusIndex(engine, slotPlan, attachment.scopeKind,
                                            attachment.objectId, &busIndex);
        if (bus != VN_OK) {
            return bus;
        }
        std::uint32_t slot = FirstVacantOccupancy(plan.attachmentOccupancy);
        if (slot == UINT32_MAX) {
            if (plan.attachmentOccupancy.size() >= UINT32_MAX) return VN_OUT_OF_MEMORY;
            slot = static_cast<std::uint32_t>(plan.attachmentOccupancy.size());
            if (!engine.bindings.PrepareCapacity(engine.bindings.DefinitionCapacity(), std::uint64_t{slot} + 1u)) return VN_OUT_OF_MEMORY;
            plan.attachmentOccupancy.resize(engine.bindings.AttachmentCapacity(), 0);
        }
        std::uint32_t definitionSlot =
            engine.bindings.DefinitionSlotOf(attachment.bindingId);
        const auto* existingDefinition = engine.bindings.Find(attachment.bindingId);
        std::uint32_t activityTarget = existingDefinition != nullptr
            ? existingDefinition->targetId : UINT32_MAX;
        bool definitionWillBeAdded = false;
        for (std::size_t added = 0; added < addDefinitionIndices.size(); ++added) {
            const auto& def =
                nextImage->bindingDefinitions[addDefinitionIndices[added]];
            if (def.id == attachment.bindingId) {
                activityTarget = def.desc.targetId;
                definitionSlot = plan.definitionAdds[added].SlotIndex();
                definitionWillBeAdded = true;
                break;
            }
        }
        const bool duplicateWillBeDetached = detachingOwned;
        if (attachment.scopeKind == kTargetScopeBus &&
            !engine.busTargets.PrepareActivity(busIndex, activityTarget)) {
            return VN_BACKPRESSURE;
        }
        BindingTable::PreparedAttachmentToken token;
        const VnResult result = engine.bindings.PrepareAttach(
            attachment.bindingId, attachment.scopeKind, attachment.objectId,
            busIndex, slot, handle, &token, definitionSlot, definitionWillBeAdded,
            engine.bindings.AttachmentUsedAt(slot), duplicateWillBeDetached,
            attachment.scopeKind == kTargetScopeBus || attachment.scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM
                ? (slotPlan == nullptr ? engine.buses.GenerationAt(busIndex)
                                       : slotPlan->generations[busIndex]) : 0u);
        if (result != VN_OK) {
            return result;
        }
        plan.attachmentOccupancy[slot] = 1;
        plan.attachmentAdds.push_back(std::move(token));
        if (attachment.scopeKind == kTargetScopeBus) {
            const BusPublicationTarget key{busIndex, slotPlan == nullptr ? engine.buses.GenerationAt(busIndex)
                                                                         : slotPlan->generations[busIndex], activityTarget};
            const auto at = std::lower_bound(plan.publicationTargets.begin(), plan.publicationTargets.end(), key);
            if (at == plan.publicationTargets.end() || *at != key) {
                plan.publicationTargets.insert(at, key);
            }
        }
    }
    return VN_OK;
}

VnResult FinishCanonicalBindingPlan(Engine& engine, CanonicalBindingPlanV1& plan) {
    if (plan.purgeExits.size() < engine.params.BindingCapacity()) {
        plan.purgeExits.resize(engine.params.BindingCapacity());
    }
    const auto result = engine.params.PreparePurgeInstancesOf(
        plan.purgeDefinitionIds.data(),
        static_cast<std::uint32_t>(plan.purgeDefinitionIds.size()),
        plan.purgeExits.data(),
        static_cast<std::uint32_t>(plan.purgeExits.size()), &plan.purge);
    if (result != VN_OK) return result;
    const auto before = BusPublicationUnionCount(engine);
    const auto after = BusPublicationUnionCount(engine, nullptr, plan.publicationTargets);
    if (after > UINT32_MAX || (after > before && !engine.propertyPublisher.TryGrowWorstCase(static_cast<std::uint32_t>(after - before), &engine.logicLogRing)))
        return VN_INVALID_CONFIG;
    plan.grownAttachments = after - before;
    return VN_OK;
}

VnResult PrepareCanonicalBindingPlan(
    Engine& engine, const PackComposition::PublishedView* previous,
    const std::vector<AcquiredCanonicalSetMember>& members,
    const std::vector<VnPackHandle>& nextHandles, const SlotPlanV1* slotPlan,
    CanonicalBindingPlanV1& plan) {
    CancelCanonicalBindingPlan(engine, plan);
    plan = CanonicalBindingPlanV1{};
    std::uint64_t incomingBindingRows = 0;
    for (const auto& member : members) {
        const auto rows = member.keptOwner != nullptr ?
            (member.keptOwner->voiceBindings ? member.keptOwner->voiceBindings->size() : 0u) :
            member.image.bindingAttachments.size();
        if (rows > UINT32_MAX - incomingBindingRows) return VN_OUT_OF_MEMORY;
        incomingBindingRows += rows;
    }
    if (!engine.PrepareVoiceBindingResolutionStorage(incomingBindingRows)) return VN_OUT_OF_MEMORY;
    plan.definitionOccupancy.assign(engine.bindings.DefinitionCapacity(), 0);
    plan.attachmentOccupancy.assign(engine.bindings.AttachmentCapacity(), 0);
    for (std::uint32_t i = 0; i < plan.definitionOccupancy.size(); ++i) {
        plan.definitionOccupancy[i] = engine.bindings.DefinitionUsedAt(i) ? 1 : 0;
    }
    for (std::uint32_t i = 0; i < plan.attachmentOccupancy.size(); ++i) {
        plan.attachmentOccupancy[i] = engine.bindings.AttachmentUsedAt(i) ? 1 : 0;
    }
    if (previous != nullptr) {
        for (const auto& owner : previous->owners) {
            bool kept = false;
            for (VnPackHandle handle : nextHandles) {
                if (handle == owner.handle) {
                    kept = true;
                    break;
                }
            }
            if (kept) {
                continue;
            }
            const VnResult result = PrepareCanonicalBindingDiff(
                engine, owner.handle, owner.bindingManifest, nullptr, slotPlan,
                plan);
            if (result != VN_OK) {
                CancelCanonicalBindingPlan(engine, plan);
                return result;
            }
        }
    }
    for (VnPackHandle handle : nextHandles) {
        PackBindingManifestV1 previousManifest;
        if (const auto* owner = FindPublishedOwner(previous, handle)) {
            previousManifest = owner->bindingManifest;
        }
        const PackCanonicalImage* nextImage = nullptr;
        for (const auto& member : members) {
            if (member.handle == handle && member.keptOwner == nullptr) {
                nextImage = &member.image;
                break;
            }
        }
        if (nextImage == nullptr) {
            continue;
        }
        const VnResult result = PrepareCanonicalBindingDiff(
            engine, handle, previousManifest, nextImage, slotPlan, plan);
        if (result != VN_OK) {
            CancelCanonicalBindingPlan(engine, plan);
            return result;
        }
    }
    const VnResult finished = FinishCanonicalBindingPlan(engine, plan);
    if (finished != VN_OK) {
        CancelCanonicalBindingPlan(engine, plan);
        return finished;
    }
    return VN_OK;
}

void CommitCanonicalBindingPlanStageA(Engine& engine,
                                      CanonicalBindingPlanV1& plan) noexcept {
    plan.busTargetsBefore = BusPublicationUnionCount(engine, nullptr, plan.publicationTargets);
    for (const auto& token : plan.attachmentRemovals) {
        if (token.IsPrepared()) {
            assert(engine.bindings.CanCommitPreparedAttachment(token));
        }
    }
    for (auto& token : plan.attachmentRemovals) {
        if (token.IsPrepared()) {
            engine.bindings.CommitPreparedAttachment(&token, &engine.busTargets);
        }
    }
    for (auto& token : plan.definitionRemovals) {
        engine.bindings.CommitPreparedDefinition(&token);
    }
    engine.params.CommitPreparedPurgeInstances(&plan.purge);
    for (VnBindingId id : plan.purgeDefinitionIds) {
        engine.bindings.PurgeVoiceEffectInstancesOf(id);
    }
}

void CommitCanonicalBindingPlanStageC(Engine& engine,
                                      CanonicalBindingPlanV1& plan,
                                      bool installBusRevisionImmediately) noexcept {
    for (auto& token : plan.definitionAdds) {
        engine.bindings.CommitPreparedDefinition(&token);
    }
    for (auto& token : plan.definitionRevisions) {
        engine.bindings.CommitPreparedDefinition(&token, installBusRevisionImmediately);
    }
    for (auto& token : plan.attachmentAdds) {
        engine.bindings.CommitPreparedAttachment(&token, nullptr);
    }
    const auto busTargetsAfter = BusPublicationUnionCount(engine);
    assert(plan.busTargetsBefore >= busTargetsAfter);
    const auto shrink = plan.busTargetsBefore - busTargetsAfter;
    engine.propertyPublisher.ShrinkWorstCase(shrink);
    plan.shrinkAttachments = shrink;
    plan.grownAttachments = 0;
    plan.publicationTargets.clear();
}

struct PreparedCanonicalPackSetV1 {
    std::shared_ptr<ExternalMediaRoot> mediaRoot;
    detail::PackDecodeBudget budget;
    detail::PackDecodeCharge staging;
    const PackComposition::PublishedView* basePublication = nullptr;
    std::uint64_t baseGeneration = 0;
    bool preserveInit = false;
    bool externalMediaUsed = false;
    std::vector<AcquiredCanonicalSetMember> members;
    PackTable::PreparedSetMutation storage;
    Spatializer::PreparedProfileSet attenuation;
    PreparedCanonicalPublication publication;
    SlotPlanV1 slotPlan{};
    std::unique_ptr<PreparedBusEffectsV1> busEffects;
    bool requiresSoleMasterEffects = false;
    std::vector<CommandRecord> commands;
    std::vector<float> authoredMixDb;
    std::vector<float> authoredOutputDb;
    std::vector<float> effectiveMixDb;
    std::vector<float> effectiveOutputDb;
    std::vector<std::uint8_t> projectedVolumeApply;
    std::vector<float> sourceMixDb;
    std::vector<float> sourceOutputDb;
    std::uint64_t bindingSourceStamp = 0;
    struct CandidateVariableInput {
        VnVariableId id{};
        float value = 0.0f;
        bool present = false;
    };
    std::vector<CandidateVariableInput> candidateVariableInputs;
    bool volumeOnly = false;
    std::uint32_t soloCount = 0;
    std::uint32_t planIndex = kInvalidTopologyPlanIndex;
    CommandQueue::BatchReservation reservation{};
    CommandQueue::PreparedBatchProof proof;
    EnginePreparedRoutingMigrationV1 unpublishedRouting{};
    std::uint32_t ownerSlot = UINT32_MAX;
    BusTopologyOwnerRecord expectedOwner{};
    BusTopologyOwnerRecord nextOwner{};
    PreviewMasterHolderV1 expectedHolder{};
    PreviewMasterHolderV1 nextHolder{};
    std::vector<Engine::CurrentWorldBusAdmissionRowV1> admission;
    Engine::CanonicalPackSetTombstoneV1 tombstone{};
    CanonicalBindingPlanV1 bindings;
    bool occupied = false;
    Engine* engine = nullptr;

    ~PreparedCanonicalPackSetV1() {
        if (engine == nullptr) {
            return;
        }
        CancelCanonicalBindingPlan(*engine, bindings);
        engine->packs.CancelPreparedSet(&storage);
        engine->spatial.CancelPreparedSet(&attenuation);
        proof.Release();
        engine->commands.CancelReservedBatch(&reservation);
        if (planIndex != kInvalidTopologyPlanIndex) {
            engine->topologyPlans.Recycle(planIndex);
        }
        engine = nullptr;
        occupied = false;
        planIndex = kInvalidTopologyPlanIndex;
    }
};

VnResult ValidateCanonicalVolumeBusProfile(const Engine& engine,
                                           const PackCanonicalImage& image) noexcept {
    const auto& header = image.busDefinitionSnapshotHeader;
    if (!image.hasBusDefinitionSnapshot || header.schemaVersion != 2 ||
        header.storageModelVersion != 2 ||
        (header.publicationCapabilityVintage != 3 &&
         header.publicationCapabilityVintage != 4 &&
         header.publicationCapabilityVintage != 5) ||
        header.profileVintage != 1 || header.renderSampleRateHz == 0 ||
        header.renderSampleRateHz > 384000 || header.mixLayout == 0 ||
        header.deviceLayout == 0 ||
        (header.runtimeCapabilityMask & ~busfingerprint::kKnownTargetCapabilityMaskV1) != 0 ||
        (header.publicationCapabilityVintage != 5 &&
         (header.effectCount != 0 || header.effectParameterCount != 0)) ||
        header.compileTargetProfileFingerprint != busfingerprint::ProfileFingerprintV1(
            header.profileVintage, header.renderSampleRateHz, header.mixLayout,
            header.deviceLayout, header.runtimeCapabilityMask)) {
        return VN_BAD_PACK;
    }
    if (header.renderSampleRateHz != engine.config.mixRate.SampleRate() ||
        header.mixLayout != engine.config.mixChannelLayout ||
        header.deviceLayout != engine.config.deviceChannelLayout ||
        (header.runtimeCapabilityMask & busfingerprint::kRequiredBusCapabilityMaskV1) !=
            busfingerprint::kRequiredBusCapabilityMaskV1) {
        return VN_CAPABILITY_UNAVAILABLE;
    }
    if (image.busDefinitionBusesV2.size() != header.busCount ||
        image.busDefinitionSendsV2.size() != header.sendCount ||
        image.busDefinitionEffects.size() != header.effectCount ||
        image.busDefinitionEffectParameters.size() != header.effectParameterCount ||
        image.busDefinitionDownmixesV2.size() != header.downmixCount ||
        image.busDefinitionCoefficients.size() != header.coefficientCount) return VN_BAD_PACK;
    for (const auto& row : image.busDefinitionBusesV2) {
        const auto output = row.busId == VN_BUS_MASTER
            ? header.deviceLayout : header.mixLayout;
        if (row.faderAfterSlot != busfingerprint::kNeutralFaderAfterSlotV1 ||
            row.outputLayout != output ||
            (header.publicationCapabilityVintage != 5 &&
             (row.effectFirst != 0 || row.effectCount != 0)) ||
            static_cast<std::uint64_t>(row.effectFirst) + row.effectCount >
                image.busDefinitionEffects.size() ||
            row.downmixCount != 1 || row.downmixFirst >= image.busDefinitionDownmixesV2.size() ||
            !TryVolumeGainFromDb(row.faderDb) ||
            !TryVolumeGainFromDb(row.outputBusVolumeDb)) return VN_BAD_PACK;
        const auto& downmix = image.busDefinitionDownmixesV2[row.downmixFirst];
        if (downmix.busId != row.busId || downmix.sourceLayout != header.mixLayout ||
            downmix.destinationLayout != output || downmix.coefficientCount != 64 ||
            downmix.coefficientFirst > image.busDefinitionCoefficients.size() ||
            image.busDefinitionCoefficients.size() - downmix.coefficientFirst < 64)
            return VN_BAD_PACK;
        float expected[64]{};
        DefaultDownmixMatrix(header.mixLayout, output, expected);
        for (std::uint32_t i = 0; i < 64; ++i) {
            if (busfingerprint::CanonicalFloatBits(expected[i]) !=
                busfingerprint::CanonicalFloatBits(
                    image.busDefinitionCoefficients[downmix.coefficientFirst + i]))
                return VN_BAD_PACK;
        }
    }
    return CanonicalVolumeBusFingerprint(image, image.busDefinitionEffects,
        image.busDefinitionEffectParameters) == header.publishedBusFingerprint &&
        header.contentGeneration == header.publishedBusFingerprint ? VN_OK : VN_BAD_PACK;
}

VnResult ValidateCanonicalV2InitBusEntries(const PackCanonicalImage& init) {
    std::map<VnBusId, const PackBusEntry*> legacy;
    for (const auto& row : init.buses) {
        if (row.busId == VN_BUS_MASTER || row.busId == VnObjectId{} ||
            !legacy.emplace(row.busId, &row).second) return VN_BAD_PACK;
    }
    if (legacy.size() + 1 != init.busDefinitionBusesV2.size()) return VN_BAD_PACK;
    for (const auto& row : init.busDefinitionBusesV2) {
        if (row.busId == VN_BUS_MASTER) continue;
        const auto found = legacy.find(row.busId);
        if (found == legacy.end()) return VN_BAD_PACK;
        const auto& old = *found->second;
        if (old.parentBusId != row.parentId ||
            busfingerprint::CanonicalFloatBits(old.volume) !=
                busfingerprint::CanonicalFloatBits(row.faderDb) ||
            busfingerprint::CanonicalFloatBits(old.outputBusVolume) !=
                busfingerprint::CanonicalFloatBits(row.outputBusVolumeDb)) return VN_BAD_PACK;
    }
    if (init.busDefinitionSnapshotHeader.publicationCapabilityVintage >= 4) {
        std::map<std::pair<VnBusId, VnBusId>, std::uint32_t> sends;
        for (const auto& row : init.busSends) {
            if (!sends.emplace(std::make_pair(row.fromBusId, row.toBusId),
                busfingerprint::CanonicalFloatBits(row.levelDb)).second)
                return VN_BAD_PACK;
        }
        if (sends.size() != init.busDefinitionSendsV2.size()) return VN_BAD_PACK;
        for (const auto& row : init.busDefinitionSendsV2) {
            const auto found = sends.find(std::make_pair(row.source, row.target));
            if (found == sends.end() || found->second !=
                busfingerprint::CanonicalFloatBits(row.levelDb)) return VN_BAD_PACK;
        }
    }
    return VN_OK;
}

// Prepare all rows of a mixed memory-backed member together. Pack publication
// consumes either raw PCM bytes or a complete array of unpublished owners.
VnResult PrepareMemoryMember(PCMRegistry& registry, std::uint64_t resourceLimit, PackCanonicalImage& image,
    std::span<const std::uint8_t> bytes, std::vector<PCMRegistry::PreparedPackSamples>& samples,
    detail::PackDecodeCharge& staging, ExternalMediaRoot* mediaRoot,
    std::shared_ptr<const std::uint8_t[]> snapshot = {}, PackRuntimeMediaReadObserver* observer = nullptr) {
    if (!image.soundMediaReferences.empty())
        return PreparePackRuntimeMediaSpan(image, bytes, registry, mediaRoot, samples, staging,
            resourceLimit ? resourceLimit : UINT64_MAX, std::move(snapshot), observer);
    if (std::none_of(image.media.begin(), image.media.end(), [](const auto& row) {
            return row.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT;
        })) return VN_OK;
    detail::DecodeResize(samples, image.media.size(), staging);
    for (std::size_t i = 0; i < image.media.size(); ++i) {
        const auto& row = image.media[i];
        const auto* blob = bytes.data() + row.blobOffset;
        VnResult result;
        if (row.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
            const auto available = staging.Budget()->limit - staging.Budget()->live;
            if (row.blobBytes > available) return VN_PACK_RESIDENT_CAPACITY;
            result = registry.PrepareResidentVorbis(row.soundId,
                {blob, blob + row.blobBytes}, static_cast<std::size_t>(available), &samples[i], &row.blobChecksum);
            if (result == VN_OK) {
                const auto view = samples[i].View();
                if (view.sampleRate != row.sampleRate || view.channelCount != row.channelCount ||
                    view.frames != row.frameCount || view.loop.startFrame != row.loopStartFrame ||
                    view.loop.endFrame != row.loopEndFrame ||
                    bool(view.loop.endFrame) != bool(row.flags & HK_PACK_MEDIA_FLAG_LOOPABLE))
                    return VN_BAD_PACK;
                staging.Add(view.encoded->ResidentBytes());
            }
        } else {
            std::array<const float*, kMaxChannels> planes{};
            for (std::uint32_t ch = 0; ch < row.channelCount; ++ch)
                planes[ch] = reinterpret_cast<const float*>(blob) + ch * row.frameCount;
            VnPCMDesc desc{};
            desc.structSize = sizeof(desc); desc.sampleRate = row.sampleRate; desc.channels = row.channelCount;
            desc.frames = row.frameCount; desc.layout = VN_PCM_LAYOUT_PLANAR; desc.policy = VN_PCM_POLICY_COPY;
            desc.samplesPlanar = planes.data();
            result = registry.PreparePackSamples(row.soundId, &desc, &samples[i],
                CanonicalPcmLoop(row), &staging);
        }
        if (result != VN_OK) return result;
    }
    return VN_OK;
}

struct TraceExternalRuntimeMedia final : PackRuntimeMediaReadObserver {
    struct Access {
        VnObjectId id;
        std::string language;
        bool probe;
        VnResult result;
        std::uint64_t resource;
    };
    explicit TraceExternalRuntimeMedia(TraceRecorder* recorder) : recorder(recorder) {}
    TraceRecorder* recorder;
    std::uint64_t packResource = 0;
    void OnPackSource(std::shared_ptr<const StreamByteSource>& source) noexcept override {
        packResource = tracing::ObservePackSource(recorder, source);
    }
    std::vector<Access> accesses;
    std::shared_ptr<TraceRuntimeMediaImage> pending;

    void FailTrace() noexcept { (void)tracing::RecordPackBytes(recorder, nullptr, 0); }

    void OnLocate(const PackSoundMediaReference& ref, VnResult result,
                  const std::shared_ptr<const PackMediaRange>& range) noexcept override try {
        CommitReads(VN_OK);
        if (!tracing::Active(recorder)) return;
        const auto token = result == VN_OK ? tracing::ObserveRuntimeMediaOpens(recorder, *range->external) : 0;
        accesses.push_back({ref.mediaId, ref.language, true, result, token});
    } catch (const std::bad_alloc&) { FailTrace(); }

    void OnOpen(const PackSoundMediaReference& ref, VnResult result,
                std::shared_ptr<const StreamByteSource>& source) noexcept override try {
        CommitReads(VN_OK);
        if (!tracing::Active(recorder)) return;
        if (result != VN_OK) {
            accesses.push_back({ref.mediaId, ref.language, false, result, 0});
            return;
        }
        const auto size = source->ByteCount();
        if (size > UINT32_MAX - 24u) { FailTrace(); return; }
        auto image = std::make_shared<TraceRuntimeMediaImage>(static_cast<std::size_t>(size));
        auto observed = std::make_shared<TraceRuntimeMediaSource>(source, image);
        accesses.push_back({ref.mediaId, ref.language, false, VN_OK, UINT64_MAX});
        pending = std::move(image);
        source = std::move(observed);
    } catch (const std::bad_alloc&) { FailTrace(); }

    void CommitReads(VnResult activation) noexcept {
        auto image = std::move(pending);
        if (!image || !tracing::Active(recorder)) return;
        auto& access = accesses.back();
        if (image->readFailed) {
            if (activation == VN_OK) { FailTrace(); return; }
            access.result = activation;
            access.resource = 0;
        } else if (!image->bytes.empty()) {
            access.resource = tracing::RecordPackBytes(recorder, image->bytes.data(), image->bytes.size());
        }
    }
};

struct CanonicalMemberInputs {
    PCMRegistry& registry;
    std::uint64_t resourceLimit;
    const PackByteSourceCall& sources;
};

VnResult AcquireCanonicalSetMember(const CanonicalMemberInputs& inputs, const VnPackLoadDesc& load,
    const detail::PackDecodeBudget& budget, ExternalMediaRoot* mediaRoot,
    AcquiredCanonicalSetMember* out, std::uint64_t* traceResource = nullptr,
    std::span<const AcquiredCanonicalSetMember> previous = {},
    TraceExternalRuntimeMedia* external = nullptr) {
    if (!budget || budget->live > budget->limit) return VN_PACK_RESIDENT_CAPACITY;
    out->encodedStaging = detail::PackDecodeCharge(budget);
    out->sampleStaging = detail::PackDecodeCharge(budget);
    VnResult parsed = VN_OK;
    CanonicalByteSpanGuard guard{load};
    const std::uint8_t* preparedBytes = nullptr;
    const auto byteSource = (load.flags & kPackLoadFlagByteSource) != 0
        ? inputs.sources.Find(load.providerUserData) : nullptr;
    if ((load.flags & VN_PACK_LOAD_FLAG_PROVIDER) == 0) {
        std::string path;
        if (byteSource == nullptr) {
            const auto rooted = ResolveCanonicalFilePath(load, &path);
            if (rooted != VN_OK) return rooted;
        }
        detail::PackDecodeCharge candidateScratch(budget);
        std::size_t candidateCount = 0;
        for (const auto& member : previous)
            if (member.image.soundMediaReferences.empty()) candidateCount += member.samples.size();
        std::vector<const PCMRegistry::PreparedPackSamples*> candidates;
        detail::DecodeReserve(candidates, candidateCount, candidateScratch);
        for (const auto& member : previous) {
            if (!member.image.soundMediaReferences.empty()) continue;
            for (const auto& samples : member.samples) candidates.push_back(&samples);
        }
        bool retry = false;
        if (external) external->packResource = 0;
        parsed = byteSource != nullptr
            ? ReadPackCanonicalSource(byteSource, inputs.registry, &out->image, &out->samples,
                  &out->byteCount, &out->hash, budget->limit - budget->live,
                  candidates, &retry, budget, &out->sampleStaging, false, mediaRoot, external)
            : ReadPackCanonicalFile(path.c_str(), inputs.registry, &out->image, &out->samples,
                  &out->byteCount, &out->hash, budget->limit - budget->live,
                  candidates, &retry, nullptr, budget, &out->sampleStaging, false, mediaRoot, external);
        if (external && traceResource) {
            *traceResource = external->packResource;
            if ((parsed == VN_BAD_PACK || parsed == VN_PACK_PROVIDER_FAILED) &&
                tracing::DiscardUnreadablePack(external->recorder, *traceResource))
                *traceResource = 0;
        }
        if (parsed == VN_OK) {
            out->boundedFile = true;
        } else if (!retry) {
            return parsed;
        }
    }
    if (!out->boundedFile) {
        const auto acquired = AcquireCanonicalBytes(load, &out->bytes, &guard.span, &guard.release,
            budget->limit - budget->live, byteSource.get());
        if (acquired != VN_OK) { return acquired; }
        if (guard.span.structSize != sizeof(VnPackByteSpan) || guard.span.reserved0 != 0) {
            return VN_PACK_PROVIDER_FAILED;
        }
        out->encodedStaging.Add(guard.span.byteCount);
        out->byteCount = guard.span.byteCount;
        const bool recording = traceResource != nullptr && external != nullptr;
        const bool haveImage = !recording &&
            TakeResidentDirectoryImage(load, guard.span, budget, out->image, out->hash);
        // Directory bytes stay immutable until this visit ends. Vorbis preparation
        // copies each blob into its final owner before releasing the provider.
        if (haveImage && !out->image.media.empty() &&
            std::all_of(out->image.media.begin(), out->image.media.end(), [](const auto& row) {
                return row.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT;
            })) {
            preparedBytes = guard.span.bytes;
        } else {
            const auto adopted = AdoptOwnedPackBytes(guard.span, &out->bytes);
            if (adopted != VN_OK) return adopted;
            preparedBytes = out->bytes.get();
        }
        if (recording) {
            *traceResource = harken::tracing::RecordPackBytes(external->recorder, out->bytes.get(), out->byteCount);
            parsed = ParsePackForResidentPreparation(out->bytes.get(), out->byteCount, &out->image, &out->hash, budget);
        } else if (!haveImage) {
            parsed = ParsePackForResidentPreparation(out->bytes.get(), out->byteCount,
                                             &out->image, &out->hash, budget);
        }
    }
    if (parsed != VN_OK) { return parsed; }
    if (!out->boundedFile) {
        std::shared_ptr<const std::uint8_t[]> snapshot;
        if (traceResource && (load.flags & VN_PACK_LOAD_FLAG_PROVIDER) == 0 &&
            std::any_of(out->image.soundMediaReferences.begin(), out->image.soundMediaReferences.end(), [](const auto& ref) {
                return ref.location == HK_PACK_MEDIA_LOCATION_EMBEDDED && ref.loadMode == HK_PACK_MEDIA_LOAD_STREAM;
            })) {
            snapshot = std::move(out->bytes);
            if (*traceResource) *traceResource |= kTracePackRandomAccess;
        }
        const auto prepared = PrepareMemoryMember(inputs.registry, inputs.resourceLimit, out->image, {preparedBytes, static_cast<std::size_t>(out->byteCount)},
            out->samples, out->sampleStaging, mediaRoot, std::move(snapshot), external);
        if (prepared != VN_OK) return prepared;
        if (!out->samples.empty()) {
            out->bytes.reset();
            out->encodedStaging.Reset();
            out->boundedFile = true;
        }
    }
    if (out->image.requirement.storageModelVersion != 2) { return VN_PACK_INCOMPATIBLE; }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFault(PackStagingFault::AfterParse) || PackFault(PackStagingFault::PartitionDecode)) {
        return VN_BAD_PACK;
    }
#endif
    if (out->image.packStableId != load.packStableId) { return VN_UNKNOWN_ID; }
    return VN_OK;
}

VnResult ValidateCanonicalSetReferences(const PackComposition::PublishedView& next,
    const PackComposition::PublishedView* previous) noexcept {
    using PropertyId = playableproperties::PlayablePropertyIdV1;
    constexpr auto attenuationSlot = static_cast<std::size_t>(PropertyId::SpatialAttenuationRef) - 1;
    constexpr auto busSlot = static_cast<std::size_t>(PropertyId::OutputBusRef) - 1;
    const auto busExists = [&](VnBusId id) {
        if (id == VnObjectId{}) {
            return true;
        }
        return std::any_of(next.catalog.busDefinitionBusesV2.begin(),
            next.catalog.busDefinitionBusesV2.end(),
            [&](const auto& bus) { return bus.busId == id; });
    };
    const auto validate = [&](const PlayablePropertyPayloadViewV1& payload) -> VnResult {
        if ((payload.presentMask & (UINT64_C(1) << attenuationSlot)) != 0) {
            const auto id = payload.values[attenuationSlot].objectId;
            if (id != VnObjectId{} && next.attenuationBindings.GenerationFor(id) == 0) {
                return previous != nullptr && previous->attenuationBindings.GenerationFor(id) != 0
                    ? VN_IN_USE : VN_BAD_PACK;
            }
        }
        if ((payload.presentMask & (UINT64_C(1) << busSlot)) != 0 &&
            !busExists(payload.values[busSlot].objectId)) { return VN_BAD_PACK; }
        for (std::uint32_t i = 0; i < payload.sendCount; ++i) {
            if (!busExists(payload.sends[i].targetBusId)) { return VN_BAD_PACK; }
        }
        return VN_OK;
    };
    for (const auto& owner : next.owners) {
        for (std::uint32_t i = 0; i < owner.view.playablePropertyCount; ++i) {
            const auto& row = owner.view.playableProperties[i];
            auto result = validate(row.payload);
            if (result != VN_OK) { return result; }
            for (std::uint32_t j = 0; j < row.structuralAncestorCount; ++j) {
                result = validate(row.structuralAncestors[j].payload);
                if (result != VN_OK) { return result; }
            }
        }
        for (std::uint32_t i = 0; i < owner.view.playableOccurrenceCount; ++i) {
            const auto result = validate(owner.view.playableOccurrences[i].payload);
            if (result != VN_OK) { return result; }
        }
    }
    return VN_OK;
}

void CollectRetainedResourceTokens(const Engine& engine,
    std::vector<PackResourceRevisionToken>* out) {
    out->clear();
    const auto* published = engine.packComposition.Published();
    if (published == nullptr) {
        return;
    }
    for (const auto& owner : published->owners) {
        if (owner.resourceToken != 0 &&
            engine.packComposition.HasLiveResourceToken(owner.resourceToken)) {
            out->push_back(owner.resourceToken);
        }
    }
    std::sort(out->begin(), out->end());
    out->erase(std::unique(out->begin(), out->end()), out->end());
}

void CollectRetainedProfileKeys(const Engine& engine,
    std::vector<Spatializer::RetainedProfileKey>* out) {
    out->clear();
    const auto push = [&](VnAttenuationId id, std::uint64_t generation) {
        if (id == VnObjectId{} || generation == 0) {
            return;
        }
        if (CanonicalAttenuationGenerationIsLiveV1(engine, id, generation)) {
            out->push_back({id, generation});
        }
    };
    const auto* published = engine.packComposition.Published();
    if (published != nullptr) {
        for (std::uint32_t i = 0; i < published->attenuationBindings.count; ++i) {
            push(published->attenuationBindings.entries[i].id,
                 published->attenuationBindings.entries[i].generation);
        }
    }
    for (const auto& pending : engine.pendingStarts) {
        if (pending.active && pending.hasAttenuation) {
            push(pending.attenuationId, pending.attenuationGeneration);
        }
    }
    for (const auto& park : engine.parkRecords) {
        if (park.active) {
            push(park.spatial.attenuationId, park.spatial.attenuationGeneration);
        }
    }
    Spatializer::SpatialVoiceState state{};
    const auto inspect = [&](VnVoiceHandle handle) {
        if (engine.spatial.CaptureVoice(handle, &state)) {
            push(state.attenuationId, state.attenuationGeneration);
        }
    };
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle handle, std::uint32_t, std::uint32_t, bool) { inspect(handle); });
    engine.ledger.ForEachPlayableOwnedLive(
        [&](VnVoiceHandle handle, const VoiceLedger::PlayableParentRef&) { inspect(handle); });
    std::sort(out->begin(), out->end(), [](const auto& a, const auto& b) {
        return a.id < b.id || (a.id == b.id && a.generation < b.generation);
    });
    out->erase(std::unique(out->begin(), out->end(), [](const auto& a, const auto& b) {
        return a.id == b.id && a.generation == b.generation;
    }), out->end());
}

bool AttenuationMirrorVoiceAlive(void* context, VnVoiceHandle handle) noexcept {
    auto* engine = static_cast<Engine*>(context);
    // An exclusively held render payload is inaccessible but still alive.
    return engine != nullptr && engine->voices.IsAlive(handle);
}

} // namespace

void ReclaimRetiredAttenuationProfiles(Engine& engine) noexcept {
    harken::detail::LogicAllocCallScope backgroundAllocation;
    auto& keys = engine.retainedProfileKeyScratch;
    if (engine.spatial.RetainedProfileCount() == 0) {
        keys.clear();
        engine.spatial.SweepEndedVoices(&AttenuationMirrorVoiceAlive, &engine);
        return;
    }
    const std::size_t reserved = keys.capacity();
    if (reserved == 0) {
        return;
    }
    try {
        keys.clear();
        CollectRetainedProfileKeys(engine, &keys);
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        keys.clear();
        return;
    } catch (const std::length_error&) {
        keys.clear();
        return;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        keys.clear();
        return;
    }
    if (keys.capacity() != reserved || keys.size() > reserved) {
        keys.clear();
        return;
    }
    std::sort(keys.begin(), keys.end(), [](const auto& left, const auto& right) {
        return left.id < right.id || (left.id == right.id && left.generation < right.generation);
    });
    keys.erase(std::unique(keys.begin(), keys.end(), [](const auto& left, const auto& right) {
        return left.id == right.id && left.generation == right.generation;
    }), keys.end());
    struct RetainKeyInsert {
        Engine* engine = nullptr;
        std::vector<Spatializer::RetainedProfileKey>* keys = nullptr;
        std::size_t reserved = 0;
        bool overflow = false;
    } insert{&engine, &keys, reserved, false};
    const auto keepNamedSlot = [](void* context, VnAttenuationId id,
                                  std::uint64_t generation) noexcept {
        auto* row = static_cast<RetainKeyInsert*>(context);
        const Spatializer::RetainedProfileKey key{id, generation};
        const auto less = [](const Spatializer::RetainedProfileKey& left,
                             const Spatializer::RetainedProfileKey& right) {
            return left.id < right.id ||
                (left.id == right.id && left.generation < right.generation);
        };
        if (std::binary_search(row->keys->begin(), row->keys->end(), key, less)) {
            return true;
        }
        if (!row->engine->packComposition.HasLiveAttenuationGeneration(id, generation)) {
            return true;
        }
        if (row->keys->size() >= row->reserved ||
            row->keys->size() >= row->keys->capacity()) {
            row->overflow = true;
            return false;
        }
        const auto at = std::upper_bound(row->keys->begin(), row->keys->end(), key, less);
        row->keys->insert(at, key);
        return true;
    };
    if (!engine.spatial.VisitPublishedRetainSlots(keepNamedSlot, &insert) ||
        insert.overflow || keys.capacity() != reserved || keys.size() > reserved) {
        keys.clear();
        return;
    }
    if (engine.spatial.CheckRetainedProfileKeys(keys) != VN_OK) {
        keys.clear();
        return;
    }
    engine.spatial.SweepEndedVoices(&AttenuationMirrorVoiceAlive, &engine);
    (void)engine.spatial.SweepRetainedProfiles(keys);
}

namespace {

bool SnapshotHasMaster(const PackCanonicalImage& image) noexcept {
    return std::any_of(image.busDefinitionBusesV2.begin(),
        image.busDefinitionBusesV2.end(),
        [](const auto& bus) { return bus.busId == VN_BUS_MASTER; });
}

VnResult PreparePackGraphV1(Engine& engine, const PackCanonicalImage* image,
                            VnPackHandle initHandle, PreparedCanonicalPackSetV1& out) {
    if (initHandle == 0 || engine.BusCapacity() == 0 ||
        (image != nullptr && (!image->hasBusDefinitionSnapshot || !SnapshotHasMaster(*image)))) {
        return VN_BAD_PACK;
    }
    const bool volumeOnly = image != nullptr;
    std::vector<std::pair<VnBusId, VnBusId>> snapshotBuses;
    struct SnapshotSend {
        VnBusId source{};
        VnBusId target{};
        float levelDb = 0.0f;
    };
    std::vector<SnapshotSend> snapshotSends;
    if (image != nullptr) {
        for (const auto& row : image->busDefinitionBusesV2)
            snapshotBuses.emplace_back(row.busId, row.parentId);
        for (const auto& row : image->busDefinitionSendsV2)
            snapshotSends.push_back({row.source, row.target, row.levelDb});
    }
    std::map<VnBusId, std::pair<VnBusId, bool>> graph;
    for (std::uint32_t slot = 0; slot < engine.buses.BusCount(); ++slot) {
        if (!engine.buses.AliveAt(slot)) {
            continue;
        }
        const bool own = slot != 0 && engine.busControl.Cookies()[slot] == initHandle;
        if (own && engine.busControl.OwnerIds()[slot] != 0 &&
            engine.busControl.OwnerIds()[slot] != kCanonicalPackSetMasterOwnerId) {
            return VN_IN_USE;
        }
        if (own) {
            continue;
        }
        const VnBusId id = engine.buses.IdAt(slot);
        const VnBusId parent = slot == 0 ? VnObjectId{} : engine.buses.IdAt(engine.buses.ParentOf(slot));
        if (id == VnObjectId{} || (slot != 0 && parent == VnObjectId{})) {
            return VN_IN_USE;
        }
        graph.emplace(id, std::make_pair(parent, false));
    }
    if (image != nullptr) {
        for (const auto& [id, parent] : snapshotBuses) {
            if (id == VN_BUS_MASTER) {
                if (parent != VnObjectId{}) {
                    return VN_BAD_PACK;
                }
                continue;
            }
            if (id == VnObjectId{} || parent == VnObjectId{} || graph.contains(id)) {
                return VN_IN_USE;
            }
            graph.emplace(id, std::make_pair(parent, true));
        }
    }
    if (!graph.contains(VN_BUS_MASTER)) {
        return VN_BAD_PACK;
    }
    if (graph.size() >= UINT32_MAX) return VN_BACKPRESSURE;
    for (const auto& [id, row] : graph) {
        if (id != VN_BUS_MASTER && !graph.contains(row.first)) {
            return row.second ? VN_BAD_PACK : VN_IN_USE;
        }
    }
    std::vector<VnBusId> ids;
    std::map<VnBusId, std::uint32_t> indexes;
    for (const auto& [id, row] : graph) {
        indexes.emplace(id, static_cast<std::uint32_t>(ids.size()));
        ids.push_back(id);
    }
    std::vector<std::uint32_t> parents(ids.size(), 0), generations(ids.size(), 1);
    std::vector<std::uint8_t> alive(ids.size(), 1);
    BusSendTable sends;
    const auto oldHandle = out.basePublication != nullptr
        ? out.basePublication->initHandle : 0;
    for (const auto& [id, row] : graph) {
        const auto index = indexes.at(id);
        parents[index] = id == VN_BUS_MASTER ? index : indexes.at(row.first);
    }
    for (auto edge : engine.busSends.Records()) {
        if (oldHandle != 0 && edge.ownerCookie == oldHandle) continue;
        if (!engine.buses.AliveAt(edge.source) || !engine.buses.AliveAt(edge.target) ||
            !graph.contains(engine.buses.IdAt(edge.source)) ||
            !graph.contains(engine.buses.IdAt(edge.target))) return VN_IN_USE;
        edge.source = indexes.at(engine.buses.IdAt(edge.source));
        edge.target = indexes.at(engine.buses.IdAt(edge.target));
        edge.applyLevel = false;
        sends.Add(edge);
    }
    if (image != nullptr) {
        for (const auto& send : snapshotSends) {
            if (!indexes.contains(send.source) || !indexes.contains(send.target) ||
                send.source == send.target || !TryVolumeGainFromDb(send.levelDb)) return VN_BAD_PACK;
            const auto from = indexes.at(send.source), to = indexes.at(send.target);
            if (const auto* existing = sends.Find(from, to))
                return existing->generation != 0 ? VN_IN_USE : VN_BAD_PACK;
            BusSendRecord edge;
            edge.source = from;
            edge.target = to;
            edge.levelDb = send.levelDb;
            edge.ownerCookie = initHandle;
            edge.preparedGain = std::pow(10.0f, send.levelDb / 20.0f);
            edge.applyLevel = true;
            sends.Add(edge);
        }
    }
    ProspectiveTopologyView view{};
    view.busCount = static_cast<std::uint32_t>(ids.size());
    view.busIds = ids.data();
    view.parents = parents.data();
    view.generations = generations.data();
    view.alive = alive.data();
    view.sends = &sends;
    std::vector<std::uint32_t> feederScratch(ids.size(), 0);
    std::vector<std::uint32_t> emittedFeederScratch(ids.size(), 0);
    std::vector<std::uint8_t> emittedScratch(ids.size(), 0);
    view.feederCount = feederScratch.data();
    view.emittedFeeders = emittedFeederScratch.data();
    view.emitted = emittedScratch.data();
    if (!ProspectiveTopologyIsAcyclic(engine, &view)) return VN_BAD_PACK;
    if (!BuildSlotPlanFromProspective(engine, &view, 0, out.slotPlan)) return VN_NO_BUS;
    BusSendTable remappedSends;
    remappedSends.Reserve(sends.Count());
    // Reserve continuing ordinals before filling holes with newly authored edges.
    for (int retainedPass = 1; retainedPass >= 0; --retainedPass) {
        for (auto edge : sends.Records()) {
            const auto sourceId = ids[edge.source], targetId = ids[edge.target];
            const auto source = FindAssignedSlot(out.slotPlan, sourceId);
            const auto target = FindAssignedSlot(out.slotPlan, targetId);
            const auto oldSource = engine.buses.FindIndex(sourceId);
            const auto oldTarget = engine.buses.FindIndex(targetId);
            const auto* prior = engine.busSends.Find(oldSource, oldTarget);
            const bool foreign = edge.generation != 0;
            const bool retained = prior && source == oldSource && target == oldTarget &&
                out.slotPlan.generations[source] == engine.buses.GenerationAt(source) &&
                out.slotPlan.generations[target] == engine.buses.GenerationAt(target) &&
                (foreign ? prior->generation == edge.generation :
                    oldHandle != 0 && prior->ownerCookie == oldHandle && oldHandle == initHandle);
            if (foreign && !retained) return VN_IN_USE;
            if (retained != (retainedPass != 0)) continue;
            edge.source = source;
            edge.target = target;
            edge.slot = retained ? prior->slot : UINT32_MAX;
            edge.generation = retained ? prior->generation : engine.NewBusSendGeneration();
            if (edge.generation == 0) return VN_RUNTIME_RECREATE_REQUIRED;
            edge.applyLevel = !foreign && (!retained || prior->levelDb != edge.levelDb);
            edge.rampMs = retained && edge.applyLevel && image != nullptr &&
                image->busDefinitionSnapshotHeader.publicationCapabilityVintage >= 4 ? 20u : 0u;
            remappedSends.Add(edge);
        }
    }
    out.slotPlan.sends.Swap(remappedSends);
    const auto capacity = engine.BusCapacity();
    if (volumeOnly || (image == nullptr && oldHandle != 0 &&
        engine.busControl.Effects().HasOwner(0, oldHandle))) out.slotPlan.neutralSlots[0] = 1;
    if (image != nullptr) {
        for (const auto& [id, parent] : snapshotBuses) {
            (void)parent;
            if (id == VN_BUS_MASTER) {
                continue;
            }
            const auto slot = FindAssignedSlot(out.slotPlan, id);
            if (slot == UINT32_MAX || slot >= out.slotPlan.busCookies.size()) {
                return VN_NO_BUS;
            }
            out.slotPlan.busOwnerIds[slot] = 0;
            out.slotPlan.busCookies[slot] = initHandle;
            out.slotPlan.neutralSlots[slot] = 1;
        }
    }
    for (const auto& removed : out.slotPlan.removed) {
        if (out.slotPlan.busCookies[removed.slot] != initHandle) return VN_IN_USE;
        out.slotPlan.busCookies[removed.slot] = 0;
        out.slotPlan.busOwnerIds[removed.slot] = 0;
    }
    if (engine.acceptedBusTopologyRevision == UINT64_MAX) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    engine.topologyPlans.DrainRetire();
    // Register the owner before acquiring a plan so every refusal can unwind it.
    out.engine = &engine;
    out.planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
    if (out.planIndex == kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    ProspectiveTopologyView remapped{};
    ApplySlotPlanToProspective(out.slotPlan, remapped);
    FillLiveOrPreparedPlan(engine, engine.topologyPlans, out.planIndex, &remapped);
    out.volumeOnly = volumeOnly;
    // Publication v5 owns its snapshot rows. Older publications retain their
    // sidecar effects through the same atomic installer.
    std::vector<PackBusDefinitionEffect> legacyEffects;
    std::vector<PackBusDefinitionEffectParameter> legacyParameters;
    if (image != nullptr && image->busDefinitionSnapshotHeader.publicationCapabilityVintage < 5) {
        for (const auto& effect : image->busEffects) {
            const auto first = static_cast<std::uint32_t>(legacyParameters.size());
            legacyEffects.push_back({effect.busId, effect.effectId, effect.slot,
                effect.effectType, effect.descriptorVintage, effect.bypass, first, effect.paramCount});
            for (std::uint32_t p = 0; p < effect.paramCount; ++p)
                legacyParameters.push_back({p, effect.params[p]});
        }
    }
    out.busEffects = std::make_unique<PreparedBusEffectsV1>();
    const bool snapshotEffects = image != nullptr &&
        image->busDefinitionSnapshotHeader.publicationCapabilityVintage == 5;
    const bool masterEffects = snapshotEffects
        ? std::any_of(image->busDefinitionEffects.begin(), image->busDefinitionEffects.end(),
            [](const auto& row) { return row.busId == VN_BUS_MASTER; })
        : std::any_of(legacyEffects.begin(), legacyEffects.end(),
            [](const auto& row) { return row.busId == VN_BUS_MASTER; });
    if (masterEffects && !PreviewOwnsSoleMasterV1(engine, kCanonicalPackSetMasterOwnerId))
        return VN_IN_USE;
    out.requiresSoleMasterEffects = masterEffects;
    for (const auto& removed : out.slotPlan.removed)
        if (!CanResetVolumeOnlyNonVolumePropertiesV2(engine, removed.slot, oldHandle, oldHandle))
            return VN_IN_USE;
    if (image == nullptr) {
        if (out.slotPlan.neutralSlots[0] != 0 &&
            !CanResetVolumeOnlyNonVolumePropertiesV2(engine, 0, oldHandle, oldHandle)) return VN_IN_USE;
    }
    const auto effects = out.busEffects->Prepare(engine, out.slotPlan,
        snapshotEffects ? std::span<const PackBusDefinitionEffect>(image->busDefinitionEffects)
                        : std::span<const PackBusDefinitionEffect>(legacyEffects),
        snapshotEffects ? std::span<const PackBusDefinitionEffectParameter>(image->busDefinitionEffectParameters)
                        : std::span<const PackBusDefinitionEffectParameter>(legacyParameters),
        oldHandle, image != nullptr ? initHandle : 0);
    if (effects != VN_OK) return effects;
    if (volumeOnly) {
        out.authoredMixDb.assign(capacity, 0.0f);
        out.authoredOutputDb.assign(capacity, 0.0f);
        out.effectiveMixDb.assign(capacity, 0.0f);
        out.effectiveOutputDb.assign(capacity, 0.0f);
        const auto allowedCookie = out.basePublication != nullptr
            ? out.basePublication->initHandle : 0;
        for (const auto& row : image->busDefinitionBusesV2) {
            const auto slot = FindAssignedSlot(out.slotPlan, row.busId);
            if (slot == UINT32_MAX || slot >= capacity ||
                out.slotPlan.neutralSlots[slot] == 0) return VN_BAD_PACK;
            const float authoredMix = row.faderDb;
            const float authoredOutput = row.outputBusVolumeDb;
            const bool retained = slot < engine.buses.BusCount() &&
                engine.buses.AliveAt(slot) && engine.buses.IdAt(slot) == row.busId &&
                engine.buses.GenerationAt(slot) == out.slotPlan.generations[slot];
            if (retained && !CanResetVolumeOnlyNonVolumePropertiesV2(
                    engine, slot, allowedCookie, out.busEffects ? allowedCookie : 0))
                return VN_IN_USE;
            const float effectiveMix = retained
                ? engine.busTargets.ReduceWithSlot(slot, kBusTargetBusVolume,
                    BusTargetStore::kSlotAuthoredIndex, authoredMix) : authoredMix;
            const float effectiveOutput = retained
                ? engine.busTargets.ReduceWithSlot(slot, kBusTargetBusOutputVolume,
                    BusTargetStore::kSlotAuthoredIndex, authoredOutput) : authoredOutput;
            if (!TryVolumeGainFromDb(authoredMix) ||
                !TryVolumeGainFromDb(authoredOutput) ||
                !TryVolumeGainFromDb(effectiveMix) ||
                !TryVolumeGainFromDb(effectiveOutput)) return VN_BAD_PACK;
            out.authoredMixDb[slot] = authoredMix;
            out.authoredOutputDb[slot] = authoredOutput;
            out.effectiveMixDb[slot] = effectiveMix;
            out.effectiveOutputDb[slot] = effectiveOutput;
            engine.topologyPlans.BusVolumeApplyData(out.planIndex)[slot] =
                (out.busEffects ? 0 : kApplyBusNeutralProperties) |
                kApplyBusVolume | kApplyBusOutputVolume;
            engine.topologyPlans.PreparedBusVolumeDbData(out.planIndex)[slot] = effectiveMix;
            engine.topologyPlans.PreparedBusOutputVolumeDbData(out.planIndex)[slot] = effectiveOutput;
            engine.topologyPlans.PreparedBusVolumeRampMsData(out.planIndex)[slot] = 0;
            const auto outputLayout = slot == 0
                ? engine.config.deviceChannelLayout : engine.config.mixChannelLayout;
            engine.topologyPlans.OutputLayoutData(out.planIndex)[slot] = outputLayout;
            engine.topologyPlans.SetCustomDownmix(out.planIndex, slot, {});
        }
        if (!ValidateTopologyPlanVolumesV1(engine.topologyPlans.View(out.planIndex)))
            return VN_BAD_PACK;
    }
    engine.topologyPlans.MigrationTargetsData(out.planIndex)[0] = 0;
    for (std::uint32_t slot = 0; slot < out.slotPlan.busCount &&
         slot < engine.BusCapacity(); ++slot) {
        engine.topologyPlans.MigrationTargetsData(out.planIndex)[slot] =
            out.slotPlan.migrationTargets.empty() ? slot : out.slotPlan.migrationTargets[slot];
    }
    out.commands.resize(1);
    if (out.busEffects) {
        const auto effects = out.busEffects->Commands();
        out.commands.insert(out.commands.end(), effects.begin(), effects.end());
    }
    if (out.commands.size() > UINT32_MAX ||
        !AtomicBatchFitsCapacities(engine, static_cast<std::uint32_t>(out.commands.size())))
        return VN_INVALID_CONFIG;
    const auto commandCount = static_cast<std::uint32_t>(out.commands.size());
    if (!AdmitCommandBatch(engine, commandCount) ||
        !engine.commands.ReserveBatch(commandCount, &out.reservation)) {
        return VN_BACKPRESSURE;
    }
    if (!PrepareUnpublishedTimelineRoutingV1(engine, engine.topologyPlans.View(out.planIndex),
                                             out.unpublishedRouting)) {
        return VN_BACKPRESSURE;
    }
    out.occupied = true;
    return VN_OK;
}

VnResult ProjectCanonicalVolumeBindingsV2(Engine& engine,
                                          PreparedCanonicalPackSetV1& prepared) {
    if (!prepared.volumeOnly) return VN_OK;
    prepared.bindingSourceStamp = ComputeBusBindingSourceStamp(engine.bindings, engine.params);
    prepared.sourceMixDb.resize(prepared.slotPlan.busCount);
    prepared.sourceOutputDb.resize(prepared.slotPlan.busCount);
    for (std::uint32_t slot = 0; slot < prepared.slotPlan.busCount; ++slot) {
        prepared.sourceMixDb[slot] = engine.busTargets.Reduce(slot, kBusTargetBusVolume);
        prepared.sourceOutputDb[slot] = engine.busTargets.Reduce(slot, kBusTargetBusOutputVolume);
    }
    BindingTable bindings = engine.bindings;
    BusTargetStore targets = engine.busTargets;
    const auto& plan = prepared.bindings;
    for (const auto& original : plan.attachmentRemovals) {
        auto token = original;
        bindings.CommitPreparedAttachment(&token, &targets);
    }
    for (const auto& original : plan.definitionRemovals) {
        auto token = original;
        bindings.CommitPreparedDefinition(&token);
    }
    for (const auto& original : plan.definitionAdds) {
        auto token = original;
        bindings.CommitPreparedDefinition(&token);
    }
    for (const auto& original : plan.definitionRevisions) {
        auto token = original;
        bindings.CommitPreparedDefinition(&token, true);
    }
    for (const auto& original : plan.attachmentAdds) {
        auto token = original;
        bindings.CommitPreparedAttachment(&token, nullptr);
    }
    std::vector<VnVariableId> candidateIds;
    bindings.ForEachBusAttachment([&](const auto&, const auto& definition) {
        candidateIds.push_back(definition.variableId);
    });
    std::sort(candidateIds.begin(), candidateIds.end());
    candidateIds.erase(std::unique(candidateIds.begin(), candidateIds.end()), candidateIds.end());
    prepared.candidateVariableInputs.reserve(candidateIds.size());
    for (VnVariableId id : candidateIds) {
        float value = 0.0f;
        const bool present = engine.params.ScopedVariableValue(nullptr, 0, id, &value);
        prepared.candidateVariableInputs.push_back({id, value, present});
    }
    ParamSystem params = engine.params;
    params.ClearInstalledValues();
    bool globalsReady = true;
    prepared.publication.variables.ForEachGlobal([&](VnVariableId id, float value) {
        globalsReady &= params.SetInstalledValue(id, value) == VN_OK;
    });
    if (!globalsReady) return VN_BAD_PACK;
    for (const auto& row : prepared.members.front().image.busDefinitionBusesV2) {
        const auto slot = FindAssignedSlot(prepared.slotPlan, row.busId);
        const bool retained = slot < engine.buses.BusCount() &&
            engine.buses.AliveAt(slot) && engine.buses.IdAt(slot) == row.busId &&
            engine.buses.GenerationAt(slot) == prepared.slotPlan.generations[slot];
        if (!retained)
            targets.InitializeBusGeneration(slot, prepared.slotPlan.generations[slot]);
        targets.SetSlot(slot, kBusTargetBusVolume,
            BusTargetStore::kSlotAuthoredIndex, prepared.authoredMixDb[slot]);
        targets.SetSlot(slot, kBusTargetBusOutputVolume,
            BusTargetStore::kSlotAuthoredIndex, prepared.authoredOutputDb[slot]);
    }
    bindings.EvaluateBusAttachments(params, targets);
    prepared.projectedVolumeApply.assign(prepared.slotPlan.busCount, 0);
    for (std::uint32_t slot = 0; slot < prepared.slotPlan.busCount; ++slot) {
        if (prepared.slotPlan.alive[slot] == 0) continue;
        const float mix = targets.Reduce(slot, kBusTargetBusVolume);
        const float output = targets.Reduce(slot, kBusTargetBusOutputVolume);
        if (!TryVolumeGainFromDb(mix) || !TryVolumeGainFromDb(output)) return VN_BAD_PACK;
        const bool owned = prepared.slotPlan.neutralSlots[slot] != 0;
        std::uint8_t apply = 0;
        if (owned || busfingerprint::CanonicalFloatBits(mix) !=
                busfingerprint::CanonicalFloatBits(prepared.sourceMixDb[slot]))
            apply |= kApplyBusVolume;
        if (owned || busfingerprint::CanonicalFloatBits(output) !=
                busfingerprint::CanonicalFloatBits(prepared.sourceOutputDb[slot]))
            apply |= kApplyBusOutputVolume;
        prepared.projectedVolumeApply[slot] = apply;
        prepared.effectiveMixDb[slot] = mix;
        prepared.effectiveOutputDb[slot] = output;
        if (apply == 0) continue;
        auto* volumeApply = engine.topologyPlans.BusVolumeApplyData(prepared.planIndex);
        volumeApply[slot] |= apply;
        engine.topologyPlans.PreparedBusVolumeDbData(prepared.planIndex)[slot] = mix;
        engine.topologyPlans.PreparedBusOutputVolumeDbData(prepared.planIndex)[slot] = output;
        engine.topologyPlans.PreparedBusVolumeRampMsData(prepared.planIndex)[slot] = 0;
    }
    return ValidateTopologyPlanVolumesV1(engine.topologyPlans.View(prepared.planIndex))
        ? VN_OK : VN_BAD_PACK;
}

bool CanCommitCanonicalVolumesV2(const Engine& engine,
                                  const PreparedCanonicalPackSetV1& prepared) noexcept {
    if (prepared.requiresSoleMasterEffects &&
        !PreviewOwnsSoleMasterV1(engine, kCanonicalPackSetMasterOwnerId)) return false;
    if (prepared.busEffects && !prepared.busEffects->CanCommit()) return false;
    if (prepared.basePublication != nullptr) {
        const auto owner = prepared.basePublication->initHandle;
        for (const auto& removed : prepared.slotPlan.removed)
            if (!CanResetVolumeOnlyNonVolumePropertiesV2(engine, removed.slot, owner, owner)) return false;
        if (!prepared.volumeOnly && !prepared.slotPlan.neutralSlots.empty() && prepared.slotPlan.neutralSlots[0] != 0 &&
            !CanResetVolumeOnlyNonVolumePropertiesV2(engine, 0, owner, owner)) return false;
    }
    if (!prepared.volumeOnly) return true;
    if (!SlotPlanMatchesLive(engine, prepared.slotPlan) ||
        !ValidateTopologyPlanVolumesV1(engine.topologyPlans.View(prepared.planIndex)) ||
        prepared.bindingSourceStamp != ComputeBusBindingSourceStamp(engine.bindings, engine.params) ||
        prepared.sourceMixDb.size() != prepared.slotPlan.busCount ||
        prepared.sourceOutputDb.size() != prepared.slotPlan.busCount ||
        prepared.projectedVolumeApply.size() != prepared.slotPlan.busCount)
        return false;
    for (const auto& token : prepared.bindings.attachmentRemovals)
        if (token.IsPrepared() && !engine.bindings.CanCommitPreparedAttachment(token))
            return false;
    for (const auto& input : prepared.candidateVariableInputs) {
        float value = 0.0f;
        const bool present = engine.params.ScopedVariableValue(nullptr, 0, input.id, &value);
        if (present != input.present ||
            (present && busfingerprint::CanonicalFloatBits(value) !=
                busfingerprint::CanonicalFloatBits(input.value))) return false;
    }
    for (std::uint32_t slot = 0; slot < prepared.slotPlan.busCount; ++slot) {
        if (busfingerprint::CanonicalFloatBits(engine.busTargets.Reduce(
                slot, kBusTargetBusVolume)) !=
                busfingerprint::CanonicalFloatBits(prepared.sourceMixDb[slot]) ||
            busfingerprint::CanonicalFloatBits(engine.busTargets.Reduce(
                slot, kBusTargetBusOutputVolume)) !=
                busfingerprint::CanonicalFloatBits(prepared.sourceOutputDb[slot]))
            return false;
    }
    const auto allowedCookie = prepared.basePublication != nullptr
        ? prepared.basePublication->initHandle : 0;
    const auto& image = prepared.members.front().image;
    for (const auto& row : image.busDefinitionBusesV2) {
        const auto slot = FindAssignedSlot(prepared.slotPlan, row.busId);
        if (slot == UINT32_MAX || slot >= prepared.slotPlan.busCount) return false;
        const bool retained = slot < engine.buses.BusCount() &&
            engine.buses.AliveAt(slot) && engine.buses.IdAt(slot) == row.busId &&
            engine.buses.GenerationAt(slot) == prepared.slotPlan.generations[slot];
        if (retained && !CanResetVolumeOnlyNonVolumePropertiesV2(
                engine, slot, allowedCookie, prepared.busEffects ? allowedCookie : 0))
            return false;
        const float mix = prepared.effectiveMixDb[slot];
        const float output = prepared.effectiveOutputDb[slot];
        if (!TryVolumeGainFromDb(mix) || !TryVolumeGainFromDb(output) ||
            busfingerprint::CanonicalFloatBits(mix) !=
                busfingerprint::CanonicalFloatBits(prepared.effectiveMixDb[slot]) ||
            busfingerprint::CanonicalFloatBits(output) !=
                busfingerprint::CanonicalFloatBits(prepared.effectiveOutputDb[slot]))
            return false;
    }
    return true;
}

bool FreezeCanonicalPackTopology(Engine& engine, PreparedCanonicalPackSetV1& prepared) noexcept {
    if (prepared.ownerSlot != UINT32_MAX &&
        !engine.busControl.MatchesOwner(prepared.ownerSlot, prepared.expectedOwner, prepared.expectedHolder))
        return false;
    try {
        std::vector<BusEffectSettings::Write> effectWrites;
        if (prepared.busEffects && !prepared.busEffects->AppendSettingsWrites(effectWrites)) return false;
        if (!engine.busControl.PrepareEffects(effectWrites)) return false;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    bool targetsReady = true;
    for (const auto& assignment : prepared.slotPlan.assignments) {
        targetsReady &= engine.busTargets.PrepareSettings(assignment.slot, kBusTargetBusVolume);
        targetsReady &= engine.busTargets.PrepareSettings(assignment.slot, kBusTargetBusOutputVolume);
    }
    engine.bindings.ForEachBusAttachment([&](const auto& attachment, const auto& definition) {
        targetsReady &= engine.busTargets.PrepareActivity(attachment.busIndex, definition.targetId);
    });
    if (!targetsReady) return false;
    if (prepared.planIndex == kInvalidTopologyPlanIndex) return true;
    const auto& slots = prepared.slotPlan;
    const CandidateBusAudibility audibility(engine, slots.busCount, slots.alive.data(),
        slots.generations.data(), slots.parents.data(),
        prepared.volumeOnly ? slots.neutralSlots.data() : nullptr);
    if (audibility.ClaimedChange() != kInvalidBusIndex) return false;
    prepared.soloCount = audibility.SoloCount();
    audibility.Stamp(engine, prepared.planIndex);
    if (!engine.busControl.PrepareRetirements(prepared.slotPlan.removed.size())) return false;
    if (prepared.commands.empty() || engine.acceptedBusTopologyRevision == UINT64_MAX) return false;
    const auto acceptedRevision = engine.acceptedBusTopologyRevision + 1;
    for (const auto& removed : prepared.slotPlan.removed)
        if (!engine.busControl.CanRetire({removed.slot, removed.generation}, acceptedRevision)) return false;
    auto& command = prepared.commands.front();
    command.opcode = kOpcodeSetBusTopologyPlan;
    command.payload.setBusTopologyPlan.planIndex = prepared.planIndex;
    command.payload.setBusTopologyPlan.dynamicRoutePlanIndex = kInvalidDynamicRoutePlanIndex;
    command.payload.setBusTopologyPlan.connectFrom = kInvalidBusIndex;
    command.payload.setBusTopologyPlan.connectTo = kInvalidBusIndex;
    command.payload.setBusTopologyPlan.acceptedGraphRevision = acceptedRevision;
    command.payload.setBusTopologyPlan.batchCommandCount =
        static_cast<std::uint32_t>(prepared.commands.size());
    return PrepareTopologyActivity(engine, engine.topologyPlans.View(prepared.planIndex),
    prepared.reservation, prepared.commands, prepared.proof);
}

void CommitCanonicalPackSet(Engine& engine, PreparedCanonicalPackSetV1& prepared) noexcept {
    assert(engine.canonicalPackSetBusy);
    assert(engine.packComposition.Published() == prepared.basePublication);
    assert(engine.packComposition.CompositeGeneration() == prepared.baseGeneration);
    if (prepared.storage.IsPrepared())
        engine.packs.CommitPreparedSet(&prepared.storage, engine.registry);
    CommitCanonicalOwners(engine, &prepared.publication);
    if (!prepared.preserveInit)
        engine.spatial.CommitPreparedSet(&prepared.attenuation);
    if (prepared.ownerSlot < engine.busControl.Owners().size()) {
        const bool ownerPublished = engine.busControl.PublishOwner(prepared.ownerSlot, prepared.expectedOwner,
            prepared.expectedHolder, prepared.nextOwner, prepared.nextHolder);
        assert(ownerPublished);
        (void)ownerPublished;
    }
    if (!prepared.preserveInit)
        engine.currentWorldBusAdmission.swap(prepared.admission);
    engine.packSetTombstone = prepared.tombstone;
    CommitCanonicalBindingPlanStageA(engine, prepared.bindings);
    if (prepared.planIndex != kInvalidTopologyPlanIndex) {
        const auto acceptedRevision = engine.acceptedBusTopologyRevision + 1;
        for (const auto& removed : prepared.slotPlan.removed) {
            const BusSlotRef ref{removed.slot, removed.generation};
            CommitRetireTopologyBusV1(engine, ref, acceptedRevision);
            ClearRetiredBusPropertiesV1(engine, ref);
        }
        CommitUnpublishedTimelineRoutingV1(engine, prepared.unpublishedRouting);
        CommitMigratedLogicVoiceMirrorsV1(engine, prepared.slotPlan.migrationTargets.data(),
            prepared.slotPlan.generations.data(), prepared.slotPlan.alive.data(),
            prepared.slotPlan.busCount);
        InstallSlotPlanLogic(engine, prepared.slotPlan);
        CommitCanonicalBindingPlanStageC(engine, prepared.bindings, prepared.volumeOnly);
        if (prepared.volumeOnly) {
            for (const auto& row : prepared.members.front().image.busDefinitionBusesV2) {
                const auto slot = FindAssignedSlot(prepared.slotPlan, row.busId);
                const bool retained = slot == 0 || std::any_of(
                    prepared.slotPlan.assignments.begin(),
                    prepared.slotPlan.assignments.end(),
                    [&](const auto& assignment) {
                        return assignment.slot == slot && assignment.retain != 0;
                    });
                if (retained) ResetVolumeOnlyNonVolumePropertiesV2(
                    engine, slot, prepared.busEffects != nullptr);
                else ResetNeutralBusPropertiesV1(engine, slot);
                engine.busTargets.SetSlot(slot, kBusTargetBusVolume,
                    BusTargetStore::kSlotAuthoredIndex, prepared.authoredMixDb[slot]);
                engine.busTargets.SetSlot(slot, kBusTargetBusOutputVolume,
                    BusTargetStore::kSlotAuthoredIndex, prepared.authoredOutputDb[slot]);
            }
            engine.bindings.EvaluateBusAttachments(engine.params, engine.busTargets);
            for (std::uint32_t slot = 0; slot < prepared.slotPlan.busCount; ++slot) {
                const auto apply = prepared.projectedVolumeApply[slot];
                if ((apply & kApplyBusVolume) != 0) {
                    assert(busfingerprint::CanonicalFloatBits(engine.busTargets.Reduce(
                        slot, kBusTargetBusVolume)) ==
                        busfingerprint::CanonicalFloatBits(prepared.effectiveMixDb[slot]));
                    engine.busTargets.MarkCommitted(slot, kBusTargetBusVolume,
                        prepared.effectiveMixDb[slot], 0);
                }
                if ((apply & kApplyBusOutputVolume) != 0) {
                    assert(busfingerprint::CanonicalFloatBits(engine.busTargets.Reduce(
                        slot, kBusTargetBusOutputVolume)) ==
                        busfingerprint::CanonicalFloatBits(prepared.effectiveOutputDb[slot]));
                    engine.busTargets.MarkCommitted(slot, kBusTargetBusOutputVolume,
                        prepared.effectiveOutputDb[slot], 0);
                }
            }
        }
        engine.busSoloActiveCount = prepared.soloCount;
        if (prepared.busEffects) prepared.busEffects->Commit();
        const auto published = engine.commands.ConsumePreparedBatch(std::move(prepared.proof));
        assert(published.Count() == prepared.commands.size());
        (void)published;
        for (const auto& command : prepared.commands) engine.NoteBusSettingCommand(command);
        ++engine.acceptedBusTopologyRevision;
        prepared.planIndex = kInvalidTopologyPlanIndex;
    } else {
        CommitCanonicalBindingPlanStageC(engine, prepared.bindings, false);
    }
    engine.activeMediaRoot = std::move(prepared.mediaRoot);
    prepared.engine = nullptr;
    prepared.occupied = false;
}

VnResult PrepareCanonicalSetActivation(Engine& engine, const PackByteSourceCall& sources,
    const VnCanonicalPackSetActivationDescV1& desc, std::uint64_t semanticKey,
    const PackComposition::PublishedView* previous, PreparedCanonicalPackSetV1* out,
    const std::vector<std::uint32_t>* operations = nullptr,
    std::vector<AcquiredCanonicalSetMember>* capturedMembers = nullptr) {
    const auto priorGeneration = previous != nullptr && previous->initHandle != 0
        ? previous->ledger.activationGeneration : engine.packSetTombstone.activationGeneration;
    if (priorGeneration == UINT64_MAX) { return VN_RUNTIME_RECREATE_REQUIRED; }
    out->basePublication = previous;
    out->baseGeneration = engine.packComposition.CompositeGeneration();
    out->engine = &engine;
    const auto& budget = out->budget;
    if (capturedMembers != nullptr) out->members = std::move(*capturedMembers);
    else {
        detail::DecodeResize(out->members, desc.memberCount, out->staging);
    }
    detail::PackDecodeCharge scratch(budget);
    std::vector<PackTable::CanonicalSetMember> inputs;
    detail::DecodeReserve(inputs, desc.memberCount, scratch);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        auto& captured = out->members[i];
        const auto* old = previous != nullptr ? FindPublishedOwner(previous, desc.members[i].expectedHandle) : nullptr;
        const auto operation = operations != nullptr ? (*operations)[i] : VN_PACK_MEMBER_CONTENT;
        if (operation == VN_PACK_MEMBER_KEEP) {
            if (old == nullptr) return VN_STALE_HANDLE;
            captured.keptOwner = old;
            captured.hash = old->contentHash;
            if (i == 0) captured.image = CopyCanonicalImageWithBudget(previous->catalog, budget);
            else {
                captured.image.packKind = HK_PACK_KIND_CANONICAL_CONTENT;
                captured.image.packStableId = old->packStableId;
                captured.image.requirement.packContentRevision = old->contentRevision;
                captured.image.staging = detail::PackDecodeCharge(budget);
                captured.image.staging.AddRows<PackDependencyEdge>(old->dependencyEdges.size());
                captured.image.dependencyEdges = old->dependencyEdges;
            }
        } else {
            if (capturedMembers == nullptr) {
                const auto loaded = AcquireCanonicalSetMember(
                    {engine.registry, engine.config.maxPackResourceBytes, sources}, MemberToLoadDesc(desc.members[i]),
                    budget, out->mediaRoot.get(), &captured,
                    nullptr, std::span<const AcquiredCanonicalSetMember>(out->members.data(), i));
                if (loaded != VN_OK) return loaded;
            }
            const auto& references = captured.image.soundMediaReferences;
            const bool hasExternal = std::any_of(references.begin(), references.end(), [](const auto& ref) {
                return ref.location == HK_PACK_MEDIA_LOCATION_EXTERNAL;
            });
            out->externalMediaUsed |= hasExternal;
            if (operations != nullptr && old != nullptr && captured.hash == old->contentHash && !hasExternal)
                captured.keptOwner = old;
        }
        const auto& image = captured.image;
        if (image.packKind != (i == 0 ? HK_PACK_KIND_INIT : HK_PACK_KIND_CANONICAL_CONTENT)) {
            return VN_PACK_INIT_LIFECYCLE;
        }
        if (i == 0 && !image.hasBusDefinitionSnapshot) {
            return VN_BAD_PACK;
        }
        inputs.push_back({desc.members[i].expectedHandle,
            MakeCanonicalRevisionKey(desc.members[i].expectedHandle, image),
            captured.keptOwner == nullptr && !captured.boundedFile ? &captured.bytes : nullptr,
            captured.keptOwner == nullptr ? &image.media : nullptr,
            captured.keptOwner != nullptr,
            captured.keptOwner == nullptr && captured.boundedFile ? &captured.samples : nullptr});
    }
    const auto closure = ValidateCanonicalSetClosure(out->members);
    if (closure != VN_OK) { return closure; }
    const auto recipeClosure = ValidateCanonicalPackSetVoiceRecipes(out->members, previous);
    if (recipeClosure != VN_OK) { return recipeClosure; }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFault(PackStagingFault::AfterClosure)) { return VN_BAD_PACK; }
#endif
    const auto& init = out->members.front().image;
    out->preserveInit = out->members.front().keptOwner != nullptr;
    const auto profile = ValidateCanonicalVolumeBusProfile(engine, init);
    if (profile != VN_OK) { return profile; }
    const auto initBusEntries = ValidateCanonicalV2InitBusEntries(init);
    if (initBusEntries != VN_OK) { return initBusEntries; }
    std::vector<VnPackHandle> removed;
    if (previous != nullptr) {
        for (const auto& owner : previous->owners) {
            bool kept = false;
            for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
                kept |= desc.members[i].expectedHandle == owner.handle;
            }
            if (!kept) { removed.push_back(owner.handle); }
        }
    }
    std::vector<PackResourceRevisionToken> retainedTokens;
    CollectRetainedResourceTokens(engine, &retainedTokens);
    const bool contentChanged = !removed.empty() || std::any_of(inputs.begin(), inputs.end(),
        [](const auto& input) { return !input.keep; });
    if (contentChanged) {
        const auto stored = engine.packs.PrepareCanonicalSet(inputs, removed, engine.registry,
            &out->storage, retainedTokens);
        if (stored != VN_OK) return stored;
        if (engine.config.maxPackResourceBytes != 0 &&
            !engine.packs.FitsResidentMediaBudget(out->storage, engine.config.maxPackResourceBytes))
            return VN_PACK_RESIDENT_CAPACITY;
    }
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        auto& member = out->members[i];
        member.handle = contentChanged ? out->storage.HandleAt(i) : member.keptOwner->handle;
        member.resourceToken = contentChanged ? out->storage.ResourceTokenAt(i) : member.keptOwner->resourceToken;
    }
    const auto initHandle = out->members.front().handle;
    std::vector<Spatializer::PackProfileInput> profiles;
    profiles.reserve(init.attenuations.size());
    for (const auto& row : init.attenuations) { profiles.push_back({row.id, &row.desc}); }
    std::vector<Spatializer::RetainedProfileKey> retainedKeys;
    CollectRetainedProfileKeys(engine, &retainedKeys);
    if (!out->preserveInit) {
        const auto attenuated = engine.spatial.PreparePackProfiles(profiles.data(), profiles.size(),
            out->members.front().resourceToken, &out->attenuation, retainedKeys);
        if (attenuated != VN_OK) return attenuated;
    }
    detail::PackDecodeCharge bindingsStaging(budget);
    PackAttenuationBindingMapV1 bindings;
    if (out->preserveInit) {
        bindingsStaging.AddRows<PackAttenuationBindingMapV1::Binding>(previous->attenuationBindings.entries.size());
        bindings = previous->attenuationBindings;
    } else {
        detail::DecodeReserve(bindings.entries, init.attenuations.size(), bindingsStaging);
    }
    for (std::uint32_t slot = 0; !out->preserveInit && slot < out->attenuation.SlotCount(); ++slot) {
        if (out->attenuation.IdAt(slot) != VnObjectId{}) {
            bindings.entries.push_back({out->attenuation.IdAt(slot), out->attenuation.GenerationAt(slot)});
            ++bindings.count;
        }
    }
    if (!out->preserveInit) {
        std::sort(bindings.entries.begin(), bindings.entries.begin() + bindings.count,
            [](const auto& a, const auto& b) { return a.id < b.id; });
    }
    std::vector<PackComposition::CandidateOwner> owners;
    detail::DecodeReserve(owners, desc.memberCount, scratch);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        PackComposition::CandidateOwner owner;
        const auto& member = out->members[i];
        if (member.keptOwner != nullptr) owner = PackComposition::Keep(*member.keptOwner, budget);
        else {
            const auto candidate = engine.packComposition.PrepareCandidate(member.image,
                member.handle, &owner, member.resourceToken);
            if (candidate != VN_OK) return candidate;
        }
        owner.contentHash = member.hash;
        owner.setMember = operations != nullptr;
        owners.push_back(std::move(owner));
    }
    const auto fingerprint = NeutralMasterFingerprintV1(engine);
    if (!PreviewMasterCompatible(engine, fingerprint, kCanonicalPackSetMasterOwnerId)) {
        return VN_IN_USE;
    }
    if (!out->preserveInit) {
        out->ownerSlot = SelectPreviewOwnerDestination(engine, kCanonicalPackSetMasterOwnerId);
        if (out->ownerSlot == UINT32_MAX ||
            out->ownerSlot >= engine.busControl.Owners().size() ||
            out->ownerSlot >= engine.busControl.Holders().size()) {
            return VN_NO_BUS;
        }
        out->expectedOwner = engine.busControl.Owners()[out->ownerSlot];
        out->expectedHolder = engine.busControl.Holders()[out->ownerSlot];
        out->nextOwner = out->expectedOwner;
        out->nextOwner.live = true;
        out->nextOwner.ownerId = kCanonicalPackSetMasterOwnerId;
        out->nextOwner.predecessorRevision = previous != nullptr && previous->initHandle != 0
            ? previous->ledger.activationGeneration : 0;
        out->nextOwner.currentRevision = priorGeneration + 1;
        out->nextOwner.digestLow = init.busDefinitionSnapshotHeader.publishedBusFingerprint;
        out->nextOwner.digestHigh = init.busDefinitionSnapshotHeader.compileTargetProfileFingerprint;
        out->nextHolder = {};
        out->nextHolder.occupied = true;
        out->nextHolder.ownerId = kCanonicalPackSetMasterOwnerId;
        out->nextHolder.fingerprint = fingerprint;
        out->nextHolder.revision = priorGeneration + 1;
    }
    PackComposition::CanonicalPackSetLedgerV1 ledger;
    ledger.setRevision = desc.setRevision;
    ledger.activationGeneration = out->preserveInit ? priorGeneration : priorGeneration + 1;
    ledger.semanticKey = semanticKey;
    ledger.busContentGeneration = init.busDefinitionSnapshotHeader.contentGeneration;
    ledger.publishedBusFingerprint = init.busDefinitionSnapshotHeader.publishedBusFingerprint;
    ledger.compileTargetProfileFingerprint = init.busDefinitionSnapshotHeader.compileTargetProfileFingerprint;
    ledger.masterFingerprint = fingerprint;
    ledger.initHandle = initHandle;
    ledger.memberCount = desc.memberCount;
    ledger.packMasterHeld = 1;
    detail::DecodeReserve(ledger.acceptedMembers, desc.memberCount, scratch);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        const auto& member = desc.members[i];
        if (member.utf8Path != nullptr) scratch.Add(std::strlen(member.utf8Path) + 1);
        if (member.utf8ContainmentRoot != nullptr) scratch.Add(std::strlen(member.utf8ContainmentRoot) + 1);
        ledger.acceptedMembers.push_back({member.packStableId, out->members[i].hash,
            member.flags, member.packKind, member.utf8Path == nullptr ? "" : member.utf8Path,
            member.utf8ContainmentRoot == nullptr ? "" : member.utf8ContainmentRoot});
    }
    std::vector<PackComposition::PublishedOwner> resultOwners;
    detail::DecodeReserve(resultOwners, desc.memberCount, scratch);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        PackComposition::PublishedOwner row;
        row.packStableId = desc.members[i].packStableId;
        row.handle = out->members[i].handle;
        resultOwners.push_back(std::move(row));
    }
    std::vector<VnCanonicalPackSetMemberResultV1> results;
    detail::DecodeResize(results, desc.memberCount, scratch);
    auto privateDesc = desc;
    privateDesc.outputMembers = results.data();
    VnCanonicalPackSetActivationReportV1 report{};
    WriteActivationOutputs(ledger, resultOwners, privateDesc, &report);
    detail::DecodeResize(ledger.lastReport, sizeof(report), scratch);
    detail::DecodeResize(ledger.lastMemberResults, results.size() * sizeof(results.front()), scratch);
    std::memcpy(ledger.lastReport.data(), &report, sizeof(report));
    std::memcpy(ledger.lastMemberResults.data(), results.data(), ledger.lastMemberResults.size());
    const auto published = PrepareCanonicalOwners(engine, std::move(owners), &init, initHandle,
        out->preserveInit ? PackVariablePublicationReason::ContentMutation : PackVariablePublicationReason::InitPublication,
        &out->publication, &bindings, &ledger, budget);
    if (published != VN_OK) { return published; }
    if (out->preserveInit) {
        out->ownerSlot = UINT32_MAX;
        std::vector<VnPackHandle> nextHandles;
        nextHandles.reserve(desc.memberCount);
        for (const auto& member : out->members) nextHandles.push_back(member.handle);
        if (!contentChanged) return VN_OK;
        return PrepareCanonicalBindingPlan(engine, previous, out->members,
            nextHandles, nullptr, out->bindings);
    }
    out->admission = engine.currentWorldBusAdmission;
    for (auto& row : out->admission) {
        if (row.occupied && row.key.tag == kBusAdmissionTagPackActivation) { row = {}; }
    }
    auto slot = std::find_if(out->admission.begin(), out->admission.end(),
        [](const auto& row) { return !row.occupied; });
    if (slot == out->admission.end()) { return VN_BACKPRESSURE; }
    slot->occupied = true;
    slot->generation = ledger.activationGeneration;
    slot->key.tag = kBusAdmissionTagPackActivation;
    slot->key.fields[0] = initHandle;
    slot->key.fields[1] = ledger.activationGeneration;
    slot->key.fields[2] = ledger.busContentGeneration;
    slot->key.fields[3] = ledger.publishedBusFingerprint;
    slot->key.fields[4] = ledger.compileTargetProfileFingerprint;
    slot->state = BusAdmissionClaimState::Open;
    const auto topology = PreparePackGraphV1(engine, &init, initHandle, *out);
    if (topology != VN_OK) {
        return topology;
    }
    std::vector<VnPackHandle> nextHandles;
    nextHandles.reserve(desc.memberCount);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        nextHandles.push_back(out->members[i].handle);
    }
    const auto bindingStatus = PrepareCanonicalBindingPlan(engine, previous, out->members,
        nextHandles, &out->slotPlan, out->bindings);
    return bindingStatus == VN_OK ? ProjectCanonicalVolumeBindingsV2(engine, *out) : bindingStatus;
}

} // namespace

namespace {

void JournalSuccessfulCanonicalPackSetActivation(
    Engine& engine, const VnCanonicalPackSetActivationDescV1& desc,
    const VnCanonicalPackSetActivationReportV1& report) {
    if (engine.trace == nullptr || !harken::tracing::Active(engine.trace.get())) {
        return;
    }
    TraceCallScribe trace =
        ::TraceStateful(&engine, kTraceCallActivateCanonicalPackSet);
    trace.U32(1)
        .U32(desc.structSize)
        .U32(desc.flags)
        .U64(desc.expectedCurrentInitHandle)
        .U64(desc.baseSetRevision)
        .U64(desc.setRevision)
        .U32(desc.memberCount)
        .U32(desc.memberStructSize);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        const VnCanonicalPackSetMemberV1& member = desc.members[i];
        const bool provider =
            (member.flags & (VN_CANONICAL_PACK_SET_MEMBER_PROVIDER |
                             VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE)) != 0;
        const bool root = (member.flags & VN_CANONICAL_PACK_SET_MEMBER_ROOT) != 0;
        const std::uint32_t providerTag = provider ? 2u : (root ? 1u : 0u);
        trace.U32(member.structSize)
            .U32(member.flags)
            .U64(member.packStableId)
            .U64(member.expectedHandle)
            .U32(member.packKind)
            .U32(member.reserved0)
            .U32(providerTag);
        JournalCanonicalPackFileRef(trace, engine, MemberToLoadDesc(member));
    }
    trace.U32(static_cast<std::uint32_t>(VN_OK))
        .U32(0)
        .U32(report.structSize)
        .U32(report.flags)
        .U64(report.initHandle)
        .U64(report.priorSetRevision)
        .U64(report.resultSetRevision)
        .U64(report.activationGeneration)
        .U64(report.busContentGeneration)
        .U64(report.publishedBusFingerprint)
        .U64(report.compileTargetProfileFingerprint)
        .U32(report.memberCount)
        .U32(report.reserved0);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        const VnCanonicalPackSetMemberResultV1& row = desc.outputMembers[i];
        trace.U32(row.flags).U64(row.packStableId).U64(row.handle);
    }
}

}  // namespace

VnResult ValidateActivationMember(const VnCanonicalPackSetMemberV1& member,
    bool init, bool keep) {
    if (!keep) return ValidateCanonicalPackSetMember(member, init);
    const bool valid = member.structSize == sizeof(member) && member.packStableId != 0 &&
        member.expectedHandle != 0 && member.flags == 0 && member.reserved0 == 0 &&
        member.packKind == (init ? HK_PACK_KIND_INIT : HK_PACK_KIND_CANONICAL_CONTENT) &&
        member.utf8Path == nullptr && member.utf8ContainmentRoot == nullptr &&
        member.providerUserData == nullptr && member.provide == nullptr && member.release == nullptr;
    return valid ? VN_OK : VN_INVALID_ARG;
}

template<class T>
bool ActivationArrayFits(std::size_t count, const T*) noexcept {
    return count <= SIZE_MAX / sizeof(T);
}

VnResult ActivateCanonicalPackSetAttempt(
    Engine& engine, PackByteSourceCall& byteSources, std::uint64_t session,
    VorbisPackPreparation* codebooks, const VnCanonicalPackSetActivationDescV1* descriptor,
    VnCanonicalPackSetActivationReportV1* outReport,
    const std::vector<std::uint32_t>* operations,
    std::vector<std::uint64_t>* traceResources,
    bool* traceInputMissing, bool widenPrepared, const detail::PackDecodeBudget& outerBudget,
    const std::uint64_t* expectedFileHashes, TraceExternalRuntimeMedia* external) {
    std::optional<VariableOperationScope> variableOperation;
    if (!session) variableOperation.emplace(&engine);
    if (descriptor == nullptr || outReport == nullptr ||
        descriptor->structSize != sizeof(VnCanonicalPackSetActivationDescV1) ||
        outReport->structSize != sizeof(VnCanonicalPackSetActivationReportV1) ||
        descriptor->flags != 0 ||
        descriptor->memberStructSize != sizeof(VnCanonicalPackSetMemberV1) ||
        descriptor->outputMemberStructSize != sizeof(VnCanonicalPackSetMemberResultV1) ||
        descriptor->members == nullptr || descriptor->memberCount == 0 ||
        !ActivationArrayFits(descriptor->memberCount, descriptor->members) ||
        !ActivationArrayFits(descriptor->memberCount, descriptor->outputMembers) ||
        descriptor->outputMemberCapacity < descriptor->memberCount ||
        descriptor->outputMembers == nullptr) {
        return VN_INVALID_ARG;
    }
    if (engine.canonicalPackSetBusy) {
        return VN_IN_USE;
    }
    CanonicalSetScope scope(engine);
    try {
        const auto& input = *descriptor;
        for (std::uint32_t i = 0; i < input.memberCount; ++i) {
            const auto& member = input.members[i];
            const bool keep = operations != nullptr && (*operations)[i] == VN_PACK_MEMBER_KEEP;
            const auto result = ValidateActivationMember(member, i == 0, keep);
            if (result != VN_OK) {
                return result;
            }
            if (input.outputMembers[i].structSize != sizeof(VnCanonicalPackSetMemberResultV1) ||
                (i > 1 && input.members[i].packStableId <= input.members[i - 1].packStableId) ||
                (i != 0 && input.members[i].packStableId == input.members[0].packStableId)) {
                return VN_INVALID_ARG;
            }
        }
        PreparedCanonicalPackSetV1 prepared;
        prepared.budget = outerBudget ? outerBudget : detail::MakePackDecodeBudget(engine.config.maxPackDecodeStagingBytes);
        prepared.staging = detail::PackDecodeCharge(prepared.budget);
        std::vector<VnCanonicalPackSetMemberV1> members;
        detail::DecodeReserve(members, input.memberCount, prepared.staging);
        members.assign(input.members, input.members + input.memberCount);
        std::vector<std::string> paths, roots;
        detail::DecodeResize(paths, input.memberCount, prepared.staging);
        detail::DecodeResize(roots, input.memberCount, prepared.staging);
        const auto normalize = [&prepared](const char* raw, bool absolute) {
            std::filesystem::path path;
            if (!TryMakeUtf8Path(raw, &path)) {
                throw std::invalid_argument("canonical pack path");
            }
            if (absolute) {
                path = std::filesystem::absolute(path);
            }
            const auto utf8 = path.lexically_normal().generic_u8string();
            prepared.staging.Add(utf8.size() + 1);
            return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
        };
        for (std::uint32_t i = 0; i < input.memberCount; ++i) {
            auto& member = members[i];
            if (member.utf8Path != nullptr) {
                paths[i] = normalize(
                    member.utf8Path,
                    (member.flags & VN_CANONICAL_PACK_SET_MEMBER_ROOT) == 0);
                member.utf8Path = paths[i].c_str();
            }
            if (member.utf8ContainmentRoot != nullptr) {
                roots[i] = normalize(member.utf8ContainmentRoot, true);
                member.utf8ContainmentRoot = roots[i].c_str();
            }
        }
        auto desc = input;
        desc.members = members.data();
        prepared.mediaRoot = engine.mediaRoot;
        if (!prepared.mediaRoot && operations && operations->front() == VN_PACK_MEMBER_KEEP)
            prepared.mediaRoot = engine.activeMediaRoot;
        if (!engine.mediaRoot && members.front().utf8Path != nullptr) {
            std::string initPath;
            std::filesystem::path path;
            const auto resolved = ResolveCanonicalFilePath(MemberToLoadDesc(members.front()), &initPath);
            if (resolved != VN_OK) return resolved;
            if (!TryMakeUtf8Path(initPath.c_str(), &path)) return VN_INVALID_ARG;
            const auto mediaPath = path.parent_path() / "Media";
            if (engine.activeMediaRoot && engine.activeMediaRoot->Directory() == mediaPath) {
                prepared.mediaRoot = engine.activeMediaRoot;
            } else {
                const auto made = ExternalMediaRoot::Create(Utf8PathString(mediaPath).c_str(), prepared.mediaRoot);
                if (made != VN_OK) return made;
            }
        }
        const auto previousHandle = engine.packComposition.PublishedHandle();
        const PackComposition::PublishedView* success = nullptr;
        bool commit = false;
        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                if (engine.packComposition.Authority() == PackAuthorityMode::DirectWorld) {
                    return VN_AUTHORITY_CONFLICT;
                }
                const auto* previous = previousHandle.get();
                const bool hasMemberOperations = operations != nullptr;
                if (previous != nullptr && previous->initHandle != 0 &&
                    previous->setActivated != hasMemberOperations) return VN_AUTHORITY_CONFLICT;
                for (const auto& member : members) byteSources.Prepare(member);
                auto semanticKey = HashCanonicalPackSetSemanticKey(desc, !hasMemberOperations);
                std::vector<AcquiredCanonicalSetMember> captured;
                if (hasMemberOperations) {
                    detail::DecodeResize(captured, desc.memberCount, prepared.staging);
                    const auto generation = engine.packComposition.CompositeGeneration();
                    const auto init = previous ? previous->initHandle : 0;
                    const auto root = engine.mediaRoot;
                    const auto activeRoot = engine.activeMediaRoot;
                    const auto resourceLimit = engine.config.maxPackResourceBytes;
                    std::optional<PCMRegistry> stagingRegistry;
                    if (session) stagingRegistry.emplace(engine.vorbis, codebooks);
                    const CanonicalMemberInputs inputs{
                        stagingRegistry ? *stagingRegistry : engine.registry, resourceLimit, byteSources};
                    {
                        std::optional<PackPreparationWindow> window;
                        if (session) window.emplace(engine);
                        for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
                            const auto operation = (*operations)[i];
                            const std::uint64_t identity[] = {2, operation};
                            semanticKey = Fnv1a64(identity, sizeof(identity), semanticKey);
                            if (operation == VN_PACK_MEMBER_KEEP) continue;
                            const auto result = AcquireCanonicalSetMember(inputs,
                                MemberToLoadDesc(desc.members[i]), prepared.budget, prepared.mediaRoot.get(), &captured[i],
                                traceResources != nullptr ? &(*traceResources)[i] : nullptr,
                                std::span<const AcquiredCanonicalSetMember>(captured.data(), i),
                                external);
                            if (result != VN_OK) {
                                if (traceInputMissing != nullptr && traceResources != nullptr)
                                    *traceInputMissing = (*traceResources)[i] == 0;
                                return result;
                            }
                            if (expectedFileHashes != nullptr &&
                                (desc.members[i].flags & VN_CANONICAL_PACK_SET_MEMBER_PROVIDER) == 0 &&
                                captured[i].hash != expectedFileHashes[i]) return VN_PACK_STALE_REVISION;
                            semanticKey = Fnv1a64(&captured[i].hash, sizeof(captured[i].hash), semanticKey);
                        }
                    }
                    if (session) {
                        if (engine.runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
                        if (engine.callbackFatalSticky) return VN_NOT_INITIALIZED;
                        if (session != detail::PackPreparationSession(engine) || !engine.canonicalPackSetBusy ||
                            engine.packComposition.Published() != previous ||
                            engine.packComposition.CompositeGeneration() != generation ||
                            (previous && init != previous->initHandle) || engine.mediaRoot != root ||
                            engine.activeMediaRoot != activeRoot || engine.config.maxPackResourceBytes != resourceLimit ||
                            engine.config.maxPackDecodeStagingBytes != prepared.budget->limit)
                            return VN_BACKPRESSURE;
                        variableOperation.emplace(&engine);
                    }
                }
                if (previous != nullptr && previous->ledger.setRevision == desc.setRevision &&
                    previous->ledger.semanticKey == semanticKey && previous->initHandle != 0) {
                    success = previous;
                    return VN_OK;
                }
                const bool first = previous == nullptr || previous->initHandle == 0;
                if (first) {
                    if (desc.expectedCurrentInitHandle != 0 || desc.baseSetRevision != 0 ||
                        desc.setRevision != 1) {
                        return VN_REVISION_CONFLICT;
                    }
                } else {
                    if (desc.expectedCurrentInitHandle != previous->initHandle) {
                        return VN_STALE_HANDLE;
                    }
                    if (desc.baseSetRevision != previous->ledger.setRevision ||
                        desc.setRevision <= desc.baseSetRevision) {
                        return VN_REVISION_CONFLICT;
                    }
                    if (desc.members[0].packStableId != previous->initPackStableId) {
                        return VN_PACK_INIT_LIFECYCLE;
                    }
                }
                for (const auto& member : members) {
                    VnPackHandle expected = 0;
                    if (previous != nullptr) {
                        for (const auto& owner : previous->owners) {
                            if (owner.packStableId == member.packStableId) {
                                expected = owner.handle;
                                break;
                            }
                        }
                    }
                    if (member.expectedHandle != expected) {
                        return VN_STALE_HANDLE;
                    }
                }
                const auto preparedResult = PrepareCanonicalSetActivation(
                    engine, byteSources, desc, semanticKey, previous, &prepared, operations,
                    hasMemberOperations ? &captured : nullptr);
                if (preparedResult != VN_OK) {
                    return preparedResult;
                }
                const auto signals = PrepareCanonicalSignals(engine, prepared.publication, prepared.planIndex);
                if (signals != VN_OK) return signals;
#if defined(HARKEN_TEST_CORE_INJECTION)
                if (PackFault(PackStagingFault::AfterAllPreparedBeforeCommit)) {
                    return VN_PACK_RESIDENT_CAPACITY;
                }
#endif
                for (const auto& member : prepared.members)
                    if (PreviewBusEffectAttachmentConflict(engine, member.image.bindingAttachments))
                        return VN_IN_USE;
                if (!PreviewMasterCompatible(engine,
                        prepared.publication.composition.Published()->ledger.masterFingerprint,
                        kCanonicalPackSetMasterOwnerId) ||
                    !CanCommitCanonicalVolumesV2(engine, prepared) ||
                    !CanCommitSignals(engine, prepared.publication.signals) ||
                    engine.packComposition.Published() != prepared.basePublication ||
                    engine.packComposition.CompositeGeneration() !=
                        prepared.baseGeneration) {
                    return VN_BACKPRESSURE;
                }
                if (!FreezeCanonicalPackTopology(engine, prepared)) return VN_BACKPRESSURE;
                success = prepared.publication.composition.Published();
                commit = true;
                return VN_OK;
            }();
        } catch (const detail::PackDecodeCapacity&) {
            result = VN_PACK_RESIDENT_CAPACITY;
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            result = VN_DEVICE_ERROR;
        } catch (const std::length_error&) {
            result = VN_PACK_RESIDENT_CAPACITY;
        } catch (const std::filesystem::filesystem_error&) {
            result = VN_INVALID_ARG;
        } catch (const std::invalid_argument&) {
            result = VN_INVALID_ARG;
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            result = VN_DEVICE_ERROR;
        }
        // This is the final fallible gate for both commit and exact retry.
        if (result == VN_OK && !byteSources.Adopt(engine.streams)) return VN_BACKPRESSURE;
        if (commit) {
            if (widenPrepared) {
                // Provider spans have been released. Only new, unpublished
                // registrations may spend the remaining transaction budget.
                VorbisSettingsCache::CodebookScope wide(engine.vorbis.settings, false);
                const auto available = prepared.budget->limit - prepared.budget->live;
                prepared.storage.PreferWideVorbisCodebooks(static_cast<std::size_t>(
                    std::min<std::uint64_t>(available, SIZE_MAX)));
            }
            CommitCanonicalPackSet(engine, prepared);
        }
        engine.statefulCallSeen = true;
        engine.traceOriginWorldProbeOnly = false;
        if (result == VN_OK) {
            WriteActivationOutputs(success->ledger, success->owners, desc, outReport);
            try {
                // Commit already published. Scribe write failure is FailTrace
                // and must not change this VN_OK. Path allocation must not roll back.
                if (operations == nullptr && prepared.externalMediaUsed) {
                    // V1 journals paths and hashes for Pack members only.
                    ::TraceStateful(&engine, kTraceCallActivateCanonicalPackSet).MarkUnreplayable();
                } else if (operations == nullptr) {
                    JournalSuccessfulCanonicalPackSetActivation(engine, desc, *outReport);
                }
            } catch (...) {
            }
        }
        return result;
    } catch (const detail::PackDecodeCapacity&) {
        return VN_PACK_RESIDENT_CAPACITY;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    } catch (const std::length_error&) {
        return VN_PACK_RESIDENT_CAPACITY;
    } catch (const std::filesystem::filesystem_error&) {
        return VN_INVALID_ARG;
    } catch (const std::invalid_argument&) {
        return VN_INVALID_ARG;
    }
}

namespace {
template<class F> VnResult WithDetachedPackCodebooks(Engine& engine, bool replayable, F&& attempt) {
    VorbisPackPreparation codebooks{detail::TimelineControlMutex(),
#if defined(HARKEN_TEST_CORE_INJECTION)
        PackStagingFaultForTests() != PackStagingFault::None ||
#endif
        engine.vorbis.settings.PrefersCompact() || !replayable};
    const auto result = attempt(&codebooks);
    if (result != VN_PACK_RESIDENT_CAPACITY || !codebooks.wideRequested) return result;
    codebooks.compact = true;
    return attempt(&codebooks);
}

template<class F> VnResult WithPackCodebookFallback(Engine& engine, bool replayable, F&& attempt) {
    auto& cache = engine.vorbis.settings;
    if (cache.PrefersCompact()) return attempt();
    if (
#if defined(HARKEN_TEST_CORE_INJECTION)
        PackStagingFaultForTests() != PackStagingFault::None ||
#endif
        !replayable || engine.trace) {
        VorbisSettingsCache::CodebookScope compact(cache, true);
        return attempt();
    }
    const auto before = cache.WideRequests();
    const auto result = attempt();
    if (result != VN_PACK_RESIDENT_CAPACITY || cache.WideRequests() == before) return result;
    // A capacity refusal precedes publication. The first attempt has released its
    // staging owners. Re-open file inputs and validate the complete transaction.
    VorbisSettingsCache::CodebookScope compact(cache, true);
    return attempt();
}
} // namespace

VnResult ActivateCanonicalPackSetImpl(
    Engine& engine, const VnCanonicalPackSetActivationDescV1* descriptor,
    VnCanonicalPackSetActivationReportV1* outReport,
    const std::vector<std::uint32_t>* operations = nullptr,
    std::vector<std::uint64_t>* traceResources = nullptr,
    bool* traceInputMissing = nullptr, const detail::PackDecodeBudget& outerBudget = {},
    const std::uint64_t* expectedFileHashes = nullptr, TraceExternalRuntimeMedia* external = nullptr,
    std::uint64_t session = 0) {
    bool replayable = descriptor && descriptor->structSize == sizeof(*descriptor) &&
        descriptor->members && descriptor->memberStructSize == sizeof(VnCanonicalPackSetMemberV1) &&
        descriptor->memberCount != 0 && ActivationArrayFits(descriptor->memberCount, descriptor->members);
    if (replayable) {
        for (std::uint32_t i = 0; i < descriptor->memberCount; ++i) {
            const auto& member = descriptor->members[i];
            if (operations && (*operations)[i] == VN_PACK_MEMBER_KEEP) continue;
            if ((member.flags & VN_CANONICAL_PACK_SET_MEMBER_PROVIDER) &&
                (engine.config.maxPackResourceBytes != 0 ||
                 !IsResidentDirectorySource(member.provide, member.release, member.providerUserData))) {
                replayable = false;
                break;
            }
        }
    }
    const bool widenPrepared =
#if defined(HARKEN_TEST_CORE_INJECTION)
        PackStagingFaultForTests() == PackStagingFault::None &&
#endif
        operations != nullptr && !replayable &&
        engine.config.maxPackResourceBytes == 0 && !engine.trace;
    // Byte sources opened by any attempt stay alive for the whole call, so a
    // codebook retry re-reads the same host source. VN_OK transfers them.
    PackByteSourceCall byteSources;
    const auto attempt = [&](VorbisPackPreparation* codebooks) {
        return ActivateCanonicalPackSetAttempt(engine, byteSources, session, codebooks, descriptor,
            outReport, operations, traceResources, traceInputMissing, widenPrepared, outerBudget,
            expectedFileHashes, external);
    };
    if (!session) return WithPackCodebookFallback(engine, replayable, [&] { return attempt(nullptr); });
    return WithDetachedPackCodebooks(engine, replayable, attempt);
}

VnResult ActivateCanonicalPackSetV1(
    Engine& engine, const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    return ActivateCanonicalPackSetImpl(engine, desc, outReport);
}

VnResult ActivateCanonicalPackSetV2(
    Engine& engine, const VnCanonicalPackSetActivationDescV2* input,
    VnCanonicalPackSetActivationReportV1* outReport) try {
    const auto session = detail::PackPreparationSession(engine);
    std::optional<VariableOperationScope> variableOperation;
    if (!session) variableOperation.emplace(&engine);
    const auto refuse = [&](VnResult result) {
        auto trace = ::TraceStateful(&engine, kTraceCallActivateCanonicalPackSetV2);
        trace.MarkUnreplayable();
        return result;
    };
    const bool checkedFiles = input != nullptr && input->structSize == sizeof(*input);
    const auto* hashes = checkedFiles ? input->expectedFileHashes : nullptr;
    if (input == nullptr || (!checkedFiles && input->structSize != offsetof(VnCanonicalPackSetActivationDescV2, expectedFileHashes)) ||
        input->flags != 0 ||
        input->memberStructSize != sizeof(VnCanonicalPackSetMemberV2) ||
        input->members == nullptr || input->memberCount == 0 ||
        outReport == nullptr || outReport->structSize != sizeof(*outReport) ||
        input->outputMembers == nullptr || input->outputMemberStructSize != sizeof(*input->outputMembers) ||
        input->outputMemberCapacity < input->memberCount ||
        !ActivationArrayFits(input->memberCount, input->members) ||
        !ActivationArrayFits(input->memberCount, input->outputMembers)) return refuse(VN_INVALID_ARG);
    if (engine.canonicalPackSetBusy) return VN_IN_USE;
    std::vector<VnCanonicalPackSetMemberV1> members;
    std::vector<std::uint32_t> operations;
    const auto budget = detail::MakePackDecodeBudget(engine.config.maxPackDecodeStagingBytes);
    detail::PackDecodeCharge staging(budget);
    detail::DecodeReserve(members, input->memberCount, staging);
    detail::DecodeReserve(operations, input->memberCount, staging);
    for (std::uint32_t i = 0; i < input->memberCount; ++i) {
        const auto& member = input->members[i];
        if (member.structSize != sizeof(member) || member.operation > VN_PACK_MEMBER_CONTENT)
            return refuse(VN_INVALID_ARG);
        members.push_back(member.source);
        operations.push_back(member.operation);
    }
    VnCanonicalPackSetActivationDescV1 desc{};
    desc.structSize = sizeof(desc);
    desc.expectedCurrentInitHandle = input->expectedCurrentInitHandle;
    desc.baseSetRevision = input->baseSetRevision;
    desc.setRevision = input->setRevision;
    desc.memberCount = input->memberCount;
    desc.memberStructSize = sizeof(VnCanonicalPackSetMemberV1);
    desc.members = members.data();
    desc.outputMemberCapacity = input->outputMemberCapacity;
    desc.outputMemberStructSize = input->outputMemberStructSize;
    desc.outputMembers = input->outputMembers;
    bool recording = engine.trace && tracing::Active(engine.trace.get());
    std::vector<std::uint64_t> resources;
    if (recording) try {
        resources.resize(desc.memberCount);
    } catch (const std::bad_alloc&) {
        (void)tracing::RecordPackBytes(engine.trace.get(), nullptr, 0);
        recording = false;
    }
    const auto* before = engine.packComposition.Published();
    const auto priorRevision = before != nullptr ? before->ledger.setRevision : 0;
    bool missingInput = false;
    TraceExternalRuntimeMedia external(engine.trace.get());
    const auto result = ActivateCanonicalPackSetImpl(engine, &desc, outReport, &operations,
        recording ? &resources : nullptr, recording ? &missingInput : nullptr, budget, hashes, recording ? &external : nullptr, session);
    if (!recording) return result;
    external.CommitReads(result);
    auto trace = ::TraceStateful(&engine, kTraceCallActivateCanonicalPackSetV2);
    const bool externalRefusal = !external.accesses.empty() && external.accesses.back().result != VN_OK;
    if (!externalRefusal &&
        (result == VN_INVALID_ARG || (hashes != nullptr && result == VN_PACK_STALE_REVISION))) {
        trace.MarkUnreplayable();
        return result;
    }
    const bool hasRandomAccess = std::any_of(resources.begin(), resources.end(), [](std::uint64_t id) {
        return (id & kTracePackRandomAccess) != 0;
    });
    const auto vintage = !external.accesses.empty() ? 6u : hasRandomAccess ? 2u : 1u;
    trace.U32(vintage).U64(desc.expectedCurrentInitHandle).U64(desc.baseSetRevision)
        .U64(desc.setRevision).U32(desc.memberCount);
    for (std::uint32_t i = 0; i < desc.memberCount; ++i) {
        const auto& member = members[i];
        trace.U32(operations[i]).U64(member.packStableId).U64(member.expectedHandle)
            .U32(member.packKind).U64(resources[i]);
    }
    if (!external.accesses.empty()) {
        trace.U32(static_cast<std::uint32_t>(external.accesses.size()));
        for (const auto& access : external.accesses)
            trace.ObjectId(access.id).Str(access.language.c_str()).U32(access.probe)
                .U32(static_cast<std::uint32_t>(access.result)).U64(access.resource);
    }
    const auto policy = externalRefusal ? 0u : IsTransientPackTraceRefusal(result) ? 1u :
        (missingInput && (result == VN_PACK_PROVIDER_FAILED || result == VN_BAD_PACK) ? 2u : 0u);
    const auto* after = engine.packComposition.Published();
    trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result))).U32(policy).U64(priorRevision)
        .U64(after != nullptr ? after->ledger.setRevision : 0)
        .U64(after != nullptr ? after->ledger.activationGeneration : 0)
        .U64(after != nullptr ? after->compositeGeneration : 0);
    if (result == VN_OK) {
        trace.U64(outReport->initHandle).U64(outReport->busContentGeneration)
            .U64(outReport->publishedBusFingerprint).U64(outReport->compileTargetProfileFingerprint);
        for (std::uint32_t i = 0; i < desc.memberCount; ++i)
            trace.U64(desc.outputMembers[i].packStableId).U64(desc.outputMembers[i].handle)
                .U32(desc.outputMembers[i].flags);
    }
    return result;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
}

VnResult UnloadCanonicalPackSetV1(Engine& engine,
                                  const VnCanonicalPackSetUnloadDescV1* desc) {
    VariableOperationScope variableOperation(&engine);
    if (desc == nullptr || desc->structSize != sizeof(VnCanonicalPackSetUnloadDescV1) ||
        desc->flags != 0 || desc->reserved0 != 0) {
        return VN_INVALID_ARG;
    }
    if (engine.canonicalPackSetBusy) {
        return VN_IN_USE;
    }
    CanonicalSetScope scope(engine);
    const auto input = *desc;
    desc = &input;
    const auto* before = engine.packComposition.Published();
    const auto priorRevision = before != nullptr ? before->ledger.setRevision : 0;
    PreparedCanonicalPackSetV1 prepared;
    bool commit = false;
    VnResult result = VN_DEVICE_ERROR;
    try {
        result = [&]() -> VnResult {
            if (engine.packComposition.Authority() == PackAuthorityMode::DirectWorld) {
                return VN_AUTHORITY_CONFLICT;
            }
            const auto previousHandle = engine.packComposition.PublishedHandle();
            const auto* previous = previousHandle.get();
            if (previous == nullptr || previous->initHandle == 0) {
                const auto& tombstone = engine.packSetTombstone;
                if (tombstone.hasTombstone &&
                    tombstone.unloadRevision == desc->unloadRevision &&
                    tombstone.initHandle == desc->expectedInitHandle) {
                    return tombstone.setRevision == desc->baseSetRevision
                        ? VN_OK
                        : VN_REVISION_CONFLICT;
                }
                return VN_UNKNOWN_ID;
            }
            if (desc->expectedInitHandle != previous->initHandle) {
                return VN_STALE_HANDLE;
            }
            if (desc->baseSetRevision != previous->ledger.setRevision ||
                desc->unloadRevision <= previous->ledger.setRevision) {
                return VN_REVISION_CONFLICT;
            }
            prepared.basePublication = previous;
            prepared.baseGeneration = engine.packComposition.CompositeGeneration();
            std::vector<VnPackHandle> removed;
            removed.reserve(previous->owners.size());
            for (const auto& owner : previous->owners) {
                removed.push_back(owner.handle);
            }
            std::vector<PackResourceRevisionToken> retainedTokens;
            CollectRetainedResourceTokens(engine, &retainedTokens);
            const auto stored = engine.packs.PrepareCanonicalSet(
                {}, removed, engine.registry, &prepared.storage, retainedTokens);
            if (stored != VN_OK) {
                return stored;
            }
            std::vector<Spatializer::RetainedProfileKey> retainedKeys;
            CollectRetainedProfileKeys(engine, &retainedKeys);
            const auto retained = engine.spatial.PreparePackProfiles(
                nullptr, 0, 0, &prepared.attenuation, retainedKeys);
            if (retained != VN_OK) {
                return retained;
            }
            const PackComposition::CanonicalPackSetLedgerV1 emptyLedger{};
            const auto published = PrepareCanonicalOwners(
                engine, {}, nullptr, 0, PackVariablePublicationReason::InitUnload,
                &prepared.publication, nullptr, &emptyLedger);
            if (published != VN_OK) {
                return published;
            }
            std::uint32_t ownerSlot = UINT32_MAX;
            for (std::uint32_t i = 0; i < engine.busControl.Owners().size(); ++i) {
                if (engine.busControl.Owners()[i].live &&
                    engine.busControl.Owners()[i].ownerId == kCanonicalPackSetMasterOwnerId) {
                    ownerSlot = i;
                    break;
                }
            }
            if (ownerSlot == UINT32_MAX) {
                ownerSlot = SelectPreviewOwnerDestination(
                    engine, kCanonicalPackSetMasterOwnerId);
            }
            if (ownerSlot == UINT32_MAX ||
                ownerSlot >= engine.busControl.Owners().size() ||
                ownerSlot >= engine.busControl.Holders().size()) {
                return VN_NO_BUS;
            }
            prepared.ownerSlot = ownerSlot;
            prepared.expectedOwner = engine.busControl.Owners()[ownerSlot];
            prepared.expectedHolder = engine.busControl.Holders()[ownerSlot];
            prepared.nextOwner = prepared.expectedOwner;
            prepared.nextOwner.live = false;
            prepared.nextHolder = {};
            prepared.admission = engine.currentWorldBusAdmission;
            for (auto& row : prepared.admission) {
                if (row.occupied && row.key.tag == kBusAdmissionTagPackActivation) {
                    row = {};
                }
            }
            prepared.tombstone = {};
            prepared.tombstone.hasTombstone = true;
            prepared.tombstone.setRevision = previous->ledger.setRevision;
            prepared.tombstone.unloadRevision = desc->unloadRevision;
            prepared.tombstone.semanticKey = previous->ledger.semanticKey;
            prepared.tombstone.activationGeneration = previous->ledger.activationGeneration;
            prepared.tombstone.initHandle = previous->initHandle;
            prepared.tombstone.busContentGeneration = previous->ledger.busContentGeneration;
            prepared.tombstone.publishedBusFingerprint =
                previous->ledger.publishedBusFingerprint;
            prepared.tombstone.compileTargetProfileFingerprint =
                previous->ledger.compileTargetProfileFingerprint;
            const auto topology = PreparePackGraphV1(engine, nullptr, previous->initHandle, prepared);
            if (topology != VN_OK) {
                return topology;
            }
            const auto bindings = PrepareCanonicalBindingPlan(
                engine, previous, {}, {}, &prepared.slotPlan, prepared.bindings);
            if (bindings != VN_OK) {
                return bindings;
            }
            const auto signals = PrepareCanonicalSignals(engine, prepared.publication, prepared.planIndex);
            if (signals != VN_OK) return signals;
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (PackFault(PackStagingFault::AfterAllPreparedBeforeCommit)) {
                return VN_PACK_RESIDENT_CAPACITY;
            }
#endif
            if (!CanCommitCanonicalVolumesV2(engine, prepared) ||
                !FreezeCanonicalPackTopology(engine, prepared)) return VN_BACKPRESSURE;
            commit = true;
            return VN_OK;
        }();
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        result = VN_DEVICE_ERROR;
    } catch (const std::length_error&) {
        result = VN_PACK_RESIDENT_CAPACITY;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        result = VN_DEVICE_ERROR;
    }
    if (commit) {
        CommitCanonicalPackSet(engine, prepared);
    }
    engine.statefulCallSeen = true;
    engine.traceOriginWorldProbeOnly = false;
    auto trace = ::TraceStateful(&engine, kTraceCallUnloadCanonicalPackSet);
    const auto* after = engine.packComposition.Published();
    trace.U32(1).U64(desc->expectedInitHandle).U64(desc->baseSetRevision)
        .U64(desc->unloadRevision).U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U64(priorRevision).U64(after != nullptr ? after->ledger.setRevision : 0);
    return result;
}

void JournalCanonicalPackFileRef(TraceCallScribe& trace, const Engine& engine,
                                 const VnPackLoadDesc& load) {
    if (!engine.trace || !tracing::Active(engine.trace.get())) return;
    std::string resolved;
    const char* path = CanonicalPackJournalPath(load, &resolved);
    if (path != nullptr) {
        trace.U32(1).FileRef(path);
        return;
    }
    trace.U32(0).FileRef(nullptr);
}

namespace {

enum class CanonicalLoadMode { Public, ProvisionalContent };

VnResult LoadCanonicalPackImpl(Engine& engine, const VnPackLoadDesc* desc,
                               VnPackHandle* outHandle, CanonicalLoadMode mode,
                               std::vector<PCMRegistry::PreparedPackSamples>* samples = nullptr) try {
    if (samples != nullptr && mode != CanonicalLoadMode::ProvisionalContent)
        return VN_INVALID_ARG;
    if (desc == nullptr || outHandle == nullptr ||
        desc->structSize != sizeof(VnPackLoadDesc) ||
        (desc->flags & ~(VN_PACK_LOAD_FLAG_PROVIDER | VN_PACK_LOAD_FLAG_ROOT)) !=
            0 ||
        ((desc->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0 &&
         (desc->flags & VN_PACK_LOAD_FLAG_ROOT) != 0)) {
        return VN_INVALID_ARG;
    }
    *outHandle = 0;
    if (engine.packComposition.Authority() == PackAuthorityMode::DirectWorld) {
        return VN_AUTHORITY_CONFLICT;
    }
    const auto budget = detail::MakePackDecodeBudget(engine.config.maxPackDecodeStagingBytes);
    detail::PackDecodeCharge staging(budget);
    PackTable::AlignedBuffer owned;
    if (const auto* published = engine.packComposition.Published()) {
        if (published->setActivated) return VN_AUTHORITY_CONFLICT;
    }
    const auto limit = engine.config.maxPackDecodeStagingBytes;
    PackCanonicalImage image;
    const auto read = [&](CanonicalByteSpanGuard& guard) -> VnResult {
        const auto acquired = AcquireCanonicalBytes(*desc, &owned, &guard.span, &guard.release, limit);
        if (acquired != VN_OK) return acquired;
        staging.Add(guard.span.byteCount);
        return ParsePackCanonicalImageWithBudget(guard.span.bytes, guard.span.byteCount,
                                                 &image, nullptr, budget);
    };
    if (mode == CanonicalLoadMode::Public) {
        // This descriptor can identify Init or Content but cannot install
        // either outside a set. Return the borrow in the same read window.
        return PrepareSinglePackInput(engine, [&]() -> VnResult {
            CanonicalByteSpanGuard guard{*desc};
            const auto parsed = read(guard);
            if (parsed != VN_OK) return parsed;
            return image.packKind == HK_PACK_KIND_INIT || image.packKind == HK_PACK_KIND_CANONICAL_CONTENT
                ? VN_PACK_INIT_LIFECYCLE : VN_BAD_PACK;
        });
    }
    CanonicalByteSpanGuard spanGuard{*desc};
    const auto parsed = read(spanGuard);
    if (parsed != VN_OK) return parsed;
    const auto& span = spanGuard.span;
    if (image.packKind != HK_PACK_KIND_CANONICAL_CONTENT) return VN_PACK_INIT_LIFECYCLE;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFault(PackStagingFault::AfterParse) ||
        PackFault(PackStagingFault::PartitionDecode)) {
        return VN_BAD_PACK;
    }
#endif
    if (image.packKind != HK_PACK_KIND_INIT &&
        image.packKind != HK_PACK_KIND_CANONICAL_CONTENT) {
        return VN_BAD_PACK;
    }
    if (image.packKind == HK_PACK_KIND_INIT && engine.packComposition.Published() != nullptr &&
        engine.packComposition.Published()->initHandle != 0) {
        return VN_PACK_INIT_LIFECYCLE;
    }
    if (desc->packStableId != 0 && desc->packStableId != image.packStableId) {
        return VN_UNKNOWN_ID;
    }
    if (image.hasPartition && engine.config.maxResidentDefinitionBytes != 0 &&
        image.partitionBody.size() >
            engine.config.maxResidentDefinitionBytes) {
        engine.packComposition.NoteRefusal(
            image.partitionBody.size(),
            engine.config.maxResidentDefinitionBytes,
            VN_PACK_RESIDENT_CAPACITY);
        return VN_PACK_RESIDENT_CAPACITY;
    }
    if (span.byteCount > engine.config.maxPackDecodeStagingBytes) {
        engine.packComposition.NoteRefusal(
            span.byteCount, engine.config.maxPackDecodeStagingBytes,
            VN_PACK_RESIDENT_CAPACITY);
        return VN_PACK_RESIDENT_CAPACITY;
    }
    if (RequiredCycle(engine.packComposition.Published(), image.dependencyEdges,
                      image.packStableId)) {
        return VN_PACK_CYCLE;
    }
    const VnResult adopted = AdoptOwnedPackBytes(span, &owned);
    if (adopted != VN_OK) {
        return adopted;
    }
    PackTable::PreparedLoadToken token;
    const VnResult prepared = engine.packs.PrepareLoad(&token);
    if (prepared != VN_OK) {
        return prepared;
    }
    VnPackHandle handle = 0;
    struct LoadGuard {
        Engine& engine;
        PackTable::PreparedLoadToken& token;
        VnPackHandle& handle;
        bool committed = false;
        ~LoadGuard() {
            if (!committed) {
                if (handle != 0) (void)engine.packs.Unload(handle, engine.registry);
                engine.packs.CancelPreparedLoad(&token);
            }
        }
    } guard{engine, token, handle};
    if (static_cast<std::uint32_t>(token.Handle() >> 32) == UINT32_MAX) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    const PackRevisionKey revisionKey =
        MakeCanonicalRevisionKey(token.Handle(), image);
    std::vector<PCMRegistry::PreparedPackSamples> decoded;
    if (samples == nullptr) {
        const auto result = PrepareMemoryMember(engine.registry, engine.config.maxPackResourceBytes, image, {owned.get(), static_cast<std::size_t>(span.byteCount)}, decoded, staging, (engine.mediaRoot ? engine.mediaRoot : engine.activeMediaRoot).get());
        if (result != VN_OK) return result;
        if (!decoded.empty()) samples = &decoded;
    }
    std::vector<PackEntry> mediaEntries = MakeCanonicalMediaEntries(image.media);
    PackTable::AlignedBuffer noMediaBytes;
    const VnResult loaded = engine.packs.LoadPrepared(
        &token, samples ? noMediaBytes : owned, std::move(mediaEntries), image.media, engine.registry,
        &handle, &revisionKey, samples);
    if (loaded != VN_OK) {
        ReportCanonicalMediaConflict(engine, image);
        return loaded;
    }
    PackRevisionKey activeKey{};
    PackResourceRevisionToken activeToken = 0;
    const bool hasActiveIdentity = engine.packs.ActiveRevisionIdentity(
        handle, &activeKey, &activeToken);
    assert(hasActiveIdentity && activeKey == revisionKey);
    if (!hasActiveIdentity || !(activeKey == revisionKey)) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    PackComposition::CandidateOwner candidate;
    const VnResult staged = engine.packComposition.PrepareCandidate(
        image, handle, &candidate, activeToken);
    if (staged != VN_OK) {
        return staged;
    }
    std::vector<PackComposition::CandidateOwner> owners;
    detail::DecodeReserve(owners, 1 + (engine.packComposition.Published() ? engine.packComposition.Published()->owners.size() : 0), staging);
    if (const auto* published = engine.packComposition.Published()) {
        for (const auto& existing : published->owners) {
            if (existing.readiness != PackOwnerReadiness::Active) {
                continue;
            }
            owners.push_back(PackComposition::Keep(existing, budget));
        }
    }
    owners.push_back(std::move(candidate));
    const PackCanonicalImage* catalog =
        image.packKind == HK_PACK_KIND_INIT ? &image : nullptr;
    PreparedCanonicalPublication publication;
    const VnResult published = PrepareCanonicalOwners(
        engine, std::move(owners), catalog,
        image.packKind == HK_PACK_KIND_INIT ? handle
                                        : (engine.packComposition.Published() != nullptr
                                               ? engine.packComposition.Published()
                                                     ->initHandle
                                               : 0),
        image.packKind == HK_PACK_KIND_INIT ? PackVariablePublicationReason::InitPublication
                                       : PackVariablePublicationReason::ContentMutation,
        &publication, nullptr, nullptr, budget);
    if (published != VN_OK) {
        return published;
    }
    if (image.packKind == HK_PACK_KIND_INIT) {
        PackStaging resources;
        resources.image.packKind = HK_PACK_KIND_RESIDENT;
        resources.image.buses = image.buses;
        resources.image.busSends = image.busSends;
        resources.image.busEffects = image.busEffects;
        resources.image.dynamicRoutes = image.dynamicRoutes;
        resources.image.attenuations = image.attenuations;
        resources.image.bindingDefinitions = image.bindingDefinitions;
        resources.image.bindingAttachments = image.bindingAttachments;
        VnResult applied = StagePackLogic(engine, resources);
        if (applied == VN_OK) {
            applied = PrepareAndApplyInitialPackLogic(engine, resources, &handle, handle,
                publication.composition.Published()->projectId);
        }
        if (applied != VN_OK) {
            return applied;
        }
    }
    const auto signals = PrepareCanonicalSignals(engine, publication);
    if (signals != VN_OK) return signals;
    CommitCanonicalOwners(engine, &publication);
    *outHandle = handle;
    guard.committed = true;
    return VN_OK;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
}

} // namespace

VnResult LoadCanonicalPack(Engine& engine, const VnPackLoadDesc* desc,
                           VnPackHandle* outHandle) {
    return LoadCanonicalPackImpl(engine, desc, outHandle, CanonicalLoadMode::Public);
}

VnResult LoadProvisionalCanonicalContentForTests(
    Engine& engine, const VnPackLoadDesc* desc, VnPackHandle* outHandle,
    std::vector<PCMRegistry::PreparedPackSamples>* samples) {
    return LoadCanonicalPackImpl(engine, desc, outHandle,
                                 CanonicalLoadMode::ProvisionalContent, samples);
}

VnResult UnloadCanonicalPack(Engine& engine, VnPackHandle handle,
                             std::uint32_t flags) try {
    const auto* published = engine.packComposition.Published();
    if (published == nullptr) {
        return VN_STALE_HANDLE;
    }
    const auto* owner = FindPublishedOwner(published, handle);
    if (owner == nullptr) {
        return VN_STALE_HANDLE;
    }
    if (owner->packStableId == published->initPackStableId) {
        return VN_PACK_INIT_LIFECYCLE;
    }
    std::uint64_t consumer = 0;
    if (engine.packComposition.RequiredConsumerExists(owner->packStableId,
                                                      &consumer)) {
        return VN_IN_USE;
    }
    if (engine.packComposition.HasLiveLease(owner->packStableId,
                                            owner->partitionRevision,
                                            owner->resourceRevision) &&
        (flags & VN_PACK_UNLOAD_REFUSE_IF_USED) != 0) {
        return VN_IN_USE;
    }
    if ((flags & VN_PACK_UNLOAD_REFUSE_IF_USED) != 0) {
        const VnResult canUnload =
            engine.packs.CanUnload(handle, engine.registry);
        if (canUnload != VN_OK) {
            return canUnload;
        }
    }
    if (published->setActivated) {
        if (published->ledger.setRevision == UINT64_MAX) return VN_RUNTIME_RECREATE_REQUIRED;
        std::vector<VnCanonicalPackSetMemberV1> members;
        for (const auto& existing : published->owners) {
            if (existing.handle == handle) continue;
            VnCanonicalPackSetMemberV1 member{};
            member.structSize = sizeof(member);
            member.packStableId = existing.packStableId;
            member.packKind = existing.handle == published->initHandle
                ? HK_PACK_KIND_INIT : HK_PACK_KIND_CANONICAL_CONTENT;
            member.expectedHandle = existing.handle;
            members.push_back(member);
        }
        std::sort(members.begin(), members.end(), [](const auto& a, const auto& b) {
            if (a.packKind != b.packKind) return a.packKind == HK_PACK_KIND_INIT;
            return a.packStableId < b.packStableId;
        });
        const auto count = static_cast<std::uint32_t>(members.size());
        std::vector<std::uint32_t> operations(count, VN_PACK_MEMBER_KEEP);
        std::vector<VnCanonicalPackSetMemberResultV1> results(count);
        for (auto& row : results) row.structSize = sizeof(row);
        VnCanonicalPackSetActivationDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.expectedCurrentInitHandle = published->initHandle;
        desc.baseSetRevision = published->ledger.setRevision;
        desc.setRevision = desc.baseSetRevision + 1;
        desc.memberCount = count;
        desc.memberStructSize = sizeof(members.front());
        desc.members = members.data();
        desc.outputMemberCapacity = count;
        desc.outputMemberStructSize = sizeof(results.front());
        desc.outputMembers = results.data();
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        return ActivateCanonicalPackSetImpl(engine, &desc, &report, &operations);
    }
    const auto budget = detail::MakePackDecodeBudget(engine.config.maxPackDecodeStagingBytes);
    detail::PackDecodeCharge staging(budget);
    std::vector<PackComposition::CandidateOwner> owners;
    detail::DecodeReserve(owners, published->owners.size(), staging);
    for (const auto& existing : published->owners) {
        if (existing.handle == handle ||
            existing.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        owners.push_back(PackComposition::Keep(existing, budget));
    }
    PackTable::PreparedMutation media;
    const VnResult preparedMedia = engine.packs.PrepareUnloadMutation(
        handle, engine.registry, &media);
    if (preparedMedia != VN_OK) {
        return preparedMedia;
    }
    PreparedCanonicalPublication publication;
    const VnResult preparedPublication = PrepareCanonicalOwners(
        engine, std::move(owners), nullptr, published->initHandle,
        PackVariablePublicationReason::ContentMutation,
        &publication, nullptr, nullptr, budget);
    if (preparedPublication != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        return preparedPublication;
    }
    CanonicalBindingPlanV1 bindingPlan;
    std::vector<VnPackHandle> nextHandles;
    nextHandles.reserve(published->owners.size());
    for (const auto& existing : published->owners) {
        if (existing.handle != handle &&
            existing.readiness == PackOwnerReadiness::Active) {
            nextHandles.push_back(existing.handle);
        }
    }
    const VnResult preparedBindings = PrepareCanonicalBindingPlan(
        engine, published, {}, nextHandles, nullptr, bindingPlan);
    if (preparedBindings != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        CancelCanonicalBindingPlan(engine, bindingPlan);
        return preparedBindings;
    }
    PackTable::RetiredReplace predecessor;
    const PackResourceRevisionToken predecessorResourceToken =
        owner->resourceToken;
    const auto signals = PrepareCanonicalSignals(engine, publication);
    if (signals != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        CancelCanonicalBindingPlan(engine, bindingPlan);
        return signals;
    }
    engine.packs.CommitPreparedMutation(&media, engine.registry,
                                        &predecessor);
    CommitCanonicalOwners(engine, &publication);
    CommitCanonicalBindingPlanStageA(engine, bindingPlan);
    CommitCanonicalBindingPlanStageC(engine, bindingPlan, false);
    engine.packs.ParkRetiredReplace(
        handle, std::move(predecessor),
        engine.packComposition.HasLiveResourceToken(predecessorResourceToken));
    return VN_OK;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
}

static VnResult ReplaceCanonicalPackAttempt(Engine& engine, VnPackHandle handle,
    const VnPackLoadDesc* desc, std::vector<PCMRegistry::PreparedPackSamples>* supplied = nullptr,
    VorbisPackPreparation* codebooks = nullptr) try {
    if (!desc) return VN_INVALID_ARG;
    // The provider observes the completed replacement or rollback. Return
    // its single borrow after all mutation guards have gone out of scope.
    struct ReplacementBorrow {
        Engine& engine;
        std::optional<CanonicalByteSpanGuard> span;
        ~ReplacementBorrow() {
            if (!span || !span->release || !engine.canonicalPackSetBusy ||
                !detail::PackPreparationSession(engine)) return;
            PackPreparationWindow window(engine);
            span.reset();
        }
    } borrow{engine, {}};
    const auto previous = engine.packComposition.PublishedHandle();
    if (!previous) return VN_STALE_HANDLE;
    if (previous->setActivated) return VN_AUTHORITY_CONFLICT;
    for (const auto& owner : previous->owners) {
        if (owner.handle == handle && owner.packStableId == previous->initPackStableId)
            return VN_PACK_INIT_LIFECYCLE;
    }
    const auto limit = engine.config.maxPackDecodeStagingBytes;
    const auto resourceLimit = engine.config.maxPackResourceBytes;
    const auto root = engine.mediaRoot ? engine.mediaRoot : engine.activeMediaRoot;
    const auto budget = detail::MakePackDecodeBudget(limit);
    detail::PackDecodeCharge staging(budget);
    PackTable::AlignedBuffer owned;
    PackCanonicalImage image;
    detail::PackDecodeCharge sampleStaging(budget);
    std::vector<PCMRegistry::PreparedPackSamples> samples;
    std::uint64_t byteCount = 0, artifactHash = 0;
    bool boundedFile = false;
    const bool tryFile = !supplied && !(desc->flags & VN_PACK_LOAD_FLAG_PROVIDER) && !engine.trace;
    std::optional<PCMRegistry> local;
    if (codebooks) local.emplace(engine.vorbis, codebooks);
    auto& registry = local ? *local : engine.registry;
    const auto read = PrepareSinglePackInput(engine, [&]() -> VnResult {
        if (tryFile) {
            std::string path;
            const auto rooted = ResolveCanonicalFilePath(*desc, &path);
            if (rooted != VN_OK) return rooted;
            bool retry = false;
            const auto result = ReadPackCanonicalFile(path.c_str(), registry, &image, &samples,
                &byteCount, &artifactHash, limit, {}, &retry, nullptr, budget, &sampleStaging,
                false, root.get());
            if (result == VN_OK) boundedFile = true;
            else if (!retry) return result;
        }
        auto& guard = borrow.span.emplace(*desc);
        if (!boundedFile) {
            const auto acquired = AcquireCanonicalBytes(*desc, &owned, &guard.span, &guard.release, limit);
            if (acquired != VN_OK) return acquired;
            byteCount = guard.span.byteCount;
            staging.Add(byteCount);
            const auto parsed = ParsePackCanonicalImageWithBudget(guard.span.bytes, byteCount,
                                                                   &image, &artifactHash, budget);
            if (parsed != VN_OK) return parsed;
        }
        // The pinned view is immutable. Validate against it before copying
        // borrowed bytes, then require the same publication on reentry.
        if (image.packKind != HK_PACK_KIND_CANONICAL_CONTENT) return VN_PACK_INIT_LIFECYCLE;
        const auto owner = std::find_if(previous->owners.begin(), previous->owners.end(),
            [&](const auto& row) {
                return row.handle == handle && row.readiness == PackOwnerReadiness::Active;
            });
        if (owner == previous->owners.end()) return VN_STALE_HANDLE;
        if (image.packStableId != owner->packStableId) return VN_UNKNOWN_ID;
        if (RequiredCycle(previous.get(), image.dependencyEdges, image.packStableId))
            return VN_PACK_CYCLE;
        if (boundedFile) return VN_OK;
        const auto adopted = AdoptOwnedPackBytes(guard.span, &owned);
        if (adopted != VN_OK) return adopted;
        if (supplied) {
            samples = std::move(*supplied);
        } else {
            const auto prepared = PrepareMemoryMember(registry, resourceLimit, image,
                {owned.get(), static_cast<std::size_t>(byteCount)}, samples, sampleStaging, root.get());
            if (prepared != VN_OK) return prepared;
            if (samples.empty()) return VN_OK;
        }
        owned.reset();
        staging.Reset();
        boundedFile = true;
        return VN_OK;
    });
    if (read != VN_OK) return read;
    VariableOperationScope variableOperation(&engine);
    const auto* published = engine.packComposition.Published();
    std::vector<PackEntry> mediaEntries = MakeCanonicalMediaEntries(image.media);
    const VnResult canReplace = engine.packs.CanReplacePreparedV2(
        handle, image.media, engine.registry);
    if (canReplace != VN_OK) {
        return canReplace;
    }
    std::vector<PackComposition::CandidateOwner> owners;
    detail::DecodeReserve(owners, published->owners.size(), staging);
    PackResourceRevisionToken predecessorResourceToken = 0;
    for (const auto& existing : published->owners) {
        if (existing.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        if (existing.handle == handle) {
            predecessorResourceToken = existing.resourceToken;
            PackComposition::CandidateOwner next;
            const VnResult staged =
                engine.packComposition.PrepareCandidate(image, handle, &next);
            if (staged != VN_OK) {
                return staged;
            }
            owners.push_back(std::move(next));
            continue;
        }
        owners.push_back(PackComposition::Keep(existing, budget));
    }
    const PackRevisionKey successorKey =
        MakeCanonicalRevisionKey(handle, image);
    PackTable::PreparedMutation media;
    const VnResult preparedMedia = engine.packs.PrepareRevisionMutation(
        handle, owned, mediaEntries, image.media, engine.registry, &media,
        &successorKey, boundedFile ? &samples : nullptr);
    if (preparedMedia != VN_OK) {
        ReportCanonicalMediaConflict(engine, image);
        return preparedMedia;
    }
    const PackResourceRevisionToken activeToken =
        media.SuccessorResourceToken();
    for (PackComposition::CandidateOwner& owner : owners) {
        if (owner.handle == handle) {
            owner.resourceToken = activeToken;
            break;
        }
    }
    PreparedCanonicalPublication publication;
    const VnResult preparedPublication = PrepareCanonicalOwners(
        engine, std::move(owners), nullptr, published->initHandle,
        PackVariablePublicationReason::ContentMutation,
        &publication, nullptr, nullptr, budget);
    if (preparedPublication != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        return preparedPublication;
    }
    CanonicalBindingPlanV1 bindingPlan;
    std::vector<AcquiredCanonicalSetMember> members;
    detail::DecodeResize(members, 1, staging);
    members[0].image = image;
    members[0].hash = artifactHash;
    members[0].handle = handle;
    std::vector<VnPackHandle> nextHandles;
    nextHandles.reserve(published->owners.size());
    for (const auto& existing : published->owners) {
        if (existing.readiness == PackOwnerReadiness::Active) {
            nextHandles.push_back(existing.handle);
        }
    }
    const VnResult preparedBindings = PrepareCanonicalBindingPlan(
        engine, published, members, nextHandles, nullptr, bindingPlan);
    if (preparedBindings != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        CancelCanonicalBindingPlan(engine, bindingPlan);
        return preparedBindings;
    }
    PackTable::RetiredReplace predecessor;
    const auto signals = PrepareCanonicalSignals(engine, publication);
    if (signals != VN_OK) {
        engine.packs.CancelPreparedMutation(&media);
        CancelCanonicalBindingPlan(engine, bindingPlan);
        return signals;
    }
    engine.packs.CommitPreparedMutation(&media, engine.registry,
                                        &predecessor);
    CommitCanonicalOwners(engine, &publication);
    CommitCanonicalBindingPlanStageA(engine, bindingPlan);
    CommitCanonicalBindingPlanStageC(engine, bindingPlan, false);
    engine.packs.ParkRetiredReplace(
        handle, std::move(predecessor),
        engine.packComposition.HasLiveResourceToken(predecessorResourceToken));
    return VN_OK;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
}

VnResult ReplaceProvisionalCanonicalContentForTests(Engine& engine, VnPackHandle handle,
    const VnPackLoadDesc* desc, std::vector<PCMRegistry::PreparedPackSamples>* samples) {
    if (samples == nullptr) return VN_INVALID_ARG;
    return ReplaceCanonicalPackAttempt(engine, handle, desc, samples);
}

VnResult ReplaceCanonicalPack(Engine& engine, VnPackHandle handle, const VnPackLoadDesc* desc) {
    const bool file = desc && desc->structSize == sizeof(*desc) && !(desc->flags & VN_PACK_LOAD_FLAG_PROVIDER);
    if (!detail::PackPreparationSession(engine) || !engine.canonicalPackSetBusy) {
        return WithPackCodebookFallback(engine, file, [&] {
            return ReplaceCanonicalPackAttempt(engine, handle, desc);
        });
    }
    return WithDetachedPackCodebooks(engine, file, [&](VorbisPackPreparation* codebooks) {
        return ReplaceCanonicalPackAttempt(engine, handle, desc, nullptr, codebooks);
    });
}

} // namespace harken
