#include "VoicePublication.h"
#include "../container/MusicRuntime.h"
#include "../container/MusicPlanService.h"
#include "harken/media/DeferredStreamBatch.h"
#include "harken/media/MusicMedia.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionStop.h"
#include "../container/ContainerSelection.h"
#include "../container/QueueContinuation.h"
#include "../container/VariableSelection.h"
#include "../control/Audibility.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "../topology/TopologyPublication.h"
#include "FrontierOwnership.h"
#include "InitialFrontier.h"
#include "PlaybackCancellation.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "StartPublication.h"
#include "StreamPreparation.h"
#include "VoiceInstall.h"
#include "VoiceInstallPlan.h"

#include "harken/core/AllocGuard.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <tuple>
#include <utility>
#include <vector>

namespace harken_api {

void SetQueueProgramMemberFacts(harken::EnginePlayableMemberRecord& member,
    const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept {
    assert(member.programOwners != 0);
    member.leaf = leaf;
    member.arm = installed.armToken;
    member.render = installed.renderHandle;
    member.release = installed.releaseObserver;
    member.startFrame = startFrame;
    member.postSourceTailFrames = installed.postSourceTailFrames;
    member.occurrence = occurrence;
    member.nativeCompletion = installed.completionPredicate;
    member.monitorSelection = installed.monitorSelection;
}

void CaptureQueueProgramMember(harken::Engine& engine, harken::EnginePlayableMemberRecord& member,
    harken::CapturedTimelineVoiceInstall voice, const harken::PlayableRefV1& leaf,
    const TimelineVoiceInstallResult& installed, std::uint64_t startFrame,
    harken::OccurrenceToken occurrence) noexcept {
    assert(!member.primaryOwned);
    member.voice = std::move(voice);
    SetQueueProgramMemberFacts(member, leaf, installed, startFrame, occurrence);
    if (const auto* source = engine.sourceTerminals.Resolve(installed.sourceTerminal))
        engine.SetPlayableMemberCompletion(member, {source->leaf, source->acceptedEpoch, installed.sourceTerminal});
}

harken::EnginePlayableMemberRecord* RetainQueueProgramMemberAt(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank,
    std::uint32_t index, harken::EnginePlayableServiceRow& row,
    std::size_t physicalSlot) noexcept {
    const auto base = engine.playableStorage.MemberBase(row.partition.slot);
    if (physicalSlot < base || physicalSlot - base >= row.members.size()) return nullptr;
    const auto offset = static_cast<std::uint32_t>(physicalSlot - base);
    auto* member = engine.FindPlayableMember(row, offset);
    return member != nullptr && member->physicalSlot == physicalSlot &&
        engine.RetainQueueProgramMember(bank, index, row.members[offset]) ? member : nullptr;
}

VnResult ValidateTimelineVoiceInstallInputShape(
    const harken::TimelineVoiceInstallInput& input) noexcept {
    if (input.facts == nullptr) return VN_INVALID_ARG;
    if (input.sends.size() > UINT32_MAX ||
        input.bindings.size() > UINT32_MAX ||
        ((input.pathRows.size() > harken::kPlaybackPathRowCapacity || input.facts->musicPathRows != 0) &&
         input.pathRows.size() != input.facts->musicPathRows) ||
        input.effects.size() > harken::kTimelineMaxVoiceEffects) return VN_INVALID_CONFIG;
    for (const auto& binding : input.bindings) {
        if (binding.targetId >= harken::kBuiltinTargetCount || binding.curve.pointCount == 0)
            return VN_INVALID_ARG;
    }
    return VN_OK;
}

VnResult ValidateLegacyTimelineVoiceInstallCounts(
    const harken::TimelineVoiceInstallDesc& source) noexcept {
    if (source.bindingCount > source.bindings.size() ||
        source.playbackPath.rowCount > harken::kPlaybackPathRowCapacity ||
        source.sendCount > source.sends.size() ||
        source.effectCount > harken::kTimelineMaxVoiceEffects) return VN_INVALID_CONFIG;
    return VN_OK;
}

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallInput& input,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking) noexcept {
    if (ValidateTimelineVoiceInstallInputShape(input) != VN_OK)
        return harken::PlayableStartStatus::InvalidInput;
    const auto populate = [&](auto& facts, auto bindings, auto path, auto sends, auto effects) noexcept {
        facts = *input.facts;
        std::copy(input.bindings.begin(), input.bindings.end(), bindings.begin());
        std::copy(input.pathRows.begin(), input.pathRows.end(), path.begin());
        std::copy(input.sends.begin(), input.sends.end(), sends.begin());
        std::copy(input.effects.begin(), input.effects.end(), effects.begin());
        return harken::PlayableStartStatus::Accepted;
    };
    if (preparedBacking) return harken::CapturedTimelineVoiceInstallBuilder::Fill(
        static_cast<std::uint32_t>(input.bindings.size()),
        static_cast<std::uint32_t>(input.pathRows.size()),
        static_cast<std::uint32_t>(input.sends.size()),
        static_cast<std::uint32_t>(input.effects.size()),
        populate, out);
    return harken::CapturedTimelineVoiceInstallBuilder::Build(
        static_cast<std::uint32_t>(input.bindings.size()),
        static_cast<std::uint32_t>(input.pathRows.size()),
        static_cast<std::uint32_t>(input.sends.size()),
        static_cast<std::uint32_t>(input.effects.size()), populate, out);
}

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallDesc& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking) noexcept {
    const LegacyTimelineVoiceInstallProjection projection{source};
    return projection.Status() == VN_OK
        ? CaptureTimelineVoiceInstall(projection.Input(), out, preparedBacking)
        : harken::PlayableStartStatus::InvalidInput;
}

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking) noexcept {
    if (out == nullptr || !source.Valid() || harken::memguard::IsAudioTagged())
        return harken::PlayableStartStatus::InvalidInput;
    if (preparedBacking) return CaptureTimelineVoiceInstall(source.Input(), out, true);
    *out = source.Share();
    return harken::PlayableStartStatus::Accepted;
}

// Transitional value projection for readers that still own a legacy descriptor.
harken::TimelineVoiceInstallDesc ProjectLegacyTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& captured) {
    if (!captured.Valid()) return {};
    const auto input = captured.Input();
    if (input.pathRows.size() > harken::kPlaybackPathRowCapacity) return {};
    assert(ValidateTimelineVoiceInstallInputShape(input) == VN_OK);
    auto result = CopyTimelineVoiceInstallFacts<harken::TimelineVoiceInstallDesc>(*input.facts);
    result.bindingCount = static_cast<std::uint32_t>(input.bindings.size());
    result.playbackPath.rowCount = static_cast<std::uint32_t>(input.pathRows.size());
    result.sendCount = static_cast<std::uint32_t>(input.sends.size());
    result.effectCount = static_cast<std::uint32_t>(input.effects.size());
    result.SetBindings({input.bindings.begin(), input.bindings.end()});
    std::copy(input.pathRows.begin(), input.pathRows.end(), result.playbackPath.rows);
    result.SetSends({input.sends.begin(), input.sends.end()});
    std::copy(input.effects.begin(), input.effects.end(), result.effects);
    return result;
}

std::uint32_t SpatialStartCommandDemand(bool spatialized, bool hasProfile) noexcept {
    // The initial mask also includes shelf frequency. Its value shares the
    // shelf-gain tuple command, so seven targets require six physical commands.
    return !spatialized ? 0u : hasProfile ? harken::kSpatialDrivenTargetsPerVoice : 1u;
}

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallInput& input, std::uint32_t* out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    const auto status = ValidateTimelineVoiceInstallInputShape(input);
    if (status != VN_OK) return status;
    *out = 3u + static_cast<std::uint32_t>(std::min<std::size_t>(input.bindings.size(), harken::kBuiltinTargetCount)) +
        static_cast<std::uint32_t>(input.effects.size()) +
        SpatialStartCommandDemand(input.facts->spatialized, input.facts->attenuationResolved);
    for (const auto& effect : input.effects) *out += (effect.flags & 1u) != 0;
    return VN_OK;
}

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallDesc& install, std::uint32_t* out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    const auto status = ValidateLegacyTimelineVoiceInstallCounts(install);
    if (status != VN_OK) return status;
    *out = 3u + install.effectCount + std::min(install.bindingCount, harken::kBuiltinTargetCount) +
        SpatialStartCommandDemand(install.spatialized, install.attenuationResolved);
    for (std::uint32_t index = 0; index < install.effectCount; ++index)
        *out += (install.effects[index].flags & 1u) != 0;
    return VN_OK;
}

bool InitialSourceInputEligible(const harken::TimelineVoiceInstallInput& input) noexcept {
    return input.facts != nullptr && !input.facts->streamed && !input.facts->spatialized &&
        input.bindings.empty() &&
        input.sends.empty() && input.effects.empty();
}

harken::KnownCompletionFactsV1 CompletionFactsForVoice(
    const harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    const harken::PCMView& media) noexcept {
    harken::KnownCompletionFactsV1 facts{};
    if (input.facts == nullptr) return facts;
    const auto& source = *input.facts;
    const auto& adopted = source.capturedMedia.Valid() ? source.capturedMedia : media;
    facts.residentExactMedia = !source.streamed && adopted.Valid();
    facts.pcmFrameCount = source.streamed ? source.streamFrameCount : adopted.frames;
    facts.sourceStartFrame = source.sourceStartFrame;
    facts.sourcePhase = source.sourcePhase;
    facts.loopStartFrame = source.streamed ? source.streamLoopStartFrame : adopted.loop.startFrame;
    facts.loopEndFrame = source.streamed ? source.streamLoopEndFrame : adopted.LoopEndFrame();
    facts.loopCount = source.loopCount;
    facts.sourceRate = source.streamed ? source.streamSampleRate : adopted.sampleRate;
    facts.mixRate = engine.config.mixRate.SampleRate();
    facts.pitchRatio = source.pitchRatio;
    facts.pitchFixed = std::none_of(input.bindings.begin(), input.bindings.end(),
        [](const auto& binding) { return binding.targetId == harken::kTargetVoicePitch; });
    facts.authoredDurationFrames = source.authoredDurationFrames;
    if (source.sourceOutputOffsetFrames != 0 && facts.residentExactMedia && facts.pitchFixed) {
        const double ratio = static_cast<double>(facts.pitchRatio) *
            (static_cast<double>(facts.sourceRate) / facts.mixRate);
        harken::SourcePhaseStep step{};
        harken::ExactSourcePhase phase{};
        std::uint64_t consumed = 0;
        if (!harken::DecodeSourcePhaseStep(ratio, &step) ||
            !harken::TryJumpSourcePhase(step, facts.sourcePhase, source.sourceOutputOffsetFrames, &consumed, &phase)) {
            facts.pitchFixed = false;
        } else {
            harken::MapLoopedSourceFrame(facts.sourceStartFrame, facts.loopCount, consumed,
                facts.pcmFrameCount, facts.loopStartFrame, facts.loopEndFrame,
                &facts.sourceStartFrame, &facts.loopCount);
            facts.sourcePhase = phase;
            facts.resolvedSourceRatio = ratio;
        }
    }
    return facts;
}

bool ResolveLeafCompletionFacts(const harken::Engine& engine,
    const harken::CapturedTimelineVoiceInstall& voice, VnObjectId leaf,
    const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept {
    const auto input = voice.Input();
    if (input.facts == nullptr) return false;
    harken::PCMView media{};
    if (!input.facts->streamed && !input.facts->capturedMedia.Valid()) {
        if (lease != nullptr) {
            if (engine.packs.LookupExactClosure(lease->resourceClosureToken,
                    leaf, engine.registry, &media) != VN_OK) return false;
        } else media = engine.registry.Lookup(leaf);
        if (!media.Valid()) return false;
    }
    facts = CompletionFactsForVoice(engine, input, media);
    return true;
}

bool ResolveQueueCompletionFacts(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& member, const harken::PackPartitionLease* lease,
    harken::KnownCompletionFactsV1& facts) noexcept {
    return ResolveLeafCompletionFacts(engine, member.voice, member.leaf.stableId, lease, facts);
}

void ReleaseTimelineVoiceBindings(harken::Engine& engine, VnVoiceHandle render,
                                  bool snapshotOnly) {
    engine.params.RetireVoiceTargets(render);
    engine.propertyPublisher.ShrinkWorstCase(
        engine.params.PurgeVoiceInstances(render, snapshotOnly));
    if (!snapshotOnly) {
        engine.effectParamTargets.ClearObject(harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), static_cast<std::uint32_t>(render >> 32));
    }
}

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept {
    std::uint32_t commandCount = 0;
    const auto shape = TimelineVoiceStartCommandBudget(input, &commandCount);
    if (shape != VN_OK) return shape;
    const auto& install = *input.facts;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.timelinePhysicalAdmissionFault !=
        harken::TimelinePhysicalAdmissionFault::None) {
        return VN_NO_VOICE;
    }
#endif
    bool sourceValid = false;
    if (install.streamed) {
        harken::StreamManager::StreamFacts facts{};
        sourceValid = engine.streams.WorkerState() ==
                          harken::StreamWorkerState::Ready &&
                      engine.streams.FactsForFileIndex(
                          install.streamFileIndex, &facts) &&
                      facts.contentRevision == install.streamContentRevision &&
                      facts.sourceGeneration == install.streamSourceGeneration &&
                      facts.sampleRate == install.streamSampleRate &&
                      facts.channelCount == install.streamChannelCount &&
                      facts.frameCount == install.streamFrameCount &&
                      install.sourceStartFrame <= facts.frameCount;
    } else {
        sourceValid = install.capturedMedia.Valid() ||
                      engine.registry.Lookup(install.soundId).Valid();
    }
    if (!sourceValid || !engine.buses.FindRef(install.outputBusId).Valid()) {
        return VN_UNKNOWN_ID;
    }
    if (!std::isfinite(install.spatializationMix) ||
        install.spatializationMix < 0.0f || install.spatializationMix > 1.0f) {
        return VN_INVALID_ARG;
    }
    if (commandCount > engine.playLedBatchScratch.size() ||
        !AtomicBatchFitsCapacities(engine, commandCount)) {
        return VN_INVALID_CONFIG;
    }
    if (!(InitialSourceInputEligible(input) && engine.commands.HasInitialSourceRoom()) &&
        !AdmitCommandBatch(engine, commandCount)) {
        return VN_BACKPRESSURE;
    }
    if (!engine.ledger.HasFreeEntry() || !engine.voices.HasFreeSlot() ||
        !engine.timelineArms.CanAcquire()) {
        return VN_NO_VOICE;
    }
    auto* musicInstall = harken::music::MusicInstallScope::Current();
    if (install.streamed && !engine.config.dynamicVoiceScheduling &&
        !(musicInstall && musicInstall->Reservation()) &&
        !harken::DeferredStreamBatch::Current(engine.streams) &&
        engine.streams.FreeSlotCount() <= engine.pendingStreamReservations) {
        return VN_NO_STREAM;
    }
    if (install.attenuationResolved &&
        !engine.spatial.HasProfile(install.attenuationId)) {
        return VN_UNKNOWN_ID;
    }
    for (const auto& send : input.sends) {
        if (!engine.buses.FindRef(send.targetBusId).Valid()) {
            return VN_UNKNOWN_ID;
        }
    }
    for (std::size_t effect = 0; effect < input.effects.size(); ++effect) {
        const harken::TimelineVoiceEffectInstall& source =
            input.effects[effect];
        if (source.descriptorSize < sizeof(VnEffectDesc) ||
            source.descriptorSize >
                harken::kTimelineMaxEffectDescriptorBytes ||
            source.slot >= engine.config.fxSlotsPerVoice || (source.flags & ~1u) != 0) {
            return VN_INVALID_ARG;
        }
        const VnEffectDesc* descriptor =
            reinterpret_cast<const VnEffectDesc*>(source.descriptor);
        if (harken::ValidateEffectDesc(
                source.type, descriptor,
                engine.config.mixRate.SampleRate()) != VN_OK) {
            return VN_INVALID_ARG;
        }
        std::uint32_t sameTypeDemand = 1;
        for (std::uint32_t prior = 0; prior < effect; ++prior) {
            if (input.effects[prior].type == source.type) {
                ++sameTypeDemand;
            }
        }
        if (!engine.effectBank.CanAdmit(source.type, sameTypeDemand)) {
            return VN_BACKPRESSURE;
        }
    }
    return VN_OK;
}

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept {
    const LegacyTimelineVoiceInstallProjection projection{install};
    if (projection.Status() != VN_OK) return projection.Status();
    return PreflightTimelineVoiceStart(engine, projection.Input());
}

std::uint32_t CountVariableControlContinuousChildren(const harken::ContainerProgramViewV3& program) noexcept {
    std::uint32_t count = 0;
    for (std::uint32_t index = 0; index < program.continuousRowCount; ++index) {
        bool first = true;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (program.continuousRows[prior].childStableOrdinal ==
                program.continuousRows[index].childStableOrdinal) { first = false; break; }
        if (first) ++count;
    }
    return count;
}

bool AddVariableControlChildWeight(harken::EnginePlayableServiceRow& row,
    std::uint32_t ordinal, float gain, const harken::ContainerProgramViewV3& program,
    std::uint64_t onset, harken::BankVersionToken bank) noexcept {
    const auto duration = std::max(2u, program.envelopeFrames);
    if (!row.HasFeatureArrays() || row.variableControlChildWeightCount >= row.VariablePayload().variableControlMemberWeights.Children().size() ||
        duration > UINT64_MAX - onset) return false;
    auto& weight = row.VariablePayload().variableControlMemberWeights.Children()[row.variableControlChildWeightCount++];
    weight.ordinal = ordinal;
    weight.current.startFrame = onset;
    weight.current.endFrame = onset + duration;
    weight.current.startWeight = program.envelopeFrames == 0 ? gain : 0.0f;
    weight.current.endWeight = gain;
    weight.current.segmentGeneration = 1;
    weight.current.decision = row.variableControlContinuousDecision;
    weight.current.bank = bank;
    return true;
}

bool CaptureVariableControlChildWeight(
    const harken::EnginePlayableServiceRow& row, std::uint32_t ordinal,
    harken::WeightSegmentV1* weight) noexcept {
    if (!row.variableControlInstance.Valid()) return false;
    const bool pending = row.variableControlRetargetDecisionCommitted &&
        !row.variableControlRetargetMembershipFinalized &&
        !row.variableControlRetargetApplied && !row.variableControlRetargetSuperseded;
    for (std::uint32_t index = 0; index < row.variableControlChildWeightCount; ++index) {
        const auto& child = row.VariablePayload().variableControlMemberWeights.Children()[index];
        if (child.ordinal != ordinal) continue;
        *weight = pending ? child.pending : child.current;
        return true;
    }
    return false;
}

const harken::EngineScheduleAggregateChild* FindVariableScheduleBranch(
    const harken::EnginePlayableServiceRow& parent, const harken::EnginePlayableServiceRow& branch,
    const harken::EngineActionPlayScratch* privateOwner) noexcept {
    const auto identity = PlayableServiceReference(branch);
    if (!parent.variableControlInstance.Valid() ||
        !harken::Engine::SameSelectionServiceReference(branch.parentService, PlayableServiceReference(parent))) return nullptr;
    if (parent.scheduleVariableChildren != nullptr)
        for (const auto& child : *parent.scheduleVariableChildren)
            if (harken::Engine::SameSelectionServiceReference(child.service, identity)) return &child;
    if (privateOwner != nullptr && privateOwner->continuationScheduleChild != nullptr &&
        harken::Engine::SameSelectionServiceReference(privateOwner->continuationService, PlayableServiceReference(parent)) &&
        harken::Engine::SameSelectionServiceReference(privateOwner->continuationScheduleChild->service, identity))
        return privateOwner->continuationScheduleChild.get();
    return nullptr;
}

bool CaptureVariableBranchWeight(const harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& branch, harken::WeightSegmentV1* weight,
    const harken::EngineActionPlayScratch* privateOwner) noexcept {
    const auto* selected = FindVariableScheduleBranch(parent, branch, privateOwner);
    return (selected == nullptr || selected->variableControlSide == harken::VariableControlSide::Continuous) &&
        CaptureVariableControlChildWeight(parent, branch.parentChildOrdinal, weight);
}

bool PrepareVariableAncestorWeights(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, VnVoiceHandle render,
    const harken::EngineActionPlayScratch* privateOwner) noexcept {
    std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> bindings{};
    std::uint32_t count = 0;
    for (auto* branch = &service; branch->parentService.Valid();) {
        auto* ancestor = engine.ResolvePlayableService(branch->parentService);
        if (ancestor == nullptr) return false;
        harken::WeightSegmentV1 weight{};
        if (CaptureVariableBranchWeight(*ancestor, *branch, &weight, privateOwner)) {
            if (count >= bindings.size()) return false;
            bindings[count++] = {{ancestor->ownerInstance, ancestor->ownerEpoch, 1}, weight};
        }
        branch = ancestor;
    }
    return count == 0 || engine.voices.PrepareVariableWeightControls(render, bindings.data(), count);
}

void TrackStreamResync(harken::Engine& engine, VnVoiceHandle handle,
    const harken::TimelineVoiceInstallFacts& install, std::uint32_t sampleRate,
    std::uint32_t prebufferFrames) noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    if (index >= engine.streamResyncs.size()) return;
    auto& row = engine.streamResyncs[index];
    // A reused slot cannot still be rendering the previous voice.
    if (row.token != 0) (void)engine.streamSeekHandoffs.Abandon(row.token);
    if (row.ticket != 0) engine.streamSeekHandoffs.ReleaseTicket(row.ticket);
    row = {};
    row.handle = handle;
    engine.streamResyncScanEnd = std::max(engine.streamResyncScanEnd, index + 1u);
    row.fileIndex = install.streamFileIndex;
    row.sampleRate = sampleRate;
    row.prebufferFrames = prebufferFrames;
    row.contentRevision = install.streamContentRevision;
    row.frameCount = install.streamFrameCount;
}

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup,
    std::uint16_t groupMemberIndex,
    const harken::WeightSegmentV1* variableWeight,
    harken::EnginePreparedTimelineVoiceStart* preparedOut,
    harken::EnginePreparedTimelineVoiceStart* committedOut,
    harken::EnginePlayableServiceRow* resourceService,
    const harken::EnginePlayableServiceRow* variableWeightService,
    bool pendingImmediateStart,
    bool retainOriginalSingleSource,
    bool retainOriginalQueueSource,
    bool deferInheritedStop,
    harken::VariableReadCutRef* initialVariableCut,
    harken::VariablePlaybackOrder initialVariableOrder,
    bool shareInitialVariableCut,
    std::uint64_t initialVariableAuthoredOffset,
    const harken::MonitorControlCause* selectionCause,
    TimelineVoiceInstallPublication publication,
    const harken::EnginePlayableServiceRow* directSoundPreparationOwner,
    const harken::EngineActionPlayScratch* privateScheduleOwner,
    harken::EngineScheduleCohortSource* fixedGroupSource,
    const harken::EngineActionPlayScratch* pendingNativeOwner) {
    TimelineVoiceInstallResult result;
    std::uint32_t commandCount = 0;
    const auto shape = TimelineVoiceStartCommandBudget(input, &commandCount);
    if (shape != VN_OK) {
        result.status = shape;
        return result;
    }
    auto install = *input.facts;
    auto resolvedInput = input;
    resolvedInput.facts = &install;
    const auto* clipScope = resourceService != nullptr ? resourceService :
        directSoundPreparationOwner != nullptr ? directSoundPreparationOwner : variableWeightService;
    if (clipScope != nullptr) {
        auto boundedDuration = install.authoredDurationFrames;
        const auto clipStatus = LimitInheritedNaturalClipDuration(engine, clipScope, parentInstance,
            startFrame, &boundedDuration, privateScheduleOwner);
        // Captured facts are immutable: callers must bound them before capture.
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended ||
            boundedDuration != install.authoredDurationFrames) {
            result.status = VN_INVALID_ARG;
            return result;
        }
    }
    if (preparedOut != nullptr && preparedOut->prepared) {
        return result;
    }
    if (install.authoredDurationFrames != UINT64_MAX &&
        install.authoredDurationFrames > UINT64_MAX - startFrame) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    const bool prepareOnly = preparedOut != nullptr;
    if (pendingNativeOwner != nullptr && (!prepareOnly || !pendingImmediateStart || !parentGroup.Valid() ||
        !retainOriginalSingleSource || retainOriginalQueueSource || fixedGroupSource != nullptr ||
        (InitialNativePlacementOwner(engine, *pendingNativeOwner) == nullptr &&
         ScheduleSourceNativeForestOwner(engine, *pendingNativeOwner) == nullptr) ||
        std::none_of(pendingNativeOwner->voiceStarts.begin(), pendingNativeOwner->voiceStarts.end(),
            [&](const auto& start) noexcept { return &start == preparedOut; }))) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    if (fixedGroupSource != nullptr && (!prepareOnly || !parentGroup.Valid() || pendingImmediateStart ||
        retainOriginalSingleSource || retainOriginalQueueSource || fixedGroupSource->source.Valid() ||
        fixedGroupSource->body.Valid() || fixedGroupSource->arm.Valid())) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    harken::VariableTimelineReadUseRef initialVariableUse{};
    const bool capturedVariables = initialVariableCut != nullptr && initialVariableCut->Valid();
    const bool pendingVariablePlacement = capturedVariables &&
        !engine.variables.ReadCutHasFixedPlacement(*initialVariableCut);
    // A pending pitch binding can change the cropped source geometry before Start.
    if (pendingImmediateStart && pendingVariablePlacement && install.sourceOutputOffsetFrames != 0 &&
        std::any_of(input.bindings.begin(), input.bindings.end(),
            [](const auto& binding) { return binding.targetId == harken::kTargetVoicePitch; })) {
        result.status = VN_CAPABILITY_UNAVAILABLE;
        return result;
    }
    const auto variableReader = capturedVariables
        ? engine.variables.ReadCutReader(*initialVariableCut) : harken::VariableReadCutReader{};
    const auto* initialReader = capturedVariables ? &variableReader : nullptr;
    if (capturedVariables && (!prepareOnly || (parentGroup.Valid() && !shareInitialVariableCut && fixedGroupSource == nullptr) ||
        ((retainOriginalSingleSource || retainOriginalQueueSource) && !pendingImmediateStart) ||
        initialVariableOrder.frame > startFrame || initialVariableOrder.sequence == 0)) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    if ((retainOriginalSingleSource || retainOriginalQueueSource) && !prepareOnly) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    if (publication == TimelineVoiceInstallPublication::OnInstallation &&
        (pendingImmediateStart || parentGroup.Valid() ||
         retainOriginalSingleSource || retainOriginalQueueSource)) {
        result.status = VN_INVALID_ARG;
        return result;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.timelinePhysicalAdmissionFault !=
        harken::TimelinePhysicalAdmissionFault::None) {
        result.status = VN_NO_VOICE;
        return result;
    }
#endif
    const harken::PCMView view = install.streamed
                                    ? harken::PCMView{}
                                    : (install.capturedMedia.Valid()
                                           ? install.capturedMedia
                                           : engine.registry.Lookup(
                                                 install.soundId));
    const harken::BusSlotRef bus = engine.buses.FindRef(install.outputBusId);
    harken::StreamManager::StreamFacts streamFacts{};
    if ((install.streamed &&
         (!engine.streams.FactsForFileIndex(install.streamFileIndex,
                                            &streamFacts) ||
          streamFacts.contentRevision != install.streamContentRevision ||
          streamFacts.sourceGeneration != install.streamSourceGeneration ||
          streamFacts.sampleRate != install.streamSampleRate ||
          streamFacts.channelCount != install.streamChannelCount ||
          streamFacts.frameCount != install.streamFrameCount ||
          install.sourceStartFrame > streamFacts.frameCount ||
          engine.streams.WorkerState() !=
              harken::StreamWorkerState::Ready)) ||
        (!install.streamed && !view.Valid()) || !bus.Valid()) {
        return result;
    }
    if (install.spatialized &&
        (install.streamed ? streamFacts.channelCount : view.channelCount) > 2) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    VnEmitterHandle emitter = 0;
    std::uint64_t trigger = 0;
    std::uint32_t step = UINT32_MAX;
    bool inQueue = retainOriginalQueueSource || progressOccurrence != nullptr;
    for (const auto& start : engine.playableServices) {
        if (parentInstance != 0 && start.ownerInstance == parentInstance) {
            inQueue |= start.queueMode;
            if (!start.InvocationValid()) break;
            const auto& invocation = start.Invocation();
            emitter = invocation.invocationEmitter;
            step = invocation.actionExecutionOrdinal;
            harken::ActionFiringSnapshot firing{};
            if (invocation.actionFiring && engine.actionFirings.Capture(invocation.actionFiring, &firing))
                trigger = firing.acceptedLogicSequence;
            break;
        }
    }
    const bool cropped = install.sourceOutputOffsetFrames != 0;
    double croppedStreamRatio = 0.0;
    std::uint64_t streamLoopStart = 0;
    std::uint64_t streamLoopEnd = streamFacts.frameCount;
    if (install.streamed && (streamFacts.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0 &&
        streamFacts.loopStartFrame < install.streamLoopEndFrame &&
        install.streamLoopEndFrame <= streamFacts.frameCount) {
        streamLoopStart = streamFacts.loopStartFrame;
        streamLoopEnd = install.streamLoopEndFrame;
    }
    if (install.streamed && cropped) {
        struct ScopedInput {
            harken::Engine* engine;
            VnEmitterHandle emitter;
        } scoped{&engine, emitter};
        harken::VariableReadCutReader scopedReader{};
        scopedReader.context = &scoped;
        scopedReader.read = [](void* context, harken::VariableReadCutRef, VnObjectId variable,
                               float* out) noexcept {
            const auto& scope = *static_cast<ScopedInput*>(context);
            return scope.engine->params.ScopedVariableValue(&scope.engine->emitters,
                scope.emitter, variable, out) ? harken::VariableReadCutValueStatus::Value
                                             : harken::VariableReadCutValueStatus::Missing;
        };
        float cents = 0.0f;
        bool changed = false;
        harken::SourcePhaseStep step{};
        harken::ExactSourcePhase phase{};
        std::uint64_t consumed = 0, sourceStart = 0;
        std::uint32_t loops = 0;
        if (!engine.params.TryResolveInitialPitch(install.pitchRatio, input.bindings,
                initialReader != nullptr ? *initialReader : scopedReader, &cents, &changed)) {
            result.status = VN_INVALID_ARG;
            return result;
        }
        croppedStreamRatio = (changed ? WireRatioFromCents(cents) : install.pitchRatio) *
            (static_cast<double>(streamFacts.sampleRate) / engine.config.mixRate.SampleRate());
        if (!harken::DecodeSourcePhaseStep(croppedStreamRatio, &step) ||
            !harken::TryJumpSourcePhase(step, install.sourcePhase,
                install.sourceOutputOffsetFrames, &consumed, &phase)) {
            result.status = VN_INVALID_ARG;
            return result;
        }
        harken::MapLoopedSourceFrame(install.sourceStartFrame, install.loopCount, consumed,
            streamFacts.frameCount, streamLoopStart, streamLoopEnd, &sourceStart, &loops);
        if (sourceStart == streamFacts.frameCount) {
            result.status = VN_OK;
            result.emptySource = true;
            return result;
        }
        install.sourceStartFrame = sourceStart;
        install.sourcePhase = phase;
        install.loopCount = loops;
        install.sourceOutputOffsetFrames = 0;
    }
    auto* musicInstall = prepareOnly ? harken::music::MusicInstallScope::Current() : nullptr;
    const auto* reservedMusic = musicInstall ? musicInstall->Reservation() : nullptr;
    auto* batch = install.streamed && prepareOnly && !reservedMusic
        ? harken::DeferredStreamBatch::Current(engine.streams) : nullptr;
    const bool managed = engine.voices.Managed();
    harken::VoiceRenderGrant provisional{0, managed};
    harken::VoicePlayFacts policy{};
    const bool ordinaryCandidate = engine.config.dynamicVoiceScheduling && !inQueue && !variableWeight &&
        !variableWeightService && install.authoredDurationFrames == UINT64_MAX;
    // A positioned start must render its authored first sample, including
    // a one-frame outro. Keep its initial reservation across the first update.
    const bool positioned = cropped || install.sourceStartFrame != 0;
    // Gain and pan reads keep their timeline ownership without reserving a
    // physical seat. A pending pitch read can still change the source clock.
    const bool pitchBound = ordinaryCandidate && std::any_of(input.bindings.begin(), input.bindings.end(),
        [](const auto& binding) { return binding.targetId == harken::kTargetVoicePitch; });
    const bool canSchedule = ordinaryCandidate && !positioned && !(capturedVariables && pitchBound);
    if (managed && install.streamed) {
        if (canSchedule || pitchBound)
            policy.dynamicFrameLimit = streamFacts.dynamicFrameLimit;
        policy.streamFileIndex = install.streamFileIndex;
        policy.sourceSampleRate = streamFacts.sampleRate;
        policy.basePitchRatio = install.pitchRatio;
        policy.resampleProfile = harken::SelectResampleProfile(streamFacts.sampleRate, engine.config.mixRate.SampleRate());
        policy.canWaitForStream = !install.timelineResync && !parentGroup.Valid() &&
            !musicInstall && install.authoredDurationFrames == UINT64_MAX && input.effects.empty();
    }
    if (managed) {
        policy.SetElapsedPolicy(engine.config, install.streamed,
            install.streamed ? streamFacts.frameCount : view.frames, musicInstall != nullptr,
            parentGroup.Valid() || install.timelineResync ||
                (install.streamed && install.authoredDurationFrames != UINT64_MAX),
            !input.effects.empty());
    }
    provisional.dynamicVoice = canSchedule && policy.AllowsElapsedPark();
    if (provisional.dynamicVoice) policy.view = view;
    const auto admit = [&](bool needsStream) noexcept -> VnResult {
        if (!engine.musicSession || engine.musicSession->trees.empty() ||
            (engine.config.automaticRenderVoices && !(install.streamed && engine.config.maxStreams))) return VN_OK;
        const auto slot = !install.streamed ? StreamSlotUse::None :
            needsStream ? StreamSlotUse::Acquire : StreamSlotUse::AlreadyHeld;
        return CheckPostponedMusicCapacity(engine, CompletionFactsForVoice(engine, resolvedInput, view),
            startFrame, slot, musicInstall);
    };
    if (provisional.dynamicVoice) {
        // This publication takes one logical slot only. Physical admission
        // uses the music commitments in force when a return is proposed.
        const auto reserved = OutstandingMusicClaims(engine).voices;
        if (reserved && engine.voices.AvailableSlotCount() <= reserved) {
            result.status = VN_NO_VOICE;
            return result;
        }
    } else if (!batch && !reservedMusic) {
        const auto admission = admit(install.streamed);
        if (admission != VN_OK) {
            result.status = admission;
            return result;
        }
    }
    if (install.streamed && engine.config.streamRingFrames < 2u &&
        (install.loopCount != 1u || streamFacts.frameCount - install.sourceStartFrame > 1u)) {
        result.status = VN_NO_STREAM;
        return result;
    }
    if (!VolumeStagesConvertible(install.volumeDb,
                                 install.outputBusVolumeDb) ||
        !std::isfinite(install.spatializationMix) ||
        install.spatializationMix < 0.0f || install.spatializationMix > 1.0f) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    float validatedWeight = 0.0f;
    if (variableWeight != nullptr &&
        !harken::ResolveWeightSegment(
            *variableWeight, variableWeight->startFrame,
            &validatedWeight)) {
        result.status = VN_INVALID_ARG;
        return result;
    }
    commandCount += static_cast<std::uint32_t>(variableWeight != nullptr);
    if (commandCount > engine.playLedBatchScratch.size() ||
        !AtomicBatchFitsCapacities(engine, commandCount)) {
        result.status = VN_INVALID_CONFIG;
        return result;
    }
    if (!(prepareOnly && variableWeight == nullptr && !parentGroup.Valid() &&
            InitialSourceInputEligible(input) && engine.commands.HasInitialSourceRoom()) &&
        !AdmitCommandBatch(engine, commandCount)) {
        result.status = VN_BACKPRESSURE;
        return result;
    }
    harken::VoiceLedger::MonitorSelectionBacking monitorBacking;
    if (!engine.ledger.MonitorSelectionPreparedUseActive())
        (void)engine.ledger.PrepareMonitorSelectionBacking(1, &monitorBacking);
    const auto monitorUse = monitorBacking.Use();
    harken::VoiceManager::FreeRender sourceSlot;
    if (!FindUnclaimedSource(engine, &sourceSlot)) {
        engine.voices.NoteNoVoiceRefusal();
        if (!prepareOnly) engine.commands.CancelReservedBatch(&engine.timelineBatchReservation);
        result.status = VN_NO_VOICE;
        return result;
    }
    std::uint32_t ledgerSlot = 0;
    harken::VoiceLedger::PreparedPlayableIdentity ledgerPreparationIdentity{};
    harken::VoiceLedger::PlayableParentRef parent{};
    parent.internalToken = parentInstance;
    harken::MonitorRequestContext playbackRequest{};
    (void)engine.playableInstances.CapturePlaybackRequest(parentInstance, &playbackRequest);
    harken::MonitorEmitterOrigin emitterOrigin{};
    (void)engine.playableInstances.CaptureEmitterOrigin(parentInstance, &emitterOrigin);
    const bool ledgerReserved = prepareOnly
        ? engine.ledger.PreparePlayableOwned(parent, &ledgerSlot, &ledgerPreparationIdentity, playbackRequest, emitterOrigin)
        : engine.ledger.AcquirePlayableOwned(parent, &ledgerSlot, playbackRequest, emitterOrigin);
    if (!ledgerReserved) {
        engine.voices.NoteNoVoiceRefusal();
        if (!prepareOnly) {
            engine.commands.CancelReservedBatch(
                &engine.timelineBatchReservation);
        }
        result.status = VN_NO_VOICE;
        return result;
    }
    // The initial effective volume is only known after staging the bindings
    // and spatial contribution. Keep this source private until that point.
    VnVoiceHandle render = 0;
    std::uint32_t streamSlot = UINT32_MAX;
    std::uint64_t streamRingToken = 0;
    harken::VoicePool::PreparedCommitInput voicePreparation{};
    VnResult play = VN_OK;
    const bool ordinarySound = directSoundPreparationOwner != nullptr &&
        engine.MatchesOriginalPlayableServiceStorage(*directSoundPreparationOwner) &&
        directSoundPreparationOwner->InvocationValid() &&
        directSoundPreparationOwner->root.kind == harken::PlayableKindV1::Sound &&
        directSoundPreparationOwner->leaf.kind == harken::PlayableKindV1::Sound &&
        directSoundPreparationOwner->ownerInstance == parentInstance &&
        directSoundPreparationOwner->rootInstance == parentInstance &&
        playableRoot == parentInstance && parentInstance != 0 &&
        !directSoundPreparationOwner->parentService.Valid() &&
        !directSoundPreparationOwner->variableControlInstance.Valid() &&
        directSoundPreparationOwner->Invocation().variableControlOuterRootInstance == 0;
    const bool prepareOwnedWeights = !ordinarySound && variableWeightService == nullptr;
    const bool prepareTimelineCurves = !ordinarySound || resourceService != nullptr;
    if (install.streamed) {
        const auto requestedPrebuffer = std::max<std::uint64_t>(2u,
            (static_cast<std::uint64_t>(engine.config.prebufferMs) * streamFacts.sampleRate + 999u) / 1000u);
        auto prebufferFrames = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(requestedPrebuffer, UINT32_MAX));
        harken::StreamManager::ReplacementRequest request;
        request.fileIndex = install.streamFileIndex;
        request.sourceGeneration = install.streamSourceGeneration;
        request.contentRevision = install.streamContentRevision;
        request.targetFrame = install.sourceStartFrame;
        request.loopStartFrame = streamLoopStart;
        request.loopEndFrame = streamLoopEnd;
        request.loopCount = install.loopCount;
        request.prebufferTargetFrames = prebufferFrames;
        request.pendingSlotReservations = engine.pendingStreamReservations;
        if (!provisional.dynamicVoice && policy.dynamicFrameLimit && policy.AllowsElapsedPark())
            request.dynamicWindowFrames = policy.DynamicWindowFrames(engine.config, install.pitchRatio);
        std::uint32_t musicFirstBlockFrames{};
        if (musicInstall && !reservedMusic) {
            const auto status = musicInstall->InitialBuffer(request, install.sourcePhase,
                streamFacts.frameCount, engine.config, engine.streams, musicFirstBlockFrames);
            if (status != VN_OK) {
                (void)engine.ledger.CancelPreparedPlayableOwned(ledgerSlot);
                result.status = status;
                return result;
            }
            prebufferFrames = request.prebufferTargetFrames;
            if (auto* probe = harken::detail::ImmediateMediaProbe::For(engine); probe && probe->initial) {
                *probe->initial = request;
                (void)engine.ledger.CancelPreparedPlayableOwned(ledgerSlot);
                result.status = VN_BACKPRESSURE;
                return result;
            }
        }
        harken::StreamManager::PreparedToken token;
        harken::StreamManager::PreparedStream owned{};
        if (provisional.dynamicVoice) {
            // The logical start is independent of FIFO capacity. Only the
            // selected generation will open a feed at its current cursor.
            prebufferFrames = std::min(prebufferFrames, std::bit_ceil(engine.config.streamRingFrames));
        } else if (reservedMusic) {
            // A free source row or an enabled steal policy need not yield a seat.
            // Keep the loan private until the actual voice preparation succeeds.
            play = musicInstall->Borrow(engine.streams, request, install.sourcePhase, owned);
            // A private music loan already proved its exact source window.
            // A longer default startup buffer must not hold this gate again.
            if (play == VN_OK) prebufferFrames = std::min(prebufferFrames, owned.ring->ReadAvailable());
        } else if (batch) {
            play = batch->Borrow(request, &owned, musicFirstBlockFrames, admit);
        } else {
            play = engine.streams.FreeSlotCount() <= engine.pendingStreamReservations
                ? VN_NO_STREAM : engine.streams.BeginReplacement(request, &token);
            if (play == VN_OK) {
                play = engine.streams.TransferReplacement(token, &owned);
                if (play != VN_OK) (void)engine.streams.CancelReplacement(token);
            }
        }
        if (play == VN_OK) {
            streamSlot = owned.slot;
            streamRingToken = owned.ringToken;
            play = engine.voices.PlayStream(
                owned.ring, streamFacts.channelCount, streamFacts.sampleRate,
                prebufferFrames, install.volumeDb, install.pitchRatio, bus.index,
                install.spatialized, 0.0f, 0.0f, 0.0f,
                harken::ResolvePanGains(engine.config.mixChannelLayout, install.pan),
                install.sourceStartFrame, streamFacts.frameCount, streamLoopStart, streamLoopEnd,
                install.loopCount, harken::SelectResampleProfile(streamFacts.sampleRate,
                    engine.config.mixRate.SampleRate()), &render, bus.generation,
                sourceSlot.slot, sourceSlot.generation, nullptr, install.outputBusVolumeDb, true,
                install.spatializationMix, install.sourcePhase, prepareOwnedWeights, prepareTimelineCurves, provisional);
            if (play != VN_OK) {
                if (owned.ring && !batch && !reservedMusic)
                    (void)engine.streams.RetirePreparedSlot(owned.ring, owned.ringToken);
            } else if (provisional.dynamicVoice) {
                if (!engine.voices.InitializeDynamicStream(render, engine.streams, install.streamFileIndex))
                    play = VN_UNKNOWN_ID;
            } else if (!engine.voices.BindStreamRingToken(render, owned.ring, owned.ringToken)) {
                // Cancelling this private voice preserves any borrowed ring.
                play = VN_DEVICE_ERROR;
            } else if (install.timelineResync && engine.voices.EnableStreamResync(render)) {
                TrackStreamResync(engine, render, install, streamFacts.sampleRate, prebufferFrames);
            }
        }
    } else {
        play = engine.voices.Play(
            view, install.volumeDb, install.pitchRatio, bus.index,
            install.spatialized, 0.0f, 0.0f, 0.0f,
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   install.pan),
            view.loop.startFrame, view.LoopEndFrame(), install.loopCount,
            harken::ResampleProfile::LegacyCompatibility, &render,
            bus.generation, sourceSlot.slot, sourceSlot.generation, true,
            install.outputBusVolumeDb, install.spatializationMix,
            // An explicit ancestor owner prepares its actual weight bindings
            // below, before publication, using the existing demand-backed path.
            prepareOwnedWeights, prepareTimelineCurves, install.sourcePhase, provisional);
    }
    if (play != VN_OK) {
        if (render != 0) {
            (void)engine.voices.CancelPreparedVoice(render);
        }
        if (prepareOnly) {
            (void)engine.ledger.CancelPreparedPlayableOwned(ledgerSlot);
        } else {
            engine.ledger.Release(ledgerSlot);
            engine.commands.CancelReservedBatch(
                &engine.timelineBatchReservation);
        }
        result.status = play;
        return result;
    }
    voicePreparation.renderHandle = render;
    (void)engine.voices.BindMonitorControl(render, engine.ledger.ArmMonitorControl(ledgerSlot, render));
    voicePreparation.routing.busIndex = bus.index;
    voicePreparation.routing.busGeneration = bus.generation;
    if (streamRingToken) {
        voicePreparation.streamRing = engine.streams.RingOf(streamSlot);
        voicePreparation.streamRingToken = streamRingToken;
        voicePreparation.streamGeneration = static_cast<std::uint32_t>(streamRingToken >> 32);
    }
    std::uint64_t installedExitMarkerSourceFrame = 0;
    if (harken::VoiceRenderContext* renderContext =
            engine.voices.Resolve(render)) {
        auto& identity = renderContext->authoredVoice;
        identity.sound = install.soundId;
        identity.emitter = emitter == engine.emitters.DefaultState() ? 0 : emitter;
        identity.trigger = trigger;
        identity.step = step;
        identity.keepClock = inQueue && !musicInstall &&
            (install.loopCount != 0 || install.authoredDurationFrames != UINT64_MAX);
        identity.expansion = engine.voices.Limits().Bind(render, identity.sound);
        renderContext->authoredSourceDeadlineFrame =
            pendingImmediateStart || install.authoredDurationFrames == UINT64_MAX
                ? UINT64_MAX
                : startFrame + install.authoredDurationFrames;
        renderContext->pendingAuthoredDurationFrames =
            pendingImmediateStart ? install.authoredDurationFrames : UINT64_MAX;
        renderContext->pendingImmediateWeightBaseFrame = startFrame;
        renderContext->pendingImmediateWeightRebase = pendingImmediateStart;
    }
    const std::uint32_t renderSlot = static_cast<std::uint32_t>(render);
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(render >> 32);
    harken::TimelineArmToken arm{};
    const std::uint64_t armDeadline =
        (startFrame / engine.config.blockFrames) * engine.config.blockFrames;
    const bool armReserved = pendingImmediateStart
        ? parentGroup.Valid()
            ? engine.timelineArms.PreparePendingImmediateGrouped(renderSlot, renderGeneration,
                programGeneration, install.target, parentGroup, groupMemberIndex, &arm)
            : engine.timelineArms.PreparePendingImmediate(renderSlot, renderGeneration,
                programGeneration, install.target, &arm)
        : parentGroup.Valid()
            ? engine.timelineArms.PrepareGrouped(renderSlot, renderGeneration, startFrame,
                armDeadline, programGeneration, install.target, parentGroup, groupMemberIndex, &arm)
            : engine.timelineArms.Prepare(renderSlot, renderGeneration, startFrame,
                armDeadline, programGeneration, install.target, &arm);
    if (!armReserved) {
        (void)engine.voices.CancelPreparedVoice(render);
        if (prepareOnly) {
            (void)engine.ledger.CancelPreparedPlayableOwned(ledgerSlot);
        } else {
            engine.ledger.Release(ledgerSlot);
            engine.commands.CancelReservedBatch(
                &engine.timelineBatchReservation);
        }
        result.status = VN_NO_VOICE;
        return result;
    }
    std::array<harken::EffectInstanceRef, harken::kTimelineMaxVoiceEffects>
        acquiredEffects{};
    std::array<harken::EffectObjectIdentity, harken::kTimelineMaxVoiceEffects> acquiredEffectIdentities{};
    std::uint32_t acquiredEffectCount = 0;
    std::uint32_t postSourceTailFrames = 0;
    bool completionProgressBound = false;
    harken::VoiceReleaseObserver releaseObserver{};
    harken::SourceTerminalToken sourceTerminal{};
    bool sourceRetirementHeld = false;
    harken::TimelineArmTable::PreparedCommitProof originalArmProof;
    harken::VoicePool::PreparedCommitProof originalVoiceProof;
    harken::OriginalSourceLifetimePin pendingVariableSource, pendingGroupSource;
    harken::VoicePool::OriginalSourceBodyLifetimePin pendingGroupBody;
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects> originalEffectProofs;
    const auto rollback = [&](VnResult status) {
        engine.voiceManager.InvalidateBatch();
        originalArmProof.Release();
        originalVoiceProof.Release();
        for (auto& proof : originalEffectProofs) proof.Release();
        pendingGroupBody.Release();
        pendingGroupSource.Release();
        pendingVariableSource.Release();
        if (initialVariableUse.Valid()) {
            const bool returned = engine.variables.CancelPreparedTimelineReadUse(initialVariableUse);
            assert(returned);
            (void)returned;
            initialVariableUse = {};
        }
        (void)engine.originalSourceSubmissions.CancelBoundPreparation(
            arm, engine.preparedVoiceCommandBatchProof);
        ReleaseTimelineVoiceBindings(engine, render);
        engine.spatial.NoteVoiceEnded(render);
        if (completionProgressBound) {
            (void)engine.timelineOccurrences.UnbindCompletionProgress(
                *progressOccurrence, renderGeneration);
        }
        for (std::uint32_t effect = 0; effect < acquiredEffectCount; ++effect) {
            if (!engine.effectBank.CancelPrepared(acquiredEffects[effect]))
                engine.effectBank.Recycle(acquiredEffects[effect]);
        }
        if (engine.originalSourceSubmissions.HasOriginalVoice(arm))
            (void)engine.originalSourceSubmissions.DisposeUnpublishedVoice(arm);
        else if (!engine.voices.CancelPreparedVoice(render))
            (void)engine.voices.AbortClaimedVoice(render);
        const bool queueReturned = engine.ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(arm);
        const bool singleReturned = engine.ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(arm);
        const bool pendingReturned = engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(arm);
        assert(queueReturned && singleReturned && pendingReturned);
        (void)queueReturned;
        (void)singleReturned;
        (void)pendingReturned;
        const bool withdrawn = engine.originalSourceSubmissions.WithdrawUnpublished(arm);
        assert(withdrawn);
        (void)withdrawn;
        if (sourceRetirementHeld) {
            const bool returned = sourceTerminal.Valid()
                ? ReleaseUnpublishedSourceTerminal(engine, sourceTerminal)
                : engine.voices.ReleaseObserved(releaseObserver) &&
                    engine.playableInstances.ReleaseSourceRetirementHold(programGeneration);
            if (!returned) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                status = VN_RUNTIME_RECREATE_REQUIRED;
            } else {
                sourceRetirementHeld = false;
            }
        }
        (void)engine.timelineArms.CancelPrepared(arm);
        if (prepareOnly) (void)engine.ledger.CancelPreparedPlayableOwned(ledgerSlot);
        else {
            engine.ledger.Release(ledgerSlot);
            engine.commands.CancelReservedBatch(&engine.timelineBatchReservation);
        }
        result.status = status;
        return result;
    };
    if (!engine.voices.BindPreparedSignalPath(render, input.pathRows) ||
        !engine.playbackPaths[renderSlot].PreparePath(input.pathRows.size(), input.sends.size()))
        return rollback(VN_BACKPRESSURE);
    engine.params.OnVoiceStarted(render, install.volumeDb, install.pitchRatio, emitter);
    engine.voicePlayFacts[renderSlot] = policy;
    engine.voicePlayFacts[renderSlot].outputBusVolumeDb = install.outputBusVolumeDb;
    engine.params.SetApiDirect(render, harken::kTargetVoicePan, install.pan);
    engine.params.SetApiDirect(render, harken::kTargetVoiceWidth, install.spread);
    for (const auto& binding : input.bindings) {
        harken::BindingDefinitionView definition;
        definition.definitionId = binding.bindingId;
        definition.variableId = binding.variableId;
        definition.targetId = binding.targetId;
        definition.curve = &binding.curve;
        definition.transitionMs = &binding.transitionMs;
        definition.revision = &binding.revision;
        definition.snapshotOwned = true;
        if (engine.params.StageOwnedVoiceInstance(definition, render, binding.objectId, false) !=
            harken::ParamSystem::InstanceBindResult::Ok) {
            return rollback(VN_BACKPRESSURE);
        }
    }
    engine.spatial.OnVoiceStarted(render, install.spatialized, 0.0f, 0.0f,
                                  0.0f, engine.emitters.Context(emitter).spatialEmitter);
    engine.spatial.SetVoiceSpatializationMix(render, install.spatializationMix);
    engine.spatial.SetVoiceDistanceScale(render, install.attenuationDistanceScaling);
    if (install.attenuationResolved &&
        engine.spatial.BindVoice(render, install.attenuationId,
            engine.spatial.CurrentProfileGeneration(install.attenuationId)) != VN_OK) {
        return rollback(VN_UNKNOWN_ID);
    }
    std::uint32_t spatialInitialTargets = 0;
    const auto spatialInitial = engine.spatial.EvaluateVoice(
        render, engine.params, engine.emitters, &spatialInitialTargets);
    if (spatialInitial != VN_OK) return rollback(spatialInitial);
    float resolvedVolumeDb = 0.0f;
    if (!engine.params.TryPeekResolvedVolume(
            render, &engine.emitters, &resolvedVolumeDb, initialReader) ||
        !VolumeStagesConvertible(resolvedVolumeDb,
                                 install.outputBusVolumeDb)) {
        return rollback(VN_INVALID_ARG);
    }
    if (managed && install.streamed) engine.voices.SetStreamFile(render, install.streamFileIndex);
    if (managed && !ReserveTimelineRender(engine, render, ledgerSlot, resolvedVolumeDb,
            install.streamed, !install.streamed && !view.encoded && input.effects.empty(),
            (ordinarySound && !parentGroup.Valid() && !musicInstall &&
             install.authoredDurationFrames == UINT64_MAX) ||
            (!pendingImmediateStart && startFrame % engine.config.blockFrames != 0),
            inQueue && !pendingImmediateStart)) {
        engine.voices.NoteNoVoiceRefusal();
        return rollback(VN_NO_VOICE);
    }
    std::uint32_t commandIndex = 0;
    harken::CommandRecord& playCommand =
        engine.playLedBatchScratch[commandIndex++];
    playCommand = {};
    playCommand.opcode = harken::kOpcodePlay;
    playCommand.payload.play.batch.batchVersion = harken::kPlayLedBatchVersion;
    playCommand.payload.play.batch.batchKind =
        harken::PlayLedBatchKind::TimelineArm;
    playCommand.payload.play.batch.batchCommandCount = commandCount;
    playCommand.payload.play.batch.armToken =
        (static_cast<std::uint64_t>(arm.generation) << 32) | arm.slot;
    playCommand.payload.play.handle = render;
    playCommand.payload.play.sourceIdentity = render;
    playCommand.payload.play.sourceStartFrame = install.sourceStartFrame;

    harken::CommandRecord& panCommand =
        engine.playLedBatchScratch[commandIndex++];
    panCommand = {};
    panCommand.opcode = harken::kOpcodeSetVoicePan;
    const harken::ResolvedPanGains pan =
        harken::ResolvePanGains(engine.config.mixChannelLayout, install.pan);
    panCommand.payload.setVoicePan.handle = render;
    panCommand.payload.setVoicePan.pan = install.pan;
    panCommand.payload.setVoicePan.pan2d = engine.params.ReduceWithSlot(
        render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
    panCommand.payload.setVoicePan.gain0 = pan.gain0;
    panCommand.payload.setVoicePan.gain1 = pan.gain1;
    panCommand.payload.setVoicePan.channel0 = pan.channel0;
    panCommand.payload.setVoicePan.channel1 = pan.channel1;

    harken::CommandRecord& widthCommand =
        engine.playLedBatchScratch[commandIndex++];
    widthCommand = {};
    widthCommand.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    widthCommand.payload.setVoiceSpatialScalar.handle = render;
    widthCommand.payload.setVoiceSpatialScalar.value = install.spread;
    widthCommand.payload.setVoiceSpatialScalar.kind =
        harken::kSpatialScalarKindWidth;

    if (variableWeight != nullptr) {
        harken::CommandRecord& weightCommand =
            engine.playLedBatchScratch[commandIndex++];
        weightCommand = {};
        weightCommand.opcode = harken::kOpcodeSetVoiceVolume;
        weightCommand.flags = harken::kCommandFlagVariableWeightSegment;
        weightCommand.payload.setVoiceVariableWeight.handle = render;
        weightCommand.payload.setVoiceVariableWeight.startFrame =
            variableWeight->startFrame;
        weightCommand.payload.setVoiceVariableWeight.endFrame =
            variableWeight->endFrame;
        weightCommand.payload.setVoiceVariableWeight.startWeight =
            variableWeight->startWeight;
        weightCommand.payload.setVoiceVariableWeight.endWeight =
            variableWeight->endWeight;
        weightCommand.payload.setVoiceVariableWeight.segmentGeneration =
            variableWeight->segmentGeneration;
        weightCommand.payload.setVoiceVariableWeight.decisionSlot =
            variableWeight->decision.slot;
        weightCommand.payload.setVoiceVariableWeight.decisionGeneration =
            variableWeight->decision.generation;
        weightCommand.payload.setVoiceVariableWeight.bankSlot =
            variableWeight->bank.slot;
        weightCommand.payload.setVoiceVariableWeight.bankGeneration =
            variableWeight->bank.generation;
    }

    harken::VoiceSendConfigs timelineSends;
    try {
        harken::VoiceSendConfigs::Records records;
        records.reserve(input.sends.size());
        for (std::uint32_t send = 0; send < input.sends.size(); ++send) {
            const auto target = engine.buses.FindRef(input.sends[send].targetBusId);
            if (!target.Valid()) return rollback(VN_UNKNOWN_ID);
            records.push_back({true, target.index, input.sends[send].levelDb,
                target.generation, send, NextVoiceSendIncarnation(engine)});
        }
        timelineSends = harken::VoiceSendConfigs::From(std::move(records));
        const auto sendStatus = PrepareInitialVoiceSends(engine, render, timelineSends);
        if (sendStatus != VN_OK) return rollback(sendStatus);
        if (!engine.voices.CapturePreparedRoutingV1(render, &voicePreparation.routing))
            return rollback(VN_STALE_HANDLE);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return rollback(VN_DEVICE_ERROR);
    }

    for (const auto& source : input.effects) {
        if (source.descriptorSize < sizeof(VnEffectDesc) ||
            source.descriptorSize > harken::kTimelineMaxEffectDescriptorBytes ||
            source.slot >= engine.config.fxSlotsPerVoice || (source.flags & ~1u) != 0) {
            return rollback(VN_INVALID_ARG);
        }
        const VnEffectDesc* descriptor =
            reinterpret_cast<const VnEffectDesc*>(source.descriptor);
        if (harken::ValidateEffectDesc(
                source.type, descriptor,
                engine.config.mixRate.SampleRate()) != VN_OK) {
            return rollback(VN_INVALID_ARG);
        }
        engine.effectBank.DrainRetire();
        harken::PlayableRootMetadata effectOwner{};
        (void)engine.playableInstances.CaptureRootMetadata(playableRoot, &effectOwner);
        const harken::EffectObjectIdentity effectIdentity{descriptor->effectId, effectOwner.projectId};
        const harken::EffectInstanceRef ref =
            engine.effectBank.AcquirePrepared(source.type, effectIdentity);
        if (ref.type == harken::kEffectTypeNone) {
            return rollback(VN_NO_EFFECT);
        }
        acquiredEffectIdentities[acquiredEffectCount] = effectIdentity;
        acquiredEffects[acquiredEffectCount++] = ref;
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        harken::ApplyEffectDesc(source.type, descriptor, state);
        if (built.tailFrames != nullptr) {
            postSourceTailFrames = harken::SaturatingTailAdd(
                postSourceTailFrames, built.tailFrames(state));
        }
        if ((source.flags & 1u) != 0) {
            auto& bypassCommand = engine.playLedBatchScratch[commandIndex++];
            bypassCommand = {};
            bypassCommand.opcode = harken::kOpcodeSetVoiceEffectBypass;
            bypassCommand.payload.setVoiceEffectBypass.handle = render;
            bypassCommand.payload.setVoiceEffectBypass.slot = source.slot;
            bypassCommand.payload.setVoiceEffectBypass.bypass = 1;
        }
        harken::CommandRecord& effectCommand =
            engine.playLedBatchScratch[commandIndex++];
        effectCommand = {};
        effectCommand.opcode = harken::kOpcodeSetVoiceEffect;
        effectCommand.payload.setVoiceEffect.handle = render;
        effectCommand.payload.setVoiceEffect.slot = source.slot;
        effectCommand.payload.setVoiceEffect.effectType = ref.type;
        effectCommand.payload.setVoiceEffect.poolIndex = ref.poolIndex;
        effectCommand.payload.setVoiceEffect.poolGeneration = ref.generation;
        (void)harken::EffectParamsFromDesc(source.type, descriptor,
            effectCommand.payload.setVoiceEffect.initialParams);
    }
    if (!AppendTimelineBindingCommands(engine, render, &commandIndex, initialReader,
                                       spatialInitialTargets)) {
        return rollback(VN_INVALID_ARG);
    }
    auto* preparedRender = engine.voices.Resolve(render);
    if (preparedRender == nullptr) return rollback(VN_INVALID_ARG);
    double initialSourceRatio = preparedRender->resampler.CurrentRatio();
    for (std::uint32_t index = 0; index < commandIndex; ++index) {
        const auto& command = engine.playLedBatchScratch[index];
        if (command.opcode == harken::kOpcodeSetVoicePitch &&
            command.payload.setVoicePitch.handle == render)
            initialSourceRatio = command.payload.setVoicePitch.ratio * preparedRender->rateScale;
    }
    if (install.streamed && cropped && initialSourceRatio != croppedStreamRatio)
        return rollback(VN_INVALID_ARG);
    if ((reservedMusic && !install.streamed) ||
        (musicInstall && install.streamed && musicInstall->SourcePerOutput() != initialSourceRatio))
        return rollback(VN_STALE_HANDLE);
    if (cropped && !install.streamed) {
        harken::SourcePhaseStep step{};
        harken::ExactSourcePhase phase{};
        std::uint64_t consumed = 0, sourceStart = 0;
        std::uint32_t loops = 0;
        if (install.sourceStartFrame > view.frames ||
            !harken::DecodeSourcePhaseStep(initialSourceRatio, &step) ||
            !harken::TryJumpSourcePhase(step, install.sourcePhase,
                install.sourceOutputOffsetFrames, &consumed, &phase)) return rollback(VN_INVALID_ARG);
        harken::MapLoopedSourceFrame(install.sourceStartFrame, install.loopCount, consumed,
            view.frames, view.loop.startFrame, view.LoopEndFrame(), &sourceStart, &loops);
        if (sourceStart == view.frames) {
            auto empty = rollback(VN_OK);
            empty.emptySource = true;
            return empty;
        }
        install.sourceStartFrame = sourceStart;
        install.sourcePhase = phase;
        install.loopCount = loops;
        install.sourceOutputOffsetFrames = 0;
        preparedRender->loopPassesRemaining = loops;
        preparedRender->loopInfinite = loops == 0;
        preparedRender->resampler.phaseHigh = phase.high;
        preparedRender->resampler.phaseLow = phase.low;
        preparedRender->resampler.readFraction = harken::SourcePhaseFraction(phase);
        preparedRender->resampler.readPos = static_cast<double>(harken::kResampleHistoryPad) +
            preparedRender->resampler.readFraction;
        playCommand.payload.play.sourceStartFrame = sourceStart;
    }
    for (const auto& start : engine.playableServices) {
        if (parentInstance == 0 || start.rootInstance != parentInstance) continue;
        harken::ResamplerAdvanceState advance{};
        advance.currentRatio = initialSourceRatio;
        advance.targetRatio = initialSourceRatio;
        // A PCM marker retains its coordinate relative to the original source,
        // even when this occurrence omits an initial span of that source.
        advance.sourceStartFrame = input.facts->sourceStartFrame;
        advance.absoluteStartFrame = startFrame;
        FillStopLeafExitMarker(engine, start, &advance);
        preparedRender->hasExitMarker = advance.hasExitMarker;
        preparedRender->exitMarkerSourceFrame = advance.exitMarkerSourceFrame;
        installedExitMarkerSourceFrame = advance.exitMarkerSourceFrame;
        break;
    }
    assert(commandIndex <= commandCount);
    commandCount = commandIndex;
    playCommand.payload.play.batch.batchCommandCount = commandCount;
    harken::CompletionPredictability completionPredictability =
        harken::CompletionPredictability::SignalOnly;
    harken::KnownCompletionPredicateV1 completionPredicate{};
    if (progressOccurrence != nullptr && completionProgram != nullptr) {
        const std::uint64_t factsRevision =
            engine.timelineOccurrences.ScheduleEpochOf(*progressOccurrence);
        auto facts = CompletionFactsForVoice(engine, resolvedInput, view);
        if (cropped) facts.resolvedSourceRatio = initialSourceRatio;
        facts.occurrence = *progressOccurrence;
        facts.renderGeneration = renderGeneration;
        facts.absoluteLogicalStartFrame = startFrame;
        facts.progressBaselineCompletedThroughBlockSequence =
            engine.mixer.BlocksRendered();
        facts.playbackFactsRevision = factsRevision;
        facts.program = *completionProgram;
        completionPredictability = harken::MaterializeKnownCompletion(
            facts, &completionPredicate);
        if (completionPredictability ==
            harken::CompletionPredictability::Invalid) {
            return rollback(VN_INVALID_ARG);
        }
    }
    if (completionPredictability ==
        harken::CompletionPredictability::KnownFinite) {
        if (
            !engine.timelineOccurrences.BindCompletionProgress(
                *progressOccurrence, renderGeneration,
                completionPredicate.playbackFactsRevision,
                completionPredicate.
                    progressBaselineCompletedThroughBlockSequence)) {
            return rollback(VN_NO_VOICE);
        }
        completionProgressBound = true;
        auto* originalProgress = engine.timelineOccurrences.CompletionProgressOf(*progressOccurrence);
        if (!engine.voices.BindCompletionProgress(
                render, originalProgress,
                *progressOccurrence,
                completionPredicate.playbackFactsRevision,
                completionPredicate.totalLogicalOutputFrames)) {
            return rollback(VN_NO_VOICE);
        }
        voicePreparation.completionProgress = originalProgress;
        voicePreparation.completionOccurrence = *progressOccurrence;
        voicePreparation.completionRenderGeneration = renderGeneration;
        voicePreparation.playbackFactsRevision = completionPredicate.playbackFactsRevision;
    }
    if (variableWeightService != nullptr &&
        !PrepareVariableAncestorWeights(engine, *variableWeightService, render, privateScheduleOwner)) {
        return rollback(VN_NO_VOICE);
    }
    if (!engine.voices.CaptureReleaseObserver(render, &releaseObserver)) {
        return rollback(VN_NO_VOICE);
    }
    voicePreparation.originalRelease = releaseObserver;
    // Lifetime alone cannot distinguish natural completion from a terminal
    // steal, a failed stream read, or a missed return deadline. Retain the
    // original source outcome independently of notifications and monitoring.
    const bool mayFailGrant = engine.voices.Limits().Enabled() ||
        (managed && ((install.streamed && engine.voicePlayFacts[renderSlot].AllowsElapsedPark()) ||
            (engine.config.voiceStealPolicy && (!engine.config.audibilityParkEnabled ||
                                                !engine.voicePlayFacts[renderSlot].canVirtualize))));
    if (resourceService == nullptr && ordinarySound && mayFailGrant) {
        resourceService = engine.ResolvePlayableService(directSoundPreparationOwner->identity,
            directSoundPreparationOwner->ownerInstance, directSoundPreparationOwner->ownerEpoch);
        if (!resourceService) return rollback(VN_NO_VOICE);
    }
    if (resourceService == nullptr) {
        const auto controller = std::find_if(engine.playableServices.begin(), engine.playableServices.end(),
            [playableRoot](const auto& candidate) {
                return candidate.rootInstance == playableRoot && candidate.variableControlInstance.Valid();
            });
        if (controller != engine.playableServices.end()) resourceService = &*controller;
    }
    if (resourceService != nullptr) {
        auto* controller = engine.ResolvePlayableService(resourceService->identity,
            resourceService->ownerInstance, resourceService->ownerEpoch);
        if (controller == nullptr) return rollback(VN_RUNTIME_RECREATE_REQUIRED);
        if (!PrepareInheritedSourceExits(engine, *controller, render, releaseObserver, privateScheduleOwner))
            return rollback(VN_NO_VOICE);
        const auto epoch = engine.playableInstances.SourceRetirementEpoch(programGeneration);
        if (!engine.playableInstances.AcquireSourceRetirementHold(programGeneration, epoch))
            return rollback(VN_NO_VOICE);
        sourceRetirementHeld = true;
        sourceTerminal = engine.sourceTerminals.Reserve(engine.playableInstances,
            programGeneration, epoch, render, releaseObserver, controller->rootInstance,
            {controller->identity.slot, controller->identity.generation,
             controller->ownerInstance, controller->ownerEpoch,
             controller->Invocation().slot, controller->invocationGeneration});
        auto* originalSource = engine.sourceTerminals.Resolve(sourceTerminal);
        if (!sourceTerminal.Valid() || !engine.voices.BindSourceTerminal(render,
                originalSource, sourceTerminal)) {
            return rollback(VN_NO_VOICE);
        }
        voicePreparation.sourceTerminal = originalSource;
        voicePreparation.sourceTerminalToken = sourceTerminal;
    }
    const harken::TimelineArmTable::PreparedCommitInput originalArmInput{arm,
        pendingImmediateStart ? 0u : startFrame, pendingImmediateStart ? 0u : armDeadline,
        programGeneration, install.target, parentGroup, groupMemberIndex, pendingImmediateStart};
    if (!engine.timelineArms.ProvePreparedCommit(originalArmInput, &originalArmProof))
        return rollback(VN_NO_VOICE);
    if (capturedVariables) {
        const auto published = pendingVariablePlacement || shareInitialVariableCut
            ? harken::VariableReadCutStatus::Waiting
            : engine.variables.PublishReadCut(*initialVariableCut, initialVariableOrder.frame);
        const bool useReady = published != harken::VariableReadCutStatus::Failed &&
            engine.variables.PrepareTimelineReadUse(*initialVariableCut, render,
                engine.timelineArms, originalArmProof, &initialVariableUse, initialVariableAuthoredOffset);
        const bool voiceReady = useReady && engine.voices.BindPreparedTimelineReadUse(
            render, initialVariableUse, initialVariableOrder, pendingVariablePlacement);
        if (!voiceReady) return rollback(VN_BACKPRESSURE);
    }
    if (!engine.voices.ProvePreparedCommit(voicePreparation, &originalVoiceProof))
        return rollback(VN_NO_VOICE);
    for (std::uint32_t i = 0; i < acquiredEffectCount; ++i) {
        if (!engine.effectBank.ProvePreparedCommit(acquiredEffects[i], acquiredEffectIdentities[i],
                &originalEffectProofs[i])) return rollback(VN_NO_EFFECT);
    }
    const bool retainPendingGroupSource = prepareOnly && pendingImmediateStart && parentGroup.Valid();
    const bool originalCaptured = retainOriginalQueueSource
        ? engine.CaptureOriginalQueueSourcePreparation(playCommand, originalArmProof,
            originalVoiceProof, {originalEffectProofs.data(), acquiredEffectCount}, retainOriginalSingleSource,
            &preparedOut->originalQueueSource)
        : retainOriginalSingleSource
        ? engine.CaptureOriginalSingleSourcePreparation(playCommand, originalArmProof,
            originalVoiceProof, {originalEffectProofs.data(), acquiredEffectCount})
        : publication == TimelineVoiceInstallPublication::OnInstallation ||
              (capturedVariables && !pendingImmediateStart && !parentGroup.Valid())
        ? engine.originalSourceSubmissions.CapturePreparedFinalSource(playCommand, originalArmProof,
            originalVoiceProof, {originalEffectProofs.data(), acquiredEffectCount})
        : engine.originalSourceSubmissions.CapturePreparedSource(playCommand, originalArmProof,
            originalVoiceProof, {originalEffectProofs.data(), acquiredEffectCount},
            retainPendingGroupSource || fixedGroupSource != nullptr ? &pendingGroupSource :
                pendingVariablePlacement && pendingImmediateStart ? &pendingVariableSource : nullptr,
            retainPendingGroupSource || fixedGroupSource != nullptr ? &pendingGroupBody : nullptr);
    if (!originalCaptured) return rollback(VN_NO_VOICE);
    if (retainPendingGroupSource && retainOriginalQueueSource &&
        (preparedOut->originalQueueSource == nullptr ||
         !preparedOut->originalQueueSource->OriginalSource().Borrow(&pendingGroupSource) ||
         !preparedOut->originalQueueSource->OriginalBody().Borrow(&pendingGroupBody))) return rollback(VN_NO_VOICE);
    if (retainPendingGroupSource && retainOriginalSingleSource && !retainOriginalQueueSource) {
        const auto* source = engine.OriginalSinglePreparationForArm(arm);
        if (source == nullptr || !source->OriginalSource().Borrow(&pendingGroupSource) ||
            !source->OriginalBody().Borrow(&pendingGroupBody)) return rollback(VN_NO_VOICE);
    }
    if (retainPendingGroupSource && pendingVariablePlacement && !retainOriginalQueueSource && !retainOriginalSingleSource &&
        !pendingGroupSource.Borrow(&pendingVariableSource)) return rollback(VN_NO_VOICE);
    if (pendingVariablePlacement && pendingImmediateStart && retainOriginalQueueSource &&
        (preparedOut->originalQueueSource == nullptr ||
         !preparedOut->originalQueueSource->OriginalSource().Borrow(&pendingVariableSource)))
        return rollback(VN_NO_VOICE);
    if (pendingVariablePlacement && pendingImmediateStart && retainOriginalSingleSource &&
        !retainOriginalQueueSource) {
        const auto* source = engine.OriginalSinglePreparationForArm(arm);
        if (source == nullptr || !source->OriginalSource().Borrow(&pendingVariableSource))
            return rollback(VN_NO_VOICE);
    }
    if (pendingVariablePlacement && pendingImmediateStart &&
        !engine.variables.BindPreparedTimelineReadUseSource(initialVariableUse,
            engine.originalSourceSubmissions, std::move(pendingVariableSource))) return rollback(VN_NO_VOICE);
    if (retainPendingGroupSource && pendingNativeOwner == nullptr && !engine.StagePendingVariableLeafSource(playCommand, originalArmProof,
            originalVoiceProof, std::move(pendingGroupSource), std::move(pendingGroupBody),
            programGeneration, parent.internalToken, startFrame, releaseObserver)) return rollback(VN_NO_VOICE);
    if (capturedVariables && !shareInitialVariableCut) {
        const bool transferred = engine.variables.TransferReadCutToTimelineUses(*initialVariableCut);
        assert(transferred);
        (void)transferred;
        *initialVariableCut = {};
    }
    if (prepareOnly) {
        originalArmProof.Release();
        originalVoiceProof.Release();
        for (auto& proof : originalEffectProofs) proof.Release();
    }
#if HARKEN_ENGINE_DEV
    harken::VoiceLedger::MonitorContent monitorContent{};
    harken::MonitorLifecycleFacts monitorOwner{};
    const auto monitorInstance = playableRoot != 0 ? programGeneration : parentInstance;
    const bool monitorOwnerKnown = engine.playableInstances.CaptureMonitorFacts(monitorInstance, &monitorOwner);
    monitorContent.content = install.monitorContent;
    if (monitorContent.content.stableId != VnObjectId{}) {
        monitorContent.content.projectId = monitorOwner.projectId;
        monitorContent.kind = harken::monitor::kContentSound;
    } else {
        monitorContent.content.stableId = install.soundId;
        monitorContent.kind = harken::monitor::kContentMedia;
    }
    monitorContent.root = monitorOwnerKnown ? monitorOwner.root : playableRoot;
    if (playableRoot != 0 && monitorOwner.contentKind == harken::monitor::kContentSound &&
        monitorOwner.contentObject == monitorContent.content.stableId)
        monitorContent.leaf = monitorInstance;
    monitorContent.action = monitorOwner.relatedAction;
    // Prepared playable metadata may not be committed yet. The source's
    // captured selection cause already identifies the accepting Action.
#if HARKEN_ENGINE_DEV
    if (monitorContent.action == 0 && selectionCause != nullptr)
        monitorContent.action = selectionCause->actionFiring;
#endif
    if (monitorContent.action == 0 && resourceService != nullptr && resourceService->InvocationValid())
        monitorContent.action = resourceService->Invocation().actionFiring;
    monitorContent.incomplete = !monitorOwnerKnown || monitorOwner.identityObservationIncomplete;
    if (resourceService != nullptr) {
        monitorContent.resourceOwner = resourceService->ownerInstance;
        monitorContent.ownerEpoch = resourceService->ownerEpoch;
    }
    monitorContent.occurrence = install.monitorOccurrence;
    if (progressOccurrence != nullptr) {
        const auto* key = engine.timelineOccurrences.KeyOf(*progressOccurrence);
        if (key != nullptr) {
            auto& occurrence = monitorContent.occurrence;
            if (!occurrence.valid) {
                // Queue completion keys may store a Sound ID in their clip field.
                // Only authored cuts or the raw timeline carry a Clip identity.
                if (monitorContent.kind == harken::monitor::kContentMedia) occurrence.clipId = key->clipId;
                occurrence.occurrenceOrdinal = key->occurrenceOrdinal;
            }
            occurrence.arrangingInstance = key->arrangingInstance;
            occurrence.loopIteration = key->loopIteration;
            occurrence.loopKnown = true;
            occurrence.valid = true;
        } else monitorContent.incomplete = true;
    }
    engine.ledger.RecordMonitorContent(ledgerSlot, monitorContent);
#if HARKEN_ENGINE_DEV
    engine.voices.RefreshStreamObservationIdentity(render, ledgerSlot);
#endif
    (void)engine.ledger.CaptureMonitorSelection(ledgerSlot, render, &result.monitorSelection.observation, selectionCause);
    result.monitorSelection.arm = arm;
#endif
    engine.timelineVoiceInstallIdentities[renderSlot] = {
        render, playableRoot, install.target, releaseObserver, startFrame, arm,
        bus.index, bus.generation, timelineSends,
        view.frames, view.loop.startFrame, view.LoopEndFrame(),
        installedExitMarkerSourceFrame, install.sourceStartFrame, install.sourcePhase,
        install.loopCount, initialSourceRatio, preparedRender->hasExitMarker,
        {streamSlot, voicePreparation.streamRing, streamRingToken},
        pendingImmediateStart ? install.authoredDurationFrames : UINT64_MAX, install.streamed, initialVariableUse};
    if (prepareOnly) {
        preparedOut->ledgerSlot = ledgerSlot;
        preparedOut->renderHandle = render;
        preparedOut->sourceTerminal = sourceTerminal;
        preparedOut->releaseObserver = releaseObserver;
        preparedOut->arm = arm;
        preparedOut->initialVariableReadUse = initialVariableUse;
        // Freeze the actual preparation geometry, before any later ACK anchor.
        preparedOut->armPreparation = {arm,
            pendingImmediateStart ? 0u : startFrame,
            pendingImmediateStart ? 0u : armDeadline,
            programGeneration, install.target, parentGroup, groupMemberIndex,
            pendingImmediateStart};
        preparedOut->ledgerPreparation = {ledgerPreparationIdentity, parent, render, harken::VoiceManager::kPlayablePriority, {}};
        preparedOut->monitorSelection = result.monitorSelection;
        preparedOut->voicePreparation = voicePreparation;
        preparedOut->effectCount = acquiredEffectCount;
        std::copy_n(acquiredEffects.begin(), acquiredEffectCount,
                    preparedOut->effects.begin());
        std::copy_n(acquiredEffectIdentities.begin(), acquiredEffectCount,
                    preparedOut->effectIdentities.begin());
        preparedOut->commandCount = commandCount;
        std::copy_n(engine.playLedBatchScratch.begin(), commandCount,
                    preparedOut->commands.begin());
        preparedOut->postSourceTailFrames = postSourceTailFrames;
        preparedOut->completionPredictability = completionPredictability;
        preparedOut->completionPredicate = completionPredicate;
        preparedOut->progressOccurrence =
            progressOccurrence != nullptr ? *progressOccurrence
                                          : harken::OccurrenceToken{};
        preparedOut->completionProgressBound = completionProgressBound;
        preparedOut->prepared = true;
        preparedOut->voiceOwnershipHeld = true;
        preparedOut->ledgerOwnershipHeld = true;
        preparedOut->armOwnershipHeld = arm.Valid();
        preparedOut->effectOwnershipHeld.fill(false);
        for (std::uint32_t effect = 0; effect < acquiredEffectCount;
             ++effect) {
            preparedOut->effectOwnershipHeld[effect] = true;
        }
        const bool stopRefused = !deferInheritedStop && (
#if defined(HARKEN_TEST_CORE_INJECTION)
            std::exchange(engine.forceTimelineInheritedStopPreparationRefusalForTest, false) ||
#endif
             !PrepareInheritedAuthoredStop(engine, playableRoot, startFrame,
                 parentGroup.decision, *preparedOut));
        const auto admission = stopRefused ? VN_BACKPRESSURE :
            musicInstall ? musicInstall->Commit(render) : VN_OK;
        if (admission != VN_OK) {
            if (!CancelPreparedTimelineVoiceStart(engine, preparedOut))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            result.status = admission;
            return result;
        }
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.timelineVoicePreparedHookForTest != nullptr)
            engine.timelineVoicePreparedHookForTest(engine, *preparedOut, engine.timelineVoicePreparedContextForTest);
#endif
    } else {
        if (!AdmitCommandBatch(engine, commandCount) ||
            !engine.commands.ReserveBatch(commandCount, &engine.timelineBatchReservation)) {
            return rollback(VN_BACKPRESSURE);
        }
        if (!PrepareVoiceCommandBatch(engine, &engine.timelineBatchReservation,
                {engine.playLedBatchScratch.data(), commandCount})) return rollback(VN_BACKPRESSURE);
        for (std::uint32_t i = 0; i < acquiredEffectCount; ++i)
            std::move(originalEffectProofs[i]).Consume();
        harken::VoicePool::ConsumePreparedCommit(std::move(originalVoiceProof));
        harken::TimelineArmTable::ConsumePreparedCommit(std::move(originalArmProof));
        engine.params.CommitStagedVoiceBindings(render);
        engine.ledger.BindRender(ledgerSlot, render, harken::VoiceManager::kPlayablePriority);
        PublishVoiceCommandBatch(engine,
            &engine.timelineBatchReservation,
            {engine.playLedBatchScratch.data(), commandCount});
        if (committedOut != nullptr) {
            committedOut->ledgerSlot = ledgerSlot;
            committedOut->monitorSelection = result.monitorSelection;
            committedOut->renderHandle = render;
            committedOut->sourceTerminal = sourceTerminal;
            committedOut->releaseObserver = releaseObserver;
            committedOut->arm = arm;
            committedOut->effectCount = acquiredEffectCount;
            std::copy_n(acquiredEffects.begin(), acquiredEffectCount,
                        committedOut->effects.begin());
            committedOut->commandCount = commandCount;
            std::copy_n(engine.playLedBatchScratch.begin(), commandCount,
                        committedOut->commands.begin());
            committedOut->postSourceTailFrames = postSourceTailFrames;
            committedOut->completionPredictability = completionPredictability;
            committedOut->completionPredicate = completionPredicate;
            committedOut->progressOccurrence =
                progressOccurrence != nullptr ? *progressOccurrence
                                               : harken::OccurrenceToken{};
            committedOut->completionProgressBound = completionProgressBound;
            committedOut->prepared = false;
            committedOut->voiceOwnershipHeld = true;
            committedOut->ledgerOwnershipHeld = true;
            committedOut->armOwnershipHeld = arm.Valid();
            committedOut->effectOwnershipHeld.fill(false);
            for (std::uint32_t effect = 0; effect < acquiredEffectCount;
                 ++effect) {
                committedOut->effectOwnershipHeld[effect] = true;
            }
        }
    }
    auto& observedPath = engine.playbackPaths[static_cast<std::uint32_t>(render)];
    observedPath.voiceInstance = render;
    observedPath.soundId = install.soundId;
    observedPath.outputBusId = install.outputBusId;
    observedPath.AssignPath(input.pathRows);
    observedPath.sendCount = static_cast<std::uint32_t>(input.sends.size());
    std::copy(input.sends.begin(), input.sends.end(), observedPath.sends.begin());
    result.status = VN_OK;
    result.renderHandle = render;
    result.sourceTerminal = sourceTerminal;
    result.releaseObserver = releaseObserver;
    result.armToken = arm;
    result.postSourceTailFrames = postSourceTailFrames;
    result.completionPredictability = completionPredictability;
    result.completionPredicate = completionPredicate;
    if (fixedGroupSource != nullptr) {
        preparedOut->fixedGroupSource = fixedGroupSource;
        fixedGroupSource->source = std::move(pendingGroupSource);
        fixedGroupSource->body = std::move(pendingGroupBody);
        fixedGroupSource->arm = arm;
        fixedGroupSource->release = releaseObserver;
        fixedGroupSource->sourceIdentity = playCommand.payload.play.sourceIdentity;
    }
    return result;
}

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup,
    std::uint16_t groupMemberIndex,
    const harken::WeightSegmentV1* variableWeight,
    harken::EnginePreparedTimelineVoiceStart* preparedOut,
    harken::EnginePreparedTimelineVoiceStart* committedOut,
    harken::EnginePlayableServiceRow* resourceService,
    const harken::EnginePlayableServiceRow* variableWeightService,
    bool pendingImmediateStart,
    bool retainOriginalSingleSource,
    bool retainOriginalQueueSource,
    bool deferInheritedStop,
    harken::VariableReadCutRef* initialVariableCut,
    harken::VariablePlaybackOrder initialVariableOrder,
    bool shareInitialVariableCut,
    std::uint64_t initialVariableAuthoredOffset,
    const harken::MonitorControlCause* selectionCause,
    TimelineVoiceInstallPublication publication,
    const harken::EngineActionPlayScratch* privateScheduleOwner) {
    const LegacyTimelineVoiceInstallProjection projection{install};
    if (projection.Status() != VN_OK) {
        TimelineVoiceInstallResult result;
        result.status = projection.Status();
        return result;
    }
    return InstallTimelineVoiceStart(
        engine, projection.Input(), programGeneration, startFrame,
        parentInstance, playableRoot, progressOccurrence, completionProgram,
        parentGroup, groupMemberIndex, variableWeight, preparedOut,
        committedOut, resourceService, variableWeightService,
        pendingImmediateStart, retainOriginalSingleSource,
        retainOriginalQueueSource, deferInheritedStop, initialVariableCut,
        initialVariableOrder, shareInitialVariableCut, initialVariableAuthoredOffset, selectionCause, publication,
        nullptr, privateScheduleOwner);
}

bool CancelPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept {
    if (prepared == nullptr || !prepared->prepared) {
        return false;
    }
    engine.voiceManager.InvalidateBatch();
    const bool physicalOnly = jointCancellation != nullptr;
    if (physicalOnly && !jointCancellation->HoldsOriginalArm(engine.timelineArms, prepared->arm)) return false;
    if (prepared->initialVariableReadUse.Valid()) {
        if (!engine.variables.CancelPreparedTimelineReadUse(prepared->initialVariableReadUse)) return false;
        prepared->initialVariableReadUse = {};
    }
    if (!engine.ReleaseOriginalQueuePreparationProofs(*prepared)) return false;
    if (!engine.originalSourceSubmissions.CancelBoundPreparation(
            prepared->arm, engine.preparedVoiceCommandBatchProof)) return false;
    bool ok = CancelPreparedAuthoredStop(engine, prepared->inheritedStop);
    if (prepared->completionProgressBound) {
#if defined(HARKEN_TEST_CORE_INJECTION)
        const bool forcedFailure =
            engine.forceTimelineVoiceCommitRollbackUnbindFailureForTest;
        if (forcedFailure) {
            engine.forceTimelineVoiceCommitRollbackUnbindFailureForTest =
                false;
            ok = false;
        } else
#endif
        if (engine.timelineOccurrences.UnbindCompletionProgress(
                prepared->progressOccurrence,
                static_cast<std::uint32_t>(prepared->renderHandle >> 32))) {
            prepared->completionProgressBound = false;
        } else {
            ok = false;
        }
    }
    for (std::uint32_t index = prepared->effectCount;
         index-- > 0;) {
        if (!prepared->effectOwnershipHeld[index]) continue;
        if (engine.effectBank.CancelPrepared(prepared->effects[index])) {
            prepared->effectOwnershipHeld[index] = false;
        } else {
            engine.effectBank.Recycle(prepared->effects[index]);
            prepared->effectOwnershipHeld[index] = false;
        }
    }
    if (prepared->voiceOwnershipHeld) {
        if (engine.originalSourceSubmissions.Find(prepared->arm) == nullptr ||
            engine.originalSourceSubmissions.OriginalVoiceStillCurrent(prepared->arm))
            ReleaseTimelineVoiceBindings(engine, prepared->renderHandle);
        const auto* original = engine.originalSourceSubmissions.Find(prepared->arm);
        const bool disposed = original != nullptr
            ? engine.originalSourceSubmissions.DisposeUnpublishedVoice(prepared->arm)
            : engine.voices.CancelPreparedVoice(prepared->renderHandle) ||
              engine.voices.AbortClaimedVoice(prepared->renderHandle) ||
              !engine.voices.IsAlive(prepared->renderHandle);
        if (disposed) {
            prepared->voiceOwnershipHeld = false;
        } else {
            ok = false;
        }
    }
    if (!prepared->voiceOwnershipHeld) {
        if (!engine.ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnScheduleCohortSourceAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.originalSourceSubmissions.WithdrawUnpublished(prepared->arm)) return false;
        if (prepared->armOwnershipHeld && !physicalOnly) {
            const auto* original = engine.originalSourceSubmissions.OriginalUnpublishedDisposition(prepared->arm);
            using Status = harken::TimelineArmTable::UnparentedUnpublishedSourceRetirement;
            const auto retired = original != nullptr
                ? engine.timelineArms.ConsumeOriginalUnparentedUnpublishedSource(*original) : Status::NotEligible;
            if (retired == Status::Busy) {
                // The authentic unpublished Source is physically gone. Return only
                // its native prepared ledger; the Arm reader still refuses exit.
                if (prepared->ledgerOwnershipHeld &&
                    engine.ledger.CancelPreparedPlayableOwned(prepared->ledgerSlot))
                    prepared->ledgerOwnershipHeld = false;
                return false;
            }
            if (retired == Status::Consumed) {
                prepared->armOwnershipHeld = false;
            } else if (engine.timelineArms.CancelPrepared(prepared->arm)) {
                prepared->armOwnershipHeld = false;
            } else {
                if (DropTimelineArm(
                        engine, prepared->arm,
                        std::max<std::uint64_t>(1u,
                                                engine.mixer.BlocksRendered()))) {
                    prepared->armOwnershipHeld = false;
                } else {
                    ok = false;
                }
            }
        }
    }
    if (prepared->ledgerOwnershipHeld) {
        if (engine.ledger.CancelPreparedPlayableOwned(
                prepared->ledgerSlot)) {
            prepared->ledgerOwnershipHeld = false;
        } else {
            engine.ledger.Release(prepared->ledgerSlot);
            prepared->ledgerOwnershipHeld = false;
        }
    }
    if (!prepared->ledgerOwnershipHeld &&
        !engine.ReturnOriginalCompositeLedgerAfterNativeEnd(prepared->originalQueueSource)) return false;
    if (prepared->sourceTerminal.Valid() && !prepared->voiceOwnershipHeld) {
        ok = ReleaseUnpublishedSourceTerminal(engine, prepared->sourceTerminal) && ok;
    }
    bool effectsHeld = false;
    for (std::uint32_t index = 0; index < prepared->effectCount; ++index) {
        effectsHeld = effectsHeld || prepared->effectOwnershipHeld[index];
    }
    if (physicalOnly) {
        return ok && !prepared->completionProgressBound && !prepared->voiceOwnershipHeld &&
            !prepared->ledgerOwnershipHeld && !prepared->sourceTerminal.Valid() && !effectsHeld;
    }
    if (ok && !prepared->completionProgressBound &&
        !prepared->voiceOwnershipHeld && !prepared->ledgerOwnershipHeld &&
        !prepared->armOwnershipHeld && !effectsHeld) {
        if (engine.voices.ReleaseObserved(prepared->releaseObserver)) {
            (void)engine.ClearOriginalTimelineVoiceInstallIdentity(prepared->renderHandle, prepared->releaseObserver, prepared->arm);
        }
        *prepared = {};
    }
    return ok;
}

bool CommitPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    harken::LogicCommitSequence sequence,
    harken::TimelineArmTable::PreparedCommitProof* armProof,
    bool ownerCancelsOnFailure,
    harken::VoiceLedger::PreparedCommitProof* ledgerProof,
    harken::VoicePool::PreparedCommitProof* voiceProof,
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects>* effectProofs) noexcept {
    const auto releaseEffects = [&]() noexcept {
        if (effectProofs != nullptr) for (auto& proof : *effectProofs) proof.Release();
    };
    if (prepared == nullptr || !prepared->prepared) {
        if (armProof != nullptr) armProof->Release();
        if (ledgerProof != nullptr) ledgerProof->Release();
        if (voiceProof != nullptr) voiceProof->Release();
        releaseEffects();
        return false;
    }
    if ((armProof != nullptr && !armProof->Valid()) ||
        (ledgerProof != nullptr && !ledgerProof->Valid()) ||
        (voiceProof != nullptr && !voiceProof->Valid())) {
        if (armProof != nullptr) armProof->Release();
        if (ledgerProof != nullptr) ledgerProof->Release();
        if (voiceProof != nullptr) voiceProof->Release();
        releaseEffects();
        return false;
    }
    if (effectProofs != nullptr) {
        bool valid = prepared->effectCount <= effectProofs->size();
        for (std::uint32_t i = 0; valid && i < prepared->effectCount; ++i)
            valid = (*effectProofs)[i].Valid();
        if (!valid) {
            if (armProof != nullptr) armProof->Release();
            if (ledgerProof != nullptr) ledgerProof->Release();
            if (voiceProof != nullptr) voiceProof->Release();
            releaseEffects();
            return false;
        }
    }
    const auto rollback = [&]() noexcept {
        if (armProof != nullptr) armProof->Release();
        if (ledgerProof != nullptr) ledgerProof->Release();
        if (voiceProof != nullptr) voiceProof->Release();
        releaseEffects();
        // The registered owner must remove exposure dependencies before Voice.
        // Keep the original prepared or partially consumed capabilities intact.
        if (ownerCancelsOnFailure) return true;
        return CancelPreparedTimelineVoiceStart(engine, prepared);
    };
    if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, *prepared)) {
        (void)rollback();
        return false;
    }
    for (std::uint32_t index = 0;
         index < prepared->effectCount; ++index) {
        if (effectProofs != nullptr) {
            std::move((*effectProofs)[index]).Consume();
        } else if (!engine.effectBank.CommitPrepared(prepared->effects[index])) {
            (void)rollback();
            return false;
        }
    }
    if (ledgerProof != nullptr) {
        harken::VoiceLedger::ConsumePreparedPlayableCommit(std::move(*ledgerProof));
    } else if (engine.HasOriginalCompositeLedgerCommit(*prepared)) {
        const bool consumed = engine.ConsumeOriginalCompositeLedgerCommit(*prepared);
        assert(consumed);
        (void)consumed;
    } else if (engine.HasOriginalSingleLedgerCommit(*prepared)) {
        const bool consumed = engine.ConsumeOriginalSingleLedgerCommit(*prepared);
        assert(consumed);
        (void)consumed;
    } else {
        if (!engine.ledger.CommitPreparedPlayableOwned(prepared->ledgerSlot)) {
            (void)rollback();
            return false;
        }
        engine.ledger.BindRender(prepared->ledgerSlot, prepared->renderHandle, harken::VoiceManager::kPlayablePriority);
    }
    if (voiceProof != nullptr) {
        harken::VoicePool::ConsumePreparedCommit(std::move(*voiceProof));
    } else if (!engine.voices.CommitPreparedVoice(prepared->renderHandle)) {
        (void)rollback();
        return false;
    }
    if (armProof != nullptr) {
        harken::TimelineArmTable::ConsumePreparedCommit(std::move(*armProof));
    } else if (!engine.timelineArms.CommitPrepared(prepared->arm)) {
        (void)rollback();
        return false;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.forceTimelineVoiceCommitRollbackForTest) {
        engine.forceTimelineVoiceCommitRollbackForTest = false;
        (void)rollback();
        return false;
    }
#endif
    auto inherited = prepared->inheritedStop;
    if (!CommitPreparedAuthoredStop(engine, inherited, sequence)) {
        (void)rollback();
        return false;
    }
    prepared->inheritedStopCommitted = prepared->inheritedStop.resourceCount != 0;
    engine.params.CommitStagedVoiceBindings(prepared->renderHandle);
    prepared->prepared = false;
    return true;
}

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept {
    if (prepared == nullptr) return false;
    engine.voiceManager.InvalidateBatch();
    const bool physicalOnly = jointCancellation != nullptr;
    if (physicalOnly && !jointCancellation->HoldsOriginalArm(engine.timelineArms, prepared->arm)) return false;
    const bool retiredSingle = engine.PendingOriginalSingleSourceRetirementMatches(*prepared);
    if (retiredSingle || engine.PendingVariableRetiredSourceMatches(*prepared)) {
        // The original published episode already returned its physical Voice.
        // Its sealed receipt and actual terminal return replace unpublished-only cleanup.
        if (physicalOnly || prepared->prepared ||
            (!retiredSingle && !engine.PendingVariableRetiredSourceMatches(*prepared, true)) ||
            !engine.voices.ReleaseObserved(prepared->releaseObserver)) return false;
        if (retiredSingle && !ReleaseUnpublishedSourceTerminal(engine, prepared->sourceTerminal)) return false;
        if (prepared->initialVariableReadUse.Valid()) {
            if (!engine.variables.CancelPreparedTimelineReadUse(prepared->initialVariableReadUse)) return false;
            prepared->initialVariableReadUse = {};
        }
        if (!engine.ReleaseOriginalQueuePreparationProofs(*prepared)) return false;
        if (prepared->completionProgressBound) {
            if (!engine.timelineOccurrences.UnbindCompletionProgress(prepared->progressOccurrence,
                    static_cast<std::uint32_t>(prepared->renderHandle >> 32))) return false;
            prepared->completionProgressBound = false;
        }
        if (prepared->inheritedStopCommitted) {
            RetireCommittedAuthoredStopResources(engine, prepared->inheritedStop);
            prepared->inheritedStopCommitted = false;
        }
        const auto owner = engine.ledger.OwnerForRender(prepared->renderHandle);
        if (owner.live) {
            if (owner.ledgerSlot != prepared->ledgerSlot) return false;
            ReleaseTimelineVoiceBindings(engine, prepared->renderHandle);
            engine.ledger.Release(owner.ledgerSlot);
        }
        prepared->ledgerOwnershipHeld = false;
        prepared->voiceOwnershipHeld = false;
        // Physical Voice retirement owns the published effects' retire queue.
        prepared->effectOwnershipHeld = {};
        if (prepared->armOwnershipHeld) {
            if (!engine.ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(prepared->arm) ||
                !engine.ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(prepared->arm) ||
                !engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(prepared->arm) ||
                !engine.ReturnScheduleCohortSourceAfterPhysicalRelease(prepared->arm) ||
                !DropTimelineArm(engine, prepared->arm,
                    std::max<std::uint64_t>(1u, engine.mixer.BlocksRendered()))) return false;
            prepared->armOwnershipHeld = false;
        }
        (void)engine.ClearOriginalTimelineVoiceInstallIdentity(prepared->renderHandle,
            prepared->releaseObserver, prepared->arm);
        *prepared = {};
        return true;
    }
    if (prepared->initialVariableReadUse.Valid()) {
        if (!engine.variables.CancelPreparedTimelineReadUse(prepared->initialVariableReadUse)) return false;
        prepared->initialVariableReadUse = {};
    }
    if (!engine.ReleaseOriginalQueuePreparationProofs(*prepared)) return false;
    if (!engine.originalSourceSubmissions.CancelBoundPreparation(
            prepared->arm, engine.preparedVoiceCommandBatchProof)) return false;
    if (prepared->prepared) {
        return CancelPreparedTimelineVoiceStart(engine, prepared, jointCancellation);
    }
    if (prepared->inheritedStopCommitted) {
        RetireCommittedAuthoredStopResources(engine, prepared->inheritedStop);
        prepared->inheritedStopCommitted = false;
    }
    if (prepared->renderHandle == 0 && !prepared->arm.Valid() &&
        prepared->ledgerSlot == UINT32_MAX &&
        !prepared->completionProgressBound && !prepared->sourceTerminal.Valid()) {
        return true;
    }
    if (prepared->completionProgressBound) {
#if defined(HARKEN_TEST_CORE_INJECTION)
        const bool forcedFailure =
            engine.forceTimelineVoiceCommitRollbackUnbindFailureForTest;
        if (forcedFailure) {
            engine.forceTimelineVoiceCommitRollbackUnbindFailureForTest =
                false;
            return false;
        }
#endif
        if (!engine.timelineOccurrences.UnbindCompletionProgress(
                prepared->progressOccurrence,
                static_cast<std::uint32_t>(
                    prepared->renderHandle >> 32))) {
            return false;
        }
        prepared->completionProgressBound = false;
    }
    for (std::uint32_t index = prepared->effectCount; index-- > 0;) {
        if (prepared->effectOwnershipHeld[index]) {
            engine.effectBank.Recycle(prepared->effects[index]);
            prepared->effectOwnershipHeld[index] = false;
        }
    }
    if (prepared->voiceOwnershipHeld) {
        if (engine.originalSourceSubmissions.Find(prepared->arm) == nullptr ||
            engine.originalSourceSubmissions.OriginalVoiceStillCurrent(prepared->arm))
            ReleaseTimelineVoiceBindings(engine, prepared->renderHandle);
        const auto* original = engine.originalSourceSubmissions.Find(prepared->arm);
        const bool disposed = original != nullptr
            ? engine.originalSourceSubmissions.DisposeUnpublishedVoice(prepared->arm)
            : engine.voices.AbortClaimedVoice(prepared->renderHandle) ||
              !engine.voices.IsAlive(prepared->renderHandle);
        if (!disposed) {
            return false;
        }
        prepared->voiceOwnershipHeld = false;
    }
    if (prepared->ledgerOwnershipHeld) {
        engine.ledger.Release(prepared->ledgerSlot);
        prepared->ledgerOwnershipHeld = false;
    }
    if (prepared->armOwnershipHeld) {
        if (!engine.ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(prepared->arm)) return false;
        if (!engine.ReturnScheduleCohortSourceAfterPhysicalRelease(prepared->arm)) return false;
        if (physicalOnly) {
            if (!engine.originalSourceSubmissions.WithdrawUnpublished(prepared->arm)) return false;
        } else {
            if (!engine.originalSourceSubmissions.WithdrawUnpublished(prepared->arm)) return false;
            const auto* original = engine.originalSourceSubmissions.OriginalUnpublishedDisposition(prepared->arm);
            using Status = harken::TimelineArmTable::UnparentedUnpublishedSourceRetirement;
            const auto retired = original != nullptr
                ? engine.timelineArms.ConsumeOriginalUnparentedUnpublishedSource(*original) : Status::NotEligible;
            if (retired == Status::Busy) return false;
            if (retired == Status::Consumed) {
                prepared->armOwnershipHeld = false;
            } else {
                if (!DropTimelineArm(
                        engine, prepared->arm,
                        std::max<std::uint64_t>(1u, engine.mixer.BlocksRendered()))) {
                    return false;
                }
                prepared->armOwnershipHeld = false;
            }
        }
    }
    if (!ReleaseUnpublishedSourceTerminal(engine, prepared->sourceTerminal)) return false;
    bool effectsHeld = false;
    for (std::uint32_t index = 0; index < prepared->effectCount; ++index) {
        effectsHeld = effectsHeld || prepared->effectOwnershipHeld[index];
    }
    if (prepared->completionProgressBound || prepared->voiceOwnershipHeld ||
        prepared->ledgerOwnershipHeld || (!physicalOnly && prepared->armOwnershipHeld) ||
        effectsHeld) {
        return false;
    }
    if (physicalOnly) return true;
    if (engine.voices.ReleaseObserved(prepared->releaseObserver)) {
        (void)engine.ClearOriginalTimelineVoiceInstallIdentity(prepared->renderHandle, prepared->releaseObserver, prepared->arm);
    }
    *prepared = {};
    return true;
}

bool AbortTimelineArm(harken::Engine& engine, harken::TimelineArmToken token,
    const harken::MonitorControlCause* cause) {
    bool newlyCancelled = false;
    if (engine.timelineArms.RequestCancel(token, &newlyCancelled)) {
        if (newlyCancelled && cause != nullptr) {
            const auto render = (static_cast<std::uint64_t>(token.renderGeneration) << 32) | token.renderSlot;
            engine.ledger.RecordMonitorCancellation(render, *cause);
            for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
                const auto* source = engine.sourceTerminals.At(slot);
                if (source == nullptr || !source->occupied || source->render != render ||
                    engine.playableInstances.SourceRetirementEpoch(source->leaf) != source->acceptedEpoch) continue;
                if (!MonitorSourceFinishedIndependently(engine, source->leaf))
                    engine.playableInstances.RecordControlCause(source->leaf, *cause);
            }
        }
        return true;
    }
    harken::ArmState state = harken::ArmState::Free;
    return engine.timelineArms.State(token, &state) &&
           state == harken::ArmState::CancelRequested;
}

struct ResolvedTimelineVoiceInstallSource {
    harken::TimelineVoiceInstallFacts facts{};
    std::uint64_t sourceFrames = 0, loopEndFrame = 0;
    std::span<const harken::PackVoiceBinding*> bindings{};
    std::uint32_t bindingCount = 0;
    const harken::PackEffectPresetSnapshot* effectPresets[harken::kTimelineMaxVoiceEffects]{};
};

harken::PlayableStartStatus ResolveTimelineVoiceInstallSource(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    const harken::PackPartitionLease* leaseOrNull, bool allowDirectActionStream,
    ResolvedTimelineVoiceInstallSource& source,
    const harken::EngineMusicLeaf* music = nullptr) noexcept {
    const auto* musicPath = music ? &music->cut : nullptr;
    if (musicPath && (&musicPath->View() != &cut || !cut.pathCount || !leaseOrNull || !leaseOrNull->leaseToken))
        return harken::PlayableStartStatus::InvalidInput;
    if (!musicPath && cut.pathCount > harken::kPlaybackPathRowCapacity)
        return harken::PlayableStartStatus::Capacity;
    if ((cut.pathCount != 0 && cut.path == nullptr) ||
        (cut.sendCount != 0 && cut.sends == nullptr) ||
        (cut.effectNodeCount != 0 && cut.effectNodes == nullptr) ||
        (cut.effectEdgeCount != 0 && cut.effectEdges == nullptr))
        return harken::PlayableStartStatus::InvalidInput;
    bool streamed = false;
    bool explicitMediaReference = false;
    const bool leased = leaseOrNull != nullptr && leaseOrNull->leaseToken != 0;
    harken::PCMView media{};
    harken::StreamManager::StreamFacts streamFacts{};
    if (leased) {
        // The exact closure decides the source. A Pack range streams through a
        // private file record; resident-only media plays its resident samples.
        harken::PCMRegistry::PackReference reference;
        if (engine.packs.LookupExactClosureReference(
                leaseOrNull->resourceClosureToken, cut.leaf.stableId,
                engine.registry, &reference, nullptr, nullptr, &explicitMediaReference) != VN_OK) {
            return harken::PlayableStartStatus::MediaMismatch;
        }
        const auto range = reference.Range();
        if (range != nullptr) {
            if (!allowDirectActionStream) return harken::PlayableStartStatus::CapabilityUnavailable;
            streamed = true;
            const auto* scope = musicPath ? harken::music::MusicInstallScope::Current() : nullptr;
            const auto* reservation = scope ? scope->Reservation() : nullptr;
            VnResult resolved = VN_OK;
            if (reservation) {
                const auto& request = reservation->Request();
                if (request.resourceClosureToken != leaseOrNull->resourceClosureToken ||
                    !reservation->MatchesRange(range))
                    return harken::PlayableStartStatus::MediaMismatch;
                streamFacts = reservation->Facts();
                source.facts.streamPreparation = reservation->Lease();
            } else {
                // Even an embedded or already opened stream needs a private
                // decoded prefix before a musical clock can start. Only the
                // selected leaves reach this point during initial admission.
                if (auto* probe = harken::detail::ImmediateMediaProbe::For(engine); probe && scope) {
                    probe->cold = true;
                    // For an in-window fixed Play, carry the selected source
                    // through validation to capture its exact startup window.
                    // Cold files still stop at ResolveScheduledStream.
                    if (!probe->initial) return harken::PlayableStartStatus::Backpressure;
                }
                resolved = harken::detail::ResolveScheduledStream(
                    engine, *leaseOrNull, range, &streamFacts, &source.facts.streamPreparation);
            }
            if (resolved == VN_BACKPRESSURE) return harken::PlayableStartStatus::Backpressure;
            if (resolved != VN_OK || (!explicitMediaReference && streamFacts.contentRevision != cut.leaf.contentRevision))
                return harken::PlayableStartStatus::MediaMismatch;
        } else {
            streamed = false;
            media = reference.View();
        }
    } else {
        media = engine.registry.Lookup(cut.leaf.stableId);
    }
    if ((!streamed &&
         (!media.Valid() || (!explicitMediaReference && media.contentRevision != cut.leaf.contentRevision))) ||
        (streamed && engine.streams.WorkerState() !=
                         harken::StreamWorkerState::Ready)) {
        return harken::PlayableStartStatus::MediaMismatch;
    }
    if (cut.spatial.is3DEnabled &&
        (streamed ? streamFacts.channelCount : media.channelCount) > 2) {
        return harken::PlayableStartStatus::InvalidInput;
    }
    if (cut.effectNodeCount > harken::kTimelineMaxVoiceEffects ||
        cut.effectNodeCount > engine.config.fxSlotsPerVoice) return harken::PlayableStartStatus::Capacity;
    auto& voice = source.facts;
    // Registry PCM stays in the registry. Only leased media is copied
    // into capturedMedia, so keep the resolved bounds for positioned starts.
    source.sourceFrames = streamed ? streamFacts.frameCount : media.frames;
    voice.musicPathRows = musicPath ? cut.pathCount : 0;
    voice.streamed = streamed;
    if (streamed) {
        voice.streamFileIndex = streamFacts.fileIndex;
        voice.streamSampleRate = streamFacts.sampleRate;
        voice.streamChannelCount = streamFacts.channelCount;
        voice.streamFlags = streamFacts.flags;
        voice.streamFrameCount = streamFacts.frameCount;
        voice.streamContentRevision = streamFacts.contentRevision;
        voice.streamSourceGeneration = streamFacts.sourceGeneration;
        voice.streamLoopStartFrame = streamFacts.loopStartFrame;
        voice.streamLoopEndFrame =
            streamFacts.loopEndFrame == 0 ? streamFacts.frameCount
                                          : streamFacts.loopEndFrame;
    }
    source.loopEndFrame = streamed ? voice.streamLoopEndFrame : media.LoopEndFrame();
    auto& resolved = source.bindings;
    auto& bindingCount = source.bindingCount;
    if (leaseOrNull != nullptr && leaseOrNull->leaseToken != 0) {
        voice.capturedMedia = media;
        harken::PackPlaybackView playback;
        if (!engine.packComposition.PlaybackViewAtLease(*leaseOrNull, &playback)) {
            return harken::PlayableStartStatus::MediaMismatch;
        }
        if (music) {
            bindingCount = static_cast<std::uint32_t>(music->bindings.size());
            if (!engine.PrepareVoiceBindingResolutionStorage(bindingCount)) return harken::PlayableStartStatus::Capacity;
            resolved = {engine.voiceBindingResolutionScratch.data(), bindingCount};
            std::copy(music->bindings.begin(), music->bindings.end(), resolved.begin());
        } else {
            bindingCount = playback.CollectCutVoiceBindings(cut.path, cut.pathCount, nullptr, 0);
            if (!engine.PrepareVoiceBindingResolutionStorage(bindingCount)) return harken::PlayableStartStatus::Capacity;
            resolved = {engine.voiceBindingResolutionScratch.data(), bindingCount};
            if (playback.CollectCutVoiceBindings(cut.path, cut.pathCount, resolved.data(), bindingCount) != bindingCount)
                return harken::PlayableStartStatus::InvalidInput;
        }
        for (std::uint32_t index = 0; index < cut.effectNodeCount; ++index) {
            const auto& node = cut.effectNodes[index];
            if (node.presetId == VnObjectId{}) continue;
            source.effectPresets[index] = playback.ResolveEffectPreset(node.presetId);
            if (source.effectPresets[index] == nullptr)
                return harken::PlayableStartStatus::InvalidInput;
        }
    } else {
        SnapshotVoiceBindingCatalog(engine, cut);
        const auto catalogCount = static_cast<std::uint32_t>(engine.voiceBindingCatalogScratch.size());
        resolved = engine.voiceBindingResolutionScratch;
        bindingCount = harken::CollectCutVoiceBindings(cut.path, cut.pathCount,
            engine.voiceBindingCatalogScratch.data(), catalogCount, resolved.data(), static_cast<std::uint32_t>(resolved.size()));
        if (bindingCount > resolved.size()) return harken::PlayableStartStatus::Capacity;
        resolved = resolved.first(bindingCount);
    }
    for (std::uint32_t index = 0; index < bindingCount; ++index)
        if (resolved[index] == nullptr) return harken::PlayableStartStatus::InvalidInput;
    voice.soundId = cut.leaf.stableId;
#if HARKEN_ENGINE_DEV
    voice.monitorContent = harken::MakeMonitorContentIdentity({}, cut.world, cut.leaf);
    for (std::uint32_t index = 0; index < cut.pathCount; ++index) {
        const auto& path = cut.path[index];
        if (path.rowKind == harken::ResolvedPlayablePathRowKindV1::Occurrence &&
            path.clipId != VnObjectId{}) {
            voice.monitorOccurrence = {0, path.clipId, 0, path.stableOccurrenceOrdinal, true};
        }
    }
#endif
    voice.outputBusId =
        cut.outputBusRef == VnObjectId{} ? VN_BUS_MASTER : cut.outputBusRef;
    const float volume = cut.volumeDb;
    const double pitch = std::pow(
        2.0, static_cast<double>(cut.pitchCents) / 1200.0);
    if (!std::isfinite(cut.outputBusVolumeDb) ||
        !std::isfinite(volume) || !std::isfinite(pitch) || pitch <= 0.0 ||
        !harken::IsValidAuthoredSpreadPercent(cut.spatial.spread) ||
        !engine.buses.FindRef(voice.outputBusId).Valid()) {
        return harken::PlayableStartStatus::InvalidInput;
    }
    if (!VolumeStagesConvertible(volume, cut.outputBusVolumeDb)) {
        return harken::PlayableStartStatus::InvalidInput;
    }
    voice.volumeDb = volume;
    voice.outputBusVolumeDb = cut.outputBusVolumeDb;
    voice.pitchRatio = static_cast<float>(pitch);
    voice.pan = cut.spatial.panning;
    voice.spread =
        harken::AuthoredSpreadPercentToRuntimeWidth(cut.spatial.spread);
    voice.spatializationMix = cut.spatial.spatializationMix;
    voice.attenuationDistanceScaling =
        cut.spatial.attenuationDistanceScaling;
    voice.attenuationId = cut.spatial.attenuationRef;
    voice.loopCount = cut.loopCount;
    if (streamed && cut.loopCount == 1u && cut.pathCount >= 2) {
        const auto& parent = cut.path[cut.pathCount - 2];
        voice.timelineResync = parent.rowKind == harken::ResolvedPlayablePathRowKindV1::Occurrence &&
            parent.contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Track;
    }
    voice.spatialized = cut.spatial.is3DEnabled;
    voice.attenuationResolved = cut.spatial.attenuationRef != VnObjectId{};
    return harken::PlayableStartStatus::Accepted;
}

harken::PlayableStartStatus PopulateTimelineVoiceInstallColumns(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    const ResolvedTimelineVoiceInstallSource& source,
    std::span<harken::TimelineVoiceBindingInstall> bindings,
    std::span<harken::PlaybackPathRow> path,
    std::span<harken::TimelineVoiceSendInstall> sends,
    std::span<harken::TimelineVoiceEffectInstall> effects) noexcept {
    for (std::uint32_t index = 0; index < source.bindingCount; ++index) {
        const auto& binding = *source.bindings[index];
        auto& row = bindings[index];
        row.objectId = binding.objectId;
        row.bindingId = binding.bindingId;
        row.curve = binding.curve;
        row.revision = binding.revision;
        row.transitionMs = binding.descriptor.transitionMs;
        row.targetId = binding.descriptor.targetId;
        row.variableId = binding.descriptor.variableId;
    }
    for (std::uint32_t index = 0; index < cut.pathCount; ++index) {
        const auto& resolved = cut.path[index];
        path[index] = {resolved.stableId, resolved.stableOccurrenceOrdinal,
                      resolved.rowKind, resolved.contentPropertyKind,
                      resolved.programSemanticFingerprint, resolved.source};
    }
    for (std::uint32_t index = 0; index < cut.sendCount; ++index) {
        sends[index].targetBusId = cut.sends[index].targetBusId;
        sends[index].levelDb = cut.sends[index].sendLevel;
        if (!engine.buses.FindRef(sends[index].targetBusId).Valid()) {
            return harken::PlayableStartStatus::InvalidInput;
        }
    }
    for (std::uint32_t index = 0; index < cut.effectNodeCount; ++index) {
        harken::EffectNodeV1 node = cut.effectNodes[index];
        if (node.presetId != VnObjectId{}) {
            const auto* preset = source.effectPresets[index];
            if (preset == nullptr || preset->presetId != node.presetId)
                return harken::PlayableStartStatus::InvalidInput;
            node.effectType = preset->effectType;
            node.paramCount = static_cast<std::uint32_t>(preset->parameters.size());
            node.params = preset->parameters.data();
        }
        const harken::EffectRegistryRow* effect =
            harken::FindEffectRow(node.effectType);
        if (effect == nullptr || (node.flags & ~1u) != 0 || node.paramCount != effect->paramCount ||
            (node.paramCount != 0 && node.params == nullptr) ||
            effect->descriptorSize >
                harken::kTimelineMaxEffectDescriptorBytes ||
            (index != 0 &&
             (cut.effectEdgeCount != cut.effectNodeCount - 1u ||
              cut.effectEdges[index - 1].fromNodeId !=
                  cut.effectNodes[index - 1].nodeId ||
              cut.effectEdges[index - 1].toNodeId != node.nodeId))) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        harken::TimelineVoiceEffectInstall& install = effects[index];
        install.slot = index;
        install.type = node.effectType;
        install.descriptorSize = effect->descriptorSize;
        install.flags = node.flags;
        VnEffectDesc header{};
        header.structSize = effect->descriptorSize;
        header.effectId = node.effectId;
        std::memcpy(install.descriptor, &header, sizeof(header));
        for (std::uint32_t parameter = 0;
             parameter < node.paramCount; ++parameter) {
            std::memcpy(
                install.descriptor + sizeof(header) +
                    parameter * sizeof(float),
                &node.params[parameter].valueBits, sizeof(float));
        }
    }
    if (cut.effectNodeCount > 1 &&
        cut.effectEdgeCount != cut.effectNodeCount - 1u) {
        return harken::PlayableStartStatus::CapabilityUnavailable;
    }
    return harken::PlayableStartStatus::Accepted;
}

harken::PlayableStartStatus BuildTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineVoiceInstallDesc* out,
    const harken::PackPartitionLease* leaseOrNull,
    bool allowDirectActionStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept {
    if (out == nullptr) return harken::PlayableStartStatus::InvalidInput;
    ResolvedTimelineVoiceInstallSource source;
    const auto resolved = ResolveTimelineVoiceInstallSource(
        engine, cut, leaseOrNull, allowDirectActionStream, source);
    if (resolved != harken::PlayableStartStatus::Accepted) return resolved;
    if (preparedCapture != nullptr) {
        const auto filled = harken::CapturedTimelineVoiceInstallBuilder::Fill(source.bindingCount,
            cut.pathCount, cut.sendCount, cut.effectNodeCount,
            [&](auto& facts, auto bindings, auto path, auto sends, auto effects) noexcept {
                facts = source.facts;
                return PopulateTimelineVoiceInstallColumns(engine, cut, source, bindings, path, sends, effects);
            }, preparedCapture);
        if (filled != harken::PlayableStartStatus::Accepted) return filled;
        const auto input = preparedCapture->Input();
        auto voice = CopyTimelineVoiceInstallFacts<harken::TimelineVoiceInstallDesc>(*input.facts);
        voice.bindings = input.bindings;
        voice.bindingCount = static_cast<std::uint32_t>(input.bindings.size());
        voice.sends = input.sends;
        voice.sendCount = static_cast<std::uint32_t>(input.sends.size());
        voice.playbackPath.rowCount = static_cast<std::uint32_t>(input.pathRows.size());
        std::copy(input.pathRows.begin(), input.pathRows.end(), voice.playbackPath.rows);
        voice.effectCount = static_cast<std::uint32_t>(input.effects.size());
        std::copy(input.effects.begin(), input.effects.end(), voice.effects);
        *out = std::move(voice);
        return harken::PlayableStartStatus::Accepted;
    }
    try {
        auto voice = CopyTimelineVoiceInstallFacts<harken::TimelineVoiceInstallDesc>(source.facts);
        voice.bindingCount = source.bindingCount;
        voice.playbackPath.rowCount = cut.pathCount;
        voice.effectCount = cut.effectNodeCount;
        std::vector<harken::TimelineVoiceBindingInstall> bindings(source.bindingCount);
        std::vector<harken::TimelineVoiceSendInstall> sends(cut.sendCount);
        const auto populated = PopulateTimelineVoiceInstallColumns(engine, cut, source,
            bindings, {voice.playbackPath.rows, cut.pathCount},
            sends, {voice.effects, voice.effectCount});
        if (populated != harken::PlayableStartStatus::Accepted) return populated;
        voice.SetBindings(std::move(bindings));
        voice.SetSends(std::move(sends));
        *out = std::move(voice);
        return harken::PlayableStartStatus::Accepted;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return harken::PlayableStartStatus::Capacity;
    }
}

harken::PlayableStartStatus CaptureTimelineVoiceInstallFromCut(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    const harken::PackPartitionLease* leaseOrNull, bool allowDirectActionStream,
    harken::TimelineSemanticTarget finalTarget,
    harken::CapturedTimelineVoiceInstall* out,
    std::uint64_t authoredDurationFrames,
    std::uint64_t sourceOutputOffsetFrames, bool timelineClip,
    const harken::EngineMusicLeaf* music, std::uint64_t soundStartFrame) noexcept {
    const auto* musicPath = music ? &music->cut : nullptr;
    const auto* musicSource = music ? &music->planned.need.source : nullptr;
    if (out == nullptr || harken::memguard::IsAudioTagged())
        return harken::PlayableStartStatus::InvalidInput;
    ResolvedTimelineVoiceInstallSource source;
    const auto resolved = ResolveTimelineVoiceInstallSource(
        engine, cut, leaseOrNull, allowDirectActionStream, source, music);
    if (resolved != harken::PlayableStartStatus::Accepted) return resolved;
    if (soundStartFrame) {
        auto& facts = source.facts;
        if (musicSource || soundStartFrame >= source.sourceFrames)
            return harken::PlayableStartStatus::InvalidInput;
        facts.sourceStartFrame = soundStartFrame;
        // Like a seek into the outro, start on the final traversal.
        if (soundStartFrame >= source.loopEndFrame) facts.loopCount = 1;
    }
    if (musicSource) {
        auto& facts = source.facts;
        const auto frames = facts.streamed ? facts.streamFrameCount : facts.capturedMedia.frames;
        const auto rate = facts.streamed ? facts.streamSampleRate : facts.capturedMedia.sampleRate;
        const auto loopStart = facts.streamed ? facts.streamLoopStartFrame : facts.capturedMedia.loop.startFrame;
        const auto loopEnd = facts.streamed ? facts.streamLoopEndFrame : facts.capturedMedia.LoopEndFrame();
        if (!musicPath || sourceOutputOffsetFrames || musicSource->pcmFrameCount != frames ||
            musicSource->sourceRate != rate || musicSource->mixRate != engine.config.mixRate.SampleRate() ||
            musicSource->sourceStartFrame >= frames || musicSource->loopStartFrame != loopStart ||
            musicSource->loopEndFrame != loopEnd || musicSource->pitchRatio != facts.pitchRatio)
            return harken::PlayableStartStatus::MediaMismatch;
        // Locate already mapped the elapsed output interval and loop crossings.
        facts.sourceStartFrame = musicSource->sourceStartFrame;
        facts.sourcePhase = musicSource->sourcePhase;
        facts.loopCount = musicSource->loopCount;
    }
    return harken::CapturedTimelineVoiceInstallBuilder::Build(source.bindingCount,
        cut.pathCount, cut.sendCount, cut.effectNodeCount,
        [&](auto& facts, auto bindings, auto path, auto sends, auto effects) noexcept {
            facts = source.facts;
            facts.target = finalTarget;
            facts.authoredDurationFrames = authoredDurationFrames;
            facts.sourceOutputOffsetFrames = sourceOutputOffsetFrames;
            if (musicSource) facts.timelineResync = false;
            else facts.timelineResync |= timelineClip && facts.streamed && facts.loopCount == 1u;
            return PopulateTimelineVoiceInstallColumns(
                engine, cut, source, bindings, path, sends, effects);
        }, out);
}

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept {
    if (out == nullptr || materialized.selectionCount == 0 ||
        engine.playablePropertyCutScratch.Resolve(
            world, root, materialized.selectedOrdinals.data(),
            materialized.selectionCount, materialized.pathTrackIds.data()) !=
            harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        return harken::PlayableStartStatus::InvalidInput;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    if (!SamePlayableRef(cut.leaf, materialized.leaf))
        return harken::PlayableStartStatus::InvalidInput;
    PreparedScheduleLeafStart candidate{};
    candidate.leaf = cut.leaf;
    candidate.frontierPolicyIndex = materialized.frontierPolicyIndex;
    candidate.startOffsetFrames = materialized.startOffsetFrames;
    candidate.endOffsetFrames = materialized.endOffsetFrames;
    candidate.occurrenceOrdinal =
        materialized.selectedOrdinals[materialized.selectionCount - 1u];
    const harken::PlayableStartStatus voiceStatus =
        BuildTimelineVoiceInstallFromCut(engine, cut, &candidate.voice,
                                         nullptr, allowRegisteredStream, preparedCapture);
    if (voiceStatus != harken::PlayableStartStatus::Accepted) {
        return voiceStatus;
    }
    candidate.voice.sourceOutputOffsetFrames = materialized.sourceOutputOffsetFrames;
    candidate.voice.authoredDurationFrames =
        materialized.endOffsetFrames == UINT64_MAX
            ? UINT64_MAX
            : materialized.endOffsetFrames -
                  materialized.startOffsetFrames;
    *out = candidate;
    return harken::PlayableStartStatus::Accepted;
}

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease& packLease,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept {
    if (out == nullptr || materialized.selectionCount == 0 ||
        engine.playablePropertyCutScratch.Resolve(
            world, root, materialized.selectedOrdinals.data(),
            materialized.selectionCount, materialized.pathTrackIds.data()) !=
            harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        return harken::PlayableStartStatus::InvalidInput;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    if (!SamePlayableRef(cut.leaf, materialized.leaf))
        return harken::PlayableStartStatus::InvalidInput;
    PreparedScheduleLeafStart candidate{};
    candidate.leaf = cut.leaf;
    candidate.frontierPolicyIndex = materialized.frontierPolicyIndex;
    candidate.startOffsetFrames = materialized.startOffsetFrames;
    candidate.endOffsetFrames = materialized.endOffsetFrames;
    candidate.occurrenceOrdinal =
        materialized.selectedOrdinals[materialized.selectionCount - 1u];
    const harken::PlayableStartStatus voiceStatus =
        BuildTimelineVoiceInstallFromCut(engine, cut, &candidate.voice,
                                         &packLease, allowRegisteredStream, preparedCapture);
    if (voiceStatus != harken::PlayableStartStatus::Accepted) {
        return voiceStatus;
    }
    candidate.voice.sourceOutputOffsetFrames = materialized.sourceOutputOffsetFrames;
    candidate.voice.authoredDurationFrames =
        materialized.endOffsetFrames == UINT64_MAX
            ? UINT64_MAX
            : materialized.endOffsetFrames -
                  materialized.startOffsetFrames;
    *out = candidate;
    return harken::PlayableStartStatus::Accepted;
}

bool MaterializeVariableControlDiscreteLeafSchedule(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* targetSchedule,
    std::uint32_t targetCapacity) noexcept {
    if (targetSchedule == nullptr) {
        return false;
    }
    const auto* selectedChild = FindQueueChild(program, childStableOrdinal);
    if (selectedChild != nullptr && selectedChild->playable.kind == harken::PlayableKindV1::Container)
        return false;
    const bool packVariableControl =
        !row.variableControlWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0;
    if (packVariableControl) {
        const auto status = MaterializeVariableControlSoundChildSchedule(
            row.Invocation().packPlaybackView, program, childStableOrdinal,
            engine.config.mixRate.SampleRate(), targetSchedule);
        if ((status != ScheduleMaterializeStatus::Ok &&
             status != ScheduleMaterializeStatus::ZeroWork) ||
            (targetSchedule->leafCount == 0 &&
             !targetSchedule->hasZeroWorkCompletion) ||
            targetSchedule->leafCount > targetCapacity ||
            targetSchedule->leafCount > engine.config.maxKnownScheduleLeaves) {
            return false;
        }
        return true;
    }
    const harken::PlayableWorldViewV1 world =
        row.variableControlWorldUsesCurrentAuthority
            ? engine.variables.CurrentPlayableWorld()
            : row.VariableControlWorld();
    if (selectedChild != nullptr && selectedChild->playable.kind == harken::PlayableKindV1::Segment) {
        const auto segment = FindSegmentSchedule(world, selectedChild->playable);
        // Musical repetition belongs to the native schedule owner, never a flat leaf list.
        if (segment != nullptr && UsesMusicTimeline(world, *segment)) return false;
    }
    const auto status = MaterializeContainerChildSchedule(
        world, program, childStableOrdinal,
        engine.config.mixRate.SampleRate(), targetSchedule);
    if (world.generation != row.Invocation().worldGeneration ||
        (status != ScheduleMaterializeStatus::Ok &&
         status != ScheduleMaterializeStatus::ZeroWork) ||
        (targetSchedule->leafCount == 0 &&
         !targetSchedule->hasZeroWorkCompletion) ||
        targetSchedule->leafCount > targetCapacity ||
        targetSchedule->leafCount > engine.config.maxKnownScheduleLeaves) {
        return false;
    }
    return true;
}

harken::PlayableStartStatus PreflightScheduleLeafStarts(
    harken::Engine& engine, const PreparedScheduleLeafStart* leaves,
    std::uint32_t leafCount, std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity, bool useImmediateLane) noexcept {
    if (leaves == nullptr) return harken::PlayableStartStatus::Capacity;
    return PreflightScheduleLeafStartsImpl(engine,
        [&](std::uint32_t index) { return ScheduleLeafStartBorrow{leaves[index]}; },
        [&](std::uint32_t index) {
            return std::span{leaves[index].voice.effects}.first(leaves[index].voice.effectCount);
        },
        leafCount, baseStartFrame, leafCapacity, useImmediateLane);
}

harken::PlayableStartStatus PreflightCapturedScheduleLeafStarts(
    harken::Engine& engine, const MaterializedScheduleSet& materialized,
    std::span<const harken::CapturedTimelineVoiceInstall> captures,
    std::uint64_t baseStartFrame, bool useImmediateLane) noexcept {
    if (captures.size() != materialized.leafCount)
        return harken::PlayableStartStatus::InvalidInput;
    return PreflightScheduleLeafStartsImpl(engine,
        [&](std::uint32_t index) {
            return ScheduleLeafStartBorrow{materialized.leaves[index], captures[index]};
        }, [&](std::uint32_t index) { return captures[index].Input().effects; },
        materialized.leafCount, baseStartFrame, 0, useImmediateLane);
}

bool CanResetImmediateActionPlayScratchResourcesExceptParentLinks(
    const harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || scratch->queueCurrentStartTransactions.Valid() ||
        !scratch->queueCurrentDeferredStarts.empty() || scratch->packLeaseOwned ||
        scratch->storage.originalPackLease.Valid() ||
        scratch->privateInitialVcPageCohort.sequence != 0 ||
        std::any_of(scratch->privateInitialVcPageCohort.sides.begin(),
            scratch->privateInitialVcPageCohort.sides.end(),
            [](const auto& side) noexcept { return side.Valid(); }) ||
        scratch->privateInitialVcPageCohort.PageTransferHeld(scratch->frontierPreparedPrimary) ||
        scratch->privateInitialVcPageCohort.LaneTransferHeld() ||
        scratch->privateInitialVcPageCohort.lanePrimary.Exact() ||
        std::any_of(scratch->privateInitialVcPageCohort.laneSides.begin(),
            scratch->privateInitialVcPageCohort.laneSides.end(),
            [](const auto& side) noexcept { return side.Exact(); }) ||
        scratch->frontierPreparedPrimary.Valid() || scratch->initialQueueSignalAdmission != nullptr ||
        scratch->variableControlDiscreteDecisionOwnerContext.ticketCommitProof.Valid() ||
        scratch->variableControlContinuousDecisionOwnerContext.ticketCommitProof.Valid() ||
        scratch->variableControlOwnerContext.commitProof.Valid() ||
        scratch->variableControlOwnerContext.serviceCommitProof.Valid() ||
        scratch->playableTreeExecutor.ContainerCommitProofsHeld() ||
        scratch->playableTreeExecutor.InstanceCommitProofsHeld() ||
        scratch->storage.initialVcRetirementProof.Valid() ||
        scratch->VoiceOwnerCommitProofsHeld() ||
        scratch->storage.ordinaryDeferredRollback.active ||
        scratch->storage.ordinaryDeferredRollback.fault ||
        scratch->storage.deferredContainerOwner.active ||
        scratch->storage.deferredContainerOwner.fault) return false;
    return true;
}

} // namespace harken_api
