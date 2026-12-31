#include <harken/HarkenDevelopment.h>

#include "ProjectGenerationTransaction.h"
#include "PreviewMusicProject.h"
#include "HarkenApiInternal.h"
#include "TimelineControl.h"
#include "Engine.h"
#include "ActionAdmission.h"
#include "container/MusicActionHistory.h"
#include "container/MusicRuntime.h"
#include "harken/core/ChannelLayout.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/MusicProgramInstall.h"
#include "harken/core/PcmRegistration.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/VorbisDecoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace harken {

bool PreviewMusicProject::Active(const Engine& engine) noexcept {
    return engine.packs.previewResource_ != 0;
}

std::uint64_t PreviewMusicProject::WorldGeneration(const Engine& engine, std::uint64_t composite) noexcept {
    // Pack generations survive Term/Init. During a music project both counters
    // advance together, including when a prior revision still owns a voice.
    const auto latest = engine.packComposition.CompositeGeneration();
    const auto current = engine.variables.CurrentWorldGeneration();
    if (!composite || composite > latest || latest - composite >= current) return 0;
    return current - (latest - composite);
}

PlayableStartResult PreviewMusicProject::Submit(Engine& engine, PlayableKindV1 kind, VnObjectId id,
    VnEmitterHandle emitter, const MonitorRequestContext& request, ActionOpcodeV1 opcode,
    const std::int64_t* position, VnActionFiringHandle* outFiring) {
    using Status = PlayableStartStatus;
    if (!CurrentWorldBusAdmissionIsOpenV1(engine, engine.variables.CurrentWorldGeneration()))
        return {Status::Backpressure};
    // Typed auditions use the normal single-step path without an authored Action.
    const auto world = engine.variables.CurrentPlayableWorld();
    const auto property = static_cast<playableproperties::ContentPropertyKindV1>(1 + static_cast<std::uint32_t>(kind));
    const auto properties = std::span(world.properties, world.propertyCount);
    const auto root = std::find_if(properties.begin(), properties.end(), [&](const auto& row) {
        return row.contentPropertyKind == property && row.stableId == id;
    });
    if (root == properties.end()) return {Status::UnknownPlayable};
    ActionStepProgramViewV1 play{};
    play.opcode = opcode;
    if (opcode == ActionOpcodeV1::Reset) {
        if (kind != PlayableKindV1::Container) return {Status::InvalidInput};
        const auto& music = *engine.packComposition.Published()->owners.front().view.musicProgram;
        const auto* node = music::FindNode(music, id);
        if (!node || node->detail >= music.containers.size()) return {Status::UnknownPlayable};
        if (music.containers[node->detail].memoryScope == MemoryScopeV1::Emitter)
            play.scope = ActionScopeV1::Emitter;
    }
    play.target = {static_cast<ActionTargetKindV1>(kind), 0, id, root->programSemanticFingerprint};
    play.delay = play.fade = play.cooldown = {AuthoredTimeDomainV1::AbsoluteNanoseconds, 0, 1};
    ActionProgramViewV1 program{id, 0, &play, 1, 0, 0, 1, 1};
    program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
    auto& auditions = harken_api::EnsureMusicSession(engine).auditions;
    auditions.reserve(auditions.size() + 1);
    VnPostActionDesc post{sizeof(post), 0, id, emitter, 0, 0};
    VnActionFiringHandle firing = 0;
    auto& pending = engine.packComposition.audition_;
    if (pending) return {Status::Backpressure};
    const auto result = [&] {
        struct EndAudition {
            const ActionProgramViewV1*& slot;
            ~EndAudition() { slot = nullptr; }
        } end{pending};
        pending = &program;
        return detail::PostActionWithValidation(&post, &firing, nullptr, nullptr, false, request, nullptr, 0, position);
    }();
    switch (result) {
    case VN_OK: break;
    case VN_UNKNOWN_ID: case VN_CONTENT_NOT_LOADED: return {Status::UnknownPlayable};
    case VN_BACKPRESSURE: return {Status::Backpressure};
    case VN_NO_VOICE: case VN_NO_ACTION: return {Status::Capacity};
    case VN_CAPABILITY_UNAVAILABLE: return {Status::CapabilityUnavailable};
    case VN_REVISION_CONFLICT: return {Status::GenerationConflict};
    case VN_INVALID_ARG: case VN_STALE_HANDLE: return {Status::InvalidInput};
    default: return {Status::RuntimeRecreateRequired};
    }
    auditions.push_back(firing);
    if (opcode == ActionOpcodeV1::Reset) return {Status::Accepted};
    ActionFiringStepResult step{};
    if (!engine.actionFirings.CaptureStep(firing, 0, &step) || !step.producedPlayableInstance) {
        Vn_StopActionFiring(firing, 0);
        return {Status::Backpressure};
    }
    if (outFiring) *outFiring = firing;
    return {Status::Accepted, step.producedPlayableInstance};
}

VnPreviewPrepareStatus PreviewMusicProject::Prepare(Engine& engine,
    const std::shared_ptr<CurrentWorldBodyImage>& body, std::uint64_t ownerId) {
    auto& packs = engine.packComposition;
    auto& media = engine.packs;
    base_ = packs.CompositeGeneration();
    priorWorld_ = engine.variables.CurrentWorldGeneration();
    if (!body && !media.previewResource_) return VN_PREVIEW_PREPARE_OK;
    if (packs.Authority() == PackAuthorityMode::Pack && !media.previewResource_)
        return VN_PREVIEW_PREPARE_UNSUPPORTED;
    if (!body) return packs.HasLiveResourceToken(media.previewResource_)
        ? VN_PREVIEW_PREPARE_BACKPRESSURE : VN_PREVIEW_PREPARE_OK;
    if (!ownerId || media.m_resourceRevisionTokensExhausted) return VN_PREVIEW_PREPARE_INVALID;
    token_ = media.m_nextResourceRevisionToken;
    const auto& view = *body->ProductionView();
    std::vector<PackComposition::CandidateOwner> owners(1);
    auto& owner = owners.front();
    owner.body = body;
    owner.packStableId = ownerId;
    owner.contentHash = view.identity.runtimeSemanticFingerprint;
    owner.handle = UINT64_C(1) << 32;
    owner.contentRevision = owner.partitionRevision = owner.resourceRevision = token_;
    owner.resourceToken = token_;
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const auto& property = view.playableProperties[i];
        if (property.contentPropertyKind != playableproperties::ContentPropertyKindV1::Sound) continue;
        owner.residentSounds.push_back(property.stableId);
        sounds_.emplace_back().soundId = property.stableId;
    }
    std::sort(owner.residentSounds.begin(), owner.residentSounds.end());
    auto result = packs.PrepareCommit(std::move(owners), nullptr, 0, engine.config.maxActions,
                                      engine.serviceFrameClock, &composition_);
    if (result == VN_OK)
        result = music::ValidateMusicTiming(*composition_.Published(), engine.config.mixRate.SampleRate());
    if (result == VN_OK) return VN_PREVIEW_PREPARE_OK;
    if (result == VN_PACK_RESIDENT_CAPACITY || result == VN_OUT_OF_MEMORY) return VN_PREVIEW_PREPARE_CAPACITY;
    if (result == VN_CAPABILITY_UNAVAILABLE) return VN_PREVIEW_PREPARE_UNSUPPORTED;
    return VN_PREVIEW_PREPARE_INVALID_WORLD;
}

VnPreviewCommitStatus PreviewMusicProject::Bind(Engine& engine, PackTable::RetiredReplace& reservation) {
    auto& table = engine.packs;
    if (base_ != engine.packComposition.CompositeGeneration()) return VN_PREVIEW_COMMIT_INVALID;
    if (table.previewResource_) {
        const auto* refs = table.ResourceClosureRefCountFor(table.previewResource_);
        if (!refs || !*refs) return VN_PREVIEW_COMMIT_INVALID;
        if (!token_ && engine.packComposition.HasLiveResourceToken(table.previewResource_))
            return VN_PREVIEW_COMMIT_BACKPRESSURE;
    }
    if (!token_) return VN_PREVIEW_COMMIT_OK;
    if (token_ != table.m_nextResourceRevisionToken || table.m_resourceRevisionTokensExhausted)
        return VN_PREVIEW_COMMIT_INVALID;
    const auto& world = composition_.Published()->owners.front().view;
    std::size_t index = 0;
    for (std::uint32_t i = 0; i < world.playablePropertyCount; ++i) {
        const auto& property = world.playableProperties[i];
        if (property.contentPropertyKind != playableproperties::ContentPropertyKindV1::Sound) continue;
        auto& sound = sounds_[index++];
        sound.registrationCookie = engine.registry.CookieOf(sound.soundId);
        sound.registration = engine.registry.ReferenceOf(sound.soundId, sound.registrationCookie);
        if (!sound.registration.Valid() || sound.registration.Facts().contentRevision != property.contentRevision)
            return VN_PREVIEW_COMMIT_INVALID;
    }
    // These registrations belong to Studio. Keep exact references for the published
    // revision and its readers without taking ownership of a game Pack slot.
    PackTable::RetiringGeneration* row = nullptr;
    if (table.PrepareRetiringRow(0, 0, 0, &reservation, &row) != VN_OK)
        return VN_PREVIEW_COMMIT_BACKPRESSURE;
    row->packEntries.swap(sounds_);
    return VN_PREVIEW_COMMIT_OK;
}

void PreviewMusicProject::Finish(Engine& engine, PackTable::RetiredReplace& reservation, bool commit) noexcept {
    auto& table = engine.packs;
    auto& packs = engine.packComposition;
    auto* row = table.RetiringRowFor(reservation);
    // A bus-only resubmission retains the same world and all active music instances.
    if (!commit || (row && table.previewResource_ && engine.variables.CurrentWorldGeneration() == priorWorld_)) {
        if (row) {
            row->packEntries.swap(sounds_);
            table.ReleaseRetiringRow(*row);
        }
        return;
    }
    if (table.previewResource_) {
        // Drop the publication's reference. Existing firings keep their own leases.
        --*table.ResourceClosureRefCountFor(table.previewResource_);
        if (!row) {
            packs.generationFloor_ = base_;
            packs.published_.reset();
            packs.authority_ = PackAuthorityMode::Unspecified;
            packs.facts_ = {};
        }
    }
    table.previewResource_ = token_;
    if (!row) return;
    row->resourceToken = token_;
    row->closureRefCount = 1;
    row->state = PackTable::RetiringState::Live;
    table.CommitResourceRevisionToken(token_);
    packs.CommitPrepared(&composition_);
}

} // namespace harken

namespace {

constexpr bool enabled = HARKEN_DEVELOPMENT_PREVIEW != 0;

struct PreparedProject {
    std::shared_ptr<harken::CurrentWorldBodyImage> world;
    harken::PreviewMusicProject music;
    std::vector<VnBusId> ids;
    std::vector<std::uint32_t> generations, parents, feeders, emittedFeeders;
    std::vector<std::uint8_t> alive, emitted;
    harken::BusSendTable sends;
    std::vector<float> authoredVolume, authoredOutputVolume;
    std::vector<harken::PackBusDefinitionEffect> effects;
    std::vector<harken::PackBusDefinitionEffectParameter> effectParameters;
    harken::ProspectiveTopologyView topology;
    harken::PreparedProjectGenerationV1 transaction;
    std::unique_ptr<harken::VoiceLimitProgram> limits;
};

std::unordered_map<VnPreviewProjectHandle, std::unique_ptr<PreparedProject>> prepared;
VnPreviewProjectHandle nextHandle = 1;

void PrunePreparedProjects() {
    std::erase_if(prepared, [](const auto& entry) { return !entry.second->transaction.Valid(); });
}

// Every entry point holds the control scope while it uses the engine. The timeline stays with the engine, so
// that an audition goes on as a game does while the caller is busy.
harken::Engine* ActiveEngine() {
    PrunePreparedProjects();
    return enabled ? harken::ActiveEngineForProjectGenerationV1() : nullptr;
}

bool ValidMediaSpan(const VnPackByteSpan* media) {
    return media && media->structSize == sizeof(*media) && !media->reserved0 &&
        media->bytes && media->byteCount && media->byteCount <= PTRDIFF_MAX;
}

VnPreviewPrepareStatus PrepareStatus(harken::ProjectGenerationPrepareStatusV1 status) {
    using Status = harken::ProjectGenerationPrepareStatusV1;
    switch (status) {
    case Status::Ok: return VN_PREVIEW_PREPARE_OK;
    case Status::InvalidView: return VN_PREVIEW_PREPARE_INVALID;
    case Status::Backpressure: return VN_PREVIEW_PREPARE_BACKPRESSURE;
    case Status::Capacity: return VN_PREVIEW_PREPARE_CAPACITY;
    case Status::CapabilityUnavailable: return VN_PREVIEW_PREPARE_UNSUPPORTED;
    case Status::DeviceError: return VN_PREVIEW_PREPARE_DEVICE_ERROR;
    case Status::InvalidWorld: return VN_PREVIEW_PREPARE_INVALID_WORLD;
    }
    return VN_PREVIEW_PREPARE_INVALID;
}

VnPreviewCommitStatus CommitStatus(harken::ProjectGenerationCommitStatusV1 status) {
    using Status = harken::ProjectGenerationCommitStatusV1;
    switch (status) {
    case Status::Ok: return VN_PREVIEW_COMMIT_OK;
    case Status::Backpressure: return VN_PREVIEW_COMMIT_BACKPRESSURE;
    case Status::InvalidPrepared: return VN_PREVIEW_COMMIT_INVALID;
    case Status::DeviceError: return VN_PREVIEW_COMMIT_DEVICE_ERROR;
    }
    return VN_PREVIEW_COMMIT_INVALID;
}

bool BuildTopology(const VnPreviewProjectDescV1& desc, const float* sendLevelsDb,
                   const harken::Engine& engine, PreparedProject& project) {
    const auto maxBuses = desc.busCount;
    if (maxBuses == 0 || desc.busCount == 0
        || desc.busCount > maxBuses || !desc.buses
        || (desc.sendCount != 0 && !desc.sends)) return false;
    project.ids.resize(maxBuses);
    project.generations.assign(maxBuses, 1);
    project.parents.assign(maxBuses, UINT32_MAX);
    project.alive.assign(maxBuses, 0);
    project.sends.Reserve(desc.sendCount);
    project.feeders.assign(maxBuses, 0);
    project.emittedFeeders.assign(maxBuses, 0);
    project.emitted.assign(maxBuses, 0);
    for (std::uint32_t i = 0; i < desc.busCount; ++i) {
        if (harken::IsNull(desc.buses[i].id)
            || std::find(project.ids.begin(), project.ids.begin() + i, desc.buses[i].id)
                != project.ids.begin() + i) return false;
        project.ids[i] = desc.buses[i].id;
        project.alive[i] = 1;
    }
    const auto index = [&](VnBusId id) {
        const auto end = project.ids.begin() + desc.busCount;
        const auto it = std::find(project.ids.begin(), end, id);
        return it == end ? UINT32_MAX : static_cast<std::uint32_t>(it - project.ids.begin());
    };
    if (index(VN_BUS_MASTER) == UINT32_MAX) return false;
    for (std::uint32_t i = 0; i < desc.busCount; ++i) {
        const auto parent = project.ids[i] == VN_BUS_MASTER ? i : index(desc.buses[i].parent);
        if (parent == UINT32_MAX || (parent == i && project.ids[i] != VN_BUS_MASTER)) return false;
        project.parents[i] = parent;
    }
    for (std::uint32_t i = 0; i < desc.sendCount; ++i) {
        const auto from = index(desc.sends[i].source), to = index(desc.sends[i].target);
        if (from == UINT32_MAX || to == UINT32_MAX || from == to)
            return false;
        if (project.sends.Find(from, to)) return false;
        harken::BusSendRecord edge;
        edge.source = from;
        edge.target = to;
        if (sendLevelsDb != nullptr) {
            const float db = sendLevelsDb[i];
            if (!std::isfinite(db) || db < -96.0f || db > 24.0f) return false;
            const float gain = std::pow(10.0f, db / 20.0f);
            if (!std::isfinite(gain)) return false;
            edge.levelDb = db == 0.0f ? 0.0f : db;
            edge.preparedGain = gain;
            edge.applyLevel = true;
        }
        project.sends.Add(edge);
    }
    project.topology = {desc.busCount, project.ids.data(), project.generations.data(),
        project.parents.data(), project.alive.data(), nullptr,
        nullptr, nullptr, project.feeders.data(),
        project.emittedFeeders.data(), project.emitted.data()};
    project.topology.sends = &project.sends;
    return true;
}

bool ValidateVolumePublication(const VnPreviewProjectDescV2& desc,
                                const harken::Engine& engine,
                                const float* sendLevelsDb = nullptr,
                                bool authoredSends = false,
                                const VnPreviewProjectDescV4* effects = nullptr) {
    const auto& base = desc.base;
    if (base.busCount == 0 || base.busCount == UINT32_MAX || base.buses == nullptr || desc.busVolumes == nullptr ||
        desc.busVolumeCount != base.busCount ||
        (base.sendCount != 0 && base.sends == nullptr) ||
        desc.profileVintage != 1 || desc.renderSampleRateHz == 0 ||
        desc.renderSampleRateHz > 384000 || desc.mixLayout == 0 ||
        desc.deviceLayout == 0 ||
        (desc.runtimeCapabilityMask & ~harken::busfingerprint::kKnownTargetCapabilityMaskV1) != 0 ||
        (desc.runtimeCapabilityMask & harken::busfingerprint::kRequiredBusCapabilityMaskV1) !=
            harken::busfingerprint::kRequiredBusCapabilityMaskV1 ||
        desc.renderSampleRateHz != engine.config.mixRate.SampleRate() ||
        desc.mixLayout != engine.config.mixChannelLayout ||
        desc.deviceLayout != engine.config.deviceChannelLayout ||
        base.compileTargetProfileFingerprint != harken::busfingerprint::ProfileFingerprintV1(
            desc.profileVintage, desc.renderSampleRateHz, desc.mixLayout,
            desc.deviceLayout, desc.runtimeCapabilityMask) ||
        base.buses[base.busCount - 1].id != VN_BUS_MASTER ||
        !harken::IsNull(base.buses[base.busCount - 1].parent)) return false;

    std::map<VnBusId, std::uint32_t> indexes;
    for (std::uint32_t i = 0; i < base.busCount; ++i)
        if (harken::IsNull(base.buses[i].id) ||
            !indexes.emplace(base.buses[i].id, i).second) return false;
    const auto busIndex = [&](VnBusId id) {
        const auto found = indexes.find(id);
        return found == indexes.end() ? UINT32_MAX : found->second;
    };
    const auto convertible = [](float db) {
        return std::isfinite(db) && std::isfinite(std::pow(10.0f, db / 20.0f));
    };
    for (std::uint32_t i = 0; i < base.busCount; ++i) {
        const auto& bus = base.buses[i];
        const auto& volume = desc.busVolumes[i];
        if (volume.id != bus.id ||
            !std::isfinite(volume.volumeDb) || volume.volumeDb < -96.0f ||
            volume.volumeDb > 24.0f ||
            !convertible(volume.outputBusVolumeDb) ||
            !convertible(volume.volumeDb + volume.outputBusVolumeDb) ||
            (i + 1 < base.busCount &&
                (harken::IsNull(bus.parent) || busIndex(bus.parent) == UINT32_MAX)) ||
            (i + 1 == base.busCount &&
                (volume.volumeDb != 0.0f ||
                 volume.outputBusVolumeDb != 0.0f))) return false;
    }
    for (std::uint32_t i = 0; i < base.sendCount; ++i) {
        const auto& send = base.sends[i];
        if (authoredSends && (!std::isfinite(sendLevelsDb[i]) ||
            sendLevelsDb[i] < -96.0f || sendLevelsDb[i] > 24.0f ||
            !std::isfinite(std::pow(10.0f, sendLevelsDb[i] / 20.0f))))
            return false;
        if (busIndex(send.source) >= base.busCount - 1 ||
            busIndex(send.target) >= base.busCount - 1 ||
            send.source == send.target ||
            (i != 0 && !(base.sends[i - 1].source < send.source ||
                (base.sends[i - 1].source == send.source &&
                 base.sends[i - 1].target < send.target)))) return false;
    }
    std::vector<std::uint32_t> indegree(base.busCount, 0);
    for (std::uint32_t i = 0; i + 1 < base.busCount; ++i) {
        const auto parent = busIndex(base.buses[i].parent);
        if (parent < base.busCount - 1) ++indegree[parent];
    }
    for (std::uint32_t i = 0; i < base.sendCount; ++i)
        ++indegree[busIndex(base.sends[i].target)];
    // The compiler emits the smallest ready bus at each topological step.
    for (std::uint32_t i = 0; i + 1 < base.busCount; ++i) {
        VnBusId smallest{};
        bool found = false;
        for (std::uint32_t candidate = i; candidate + 1 < base.busCount; ++candidate) {
            const auto id = base.buses[candidate].id;
            if (indegree[candidate] == 0 && (!found || id < smallest)) {
                smallest = id;
                found = true;
            }
        }
        if (!found || base.buses[i].id != smallest) return false;
        const auto parent = busIndex(base.buses[i].parent);
        if (parent < base.busCount - 1) --indegree[parent];
        for (std::uint32_t send = 0; send < base.sendCount; ++send)
            if (base.sends[send].source == smallest)
                --indegree[busIndex(base.sends[send].target)];
    }

    harken::PackCanonicalImage image;
    image.hasBusDefinitionSnapshot = true;
    auto& header = image.busDefinitionSnapshotHeader;
    header.schemaVersion = 2;
    header.storageModelVersion = 2;
    header.publicationCapabilityVintage = effects ? 5 : authoredSends ? 4 : 3;
    header.profileVintage = desc.profileVintage;
    header.renderSampleRateHz = desc.renderSampleRateHz;
    header.mixLayout = desc.mixLayout;
    header.deviceLayout = desc.deviceLayout;
    header.runtimeCapabilityMask = desc.runtimeCapabilityMask;
    header.compileTargetProfileFingerprint = base.compileTargetProfileFingerprint;
    header.busCount = base.busCount;
    header.sendCount = base.sendCount;
    header.effectCount = effects ? effects->busEffectCount : 0;
    header.effectParameterCount = effects ? effects->busEffectParameterCount : 0;
    header.downmixCount = base.busCount;
    header.coefficientCount = base.busCount * 64u;
    image.busDefinitionBusesV2.reserve(base.busCount);
    image.busDefinitionSendsV2.reserve(base.sendCount);
    image.busDefinitionDownmixesV2.reserve(base.busCount);
    image.busDefinitionCoefficients.reserve(static_cast<std::size_t>(base.busCount) * 64u);
    std::uint32_t effectEnd = 0;
    for (std::uint32_t i = 0; i < base.busCount; ++i) {
        const auto& bus = base.buses[i];
        const auto& volume = desc.busVolumes[i];
        const bool root = i + 1 == base.busCount;
        const auto output = root ? desc.deviceLayout : desc.mixLayout;
        image.busDefinitionBusesV2.push_back({
            .busId = bus.id,
            .parentId = bus.parent,
            .feedsFirstOrdinal = i,
            .faderDb = volume.volumeDb,
            .outputBusVolumeDb = volume.outputBusVolumeDb,
            .faderAfterSlot = harken::busfingerprint::kNeutralFaderAfterSlotV1,
            .outputLayout = output,
            .downmixFirst = i,
            .downmixCount = 1});
        if (effects) {
            if (effects->busFaderAfterSlots[i] != harken::busfingerprint::kNeutralFaderAfterSlotV1)
                return false;
            auto& row = image.busDefinitionBusesV2.back();
            row.effectFirst = root && (effectEnd == effects->busEffectCount ||
                effects->busEffects[effectEnd].busId != bus.id) ? 0 : effectEnd;
            while (effectEnd < effects->busEffectCount &&
                   effects->busEffects[effectEnd].busId == bus.id) {
                if (row.effectCount != 0 &&
                    effects->busEffects[effectEnd - 1].slot >=
                    effects->busEffects[effectEnd].slot) return false;
                ++row.effectCount;
                ++effectEnd;
            }
        }
        image.busDefinitionDownmixesV2.push_back({bus.id, desc.mixLayout,
            output, i * 64u, 64});
        std::array<float, 64> coefficients{};
        harken::DefaultDownmixMatrix(desc.mixLayout, output, coefficients.data());
        image.busDefinitionCoefficients.insert(image.busDefinitionCoefficients.end(),
            coefficients.begin(), coefficients.end());
    }
    for (std::uint32_t i = 0; i < base.sendCount; ++i)
        image.busDefinitionSendsV2.push_back({base.sends[i].source,
             base.sends[i].target, authoredSends
                 ? (sendLevelsDb[i] == 0.0f ? 0.0f : sendLevelsDb[i]) : 0.0f});
    if (effects) {
        if (effectEnd != effects->busEffectCount) return false;
        for (std::uint32_t i = 0; i < effects->busEffectCount; ++i) {
            const auto& row = effects->busEffects[i];
            image.busDefinitionEffects.push_back({row.busId, row.effectId, row.slot,
                row.effectType, row.descriptorVintage, row.flags, row.parameterFirst, row.parameterCount});
        }
        for (std::uint32_t i = 0; i < effects->busEffectParameterCount; ++i)
            image.busDefinitionEffectParameters.push_back({effects->busEffectParameters[i].index,
                effects->busEffectParameters[i].value});
    }
    return harken::CanonicalVolumeBusFingerprint(image, image.busDefinitionEffects,
        image.busDefinitionEffectParameters) == base.publishedBusFingerprint;
}

}

VnPreviewPrepareStatus PrepareProjectImpl(
    const VnPreviewProjectDescV1* desc, const VnPreviewBusVolumeV2* busVolumes,
    std::uint32_t volumeCount, std::uint32_t expectedSize,
    const float* sendLevelsDb, bool authoredSends,
    VnPreviewProjectHandle* outHandle, const VnPreviewProjectDescV4* effects = nullptr,
    const VnPreviewProjectDescV5* limits = nullptr) {
    if (outHandle) *outHandle = 0;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (!engine) return VN_PREVIEW_PREPARE_UNAVAILABLE;
    if (!desc || !outHandle || desc->structSize != expectedSize || !desc->body
        || desc->bodyBytes == 0 || desc->bodyBytes > UINT64_C(67108864)
        || nextHandle == std::numeric_limits<VnPreviewProjectHandle>::max())
        return VN_PREVIEW_PREPARE_INVALID;
    try {
        auto project = std::make_unique<PreparedProject>();
        const bool music = desc->bodyVintage == harken::kCurrentWorldBodyVintageV22;
        project->world = std::make_shared<harken::CurrentWorldBodyImage>();
        const auto decoded = project->world->DecodeWithResult(desc->body,
            static_cast<std::size_t>(desc->bodyBytes), desc->bodyVintage,
            music ? harken::CurrentWorldDecodeMode::StrictPackPartition
                  : harken::CurrentWorldDecodeMode::StrictArtifact);
        if (decoded == harken::CurrentWorldBodyDecodeResult::Capacity)
            return VN_PREVIEW_PREPARE_CAPACITY;
        if (decoded != harken::CurrentWorldBodyDecodeResult::Ok)
            return VN_PREVIEW_PREPARE_INVALID_WORLD;
        if (!BuildTopology(*desc, sendLevelsDb, *engine, *project))
            return VN_PREVIEW_PREPARE_INVALID;
        if (busVolumes != nullptr) {
            if (volumeCount != desc->busCount) return VN_PREVIEW_PREPARE_INVALID;
            project->authoredVolume.reserve(volumeCount);
            project->authoredOutputVolume.reserve(volumeCount);
            for (std::uint32_t i = 0; i < volumeCount; ++i) {
                const auto& row = busVolumes[i];
                if (row.id != desc->buses[i].id || !std::isfinite(row.volumeDb) ||
                    !std::isfinite(row.outputBusVolumeDb))
                    return VN_PREVIEW_PREPARE_INVALID;
                project->authoredVolume.push_back(row.volumeDb);
                project->authoredOutputVolume.push_back(row.outputBusVolumeDb);
            }
        }
        harken::ProjectGenerationInstallViewV1 view;
        view.token = {desc->projectSessionId, desc->authoringRevision,
            desc->runtimeEpoch, desc->submissionSerial};
        view.publishedBusFingerprint = desc->publishedBusFingerprint;
        view.compileTargetProfileFingerprint = desc->compileTargetProfileFingerprint;
        view.ownerId = desc->ownerId;
        view.ownerBaseRevision = desc->ownerBaseRevision;
        view.ownerRevision = desc->ownerRevision;
        view.compiledWorld = *project->world->ProductionView();
        if (limits) {
            harken::detail::PackDecodeCharge charge(
                harken::detail::MakePackDecodeBudget(engine->config.maxPackDecodeStagingBytes));
            std::shared_ptr<const harken::VoiceLimitImage> image;
            const auto parsed = harken::DecodeVoiceLimits(
                {limits->voiceLimits, static_cast<std::size_t>(limits->voiceLimitBytes)},
                harken::VoiceLimitSource::Preview, charge, image);
            if (parsed != VN_OK) return VN_PREVIEW_PREPARE_INVALID;
            const auto& world = view.compiledWorld;
            std::size_t matched = 0;
            for (std::uint32_t i = 0; i < world.playablePropertyCount; ++i) {
                const auto& row = world.playableProperties[i];
                if (row.contentPropertyKind != harken::playableproperties::ContentPropertyKindV1::Sound)
                    continue;
                const auto it = std::lower_bound(image->sounds.begin(), image->sounds.end(), row.stableId,
                    [](const auto& entry, VnSoundId id) { return entry.id < id; });
                if (it == image->sounds.end() || it->id != row.stableId)
                    return VN_PREVIEW_PREPARE_INVALID_WORLD;
                ++matched;
            }
            if (matched != image->sounds.size()) return VN_PREVIEW_PREPARE_INVALID_WORLD;
            const harken::VoiceLimitImage* source = image.get();
            const auto ready = harken::VoiceLimitProgram::Prepare(*image, {&source, 1},
                engine->voices.AuthoredLimitCapacity(), engine->voices.BackingCapacity(), charge, project->limits,
                engine->voices.Limits().Bindings());
            if (ready != VN_OK || (engine->config.maxCompositeIndexBytes &&
                project->limits->IndexBytes() > engine->config.maxCompositeIndexBytes))
                return VN_PREVIEW_PREPARE_CAPACITY;
        }
        const auto status = project->music.Prepare(*engine, music ? project->world : nullptr, desc->ownerId);
        if (status != VN_PREVIEW_PREPARE_OK) return status;
        if (music) view.musicBody = &project->music;
        view.prospective = &project->topology;
        if (busVolumes != nullptr) {
            view.publicationVintage = effects ? 5 : authoredSends ? 4 : 3;
            view.authoredBusIds = project->ids.data();
            view.authoredBusVolumeDb = project->authoredVolume.data();
            view.authoredBusOutputVolumeDb = project->authoredOutputVolume.data();
            view.authoredBusCount = volumeCount;
        }
        if (effects) {
            view.forceWorldReplacement = effects->forceWorldReplacement != 0;
            view.busFaderPositions = {effects->busFaderAfterSlots, effects->busFaderCount};
            for (std::uint32_t i = 0; i < effects->busEffectCount; ++i) {
                const auto& row = effects->busEffects[i];
                project->effects.push_back({row.busId, row.effectId, row.slot, row.effectType,
                    row.descriptorVintage, row.flags, row.parameterFirst, row.parameterCount});
            }
            for (std::uint32_t i = 0; i < effects->busEffectParameterCount; ++i)
                project->effectParameters.push_back({effects->busEffectParameters[i].index,
                    effects->busEffectParameters[i].value});
            view.effects = project->effects;
            view.effectParameters = project->effectParameters;
        }
        const auto result = harken::PrepareProjectGenerationV1(*engine, view, project->transaction);
        if (result.status != harken::ProjectGenerationPrepareStatusV1::Ok)
            return PrepareStatus(result.status);
        const auto handle = nextHandle++;
        prepared.emplace(handle, std::move(project));
        *outHandle = handle;
        return VN_PREVIEW_PREPARE_OK;
    } catch (const std::bad_alloc&) {
        return VN_PREVIEW_PREPARE_CAPACITY;
    } catch (...) {
        return VN_PREVIEW_PREPARE_INVALID;
    }
}

extern "C" {

VnPreviewPrepareStatus VnPreview_PrepareProject(
    const VnPreviewProjectDescV1* desc, VnPreviewProjectHandle* outHandle) {
    return PrepareProjectImpl(desc, nullptr, 0, sizeof(VnPreviewProjectDescV1),
                              nullptr, false, outHandle);
}

VnPreviewPrepareStatus VnPreview_PrepareProjectV2(
    const VnPreviewProjectDescV2* desc, VnPreviewProjectHandle* outHandle) {
    if (outHandle != nullptr) *outHandle = 0;
    if (desc == nullptr || desc->base.structSize != sizeof(VnPreviewProjectDescV2))
        return VN_PREVIEW_PREPARE_INVALID;
    if (desc->reserved0 != 0 || desc->busVolumes == nullptr)
        return VN_PREVIEW_PREPARE_INVALID;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (engine == nullptr) return VN_PREVIEW_PREPARE_UNAVAILABLE;
    try {
        if (!ValidateVolumePublication(*desc, *engine)) return VN_PREVIEW_PREPARE_INVALID;
    } catch (...) {
        return VN_PREVIEW_PREPARE_INVALID;
    }
    return PrepareProjectImpl(&desc->base, desc->busVolumes, desc->busVolumeCount,
                               sizeof(VnPreviewProjectDescV2), nullptr, false, outHandle);
}

VnPreviewPrepareStatus VnPreview_PrepareProjectV3(
    const VnPreviewProjectDescV3* desc, VnPreviewProjectHandle* outHandle) {
    if (outHandle != nullptr) *outHandle = 0;
    if (desc == nullptr || desc->base.base.structSize != sizeof(VnPreviewProjectDescV3) ||
        desc->base.reserved0 != 0 || desc->reserved1 != 0 ||
        desc->base.busVolumes == nullptr ||
        desc->busSendLevelCount != desc->base.base.sendCount ||
        (desc->busSendLevelCount != 0 && desc->busSendLevelsDb == nullptr))
        return VN_PREVIEW_PREPARE_INVALID;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (engine == nullptr) return VN_PREVIEW_PREPARE_UNAVAILABLE;
    try {
        if (!ValidateVolumePublication(desc->base, *engine,
                desc->busSendLevelsDb, true))
            return VN_PREVIEW_PREPARE_INVALID;
    } catch (...) {
        return VN_PREVIEW_PREPARE_INVALID;
    }
    return PrepareProjectImpl(&desc->base.base, desc->base.busVolumes,
        desc->base.busVolumeCount, sizeof(VnPreviewProjectDescV3),
        desc->busSendLevelsDb, true, outHandle);
}

static VnPreviewPrepareStatus PrepareWithEffects(
    const VnPreviewProjectDescV4* desc, VnPreviewProjectHandle* outHandle,
    const VnPreviewProjectDescV5* limits) {
    const auto size = limits ? sizeof(VnPreviewProjectDescV5) : sizeof(VnPreviewProjectDescV4);
    if (outHandle) *outHandle = 0;
    if (!desc || desc->base.base.base.structSize != size ||
        desc->base.base.reserved0 != 0 || desc->base.reserved1 != 0 || desc->forceWorldReplacement > 1 ||
        !desc->base.base.busVolumes || !desc->busFaderAfterSlots ||
        desc->busFaderCount != desc->base.base.base.busCount ||
        desc->base.busSendLevelCount != desc->base.base.base.sendCount ||
        (desc->base.busSendLevelCount != 0 && !desc->base.busSendLevelsDb) ||
        desc->busEffectCount > UINT32_C(32768) || desc->busEffectParameterCount > UINT32_C(2097152) ||
        (desc->busEffectCount != 0 && !desc->busEffects) ||
        (desc->busEffectParameterCount != 0 && !desc->busEffectParameters))
        return VN_PREVIEW_PREPARE_INVALID;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (!engine) return VN_PREVIEW_PREPARE_UNAVAILABLE;
    try {
        if (!ValidateVolumePublication(desc->base.base, *engine,
                desc->base.busSendLevelsDb, true, desc)) return VN_PREVIEW_PREPARE_INVALID;
    } catch (...) {
        return VN_PREVIEW_PREPARE_INVALID;
    }
    return PrepareProjectImpl(&desc->base.base.base, desc->base.base.busVolumes,
        desc->base.base.busVolumeCount, static_cast<std::uint32_t>(size),
        desc->base.busSendLevelsDb, true, outHandle, desc, limits);
}

VnPreviewPrepareStatus VnPreview_PrepareProjectV4(
    const VnPreviewProjectDescV4* desc, VnPreviewProjectHandle* outHandle) {
    return PrepareWithEffects(desc, outHandle, nullptr);
}

VnPreviewPrepareStatus VnPreview_PrepareProjectV5(
    const VnPreviewProjectDescV5* desc, VnPreviewProjectHandle* outHandle) {
    if (outHandle) *outHandle = 0;
    if (!desc || desc->base.base.base.base.structSize != sizeof(VnPreviewProjectDescV5) ||
        desc->reserved0 || !desc->voiceLimits || desc->voiceLimitBytes > SIZE_MAX ||
        desc->voiceLimitVintage != HK_PACK_VOICE_LIMITS_VINTAGE) return VN_PREVIEW_PREPARE_INVALID;
    return PrepareWithEffects(&desc->base, outHandle, desc);
}

VnPreviewCommitStatus VnPreview_CommitProject(VnPreviewProjectHandle handle,
                                            uint64_t* outGeneration) {
    if (outGeneration) *outGeneration = 0;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (!engine) return VN_PREVIEW_COMMIT_UNAVAILABLE;
    const auto found = prepared.find(handle);
    if (found == prepared.end() || !outGeneration) return VN_PREVIEW_COMMIT_INVALID;
    auto& project = *found->second;
    harken::PackTable::RetiredReplace media;
    const auto bound = project.music.Bind(*engine, media);
    if (bound != VN_PREVIEW_COMMIT_OK) return bound;
    const auto result = harken::CommitPreparedProjectGenerationV1(*engine, project.transaction);
    project.music.Finish(*engine, media, result.status == harken::ProjectGenerationCommitStatusV1::Ok);
    if (result.status == harken::ProjectGenerationCommitStatusV1::Ok) {
        engine->voices.Limits().Publish(std::move(project.limits));
        *outGeneration = result.installedWorldGeneration;
        prepared.erase(found);
    }
    return CommitStatus(result.status);
}

void VnPreview_CancelProject(VnPreviewProjectHandle handle) {
    harken::detail::TimelineControlScope control;
    prepared.erase(handle);
}

uint32_t VnPreview_DrainProjectAcks(void) {
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    return engine ? harken::DrainProjectGenerationInstallAcksV1(*engine) : 0;
}

uint32_t VnPreview_ProjectIsOpen(uint64_t generation) {
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    return engine && generation != 0 && harken::CurrentWorldBusAdmissionIsOpenV1(*engine, generation);
}

uint32_t VnPreview_QueryOwnerRevision(uint64_t ownerId, uint64_t* outRevision) {
    if (outRevision) *outRevision = 0;
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    return engine && outRevision && harken::QueryLiveTopologyOwnerRevisionV1(*engine, ownerId, outRevision);
}

uint32_t VnPreview_HasPlayableConsumers(void) {
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    return engine && harken::HasCurrentWorldPlayableConsumers(*engine);
}

uint32_t VnPreview_HasEffectChainConsumers(void) {
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    return engine && harken::HasEffectChainPublicationConsumers(*engine);
}

uint64_t VnPreview_QueryVoiceWorldGeneration(uint64_t voiceInstance) {
    harken::detail::TimelineControlScope control;
    const auto* engine = ActiveEngine();
    const auto slot = static_cast<std::uint32_t>(voiceInstance);
    if (!engine || slot >= engine->playbackPaths.ConstructedCount() || !engine->voices.IsAlive(voiceInstance)) return 0;
    const auto& stored = engine->playbackPaths[slot];
    if (stored.voiceInstance != voiceInstance) return 0;
    const auto rows = stored.Rows();
    for (std::size_t i = rows.size(); i != 0; --i) {
        const auto& row = rows[i - 1];
        if (row.stableId != stored.soundId || row.occurrenceOrdinal != UINT32_MAX) continue;
        if (row.source.ownerStableId == 0 && row.source.leaseIdentity == 0) return row.source.worldGeneration;
        if (harken::PreviewMusicProject::Active(*engine) &&
            row.source.sourceBodyVintage == harken::kCurrentWorldBodyVintageV22)
            return harken::PreviewMusicProject::WorldGeneration(*engine, row.source.worldGeneration);
        return 0;
    }
    return 0;
}

uint32_t VnPreview_HasWorldGeneration(uint64_t generation) {
    harken::detail::TimelineControlScope control;
    const auto* engine = ActiveEngine();
    if (!engine || generation == 0) return 0;
    if (engine->variables.CurrentWorldGeneration() == generation) return 1;
    for (const auto& row : engine->playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free || !row.InvocationValid()) continue;
        const auto& invocation = row.Invocation();
        if (invocation.packLease.leaseToken == 0) {
            if (invocation.worldGeneration == generation) return 1;
        } else if (harken::PreviewMusicProject::Active(*engine) &&
                   harken::PreviewMusicProject::WorldGeneration(*engine, invocation.worldGeneration) == generation) {
            return 1;
        }
    }
    for (std::uint32_t slot = 0; slot < engine->actionDeferredRecords.Capacity(); ++slot) {
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        if (engine->actionDeferredRecords.CapturePublicationAt(slot, &token, &record, &state) &&
            ((record.owner.kind == harken::ActionFiringOwnerKind::DirectWorld &&
              record.owner.worldGeneration == generation) ||
             (harken::PreviewMusicProject::Active(*engine) &&
              record.owner.kind == harken::ActionFiringOwnerKind::Pack &&
              harken::PreviewMusicProject::WorldGeneration(*engine, record.owner.pack.compositeGeneration) == generation))) return 1;
    }
    for (const auto& path : engine->playbackPaths) {
        if (path.pathRowCount != 0 &&
            VnPreview_QueryVoiceWorldGeneration(path.voiceInstance) == generation) return 1;
    }
    return 0;
}

uint32_t VnPreview_HasAction(VnObjectId actionId) {
    harken::detail::TimelineControlScope control;
    PrunePreparedProjects();
    return enabled && harken::detail::DirectWorldHasActionProgram(actionId);
}

void VnPreview_PumpNullMixer(uint32_t blockCount) {
    harken::detail::TimelineControlScope control;
    if (auto* engine = ActiveEngine()) harken::PumpNullMixerForProjectGenerationV1(*engine, blockCount);
}

VnResult VnPreview_EnableChannelPeakMetering(void) {
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (!engine) return VN_NOT_INITIALIZED;
    try {
        engine->mixer.EnableChannelPeakMetering();
        return VN_OK;
    } catch (const std::bad_alloc&) {
        return VN_DEVICE_ERROR;
    }
}

VnResult VnPreview_TakeChannelPeaks(VnPreviewChannelPeaksV1* outPeaks) {
    if (!outPeaks || outPeaks->structSize != sizeof(*outPeaks)) return VN_INVALID_ARG;
    *outPeaks = {};
    outPeaks->structSize = sizeof(*outPeaks);
    harken::detail::TimelineControlScope control;
    auto* engine = ActiveEngine();
    if (!engine) return VN_NOT_INITIALIZED;
    harken::ChannelPeakBatch batch;
    if (!engine->mixer.TakeChannelPeaks(batch)) return VN_NOT_INITIALIZED;
    outPeaks->mixChannelCount = batch.mixChannelCount;
    outPeaks->busCount = batch.busCount;
    outPeaks->consumeSerial = batch.consumeSerial;
    std::copy(batch.busIds.begin(), batch.busIds.end(), outPeaks->busIds);
    std::copy(batch.channelPeaks.begin(), batch.channelPeaks.end(), outPeaks->channelPeaks);
    return VN_OK;
}

VnResult VnPreview_RegisterPcm(VnSoundId id, const VnPCMDesc* desc,
    uint64_t loopStartFrame, uint64_t loopEndFrame, uint64_t* revision) {
    if (revision) *revision = 0;
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    if (!desc || !revision) return VN_INVALID_ARG;
    return harken::RegisterPcmWithLoopRegionV1(id, *desc, {loopStartFrame, loopEndFrame}, revision);
}

VnResult VnPreview_RegisterResidentVorbis(VnSoundId id, const VnPackByteSpan* media,
    uint64_t* revision) {
    if (revision) *revision = 0;
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    if (!ValidMediaSpan(media) || !revision) return VN_INVALID_ARG;
    return harken::RegisterResidentVorbis(id, *media, *revision);
}

VnResult VnPreview_ValidateResidentVorbis(const VnPackByteSpan* media) {
    if (!enabled) return VN_CAPABILITY_UNAVAILABLE;
    if (!ValidMediaSpan(media)) return VN_INVALID_ARG;
    constexpr std::size_t budget = harken::EngineConfig::kDefaultPackDecodeStagingBytes;
    try {
        harken::VorbisMedia parsed;
        if (!harken::ParseResidentVorbis(media->bytes, static_cast<std::size_t>(media->byteCount),
                                        parsed, budget)) return VN_BAD_PACK;
        const auto indexBytes = parsed.seek.capacity() * sizeof(harken::VorbisSeekPoint) +
            parsed.segmentChecksums.capacity() * sizeof(std::uint64_t);
        if (indexBytes > budget) return VN_PACK_RESIDENT_CAPACITY;
        const auto result = harken::InspectResidentVorbis(parsed, budget - indexBytes);
        if (result == harken::VorbisPrepareResult::OutOfMemory) return VN_PACK_RESIDENT_CAPACITY;
        return result == harken::VorbisPrepareResult::Ok ? VN_OK : VN_BAD_PACK;
    } catch (const std::bad_alloc&) {
        return VN_PACK_RESIDENT_CAPACITY;
    }
}

VnResult VnPreview_PlayVoiceRaw(const VnPlayDesc* desc, VnVoiceHandle* outHandle) {
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    return harken::detail::PlayVoiceRaw(desc, outHandle);
}

VnResult VnPreview_RefreshVoiceBindings(uint64_t voiceInstance) {
    return enabled ? harken::RefreshPreviewVoiceBindings(voiceInstance) : VN_NOT_INITIALIZED;
}

VnResult VnPreview_SetVoiceProperty(uint64_t voiceInstance,
    uint32_t property, float value, VnBusId sendBusId) {
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    if (property > UINT8_MAX) return VN_INVALID_ARG;
    return harken::SetPreviewVoiceProperty(voiceInstance,
        static_cast<harken::playableproperties::PlayablePropertyIdV1>(property), value, sendBusId);
}

VnResult VnPreview_SetVoiceEffect(uint64_t voiceInstance, VnObjectId effectId,
    uint32_t effectType, const float* parameters, uint32_t parameterCount,
    uint32_t bypass) {
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    return harken::SetPreviewVoiceEffect(voiceInstance, effectId, effectType,
        parameters, parameterCount, bypass);
}

VnResult VnPreview_SetBusEffect(uint64_t ownerId, VnBusId busId, VnObjectId effectId,
    uint32_t effectType, const float* parameters, uint32_t parameterCount,
    uint32_t bypass) {
    harken::detail::TimelineControlScope control;
    if (!ActiveEngine()) return VN_NOT_INITIALIZED;
    return harken::SetPreviewBusEffect(ownerId, busId, effectId, effectType,
        parameters, parameterCount, bypass);
}

}
