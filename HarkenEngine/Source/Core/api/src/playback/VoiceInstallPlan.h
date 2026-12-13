#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "ChildHandoff.h"
#include "PreparationContracts.h"

namespace harken_api {

class AdmittedCommandWriter;

struct PreparedFilterSection {
    bool enabled = false;
    float cutoffHz = 0.0f;
    harken::BiquadCoeffs coeffs{};
};

bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count);

bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count);

bool PrepareVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands,
    harken::CommandQueue::PreparedBatchDispositionReceipt* disposition = nullptr,
    bool prepareActivity = true) noexcept;

void PublishVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands) noexcept;

struct TimelineVoiceInstallResult {
    harken::EngineMonitorSelection monitorSelection{};
    VnResult status = VN_INVALID_ARG;
    VnVoiceHandle renderHandle = 0;
    harken::SourceTerminalToken sourceTerminal{};
    harken::VoiceReleaseObserver releaseObserver{};
    harken::TimelineArmToken armToken{};
    std::uint32_t postSourceTailFrames = 0;
    harken::CompletionPredictability completionPredictability =
        harken::CompletionPredictability::SignalOnly;
    harken::KnownCompletionPredicateV1 completionPredicate{};
    bool emptySource = false;
};

VnResult ValidateTimelineVoiceInstallInputShape(
    const harken::TimelineVoiceInstallInput& input) noexcept;

VnResult ValidateLegacyTimelineVoiceInstallCounts(
    const harken::TimelineVoiceInstallDesc& source) noexcept;

template<class Destination, class Source>
Destination CopyTimelineVoiceInstallFacts(const Source& source) noexcept {
    Destination facts{};
    facts.monitorContent = source.monitorContent;
    facts.monitorOccurrence = source.monitorOccurrence;
    facts.capturedMedia = source.capturedMedia;
    facts.streamed = source.streamed;
    facts.streamFileIndex = source.streamFileIndex;
    facts.streamSampleRate = source.streamSampleRate;
    facts.streamChannelCount = source.streamChannelCount;
    facts.streamFlags = source.streamFlags;
    facts.streamFrameCount = source.streamFrameCount;
    facts.streamContentRevision = source.streamContentRevision;
    facts.streamSourceGeneration = source.streamSourceGeneration;
    facts.streamPreparation = source.streamPreparation;
    facts.streamLoopStartFrame = source.streamLoopStartFrame;
    facts.streamLoopEndFrame = source.streamLoopEndFrame;
    facts.timelineResync = source.timelineResync;
    facts.soundId = source.soundId;
    facts.outputBusId = source.outputBusId;
    facts.sourceStartFrame = source.sourceStartFrame;
    facts.sourcePhase = source.sourcePhase;
    facts.sourceOutputOffsetFrames = source.sourceOutputOffsetFrames;
    facts.authoredDurationFrames = source.authoredDurationFrames;
    facts.volumeDb = source.volumeDb;
    facts.outputBusVolumeDb = source.outputBusVolumeDb;
    facts.pitchRatio = source.pitchRatio;
    facts.pan = source.pan;
    facts.spread = source.spread;
    facts.spatializationMix = source.spatializationMix;
    facts.attenuationDistanceScaling = source.attenuationDistanceScaling;
    facts.attenuationId = source.attenuationId;
    facts.loopCount = source.loopCount;
    facts.spatialized = source.spatialized;
    facts.attenuationResolved = source.attenuationResolved;
    facts.target = source.target;
    return facts;
}

class LegacyTimelineVoiceInstallProjection final {
public:
    explicit LegacyTimelineVoiceInstallProjection(
        const harken::TimelineVoiceInstallDesc& source) noexcept {
        status_ = ValidateLegacyTimelineVoiceInstallCounts(source);
        if (status_ != VN_OK) return;
        facts_ = CopyTimelineVoiceInstallFacts<harken::TimelineVoiceInstallFacts>(source);
        input_ = {&facts_, source.bindings.first(source.bindingCount),
            {source.playbackPath.rows, source.playbackPath.rowCount},
            source.sends.first(source.sendCount), {source.effects, source.effectCount}};
    }

    LegacyTimelineVoiceInstallProjection(const LegacyTimelineVoiceInstallProjection&) = delete;
    LegacyTimelineVoiceInstallProjection& operator=(const LegacyTimelineVoiceInstallProjection&) = delete;
    LegacyTimelineVoiceInstallProjection(LegacyTimelineVoiceInstallProjection&&) = delete;
    LegacyTimelineVoiceInstallProjection& operator=(LegacyTimelineVoiceInstallProjection&&) = delete;

    VnResult Status() const noexcept { return status_; }
    const harken::TimelineVoiceInstallInput& Input() const & noexcept {
        assert(status_ == VN_OK);
        return input_;
    }
    const harken::TimelineVoiceInstallInput& Input() const && = delete;

private:
    harken::TimelineVoiceInstallFacts facts_{};
    harken::TimelineVoiceInstallInput input_{};
    VnResult status_ = VN_INVALID_CONFIG;
};

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallInput& input,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::TimelineVoiceInstallDesc& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

harken::PlayableStartStatus CaptureTimelineVoiceInstall(
    const harken::CapturedTimelineVoiceInstall& source,
    harken::CapturedTimelineVoiceInstall* out, bool preparedBacking = false) noexcept;

template<class Source>
harken::PlayableStartStatus PrepareNativeVoiceCapture(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch, bool successor,
    std::uint32_t index, const Source& source,
    harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput** out) noexcept {
    if (out == nullptr) return harken::PlayableStartStatus::InvalidInput;
    *out = nullptr;
    auto& side = successor ? scratch.queueSuccessorVoiceStarts : scratch.voiceStarts;
    if (index >= side.size()) return harken::PlayableStartStatus::Capacity;
    const bool borrowed = successor ? scratch.successorNativeBorrowed : scratch.currentNativeBorrowed;
    if (!side.ConstructCaptures([&]() noexcept {
            return !borrowed && engine.AllowNativeBackingAllocation();
        })) return harken::PlayableStartStatus::Backpressure;
    auto captures = side.Captures();
    const auto status = CaptureTimelineVoiceInstall(source, &captures[index].voice, borrowed);
    if (status == harken::PlayableStartStatus::Accepted) *out = &captures[index];
    return status;
}

// A call-scoped legacy projection keeps its facts alive for every borrowed input.
class RetainedTimelineVoiceInstallBorrow final {
public:
    RetainedTimelineVoiceInstallBorrow(
        const harken::CapturedTimelineVoiceInstall* captured,
        const harken::TimelineVoiceInstallDesc* legacy) noexcept {
        if (captured != nullptr) {
            if (!captured->Valid()) return;
            input_ = captured->Input();
            status_ = ValidateTimelineVoiceInstallInputShape(input_);
        } else if (legacy != nullptr) {
            legacy_.emplace(*legacy);
            status_ = legacy_->Status();
            if (status_ == VN_OK) input_ = legacy_->Input();
        }
    }

    explicit RetainedTimelineVoiceInstallBorrow(
        const harken::Engine& engine,
        const harken::EnginePlayableServiceRow& row,
        const harken::CapturedTimelineVoiceInstall* member = nullptr,
        std::uint32_t scheduleIndex = 0) noexcept
        : RetainedTimelineVoiceInstallBorrow(
              row.usesCapturedScheduleVoices && member != nullptr ? nullptr
                  : member != nullptr ? member : engine.ResolvePlayableServiceVoice(row, scheduleIndex),
              nullptr) {}

    RetainedTimelineVoiceInstallBorrow(const RetainedTimelineVoiceInstallBorrow&) = delete;
    RetainedTimelineVoiceInstallBorrow& operator=(const RetainedTimelineVoiceInstallBorrow&) = delete;
    RetainedTimelineVoiceInstallBorrow(RetainedTimelineVoiceInstallBorrow&&) = delete;
    RetainedTimelineVoiceInstallBorrow& operator=(RetainedTimelineVoiceInstallBorrow&&) = delete;

    VnResult Status() const noexcept { return status_; }
    const harken::TimelineVoiceInstallInput& Input() const & noexcept {
        assert(status_ == VN_OK);
        return input_;
    }
    const harken::TimelineVoiceInstallInput& Input() const && = delete;

private:
    std::optional<LegacyTimelineVoiceInstallProjection> legacy_;
    harken::TimelineVoiceInstallInput input_{};
    VnResult status_ = VN_DEVICE_ERROR;
};

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallInput& input, std::uint32_t* out) noexcept;

VnResult TimelineVoiceStartCommandBudget(
    const harken::TimelineVoiceInstallDesc& install, std::uint32_t* out) noexcept;

bool InitialSourceInputEligible(const harken::TimelineVoiceInstallInput& input) noexcept;

harken::KnownCompletionFactsV1 CompletionFactsForVoice(
    const harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    const harken::PCMView& media) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept;

VnResult PreflightTimelineVoiceStart(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept;

bool AddVariableControlChildWeight(harken::EnginePlayableServiceRow& row,
    std::uint32_t ordinal, float gain, const harken::ContainerProgramViewV3& program,
    std::uint64_t onset, harken::BankVersionToken bank) noexcept;

bool CaptureVariableBranchWeight(const harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& branch, harken::WeightSegmentV1* weight,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

enum class TimelineVoiceInstallPublication : std::uint8_t {
    Default,
    OnInstallation
};

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EnginePlayableServiceRow* directSoundPreparationOwner = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr,
    harken::EngineScheduleCohortSource* fixedGroupSource = nullptr,
    const harken::EngineActionPlayScratch* pendingNativeOwner = nullptr);

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, std::uint64_t startFrame,
    harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot,
    const harken::OccurrenceToken* progressOccurrence,
    const harken::PlayableProgramKey* completionProgram,
    harken::ParentAudioGroupRef parentGroup = {},
    std::uint16_t groupMemberIndex = UINT16_MAX,
    const harken::WeightSegmentV1* variableWeight = nullptr,
    harken::EnginePreparedTimelineVoiceStart* preparedOut = nullptr,
    harken::EnginePreparedTimelineVoiceStart* committedOut = nullptr,
    harken::EnginePlayableServiceRow* resourceService = nullptr,
    const harken::EnginePlayableServiceRow* variableWeightService = nullptr,
    bool pendingImmediateStart = false,
    bool retainOriginalSingleSource = false,
    bool retainOriginalQueueSource = false,
    bool deferInheritedStop = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    bool shareInitialVariableCut = false,
    std::uint64_t initialVariableAuthoredOffset = 0,
    const harken::MonitorControlCause* selectionCause = nullptr,
    TimelineVoiceInstallPublication publication = TimelineVoiceInstallPublication::Default,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr);

bool CancelPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept;

bool CommitPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    harken::LogicCommitSequence sequence,
    harken::TimelineArmTable::PreparedCommitProof* armProof,
    bool ownerCancelsOnFailure,
    harken::VoiceLedger::PreparedCommitProof* ledgerProof,
    harken::VoicePool::PreparedCommitProof* voiceProof,
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects>* effectProofs) noexcept;

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept;

bool AbortTimelineArm(harken::Engine& engine, harken::TimelineArmToken token,
    const harken::MonitorControlCause* cause);

enum class QueueCancellationLeaseStatus : std::uint8_t {
    Clear,
    Deferred,
    Failed,
};

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool PrepareInheritedAuthoredStopDecision(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine) noexcept;

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine,
    harken::QueueScheduleShape shape) noexcept;

bool CancelQueueProgramBank(harken::Engine& engine,
    harken::EngineQueueProgramBank*& bank) noexcept;

enum class QueueUnplacedCreditStatus : std::uint8_t {
    Reserved, Invalid, Capacity
};

harken::ProgramView* FreezeQueueProgram(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank, harken::ProgramView& source) noexcept;

struct NativeScheduleTransitionPreparation;

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

bool CancelNativeScheduleTransition(NativeScheduleTransitionPreparation&) noexcept;

void DelegateNativeScheduleTransitionCancellation(NativeScheduleTransitionPreparation&) noexcept;

bool NativeScheduleTransitionCancellationComplete(const NativeScheduleTransitionPreparation&) noexcept;

} // namespace harken_api
