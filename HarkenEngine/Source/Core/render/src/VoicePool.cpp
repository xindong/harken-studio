#include "harken/render/VoicePool.h"
#include "harken/media/DeferredStreamBatch.h"
#include "harken/render/SignalRenderPlan.h"
#include "harken/render/BusTree.h"
#include "harken/render/OriginalSourceSubmission.h"

#include "MonitorSeam.h"

#include "harken/core/CommandQueue.h"
#include "harken/core/LogRing.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/VoiceTimelineEligibility.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace harken {
void VoicePool::SlotStorageRegistration::Detach() noexcept {
    if (owner_ == nullptr) return;
    if (previous_ != nullptr) previous_->next_ = next_;
    else owner_->m_slotStorageRegistrations = next_;
    if (next_ != nullptr) next_->previous_ = previous_;
    owner_ = nullptr;
    previous_ = next_ = nullptr;
    context_ = nullptr;
    prepare_ = nullptr;
}

bool VoicePool::AttachSlotStoragePreparation(SlotStorageRegistration& registration,
    void* context, SlotStorageRegistration::Prepare prepare) noexcept {
    if (memguard::IsAudioTagged() || prepare == nullptr || registration.owner_ != nullptr ||
        !prepare(context, m_slots.ConstructedCount())) return false;
    registration.owner_ = this;
    registration.context_ = context;
    registration.prepare_ = prepare;
    registration.next_ = m_slotStorageRegistrations;
    if (m_slotStorageRegistrations != nullptr) m_slotStorageRegistrations->previous_ = &registration;
    m_slotStorageRegistrations = &registration;
    return true;
}

bool VoicePool::FirstOutputBackingReady(std::uint32_t count) const noexcept {
    return count <= m_slots.Capacity() &&
        m_firstOutputEndpoints.ConstructedCount() >= count * m_firstOutputStride &&
        m_firstOutputWeights.ConstructedCount() >= count * kSelectionPathNodeCapacity &&
        m_pendingTimelineVariableEvents.ConstructedCount() >= count;
}

bool VoicePool::PrepareFirstOutputBacking(std::uint32_t count) noexcept {
    if (FirstOutputBackingReady(count)) return true;
    if (count > m_slots.Capacity() || memguard::IsAudioTagged() || m_slots.PreparedUseActive()) return false;
    return m_firstOutputEndpoints.ConstructThrough(count * m_firstOutputStride) &&
        m_firstOutputWeights.ConstructThrough(count * kSelectionPathNodeCapacity) &&
        m_pendingTimelineVariableEvents.ConstructThrough(count);
}

bool VoicePool::PrepareRenderSlotBacking(std::uint32_t count, std::uint32_t channelCount,
    bool firstOutput, std::uint32_t highRatioChannels) noexcept {
    if (count > m_slots.Capacity() || channelCount > kMaxChannels ||
        highRatioChannels > kMaxChannels) return false;
    if (m_renderSeats.Capacity() &&
        !m_renderSeats.ConstructThrough(m_limits.Enabled() ? count : std::min(count, m_renderCapacity))) return false;
    if (!m_limits.PrepareRows(count) || !m_originalCallbackStorage.ConstructThrough(count) ||
        !m_streamParkMailboxes.ConstructThrough(count) ||
        !m_signalMemberImages.ConstructThrough(count) ||
        !m_jobSlots.ConstructThrough(count) || !m_jobGenerations.ConstructThrough(count)) return false;
#if HARKEN_ENGINE_DEV
    const bool monitorPrepared = m_monitorPreChainPrepared.load(std::memory_order_acquire);
#endif
    for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
        if (!m_ringStorage[ch].ConstructThrough(count)) return false;
#if HARKEN_ENGINE_DEV
        if (monitorPrepared &&
            !m_monitorPreChainStorage[ch].ConstructThrough(count * m_monitorStride)) return false;
#endif
    }
    highRatioChannels = std::max(channelCount, highRatioChannels);
    for (std::uint32_t ch = 0; ch < highRatioChannels; ++ch)
        if (!m_highRatioStorage[ch].ConstructThrough(count)) return false;
    if (firstOutput) {
        if (!PrepareFirstOutputBacking(count)) return false;
        for (std::uint32_t slot = 0; slot < count; ++slot)
            if (!PrepareVariableWeightBacking(slot) ||
                !PrepareTimelineEnvelopeCurveBacking(slot)) return false;
    }
    for (auto* registration = m_slotStorageRegistrations; registration != nullptr; registration = registration->next_)
        if (!registration->prepare_(registration->context_, count)) return false;
    return true;
}

#if HARKEN_ENGINE_DEV
bool VoicePool::PrepareMonitorPreChainBacking() noexcept {
    if (m_monitorPreChainPrepared.load(std::memory_order_acquire)) return true;
    if (memguard::IsAudioTagged() || m_slots.PreparedUseActive()) return false;
    // Include every held source prefix before capture can become live.
    for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        if (!m_monitorPreChainStorage[ch].ConstructThrough(
                m_ringStorage[ch].ConstructedCount() * m_monitorStride)) return false;
    }
    m_monitorPreChainPrepared.store(true, std::memory_order_release);
    return true;
}
#endif

bool VoicePool::RenderSlotBackingReady(std::uint32_t count, std::uint32_t channelCount,
    std::uint32_t highRatioChannels) const noexcept {
    if (count > m_slots.Capacity() || channelCount > kMaxChannels ||
        highRatioChannels > kMaxChannels) return false;
#if HARKEN_ENGINE_DEV
    const bool monitorPrepared = m_monitorPreChainPrepared.load(std::memory_order_acquire);
#endif
    for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
        if (m_ringStorage[ch].ConstructedCount() < count) return false;
#if HARKEN_ENGINE_DEV
        if (monitorPrepared &&
            m_monitorPreChainStorage[ch].ConstructedCount() < count * m_monitorStride) return false;
#endif
    }
    highRatioChannels = std::max(channelCount, highRatioChannels);
    for (std::uint32_t ch = 0; ch < highRatioChannels; ++ch)
        if (m_highRatioStorage[ch].ConstructedCount() < count) return false;
    return true;
}

void VoicePool::BindHighRatioBacking(std::uint32_t slot) noexcept {
    // Construction always extends a channel prefix and never shrinks it.
    std::uint32_t channels = 0;
    auto& native = m_slots[slot];
    while (channels < kMaxChannels && m_highRatioStorage[channels].ConstructedCount() > slot) {
        native.highRatioColumns.channels[channels] = &m_highRatioStorage[channels][slot];
        ++channels;
    }
    native.render.resampler.BindHighRatioColumns(native.highRatioColumns, 0, channels);
}

#if HARKEN_ENGINE_DEV
void VoicePool::BindMonitorPreChainBacking(std::uint32_t slot) noexcept {
    auto& render = m_slots[slot].render;
    // A capture started after the voice binds these stable pointers on its first monitored block.
    for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        render.monitorPreChain[ch] = ch < render.pcm.channelCount
            ? m_monitorPreChainStorage[ch].TryAt(slot * m_monitorStride)
            : nullptr;
    }
}
#endif

bool VoicePool::PrepareTimelineEnvelopeCurveBacking(std::uint32_t slot) noexcept {
    if (m_timelineEnvelopeCurves.IsConstructed(slot)) return true;
    if (memguard::IsAudioTagged() || m_slots.PreparedUseActive()) return false;
    return m_timelineEnvelopeCurves.Emplace(slot);
}

void VoicePool::BindTimelineEnvelopeCurveBacking(std::uint32_t slot) noexcept {
    if (!m_timelineEnvelopeCurves.IsConstructed(slot)) return;
    auto& curves = m_timelineEnvelopeCurves[slot];
    auto& envelopes = m_slots[slot].render.timelineEnvelopes;
    for (std::size_t index = 0; index < curves.size(); ++index)
        envelopes[index].curve = &curves[index];
}

bool VoicePool::PrepareVariableWeightBacking(std::uint32_t slot) noexcept {
    if (m_variableWeightStorage.IsConstructed(slot)) return true;
    if (memguard::IsAudioTagged() || m_slots.PreparedUseActive()) return false;
    return m_variableWeightStorage.Emplace(slot);
}

void VoicePool::BindVariableWeightBacking(std::uint32_t slot) noexcept {
    if (!m_variableWeightStorage.IsConstructed(slot)) return;
    auto& weights = m_variableWeightStorage[slot];
    weights = {};
    m_slots[slot].render.variableWeightControls = weights;
}

bool VoicePool::PrepareSlotWorkingSet(std::uint32_t renderSlot, std::uint32_t channelCount,
    ResampleProfile profile, bool prepareOwnedWeights, std::uint32_t highRatioChannels,
    bool prepareTimelineCurves) noexcept {
    if (renderSlot >= m_slots.Capacity() || channelCount == 0 || channelCount > kMaxChannels ||
        highRatioChannels > kMaxChannels) return false;
    if (profile != ResampleProfile::LegacyCompatibility &&
        profile != ResampleProfile::Professional44148) return false;
    if (profile == ResampleProfile::Professional44148 && m_multirateTables == nullptr) {
        if (memguard::IsAudioTagged()) return false;
        auto tables = std::unique_ptr<MultirateResampleTables>(new (std::nothrow) MultirateResampleTables);
        if (!tables) return false;
        tables->Init();
        m_ownedMultirateTables = std::move(tables);
        m_multirateTables = m_ownedMultirateTables.get();
    }
    highRatioChannels = std::max(channelCount, highRatioChannels);
    if (!m_slots.ConstructThrough(renderSlot + 1u, [this, channelCount, highRatioChannels](std::uint32_t required) noexcept {
        const bool held = m_slots.HasPreparedBacking();
        return PrepareRenderSlotBacking(held ? std::max(required, m_slots.ConstructedCount()) : required,
            held ? kMaxChannels : channelCount, held, highRatioChannels);
    })) return false;
    return RenderSlotBackingReady(renderSlot + 1u, channelCount, highRatioChannels) &&
        (!prepareOwnedWeights || PrepareVariableWeightBacking(renderSlot)) &&
        (!prepareTimelineCurves || PrepareTimelineEnvelopeCurveBacking(renderSlot)) &&
        (profile != ResampleProfile::Professional44148 || m_professionalStorage.Emplace(renderSlot));
}

bool VoicePool::PrepareSlotBacking(std::uint32_t count, StableStoragePreparation* out) noexcept {
    auto occupied = m_slots.ConstructedCount();
    while (occupied != 0 && CanClaimSlot(m_slots[occupied - 1u])) --occupied;
    return m_slots.PrepareBacking(std::min(count, m_slots.Capacity()), occupied, out,
        [this](std::uint32_t required) noexcept {
            return PrepareRenderSlotBacking(std::max(required, m_slots.ConstructedCount()), kMaxChannels, true);
        });
}

namespace {

VnVoiceHandle MakeHandle(std::uint32_t slot, std::uint32_t generation) {
    return (static_cast<std::uint64_t>(generation) << 32) | slot;
}

void InitializeFreshSourcePhase(ResamplerView& resampler, ExactSourcePhase phase) noexcept {
    // Fresh Linear playback needs the selected frame and its next neighbour,
    // supplied by the normal resident or stream feeder after Reset.
    resampler.phaseHigh = phase.high;
    resampler.phaseLow = phase.low;
    resampler.readFraction = SourcePhaseFraction(phase);
    resampler.readPos = static_cast<double>(kResampleHistoryPad) + resampler.readFraction;
}

// The constant-gain stereo balance pair for a pan scalar. Unlike the equal-power
// pair carried on the pan command line — which lands the center at 1/sqrt(2) on
// both sides, a 3 dB dip — this keeps the center at unity: a full-left pan mutes
// the right output and leaves the left untouched, and vice versa. Derived on the
// audio thread from the already-resolved pan; two mins, no trigonometry.
struct StereoBalance {
    float left = 1.0f;
    float right = 1.0f;
};

StereoBalance DeriveStereoBalance(float pan) {
    const float p = (pan < -1.0f) ? -1.0f : (pan > 1.0f) ? 1.0f : pan;
    return StereoBalance{std::min(1.0f, 1.0f - p), std::min(1.0f, 1.0f + p)};
}


float DbToLinear(float db) {
    return std::pow(10.0f, db / 20.0f);
}

VnNotification MakeVoiceNotification(std::uint32_t type, VnVoiceHandle handle,
                       std::uint64_t blockIndex) {
    VnNotification notification{};
    notification.type = type;
    notification.voiceHandle = handle;
    notification.blockTimestamp = blockIndex;
    return notification;
}

} // namespace

VoicePool::VoicePool(const EngineConfig& config, const ResampleTables* tables,
                     const MultirateResampleTables* multirateTables,
                     const BiquadTrigTable* biquadTrig,
                     EffectPoolBank& effectBank,
                     DynamicRouteSystem& dynamicRoutes,
                     TimelineArmTable* timelineArms)
    : m_sampleRate(config.mixRate.SampleRate()),
      m_streamReturnWindowFrames(config.streamReturnWindowFrames),
      m_pitchRampFrames(BiquadSmoothingFrames(config.mixRate.SampleRate())),
      m_blockFrames(config.blockFrames),
      m_monitorStride(std::bit_ceil(config.blockFrames)),
      m_fxSlotsPerVoice(config.fxSlotsPerVoice),
      m_starvationCooldownBlocks(config.starvationCooldownBlocks),
      m_mixChannels(config.mixChannelCount),
      m_mixLayout(config.mixChannelLayout),
      m_monoStereoMix(output_gain_detail::SelectMonoStereoMixKernel()),
      m_tables(tables),
      m_multirateTables(multirateTables),
      m_biquadTrig(biquadTrig),
      m_effectBank(effectBank),
      m_dynamicRoutes(dynamicRoutes),
      m_timelineArms(timelineArms) {
    assert(config.voiceCapacity.Logical() <= RenderSeat::kOffer);
    m_renderCapacity = config.voiceCapacity.Render();
    m_dynamicScheduling = config.dynamicVoiceScheduling;
    m_parkThresholdGain = DbToLinear(config.parkThresholdDb);
    if (config.VoiceSourceCapacity() > m_renderCapacity &&
        !m_renderSeats.Reserve(config.voiceCapacity.Logical())) throw harken::detail::LogicPreparationFailure{};
    if (!m_limits.Reserve(config.voiceCapacity.Logical()) ||
        !m_originalCallbackStorage.Reserve(config.voiceCapacity.Logical()) ||
        !m_streamParkMailboxes.Reserve(config.voiceCapacity.Logical()) ||
        !m_signalMemberImages.Reserve(config.voiceCapacity.Logical()) ||
        !m_jobSlots.Reserve(config.voiceCapacity.Logical()) ||
        !m_jobGenerations.Reserve(config.voiceCapacity.Logical()) ||
        !m_slots.Reserve(config.voiceCapacity.Logical()) ||
        !m_streamParkTokens.Reserve(config.voiceCapacity.Virtual())) throw harken::detail::LogicPreparationFailure{};
    m_firstOutputStride = kFirstOutputBuiltinEndpoints + config.fxSlotsPerVoice * kMaxEffectParamCount;
#if HARKEN_ENGINE_DEV
    for (auto& channel : m_monitorPreChainStorage) channel.AlignSegments(m_monitorStride);
#endif
    // Create the fixed worker set on the logic thread. Real-device workers stay
    // disabled until the backend binds them to its callback scheduling domain
    // and validates that callback. The Null backend explicitly selects offline
    // mode; it makes no real-time scheduling claim. Any creation failure must
    // abort engine construction instead of silently changing N to zero.
    // Future gated jobs can outnumber the actual DSP grants, including
    // a split handoff and admitted attempts waiting on a timeline gate.
    const auto maxJobs = config.voiceCapacity.Logical();
    if (!m_workers.Start(config.renderWorkerCount, maxJobs)) {
        throw harken::detail::LogicPreparationFailure{};
    }
    if (config.nullDevice && !m_workers.EnableOffline()) {
        throw harken::detail::LogicPreparationFailure{};
    }
}

VoicePool::~VoicePool() {
    m_workers.Stop();
    m_music.EndQuantum();
    ShutdownEffectChainUpdates();
    for (auto& slot : m_slots) delete slot.effectChainUpdate.load(std::memory_order_relaxed);
    while (m_slotStorageRegistrations != nullptr) m_slotStorageRegistrations->Detach();
    assert(m_liveOriginalVoiceOwners.load(std::memory_order_relaxed) == 0 &&
        "original physical owners must retire before the pool");
    for (const auto& slot : m_slots) {
        assert((slot.originalBodyLifetime.load(std::memory_order_relaxed) &
            (kOriginalBodyPinMask | kOriginalBodyCallbackReader)) == 0);
        assert(!slot.pendingOriginalSource.Valid() && !slot.installedOriginalSource.Valid());
    }
}

VnResult VoicePool::Play(const PCMView& view, float volumeDb,
                         double pitchRatio, std::uint32_t busIndex,
                         bool spatialized, float posX, float posY,
                         float posZ, const ResolvedPanGains& initialPan,
                         std::uint64_t loopStartFrame,
                         std::uint64_t loopEndFrame, std::uint32_t loopCount,
                         ResampleProfile resampleProfile,
                         VnVoiceHandle* outHandle,
                         std::uint32_t busGeneration,
                         std::uint32_t requestedSlot,
                         std::uint32_t expectedGeneration,
                         bool prepared, float outputBusVolumeDb,
                         float spatializationMix, bool prepareOwnedWeights,
                         bool prepareTimelineCurves, ExactSourcePhase sourcePhase,
                         VoiceRenderGrant grant) {
    if (resampleProfile != ResampleProfile::LegacyCompatibility &&
        (sourcePhase.high != 0 || sourcePhase.low != 0)) return VN_INVALID_ARG;
    float linearGain = 0.0f;
    float outputLinearGain = 0.0f;
    if (!TryVolumeGainFromDb(volumeDb, &linearGain) ||
        !TryVolumeGainFromDb(outputBusVolumeDb, &outputLinearGain) ||
        !TryVolumeGainFromDb(volumeDb + outputBusVolumeDb) ||
        !std::isfinite(spatializationMix) || spatializationMix < 0.0f ||
        spatializationMix > 1.0f || (spatialized && view.channelCount > 2)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t slotIndex = requestedSlot;
    if (requestedSlot == ~std::uint32_t{0}) {
        slotIndex = 0;
        for (; slotIndex < m_slots.size(); ++slotIndex) {
            // Acquire pairs with ReleaseSlot's release store: once Free is
            // visible, the audio thread's final writes into this slot's
            // render state happened-before our re-initialization below.
            if (CanClaimSlot(m_slots[slotIndex])) {
                break;
            }
        }
    }
    if (slotIndex >= Capacity() || !SlotAllowance() ||
        (slotIndex >= m_slots.ConstructedCount() && expectedGeneration > 1u) ||
        !PrepareSlotWorkingSet(slotIndex, view.channelCount, resampleProfile,
            prepareOwnedWeights, 0, prepareTimelineCurves) ||
        !CanClaimSlot(m_slots[slotIndex]) ||
        (expectedGeneration != 0 &&
         m_slots[slotIndex].generation.load(std::memory_order_relaxed) !=
             expectedGeneration)) {
        // Over-capacity refusal is a countable degradation, like stale
        // handles: the host can observe how often the pool ran out.
        ++m_noVoiceRefusals;
        return VN_NO_VOICE;
    }

    const auto seat = m_renderSeats.Capacity() && !grant.startVirtual
        ? (grant.incumbent ? ClaimIncumbent(grant.incumbent) : FindVacantSeat()) : UINT32_MAX;
    if ((grant.startVirtual && !m_renderSeats.Capacity()) ||
        (!grant.startVirtual && m_renderSeats.Capacity() && seat == UINT32_MAX)) {
        ++m_noVoiceRefusals;
        return VN_NO_VOICE;
    }
    const bool decodeNow = view.encoded && !grant.dynamicVoice;
    MediaDecoder* decoder = decodeNow ? view.encoded->Acquire() : nullptr;
    if (decodeNow && !decoder) { ++m_noVoiceRefusals; return VN_NO_VOICE; }
    Slot& slot = m_slots[slotIndex];
    ResetOriginalSourceBodyForReuse(slot);
    // Relaxed is enough for the claim: the audio thread acts on this slot
    // only after popping the play command, and the queue's release/acquire
    // publishes the fully built render context along with this state.
    slot.state.store(prepared ? SlotState::Prepared : SlotState::Claimed,
                     std::memory_order_relaxed);
    slot.stagedCompletionProgress = nullptr;
    slot.stagedCompletionUpdate = {};
    slot.completionProgressStaged = false;
    slot.completionProgressTerminal = false;
    slot.monitorControl = {};
#if HARKEN_ENGINE_DEV
    slot.monitorSourceTerminalPublished = false;
    slot.streamObservation = {};
#endif
    ReleaseVoiceSendSet(slot.render);
    slot.render = VoiceRenderContext{};
    BindHighRatioBacking(slotIndex);
    BindVariableWeightBacking(slotIndex);
    BindTimelineEnvelopeCurveBacking(slotIndex);
    ClearFirstOutput(slot);
    slot.render.biquadTrig = m_biquadTrig;
    slot.render.engineSampleRate = m_sampleRate;
    slot.render.pcm = view;
    slot.render.mediaDecoder = decoder;
    slot.sourceChannels.store(view.channelCount, std::memory_order_release);
#if HARKEN_ENGINE_DEV
    BindMonitorPreChainBacking(slotIndex);
#endif
    slot.render.busIndex = busIndex;
    slot.render.busGeneration = busGeneration;
    slot.render.phase = SourcePhase::Active;
    // The chain starts with every slot empty (an empty slot is skipped at
    // zero cost, bit-identical to a passthrough); fxSlotCount is how many of
    // the fixed array are active for this voice. No default effect is
    // installed — the logic side wires effects into slots at Set time.
    slot.render.fxSlotCount = m_fxSlotsPerVoice;
    // Loop state, resolved on the logic side. loopEndFrame is clamped to the
    // real length and a degenerate region collapses to whole-file, so the
    // audio side can trust [loopStartFrame, loopEndFrame) without checks.
    slot.render.loopStartFrame = loopStartFrame;
    slot.render.loopEndFrame = loopEndFrame;
    slot.render.loopInfinite = (loopCount == 0);
    slot.render.loopPassesRemaining = loopCount;
    slot.render.gain.Set(linearGain, 0);
    slot.render.outputGain.Set(outputLinearGain);
    slot.render.spatialized = spatialized;
    slot.render.pan = initialPan.pan;
    slot.render.pan2d = initialPan.pan;
    slot.render.panGain0 = initialPan.gain0;
    slot.render.panGain1 = initialPan.gain1;
    slot.render.panChannel0 = initialPan.channel0;
    slot.render.panChannel1 = initialPan.channel1;
    // The 2D balance lanes start snapped to the initial pan so a non-spatialized
    // voice folds correctly from its first block; a centered start lands at
    // unity and takes the plain frozen mapping.
    {
        const StereoBalance balance = DeriveStereoBalance(initialPan.pan);
        slot.render.balanceLeftTransition.SnapTo(balance.left);
        slot.render.balanceRightTransition.SnapTo(balance.right);
    }
    slot.render.spatializationMix = spatializationMix;
    slot.render.positionX = posX;
    slot.render.positionY = posY;
    slot.render.positionZ = posZ;

    // One combined ratio: caller pitch times source-rate / engine-rate.
    // The rate factor is kept on the context so a runtime pitch update
    // rebuilds the combined ratio without re-deriving it from the view.
    slot.render.rateScale = static_cast<double>(view.sampleRate) /
                            static_cast<double>(m_sampleRate);
    const double combined = pitchRatio * slot.render.rateScale;

    float* rings[kMaxChannels] = {};
    for (std::uint32_t ch = 0; ch < view.channelCount; ++ch) {
        rings[ch] = m_ringStorage[ch][slotIndex].data();
    }
    slot.render.resampler.Reset(rings, view.channelCount,
                                ResampleQuality::Linear, combined, m_tables,
                                resampleProfile, m_multirateTables,
                                resampleProfile == ResampleProfile::Professional44148
                                    ? &m_professionalStorage[slotIndex] : nullptr);
    InitializeFreshSourcePhase(slot.render.resampler, sourcePhase);

    if (view.useCount != nullptr) {
        view.useCount->fetch_add(1, std::memory_order_relaxed);
    }

    slot.render.virtualized = m_renderSeats.Capacity() != 0;
    slot.render.dynamicVoice = grant.dynamicVoice;
    slot.render.elapsedVirtual = grant.dynamicVoice;
    slot.wanted.store(false, std::memory_order_relaxed);
    slot.dynamic.store(grant.dynamicVoice ? DynamicState::Virtual : DynamicState::Off,
                       std::memory_order_relaxed);
    slot.render.waitingForRender = grant.incumbent != 0;
    slot.render.terminalVictim = grant.terminal ? grant.incumbent : 0;
    ReserveRender(seat, MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed)));
    if (!prepared) {
        const std::uint32_t active = ActiveCount();
        if (active > m_highWater) {
            m_highWater = active;
        }
    }

    // The generation is stable here: only ReleaseSlot writes it, and no
    // release can target a slot we just claimed (its stop/end commands
    // cannot precede the play command in the queue).
    *outHandle =
        MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed));
    return VN_OK;
}

VnResult VoicePool::PlayStream(StreamRing* ring, std::uint32_t channelCount,
                               std::uint32_t sourceSampleRate,
                               std::uint32_t prebufferTargetFrames,
                               float volumeDb, double pitchRatio,
                               std::uint32_t busIndex, bool spatialized,
                               float posX, float posY, float posZ,
                               const ResolvedPanGains& initialPan,
                               std::uint64_t activationStartFrame,
                               std::uint64_t frameCount,
                               std::uint64_t loopStartFrame,
                               std::uint64_t loopEndFrame,
                               std::uint32_t loopsRemaining,
                               ResampleProfile resampleProfile,
                               VnVoiceHandle* outHandle,
                               std::uint32_t busGeneration,
                               std::uint32_t requestedSlot,
                               std::uint32_t expectedGeneration,
                               const StreamParkTokenRef* resumeToken,
                               float outputBusVolumeDb,
                               bool prepared,
                               float spatializationMix,
                               ExactSourcePhase sourcePhase,
                               bool prepareOwnedWeights, bool prepareTimelineCurves,
                               VoiceRenderGrant grant) {
    if ((sourcePhase.high != 0 || sourcePhase.low != 0) &&
        (resumeToken != nullptr || resampleProfile != ResampleProfile::LegacyCompatibility))
        return VN_INVALID_ARG;
    float linearGain = 0.0f;
    float outputLinearGain = 0.0f;
    if (!TryVolumeGainFromDb(volumeDb, &linearGain) ||
        !TryVolumeGainFromDb(outputBusVolumeDb, &outputLinearGain) ||
        !TryVolumeGainFromDb(volumeDb + outputBusVolumeDb) ||
        !std::isfinite(spatializationMix) || spatializationMix < 0.0f ||
        spatializationMix > 1.0f || (spatialized && channelCount > 2)) {
        return VN_INVALID_ARG;
    }
    const StreamParkToken* saved = nullptr;
    if (resumeToken != nullptr) {
        saved = ResolveParkOwnedToken(*resumeToken);
        if (saved == nullptr ||
            saved->formatVersion != StreamParkToken::kFormatVersion ||
            saved->usedBytes > sizeof(StreamParkToken) ||
            saved->usedBytes !=
                sizeof(StreamParkToken) -
                    sizeof(ResamplerParkState) +
                    saved->resampler.usedBytes ||
            saved->ringGeneration == 0 ||
            saved->profile != resampleProfile ||
            saved->resampler.profile != saved->profile ||
            saved->channelCount != channelCount ||
            !Resampler::ValidateParkState(saved->resampler)) {
            ++m_noVoiceRefusals;
            return VN_NO_VOICE;
        }
    }
    std::uint32_t slotIndex = requestedSlot;
    if (requestedSlot == ~std::uint32_t{0}) {
        slotIndex = 0;
        for (; slotIndex < m_slots.size(); ++slotIndex) {
            // Same acquire pairing as Play(): a Free observation publishes the
            // audio thread's final writes into this slot's render state.
            if (CanClaimSlot(m_slots[slotIndex])) {
                break;
            }
        }
    }
    if (slotIndex >= Capacity() || !SlotAllowance() ||
        (slotIndex >= m_slots.ConstructedCount() && expectedGeneration > 1u) ||
        !PrepareSlotWorkingSet(slotIndex, channelCount, resampleProfile, prepareOwnedWeights,
            saved != nullptr ? ResamplerView::RequiredHighRatioChannels(saved->resampler) : channelCount,
            prepareTimelineCurves) ||
        !CanClaimSlot(m_slots[slotIndex]) ||
        (expectedGeneration != 0 &&
         m_slots[slotIndex].generation.load(std::memory_order_relaxed) !=
             expectedGeneration)) {
        ++m_noVoiceRefusals;
        return VN_NO_VOICE;
    }

    const auto seat = m_renderSeats.Capacity() && !grant.startVirtual
        ? (grant.incumbent ? ClaimIncumbent(grant.incumbent) : FindVacantSeat()) : UINT32_MAX;
    if ((grant.startVirtual && !m_renderSeats.Capacity()) ||
        (!grant.startVirtual && m_renderSeats.Capacity() && seat == UINT32_MAX)) {
        ++m_noVoiceRefusals;
        return VN_NO_VOICE;
    }
    Slot& slot = m_slots[slotIndex];
    ResetOriginalSourceBodyForReuse(slot);
    slot.state.store(prepared ? SlotState::Prepared : SlotState::Claimed,
                     std::memory_order_relaxed);
    slot.streamRingToken.store(0, std::memory_order_relaxed);
    slot.resyncEnabled.store(false, std::memory_order_relaxed);
    slot.monitorControl = {};
#if HARKEN_ENGINE_DEV
    slot.monitorSourceTerminalPublished = false;
    slot.streamObservation = {};
#endif
    ReleaseVoiceSendSet(slot.render);
    slot.render = VoiceRenderContext{};
    BindHighRatioBacking(slotIndex);
    BindVariableWeightBacking(slotIndex);
    BindTimelineEnvelopeCurveBacking(slotIndex);
    ClearFirstOutput(slot);
    slot.render.biquadTrig = m_biquadTrig;
    slot.render.engineSampleRate = m_sampleRate;
    // Synthetic view: the cascade's channel and rate plumbing reads these
    // two facts; the data planes stay null because the stream feed path
    // never dereferences pcm (frames == 0 keeps every pcm read unreachable).
    slot.render.pcm.channelCount = channelCount;
    slot.sourceChannels.store(channelCount, std::memory_order_release);
#if HARKEN_ENGINE_DEV
    BindMonitorPreChainBacking(slotIndex);
#endif
    slot.render.pcm.sampleRate = sourceSampleRate;
    slot.render.busIndex = busIndex;
    slot.render.busGeneration = busGeneration;
    slot.render.phase = SourcePhase::Active;
    slot.render.fxSlotCount = m_fxSlotsPerVoice;
    slot.render.streamRing = ring;
    slot.render.streamPressureWait = grant.dynamicVoice;
    slot.render.streamActivationStartFrame =
        saved != nullptr ? saved->activationFrame : activationStartFrame;
    slot.render.streamFeedActivationStartFrame =
        saved != nullptr ? saved->feedFrame : activationStartFrame;
    slot.render.streamFrameCount = frameCount;
    slot.render.streamLoopStartFrame = loopStartFrame;
    slot.render.streamLoopEndFrame = loopEndFrame;
    slot.render.streamActivationLoopsRemaining =
        saved != nullptr ? saved->activationLoopsRemaining : loopsRemaining;
    slot.render.streamFeedActivationLoopsRemaining =
        saved != nullptr ? saved->feedLoopsRemaining : loopsRemaining;
    // A target above the ring's capacity could never be reached — a full
    // ring is as prebuffered as it can get, so the gate clamps there.
    slot.render.prebufferTargetFrames =
        ring ? std::min(prebufferTargetFrames, ring->capacity) : prebufferTargetFrames;
    slot.render.streamGateOpen =
        saved != nullptr && saved->gateOpen;
    slot.render.gain.Set(linearGain, 0);
    slot.render.outputGain.Set(outputLinearGain);
    slot.render.spatialized = spatialized;
    slot.render.pan = initialPan.pan;
    slot.render.pan2d = initialPan.pan;
    slot.render.panGain0 = initialPan.gain0;
    slot.render.panGain1 = initialPan.gain1;
    slot.render.panChannel0 = initialPan.channel0;
    slot.render.panChannel1 = initialPan.channel1;
    {
        const StereoBalance balance = DeriveStereoBalance(initialPan.pan);
        slot.render.balanceLeftTransition.SnapTo(balance.left);
        slot.render.balanceRightTransition.SnapTo(balance.right);
    }
    slot.render.spatializationMix = spatializationMix;
    slot.render.positionX = posX;
    slot.render.positionY = posY;
    slot.render.positionZ = posZ;

    slot.render.rateScale = static_cast<double>(sourceSampleRate) /
                            static_cast<double>(m_sampleRate);
    const double combined = pitchRatio * slot.render.rateScale;

    float* rings[kMaxChannels] = {};
    for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
        rings[ch] = m_ringStorage[ch][slotIndex].data();
    }
    if (saved != nullptr) {
        if (!slot.render.resampler.RestoreParkState(
                saved->resampler, rings, channelCount, m_tables,
                m_multirateTables, resampleProfile == ResampleProfile::Professional44148
                    ? &m_professionalStorage[slotIndex] : nullptr)) {
            slot.state.store(SlotState::Free, std::memory_order_release);
            ++m_noVoiceRefusals;
            return VN_NO_VOICE;
        }
        if (combined != saved->resampler.targetRatio) {
            slot.render.resampler.UpdateRatio(
                combined, saved->resampler.rampRemaining);
        }
    } else {
        slot.render.resampler.Reset(
            rings, channelCount, ResampleQuality::Linear,
            combined, m_tables, resampleProfile, m_multirateTables,
            resampleProfile == ResampleProfile::Professional44148
                ? &m_professionalStorage[slotIndex] : nullptr);
        InitializeFreshSourcePhase(slot.render.resampler, sourcePhase);
    }

    slot.render.virtualized = m_renderSeats.Capacity() != 0;
    slot.render.dynamicVoice = grant.dynamicVoice;
    slot.render.elapsedVirtual = grant.dynamicVoice;
    slot.wanted.store(false, std::memory_order_relaxed);
    slot.dynamic.store(grant.dynamicVoice ? DynamicState::Virtual : DynamicState::Off,
                       std::memory_order_relaxed);
    slot.render.waitingForRender = grant.incumbent != 0;
    slot.render.terminalVictim = grant.terminal ? grant.incumbent : 0;
    ReserveRender(seat, MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed)));
    if (!prepared) {
        const std::uint32_t active = ActiveCount();
        if (active > m_highWater) {
            m_highWater = active;
        }
    }

    *outHandle =
        MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed));
    return VN_OK;
}

bool VoicePool::BindStreamRingToken(VnVoiceHandle handle, StreamRing* ring,
                                    std::uint64_t ringToken) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || ring == nullptr || ringToken == 0 ||
        slot->render.streamRing != ring ||
        static_cast<std::uint32_t>(ringToken >> 32u) !=
            ring->generation.load(std::memory_order_acquire)) {
        return false;
    }
    const SlotState state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared) {
        return false;
    }
    slot->render.streamRingToken = ringToken;
#if HARKEN_ENGINE_DEV
    slot->streamObservation.ringToken = ringToken;
#endif
    ring->observationRender.store(handle, std::memory_order_release);
    slot->streamRingToken.store(ringToken, std::memory_order_release);
    return true;
}

bool VoicePool::CaptureStreamRingToken(
    VnVoiceHandle handle, std::uint64_t* outToken) const noexcept {
    if (outToken == nullptr || handle == 0) return false;
    const std::uint32_t index = static_cast<std::uint32_t>(handle);
    if (index >= m_slots.size()) return false;
    const Slot& slot = m_slots[index];
    if (slot.generation.load(std::memory_order_acquire) !=
        static_cast<std::uint32_t>(handle >> 32u)) {
        return false;
    }
    const SlotState state = slot.state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared &&
        state != SlotState::PreparedCommitHeld &&
        !IsAudioRenderingState(state)) {
        return false;
    }
    const std::uint64_t token =
        slot.streamRingToken.load(std::memory_order_acquire);
    if (token == 0) return false;
    *outToken = token;
    return true;
}

bool VoicePool::HasDetachedStream(VnVoiceHandle source, std::uint32_t fileIndex) const noexcept {
    if (!IsAlive(source)) return false;
    const auto& wait = m_slots[static_cast<std::uint32_t>(source)].streamWait;
    const auto state = wait.state.load(std::memory_order_acquire);
    return state != WaitState::Idle && state != WaitState::Attached && state != WaitState::Failed &&
        wait.fileIndex == fileIndex && wait.outcome.renderHandle == source;
}

std::uint64_t VoicePool::PendingReturnRingToken(VnVoiceHandle source) const noexcept {
    if (!IsAlive(source)) return 0;
    const auto& wait = m_slots[static_cast<std::uint32_t>(source)].streamWait;
    if (wait.state.load(std::memory_order_acquire) != WaitState::Ready ||
        wait.outcome.renderHandle != source ||
        wait.preparedRevision != wait.revision.load(std::memory_order_acquire)) return 0;
    return wait.ringToken;
}

bool VoicePool::CanClaimSlot(const Slot& slot) noexcept {
    if (slot.state.load(std::memory_order_acquire) != SlotState::Free ||
        slot.streamWait.state.load(std::memory_order_acquire) != WaitState::Idle ||
        slot.releaseSequence.load(std::memory_order_acquire) == UINT64_MAX) return false;
    const auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    return (lifetime & (kOriginalBodyPinMask | kOriginalBodyCallbackReader)) == 0 &&
        (slot.originalBodyMarker == 0 || (lifetime & kOriginalBodyLoanReturned) != 0);
}

void VoicePool::PublishRelease(Slot& slot) noexcept {
    const auto sequence = slot.releaseSequence.load(std::memory_order_relaxed);
    if (sequence != UINT64_MAX) {
        slot.releaseSequence.store(sequence + 1u, std::memory_order_release);
    }
}

bool VoicePool::CaptureReleaseObserver(
    VnVoiceHandle handle, VoiceReleaseObserver* out) const noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    if (out == nullptr || handle == 0 || index >= m_slots.size()) return false;
    const auto& slot = m_slots[index];
    const auto state = slot.state.load(std::memory_order_acquire);
    if ((state != SlotState::Prepared && state != SlotState::PreparedCommitHeld &&
         state != SlotState::Claimed) ||
        slot.generation.load(std::memory_order_relaxed) !=
            static_cast<std::uint32_t>(handle >> 32)) return false;
    const auto sequence = slot.releaseSequence.load(std::memory_order_acquire);
    if (sequence == UINT64_MAX) return false;
    *out = {index, sequence + 1u};
    return true;
}

bool VoicePool::ReleaseObserved(const VoiceReleaseObserver& observer) const noexcept {
    return observer.Valid() && observer.slot < m_slots.size() &&
        m_slots[observer.slot].releaseSequence.load(std::memory_order_acquire) >=
            observer.targetSequence;
}

// Logic publishes requests. Audio alone advances current and may consume a
// held request after an exact-generation pressure transfer wins admission.
// A cancelled reservation cannot turn an incumbent into a completed source.
VnVoiceHandle VoicePool::SeatOwner(const RenderSeat& seat) const noexcept {
    const auto requested = seat.Requested();
    const auto owns = [this](VnVoiceHandle handle) {
        return IsAlive(handle) &&
            !m_slots[static_cast<std::uint32_t>(handle)].clockOnly.load(std::memory_order_acquire);
    };
    if (!requested || owns(requested)) return requested;
    const auto current = seat.current.load(std::memory_order_acquire);
    return owns(current) ? current : 0;
}

void VoicePool::PublishPressureChoice(VnVoiceHandle source, bool eligible, std::uint64_t order) noexcept {
    if (!IsAlive(source)) return;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    auto previous = slot.pressurePermit.load(std::memory_order_acquire);
    if (previous == UINT64_MAX) return;
    if (eligible) slot.pressureOrder.store(order, std::memory_order_relaxed);
    // An in-flight audio preflight has exclusive use of this generation.
    slot.pressurePermit.compare_exchange_strong(previous, eligible ? source : 0,
                                                std::memory_order_acq_rel);
}

// A reservation excludes this source from new offers. If its claimant
// loses admission, however, the source may be a live fallback at this cut.
// Refresh only its rank, never the grant order, eligibility or ownership.
void VoicePool::RefreshHeldPressureOrder(VnVoiceHandle source, std::uint64_t order) noexcept {
    if (!IsAlive(source)) return;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    if (slot.pressurePermit.load(std::memory_order_acquire) == source)
        slot.pressureOrder.store(order, std::memory_order_release);
}

std::uint32_t VoicePool::ClaimIncumbent(VnVoiceHandle source) noexcept {
    if (!CanYieldRender(source)) return UINT32_MAX;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    auto permit = slot.pressurePermit.load(std::memory_order_acquire);
    // Revoke the alternate before a direct reservation or park. Recheck
    // current ownership in case audio already completed the exchange.
    if (permit == UINT64_MAX || (permit &&
        !slot.pressurePermit.compare_exchange_strong(permit, 0, std::memory_order_acq_rel))) return UINT32_MAX;
    return CanYieldRender(source) ? slot.renderSeat.load(std::memory_order_acquire) : UINT32_MAX;
}

std::uint32_t VoicePool::FindVacantSeat(bool provisional) const noexcept {
    if (!provisional && m_renderSeats.size() > m_renderCapacity &&
        OccupiedRenderCount() >= m_renderCapacity) return UINT32_MAX;
    for (std::uint32_t i = 0; i < m_renderSeats.size(); ++i)
        if (SeatOwner(m_renderSeats[i]) == 0) return i;
    return UINT32_MAX;
}

bool VoicePool::HasFreeRender() const noexcept {
    if (!Managed()) return HasFreeSlot() && (!m_limits.Enabled() || ActiveCount() < m_renderCapacity);
    return m_renderSeats.size() < m_renderCapacity || FindVacantSeat() != UINT32_MAX;
}

std::uint32_t VoicePool::ReservedVirtualCount(VnVoiceHandle exclude) const noexcept {
    if (!m_renderSeats.Capacity()) return 0;
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        const auto source = MakeHandle(i, m_slots[i].generation.load(std::memory_order_acquire));
        if (source != exclude && IsAlive(source) && !m_slots[i].clockOnly.load(std::memory_order_acquire) &&
            !HasRender(source)) ++count;
    }
    return count;
}

bool VoicePool::GrantPreparedRender(VnVoiceHandle source, VoiceRenderGrant grant) noexcept {
    if (!m_renderSeats.Capacity() || !IsAlive(source)) return false;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    if (slot.state.load(std::memory_order_acquire) != SlotState::Prepared ||
        slot.renderSeat.load(std::memory_order_relaxed) != UINT32_MAX) return false;
    slot.render.playableOwned = true;
    if (grant.startVirtual) return true;
    const bool authored = !IsNull(slot.render.authoredVoice.sound);
    if (grant.provisional && !authored) return false;
    const bool offer = grant.incumbent && !grant.terminal && authored && m_limits.Enabled();
    if ((offer || grant.provisional) && !m_renderSeats.ConstructThrough(m_slots.size())) return false;
    const auto index = grant.incumbent && !offer ? ClaimIncumbent(grant.incumbent)
        : FindVacantSeat(grant.provisional || offer);
    if (index == UINT32_MAX) return false;
    if (offer) {
        // Keep the new request on its own provisional row. A rejected
        // claimant must not hide the manager's choice from a later sibling.
        const auto origin = ClaimIncumbent(grant.incumbent);
        if (origin == UINT32_MAX || origin == index) return false;
        auto& owner = m_renderSeats[origin];
        owner.requested.store(grant.incumbent, std::memory_order_release);
        // The manager chose the best available incumbent at reservation
        // time. A later collection can see different gains and omits this
        // incumbent. Preserve the choice sequence across those snapshots.
        slot.render.yieldOrder = slot.render.authoredVoice.expansion;
        owner.heldOrder.store(slot.render.yieldOrder, std::memory_order_relaxed);
        owner.heldFor.store(source, std::memory_order_release);
        // While live, the hold is usable only by starts due this block.
        m_slots[static_cast<std::uint32_t>(grant.incumbent)].pressurePermit.store(
            grant.incumbent, std::memory_order_release);
        slot.render.yieldSource = grant.incumbent;
        slot.render.yieldSeat = origin;
    }
    slot.render.mayUseYield = offer || grant.mayUseYield;
    if (offer || grant.provisional) slot.render.startSeat = VoiceStartSeat::Provisional;
    else if (!grant.incumbent) slot.render.startSeat = VoiceStartSeat::Granted;
    slot.render.waitingForRender = grant.incumbent != 0;
    slot.render.terminalVictim = grant.terminal ? grant.incumbent : 0;
    ReserveRender(index, source);
    return true;
}

bool VoicePool::HasRender(VnVoiceHandle source) const noexcept {
    if (!IsAlive(source) ||
        m_slots[static_cast<std::uint32_t>(source)].clockOnly.load(std::memory_order_acquire)) return false;
    if (!m_renderSeats.Capacity()) return true;
    const auto index = m_slots[static_cast<std::uint32_t>(source)].renderSeat.load(std::memory_order_acquire);
    return index < m_renderSeats.size() && SeatOwner(m_renderSeats[index]) == source &&
        m_slots[static_cast<std::uint32_t>(source)].pressurePermit.load(std::memory_order_acquire) != UINT64_MAX &&
        !m_renderSeats[index].heldFor.load(std::memory_order_acquire) &&
        m_slots[static_cast<std::uint32_t>(source)].elapsed.load(std::memory_order_acquire) == Elapsed::Live;
}

bool VoicePool::HasPendingPressureHold() const noexcept {
    for (const auto& seat : m_renderSeats) {
        const auto holder = seat.heldFor.load(std::memory_order_acquire);
        if (holder && IsAlive(holder) && seat.current.load(std::memory_order_acquire)) return true;
    }
    return false;
}

bool VoicePool::CanYieldRender(VnVoiceHandle source) const noexcept {
    if (!m_renderSeats.Capacity() || !HasRender(source)) return false;
    const auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    return slot.dynamic.load(std::memory_order_acquire) != DynamicState::Tail &&
        m_renderSeats[slot.renderSeat.load(std::memory_order_acquire)].current.load(
            std::memory_order_acquire) == source &&
        IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) &&
        RenderedState(source) == kVoiceSnapshotActive;
}

bool VoicePool::IsVirtual(VnVoiceHandle source) const noexcept {
    if (!m_renderSeats.Capacity() || !IsAlive(source)) return false;
    const auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    if (slot.clockOnly.load(std::memory_order_acquire)) return false;
    const auto dynamic = slot.dynamic.load(std::memory_order_acquire);
    if (dynamic != DynamicState::Off)
        return dynamic == DynamicState::Virtual || dynamic == DynamicState::Queued;
    const auto index = slot.renderSeat.load(std::memory_order_acquire);
    if (index == UINT32_MAX) return true;
    const auto& seat = m_renderSeats[index];
    return seat.current.load(std::memory_order_acquire) != source &&
        (slot.elapsed.load(std::memory_order_acquire) != Elapsed::Live || SeatOwner(seat) != source);
}

bool VoicePool::ReserveRender(std::uint32_t index, VnVoiceHandle source,
                              bool offer, VnVoiceHandle replace) noexcept {
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    slot.elapsed.store(Elapsed::Live, std::memory_order_relaxed);
    slot.renderSeat.store(index, std::memory_order_relaxed);
    slot.pressurePermit.store(0, std::memory_order_release);
    if (index != UINT32_MAX) {
        auto& seat = m_renderSeats[index];
        const auto request = offer ? source | RenderSeat::kOffer : source;
        if (replace) {
            auto expected = replace | RenderSeat::kOffer;
            return seat.requested.compare_exchange_strong(expected, request, std::memory_order_acq_rel);
        }
        seat.heldFor.store(0, std::memory_order_release);
        seat.requested.store(request, std::memory_order_release);
    }
    return true;
}

void VoicePool::WithdrawRender(Slot& slot, VnVoiceHandle source) noexcept {
    // An unpublished slot can reuse the same handle after cancellation.
    // Withdraw its exact hold before releasing the private preparation.
    if (slot.render.yieldSource) {
        auto claimant = source;
        m_renderSeats[slot.render.yieldSeat].heldFor.compare_exchange_strong(
            claimant, 0, std::memory_order_acq_rel);
    }
    const auto index = slot.renderSeat.load(std::memory_order_relaxed);
    if (index == UINT32_MAX) return;
    auto& seat = m_renderSeats[index];
    if (seat.Requested() == source)
        seat.requested.store(seat.current.load(std::memory_order_acquire), std::memory_order_release);
    slot.renderSeat.store(UINT32_MAX, std::memory_order_relaxed);
}

bool VoicePool::ParkElapsed(VnVoiceHandle source, bool atStart) noexcept {
    if (atStart ? !HasRender(source) : ClaimIncumbent(source) == UINT32_MAX) return false;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    const auto index = slot.renderSeat.load(std::memory_order_acquire);
    if (index == UINT32_MAX) return false;
    const auto& seat = m_renderSeats[index];
    if (seat.Requested() != source) return false;
    if (atStart) {
        if (slot.render.mayUseYield) return false;
        // An installed, gated source can already own the seat. Never
        // reclassify a pending pressure handoff over a live incumbent.
        const auto current = seat.current.load(std::memory_order_acquire);
        if (current != source && IsAlive(current)) return false;
    }
    slot.elapsed.store(Elapsed::Quiet, std::memory_order_release);
    return true;
}

bool VoicePool::HoldsElapsedSeat(VnVoiceHandle source) const noexcept {
    return IsAlive(source) && m_slots[static_cast<std::uint32_t>(source)].elapsed.load(
        std::memory_order_acquire) != Elapsed::Live;
}

void VoicePool::RequestElapsedReturn(VnVoiceHandle source, bool audible) noexcept {
    if (!IsAlive(source)) return;
    auto expected = audible ? Elapsed::Quiet : Elapsed::Returning;
    m_slots[static_cast<std::uint32_t>(source)].elapsed.compare_exchange_strong(expected,
        audible ? Elapsed::Returning : Elapsed::Quiet, std::memory_order_acq_rel);
}

bool VoicePool::YieldRender(VnVoiceHandle source) noexcept {
    const auto index = ClaimIncumbent(source);
    if (index == UINT32_MAX) return false;
    m_renderSeats[index].requested.store(0, std::memory_order_release);
    return true;
}

bool VoicePool::RestoreRender(VnVoiceHandle source, VnVoiceHandle incumbent) noexcept {
    if (!IsVirtual(source)) return false;
    auto index = incumbent ? ClaimIncumbent(incumbent) : FindVacantSeat();
    if (index == UINT32_MAX && !incumbent && m_renderSeats.size() < m_renderCapacity) {
        index = m_renderSeats.ConstructedCount();
        if (!m_renderSeats.ConstructThrough(index + 1u)) return false;
    }
    if (index == UINT32_MAX) return false;
    ReserveRender(index, source);
    m_highWater = std::max(m_highWater, ActiveCount());
    return true;
}

VoicePool::DynamicState VoicePool::DynamicStatus(VnVoiceHandle source) const noexcept {
    return IsAlive(source) ? m_slots[static_cast<std::uint32_t>(source)].dynamic.load(
        std::memory_order_acquire) : DynamicState::Off;
}

bool VoicePool::NeedsDynamicFeed(VnVoiceHandle source) const noexcept {
    return IsAlive(source) && m_slots[static_cast<std::uint32_t>(source)].streamWait.state.load(
        std::memory_order_acquire) == WaitState::Parked;
}

void VoicePool::SetDynamicWanted(VnVoiceHandle source, bool wanted) noexcept {
    if (IsAlive(source))
        m_slots[static_cast<std::uint32_t>(source)].wanted.store(wanted, std::memory_order_release);
}

bool VoicePool::HasDynamicOffer(VnVoiceHandle source) const noexcept {
    if (!HasRender(source)) return false;
    const auto index = m_slots[static_cast<std::uint32_t>(source)].renderSeat.load(std::memory_order_acquire);
    return index < m_renderSeats.size() && m_renderSeats[index].requested.load(std::memory_order_acquire) ==
        (source | RenderSeat::kOffer);
}

bool VoicePool::QueueDynamic(VnVoiceHandle source, VnVoiceHandle incumbent, const PCMView& view,
                             StreamManager& streams, std::uint32_t pendingStreams, std::uint32_t windowFrames) {
    if (DynamicStatus(source) != DynamicState::Virtual) return false;
    const bool replace = incumbent && HasDynamicOffer(incumbent);
    auto index = replace ? m_slots[static_cast<std::uint32_t>(incumbent)].renderSeat.load(std::memory_order_acquire)
                         : incumbent ? ClaimIncumbent(incumbent) : FindVacantSeat();
    if (index == UINT32_MAX && !incumbent && m_renderSeats.size() < m_renderCapacity) {
        index = m_renderSeats.ConstructedCount();
        if (!m_renderSeats.ConstructThrough(index + 1u)) return false;
    }
    if (index == UINT32_MAX) return false;
    auto& slot = m_slots[static_cast<std::uint32_t>(source)];
    if (!view.Valid() && !PrepareStreamReturn(source, streams, pendingStreams, windowFrames)) return false;
    auto* decoder = view.encoded ? view.encoded->Acquire() : nullptr;
    if (view.encoded && !decoder) return false;
    slot.preparedDecoder = decoder;
    slot.wanted.store(true, std::memory_order_relaxed);
    auto expected = DynamicState::Virtual;
    if (!slot.dynamic.compare_exchange_strong(expected, DynamicState::Queued, std::memory_order_acq_rel)) {
        // End-of-source won the race before the decoder was published.
        if (decoder) decoder->Retire();
        slot.preparedDecoder = nullptr;
        return false;
    }
    // Prepare the winner before exchanging requests. If audio already
    // claimed the offer, keep its original owner and unwind only our work.
    const bool published = ReserveRender(index, source, !incumbent || replace, replace ? incumbent : 0);
    if (replace) {
        auto& unused = m_slots[static_cast<std::uint32_t>(published ? incumbent : source)];
        auto queued = DynamicState::Queued;
        if (unused.dynamic.compare_exchange_strong(queued, DynamicState::Virtual, std::memory_order_acq_rel)) {
            unused.renderSeat.store(UINT32_MAX, std::memory_order_release);
            if (unused.preparedDecoder) {
                unused.preparedDecoder->Retire();
                unused.preparedDecoder = nullptr;
            }
            // ServiceStreamWaits retires any unattached feed on a virtual source.
        }
    }
    return published;
}

void VoicePool::RetireDynamic(Slot& slot) noexcept {
    if (!m_dynamicScheduling) return;
    const auto previous = slot.dynamic.exchange(DynamicState::Off, std::memory_order_acq_rel);
    if (previous == DynamicState::Queued && slot.preparedDecoder) {
        slot.preparedDecoder->Retire();
        slot.preparedDecoder = nullptr;
    }
}

void VoicePool::CancelDynamicPreparation(Slot& slot) noexcept {
    if (!slot.render.dynamicVoice) return;
    RetireDynamic(slot);
    auto& wait = slot.streamWait;
    if (wait.filePin) {
        wait.filePin->UnpinFile(wait.fileIndex);
        wait.filePin = nullptr;
        wait.state.store(WaitState::Idle, std::memory_order_release);
        m_streamWaitCount.fetch_sub(1, std::memory_order_relaxed);
    }
}

void VoicePool::SetStreamFile(VnVoiceHandle source, std::uint32_t fileIndex) noexcept {
    if (IsAlive(source)) m_slots[static_cast<std::uint32_t>(source)].streamWait.fileIndex = fileIndex;
}

void VoicePool::SetWaitMetadata(std::uint32_t index, Slot& slot) noexcept {
    auto& render = slot.render;
    auto& wait = slot.streamWait;
    wait.ring = render.streamRing;
    wait.ringToken = render.streamRingToken;
    wait.loopStart = render.streamLoopStartFrame;
    wait.loopEnd = render.streamLoopEndFrame;
    wait.channels = render.pcm.channelCount;
    wait.elapsed = render.elapsedVirtual;
    wait.failure = SourceTerminalKind::None;
    wait.prebuffer = render.prebufferTargetFrames;
    wait.activation = render.streamActivationLoopsRemaining == 1 ? 0 : render.streamActivationStartFrame;
    wait.activationPasses = render.streamActivationLoopsRemaining;
    wait.frameCount = render.streamFrameCount;
    wait.reservation = 0;
    wait.preparedRevision = 0;
    wait.revision.store(0, std::memory_order_relaxed);
    wait.outcome = {};
    wait.outcome.renderHandle = MakeHandle(index, slot.generation.load(std::memory_order_relaxed));
}

bool VoicePool::InitializeDynamicStream(VnVoiceHandle source, StreamManager& streams,
                                        std::uint32_t fileIndex) {
    auto* slot = SlotFor(source);
    if (!slot || slot->state.load(std::memory_order_acquire) != SlotState::Prepared ||
        !slot->render.dynamicVoice || slot->render.streamRing ||
        !streams.PinFile(fileIndex)) return false;
    auto& wait = slot->streamWait;
    SetWaitMetadata(static_cast<std::uint32_t>(source), *slot);
    wait.fileIndex = fileIndex;
    wait.filePin = &streams;
    const auto& render = slot->render;
    const auto base = render.streamActivationLoopsRemaining == 1 ? render.streamActivationStartFrame : 0;
    wait.position.store(base, std::memory_order_relaxed);
    wait.state.store(WaitState::Parked, std::memory_order_release);
    m_streamWaitCount.fetch_add(1, std::memory_order_release);
    return true;
}

void VoicePool::CaptureStreamWait(std::uint32_t index, Slot& slot) noexcept {
    auto& render = slot.render;
    auto& wait = slot.streamWait;
    if (!render.virtualized || render.waitingForRender || render.timelineGated ||
        render.streamParkActive || render.phase != SourcePhase::Active) return;
    if (render.elapsedVirtual && (render.streamRing || render.streamPressureWait)) {
        // Publish the first frame needed for a fresh FIFO, not a decoder's
        // speculative read head. Loop progress remains unwrapped until prepare.
        const auto position = render.resampler.readIndex - kResampleHistoryPad;
        const auto history = std::min<std::uint64_t>(position, kResampleHistoryPad);
        const auto base = render.streamActivationLoopsRemaining == 1 ? render.streamActivationStartFrame : 0;
        wait.position.store(base + position - history, std::memory_order_release);
    }
    if (!render.streamRing || (render.elapsedVirtual && !render.dynamicVoice && !render.streamGateOpen) ||
        wait.state.load(std::memory_order_acquire) != WaitState::Idle) return;
    SetWaitMetadata(index, slot);
    if (!wait.elapsed) {
        // A pressure wait freezes its FIFO, so resume after the prefetched data.
        MapLoopedSourceFrame(render.streamFeedActivationStartFrame,
            render.streamFeedActivationLoopsRemaining, wait.ring->readIndex.load(std::memory_order_relaxed),
            render.streamFrameCount, wait.loopStart, wait.loopEnd,
            &wait.outcome.sourceFrame, &wait.outcome.loopsRemaining);
        wait.position.store(wait.outcome.sourceFrame, std::memory_order_relaxed);
    }
    render.streamPressureWait = true;
    render.streamRing = nullptr;
    render.streamRingToken = 0;
    slot.streamRingToken.store(0, std::memory_order_release);
    wait.state.store(WaitState::Captured, std::memory_order_release);
    m_streamWaitCount.fetch_add(1, std::memory_order_release);
}

void VoicePool::PrepareDetachedReturn(StreamWait& wait, StreamManager& streams,
                                      std::uint32_t pendingStreams, std::uint32_t windowFrames) {
    StreamManager::StreamFacts facts{};
    const auto revision = wait.revision.load(std::memory_order_acquire);
    const auto fail = [&](SourceTerminalKind reason) {
        wait.preparedRevision = revision;
        wait.failure = reason;
        wait.state.store(WaitState::Failed, std::memory_order_release);
    };
    if (!streams.FactsForFileIndex(wait.fileIndex, &facts)) return fail(SourceTerminalKind::ProducerFailure);
    const auto position = wait.position.load(std::memory_order_acquire);
    StreamManager::ReplacementRequest request{};
    request.fileIndex = wait.fileIndex;
    request.sourceGeneration = facts.sourceGeneration;
    request.contentRevision = facts.contentRevision;
    request.loopStartFrame = wait.loopStart;
    request.loopEndFrame = wait.loopEnd;
    request.prebufferTargetFrames = wait.prebuffer;
    request.returnReservation = wait.reservation;
    request.dynamicWindowFrames = windowFrames;
    request.pendingSlotReservations = pendingStreams;
    MapLoopedSourceFrame(wait.activation, wait.activationPasses, position,
        wait.frameCount, wait.loopStart, wait.loopEnd, &request.targetFrame, &request.loopCount);
    if (request.targetFrame >= wait.frameCount) return;
    StreamManager::PreparedToken token{};
    const auto result = streams.BeginReplacement(request, &token);
    if (result == VN_BACKPRESSURE) return;
    if (result != VN_OK) return fail(SourceTerminalKind::ProducerFailure);
    StreamManager::PreparedStream ready{};
    if (streams.TransferReplacement(token, &ready) != VN_OK) {
        const auto terminal = streams.RingOf(token.slot)->TerminalReason();
        (void)streams.CancelReplacement(token);
        return fail(terminal == StreamTerminalReason::IntegrityAbort
            ? SourceTerminalKind::IntegrityAbort : SourceTerminalKind::ProducerFailure);
    }
    wait.ring = ready.ring;
    wait.ringToken = ready.ringToken;
    wait.preparedPosition = position;
    wait.preparedRevision = revision;
    wait.outcome.sourceFrame = request.targetFrame;
    wait.outcome.loopsRemaining = request.loopCount;
    wait.outcome.disposition = StreamParkDisposition::ResumeReady;
    wait.state.store(WaitState::Ready, std::memory_order_release);
}

// Only logic may pin files, allocate ring planes or start the decoder. A
// captured ring remains owned until that pin succeeds or the source ends.
void VoicePool::ServiceStreamWaits(StreamManager& streams, bool teardown, LogRing* log) {
    if (!StreamWaitCount()) return;
    for (auto& slot : m_slots) {
        auto& wait = slot.streamWait;
        auto state = wait.state.load(std::memory_order_acquire);
        if (state == WaitState::Idle) continue;
        if (teardown || state == WaitState::Attached || slot.clockOnly.load(std::memory_order_acquire) ||
            slot.state.load(std::memory_order_acquire) == SlotState::Free ||
            slot.state.load(std::memory_order_acquire) == SlotState::Quarantined) {
            const auto finalState = wait.state.load(std::memory_order_acquire);
            if (finalState == WaitState::Idle) continue;
            if (log && !teardown && finalState != WaitState::Attached && slot.render.returnTimedOut) {
                LogRecord record{};
                record.level = VN_LOG_WARN;
                record.code = kLogCodeStreamReturnTimeout;
                record.arg0 = wait.outcome.renderHandle;
                record.arg1 = m_streamReturnWindowFrames;
                log->Push(record);
            }
            if (finalState != WaitState::Attached && wait.ring)
                (void)streams.RetirePreparedSlot(wait.ring, wait.ringToken);
            if (wait.filePin) {
                wait.filePin->UnpinFile(wait.fileIndex);
                wait.filePin = nullptr;
            } else if (wait.reservation) streams.ReleaseReturn(wait.reservation);
            else if (finalState == WaitState::Parked) streams.ReleasePendingRef(wait.fileIndex);
            wait.state.store(WaitState::Idle, std::memory_order_release);
            m_streamWaitCount.fetch_sub(1, std::memory_order_relaxed);
            continue;
        }
        // A cancellation can race a re-prepare after a seek. A Virtual
        // source has no published seat that could consume this late ring.
        if (state == WaitState::Ready && wait.filePin &&
            slot.dynamic.load(std::memory_order_acquire) == DynamicState::Virtual)
            state = WaitState::Retry;
        if (state == WaitState::Retry || (state == WaitState::Captured && wait.elapsed)) {
            if (slot.render.dynamicVoice) {
                if (!wait.filePin && !streams.PinFile(wait.fileIndex)) continue;
                wait.filePin = &streams;
            } else if (!wait.reservation) {
                if (!streams.ReserveReturn(wait.fileIndex, wait.ringToken)) continue;
                wait.reservation = wait.ringToken;
            }
            const auto terminal = wait.ring->TerminalReason();
            (void)streams.RetirePreparedSlot(wait.ring, wait.ringToken);
            wait.ring = nullptr;
            // A retried preparation has lost its target. Only the original
            // captured feed may still fail the source, and only until a seek.
            if (state == WaitState::Captured && !wait.revision.load(std::memory_order_acquire) &&
                (terminal == StreamTerminalReason::IntegrityAbort ||
                 terminal == StreamTerminalReason::ProducerFailure)) {
                wait.failure = terminal == StreamTerminalReason::IntegrityAbort
                    ? SourceTerminalKind::IntegrityAbort : SourceTerminalKind::ProducerFailure;
                wait.state.store(WaitState::Failed, std::memory_order_release);
                continue;
            }
            state = WaitState::Parked;
            wait.state.store(state, std::memory_order_release);
        }
        // Quiet returns are requested by the current audibility pass. Never
        // reopen one here using the previous pass's (possibly stale) level.
        if (state == WaitState::Parked && wait.reservation && !wait.elapsed) {
            PrepareDetachedReturn(wait, streams);
            continue;
        }
        if (state != WaitState::Captured || !streams.AcquirePendingRef(wait.fileIndex)) continue;
        StreamTerminalReason terminal = StreamTerminalReason::None;
        if (!wait.ring->TryClaimPark(&terminal) || !wait.ring->TryCommitPark(&terminal)) {
            // Preserve a terminal ring, including any still-buffered tail.
            streams.ReleasePendingRef(wait.fileIndex);
            wait.state.store(WaitState::Ready, std::memory_order_release);
            continue;
        }
        wait.ring->Retire();
        wait.ring = nullptr;
        wait.outcome.disposition = StreamParkDisposition::ResumeReady;
        wait.state.store(WaitState::Parked, std::memory_order_release);
    }
}

bool VoicePool::PrepareStreamReturn(VnVoiceHandle source, StreamManager& streams,
                                    std::uint32_t pendingStreams, std::uint32_t windowFrames) {
    if (!IsAlive(source)) return false;
    auto& wait = m_slots[static_cast<std::uint32_t>(source)].streamWait;
    const auto state = wait.state.load(std::memory_order_acquire);
    if (state != WaitState::Idle && wait.elapsed) {
        if (wait.filePin) {
            if (state == WaitState::Parked) PrepareDetachedReturn(wait, streams, pendingStreams, windowFrames);
            return wait.state.load(std::memory_order_acquire) == WaitState::Ready;
        }
        if (state == WaitState::Parked && wait.reservation)
            PrepareDetachedReturn(wait, streams, pendingStreams, windowFrames);
        return false;
    }
    // The seat can be handed off before the audio epilogue captures the
    // consumed feed position. Never reserve its return in that interval.
    if (state == WaitState::Idle) return false;
    if (state == WaitState::Ready) return true;
    if (wait.outcome.renderHandle != source) return false;
    if (state == WaitState::Captured) {
        // No spare backing for a detached wait. Its original ring is still live.
        wait.state.store(WaitState::Ready, std::memory_order_release);
        return true;
    }
    if (state != WaitState::Parked || wait.reservation) return false;
    const auto revision = wait.revision.load(std::memory_order_acquire);
    if (revision) {
        wait.outcome.sourceFrame = wait.position.load(std::memory_order_acquire);
        wait.outcome.loopsRemaining = 1;
    }
    wait.preparedRevision = revision;
    std::uint32_t slot = 0;
    if (streams.FreeSlotCount() <= pendingStreams ||
        !streams.PeekPreparedFreeSlot(wait.channels, &slot)) return false;
    std::uint64_t token = 0;
    if (streams.ActivateSlot(slot, wait.fileIndex, wait.outcome.sourceFrame,
            wait.loopStart, wait.loopEnd, wait.outcome.loopsRemaining, &token) != VN_OK) {
        // Activation can fail after publishing the ring. Retire only that
        // generation and keep the parked file reference for a later retry.
        (void)streams.RetirePreparedSlot(streams.RingOf(slot), token);
        streams.ReclaimAfterWorkerFailure();
        return false;
    }
    wait.ring = streams.RingOf(slot);
    wait.ringToken = token;
    streams.ReleasePendingRef(wait.fileIndex);
    wait.state.store(WaitState::Ready, std::memory_order_release);
    return true;
}

bool VoicePool::PlanStreamResume(VnVoiceHandle source, Slot& slot, PreparedStreamCursor& cursor) noexcept {
    auto& wait = slot.streamWait;
    auto& render = slot.render;
    if (wait.state.load(std::memory_order_acquire) != WaitState::Ready ||
        wait.outcome.renderHandle != source || !wait.ring ||
        wait.ring->generation.load(std::memory_order_acquire) != wait.ringToken >> 32u) return false;
    const auto retry = [&]() {
        wait.state.store(WaitState::Retry, std::memory_order_release);
        return false;
    };
    if (wait.preparedRevision != wait.revision.load(std::memory_order_acquire)) return retry();
    // Only a ring from this seek generation can start a supply deadline.
    if (render.dynamicVoice && render.returnFramesLeft == UINT64_MAX)
        render.returnFramesLeft = m_streamReturnWindowFrames;
    if (wait.outcome.disposition == StreamParkDisposition::ResumeReady) {
        auto& ring = *wait.ring;
        const auto terminal = ring.TerminalReason();
        if (terminal == StreamTerminalReason::ProducerFailure ||
            terminal == StreamTerminalReason::IntegrityAbort) {
            render.detachedFailure = terminal == StreamTerminalReason::IntegrityAbort
                ? SourceTerminalKind::IntegrityAbort : SourceTerminalKind::ProducerFailure;
            return false;
        }
        const auto position = wait.position.load(std::memory_order_relaxed);
        const auto skip = wait.elapsed ? position - wait.preparedPosition : 0;
        if (skip >= ring.capacity) return retry();
        const auto available = ring.ReadAvailable();
        auto needed = ring.PrebufferTarget(render.prebufferTargetFrames);
        if (wait.elapsed && terminal == StreamTerminalReason::None) {
            // A moving source needs fresh interpolation history and a whole
            // output block, even if the startup prebuffer was much smaller.
            const auto& rs = render.resampler;
            const auto minimum = StreamReadWindow(std::max(rs.CurrentRatio(), rs.TargetRatio()), m_blockFrames);
            if (minimum > ring.capacity) {
                if (!render.dynamicVoice) return false;
                // A pitch command overtook preparation. Request a new window
                // without charging the supply deadline of the old generation.
                render.returnFramesLeft = UINT64_MAX;
                return retry();
            }
            const auto usable = ring.PrebufferTarget(ring.capacity);
            if (skip + minimum > usable) return retry();
            // Keep the requested lookahead wherever it fits. A saturated
            // ring cannot refill its elapsed prefix until the grant commits.
            needed = std::clamp(needed, static_cast<std::uint32_t>(minimum),
                                usable - static_cast<std::uint32_t>(skip));
        }
        if (terminal == StreamTerminalReason::None && available < skip + needed) return false;
        if (!PrepareStreamCursor(ring, static_cast<std::uint32_t>(skip), cursor)) return retry();
    }
    return true;
}

void VoicePool::CommitStreamResume(VnVoiceHandle source, Slot& slot, const PreparedStreamCursor& cursor,
                                   std::uint64_t blockIndex) noexcept {
    auto& wait = slot.streamWait;
    auto& render = slot.render;
    if (wait.outcome.disposition == StreamParkDisposition::ResumeReady) {
        cursor.Commit(*wait.ring);
        wait.ring->appliedFrame.store(blockIndex * m_blockFrames, std::memory_order_relaxed);
        wait.ring->appliedAudioBlock.store(blockIndex + 1, std::memory_order_release);
        if (wait.elapsed) {
            // The cursor proof already includes the prebuffer after catch-up.
            // Waiting for the original full-ring target a second time could
            // freeze a new dynamic stream above its producer refill watermark.
            if (render.dynamicVoice) render.streamGateOpen = true;
            const auto cursor = render.resampler.readIndex;
            render.resampler.writeIndex = cursor - std::min<std::uint64_t>(
                cursor - kResampleHistoryPad, kResampleHistoryPad);
        }
        render.streamFeedActivationStartFrame = wait.outcome.sourceFrame;
        render.streamFeedActivationLoopsRemaining = wait.outcome.loopsRemaining;
    }
    render.streamRing = wait.ring;
    render.streamRingToken = wait.ringToken;
    render.sourceTerminalStreamGeneration = static_cast<std::uint32_t>(wait.ringToken >> 32u);
    render.streamPressureWait = false;
    wait.ring->observationRender.store(source, std::memory_order_release);
    slot.streamRingToken.store(wait.ringToken, std::memory_order_release);
    if (wait.reservation || wait.filePin) wait.state.store(WaitState::Attached, std::memory_order_release);
    else {
        wait.state.store(WaitState::Idle, std::memory_order_release);
        m_streamWaitCount.fetch_sub(1, std::memory_order_relaxed);
    }
}

void VoicePool::CancelDynamicRequest(RenderSeat& seat, VnVoiceHandle request,
                                     VnVoiceHandle current) noexcept {
    if (!request || request == current) return;
    auto& slot = m_slots[static_cast<std::uint32_t>(request)];
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) ||
        slot.generation.load(std::memory_order_relaxed) != request >> 32 ||
        slot.dynamic.load(std::memory_order_acquire) != DynamicState::Queued ||
        !seat.requested.compare_exchange_strong(request, current, std::memory_order_acq_rel)) return;
    if (slot.preparedDecoder) {
        slot.preparedDecoder->Retire();
        slot.preparedDecoder = nullptr;
    }
    auto& wait = slot.streamWait;
    if (wait.state.load(std::memory_order_acquire) == WaitState::Ready)
        wait.state.store(WaitState::Retry, std::memory_order_release);
    slot.render.returnFramesLeft = UINT64_MAX;
    slot.dynamic.store(DynamicState::Virtual, std::memory_order_release);
}

void VoicePool::PlanRenderGrants(std::uint32_t blockFrames, bool collective) noexcept {
    m_yieldBudget = {};
    if (!m_renderSeats.Capacity()) return;
    for (auto& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
        if (slot.clockOnly.load(std::memory_order_relaxed)) continue;
        slot.render.plannedRender = !slot.render.virtualized;
        slot.render.plannedSeat = UINT32_MAX;
        slot.dynamicExitSeat = UINT32_MAX;
        auto& wait = slot.streamWait;
        if (slot.render.streamPressureWait && wait.state.load(std::memory_order_acquire) == WaitState::Failed) {
            if (wait.preparedRevision == wait.revision.load(std::memory_order_acquire))
                slot.render.detachedFailure = wait.failure;
            else
                wait.state.store(WaitState::Parked, std::memory_order_release);
        }
        if (!collective) slot.render.signalMemberActive = false;
    }
    auto audioSource = [this](VnVoiceHandle source) -> VoiceRenderContext* {
        const auto index = static_cast<std::uint32_t>(source);
        if (!source || index >= m_slots.size()) return nullptr;
        auto& slot = m_slots[index];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) ||
            slot.generation.load(std::memory_order_relaxed) != source >> 32 ||
            slot.clockOnly.load(std::memory_order_relaxed)) return nullptr;
        return &slot.render;
    };
    for (auto& seat : m_renderSeats) {
        seat.plan = {};
        const auto current = seat.current.load(std::memory_order_relaxed);
        auto request = seat.Requested();
        if (m_dynamicScheduling && request) {
            // The reservation can precede the Play command. Leave it open
            // for ranking until audio has installed the source.
            if (request != current && audioSource(request)) request = seat.ClaimRequest();
            auto* next = audioSource(request);
            auto* old = audioSource(current);
            if (!next && !IsAlive(request) && old && old->dynamicVoice) {
                // A pending source may have ended before it could take the seat.
                seat.requested.compare_exchange_strong(request, current, std::memory_order_acq_rel);
                request = current;
                next = old;
            }
            if (next && next->dynamicVoice) {
                auto& slot = m_slots[static_cast<std::uint32_t>(request)];
                const bool wanted = slot.wanted.load(std::memory_order_acquire);
                if (request != current && (!wanted || next->fading || next->timelineStopPending)) {
                    CancelDynamicRequest(seat, request, current);
                    request = current;
                } else if (request == current && !wanted && !next->fading && !next->timelineStopPending) {
                    request = 0;
                }
            }
        }
        if (request) {
            auto& slot = m_slots[static_cast<std::uint32_t>(request)];
            const auto desired = slot.elapsed.load(std::memory_order_acquire);
            if (desired != Elapsed::Live && audioSource(request)) {
                auto& ctx = slot.render;
                auto& wait = slot.streamWait;
                const auto state = wait.state.load(std::memory_order_acquire);
                if (desired == Elapsed::Quiet || ctx.fading || ctx.timelineStopPending) {
                    ctx.returnFramesLeft = UINT64_MAX;
                    if (state == WaitState::Ready)
                        wait.state.store(WaitState::Retry, std::memory_order_release);
                    // Do not lend a quiet seat to another voice, even on a
                    // virtual start. Pressure handoffs use a different owner.
                    slot.render.elapsedVirtual = true;
                    request = 0;
                } else if (ctx.streamPressureWait && ctx.returnFramesLeft == UINT64_MAX) {
                    ctx.returnFramesLeft = m_streamReturnWindowFrames;
                } else if (request == current || !ctx.elapsedVirtual) {
                    // The request can change twice before the first callback.
                    ctx.elapsedVirtual = false;
                    auto expected = Elapsed::Returning;
                    slot.elapsed.compare_exchange_strong(expected, Elapsed::Live,
                        std::memory_order_acq_rel);
                }
            }
        }
        if (request == current) {
            // A published claimant can retire before it has a start row.
            const auto held = seat.heldFor.load(std::memory_order_acquire);
            if (!held) continue;
#if defined(HARKEN_TEST_VOICE_RELEASE_HOOK)
            if (m_pressureReadHookForTest) m_pressureReadHookForTest(m_pressureReadContextForTest, false);
#endif
            if (IsAlive(held)) continue;
#if defined(HARKEN_TEST_VOICE_RELEASE_HOOK)
            if (m_pressureReadHookForTest) m_pressureReadHookForTest(m_pressureReadContextForTest, true);
#endif
            // A private cancellation can pass through Free and reuse the
            // same handle while this callback is reading it. Only published
            // retirement advances the generation and leaves an orphan.
            const auto& claimant = m_slots[static_cast<std::uint32_t>(held)];
            if (claimant.generation.load(std::memory_order_acquire) != held >> 32 &&
                audioSource(current) && seat.heldFor.load(std::memory_order_acquire) == held) {
                seat.plan.claimant = held;
                seat.plan.renderReturn.state = VoiceLimits::RenderReturn::Released;
                ++m_yieldBudget.available;
                ++m_yieldBudget.due;
            }
            continue;
        }
        auto* next = audioSource(request);
        if (request && !next) continue;
        auto* old = audioSource(current);
        if (old && old->dynamicVoice && (old->fading || old->timelineStopPending)) {
            CancelDynamicRequest(seat, request, current);
            continue;
        }
        std::uint32_t offset = 0;
        PreparedStreamCursor cursor{};
        if (next) {
            next->musicView = m_music.View(request);
            if (next->dynamicVoice) {
                offset = FirstRenderableOffset(*next, blockFrames);
                if (offset >= blockFrames) continue;
                // A same-frame variable write may have resolved after selection.
                // Recheck the first gain before the voice can claim a hard limit.
                if (!next->authoredVoice.order && next->gain.target < m_parkThresholdGain) {
                    CancelDynamicRequest(seat, request, current);
                    continue;
                }
            }
            if (next->streamPressureWait) {
                if (!PlanStreamResume(request, m_slots[static_cast<std::uint32_t>(request)], cursor)) continue;
                // A valid cursor has met the feed deadline. A later routing
                // or scratch rollback must not turn it into a stream timeout.
                if (next->dynamicVoice) next->returnFramesLeft = UINT64_MAX;
            }
            next->waitingForRender = !next->elapsedVirtual;
            if (!next->dynamicVoice && (old || next->mayUseYield)) {
                offset = FirstRenderableOffset(*next, blockFrames);
                if (offset >= blockFrames) continue;
            }
        }
        const bool terminal = old && next && next->terminalVictim == current;
        if (old) {
            old->plannedRender = terminal || offset != 0;
            if (old->dynamicVoice)
                m_slots[static_cast<std::uint32_t>(current)].dynamicExitSeat =
                    static_cast<std::uint32_t>(&seat - m_renderSeats.data());
        }
        if (next) {
            next->plannedRender = !terminal || offset != 0;
            next->plannedSeat = static_cast<std::uint32_t>(&seat - m_renderSeats.data());
        }
        seat.plan = {request, old, next, offset, terminal, cursor};
    }
}

bool VoicePool::CommitRenderGrants(BlockArena& arena, std::uint32_t blockFrames,
                                    std::uint64_t blockIndex) noexcept {
    const bool starting = NeedsRenderPreflight() && !m_limits.Rows().empty();
    if (!Managed() && !starting) return true;
    // A handoff must not silence an incumbent and only then discover that
    // the incoming channels, sends or effects need more scratch. Reserve
    // the complete batch once. Non-handoff blocks keep their usual paths.
    const auto bytesFor = [=, this](const VoiceRenderContext& ctx) {
        return VoiceCascadeScratchBytes(ctx, blockFrames, m_mixChannels);
    };
    const bool transfer = std::any_of(m_renderSeats.begin(), m_renderSeats.end(),
        [](const auto& seat) {
            return seat.plan.next && (seat.plan.old || seat.plan.next->elapsedVirtual);
        });
    if (transfer || starting) {
        std::uint64_t bytes = 0;
        for (const auto& slot : m_slots) {
            if (IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) &&
                slot.render.plannedRender) bytes += bytesFor(slot.render);
        }
        for (const auto& seat : m_renderSeats) {
            const auto& plan = seat.plan;
            if (!plan.old || !plan.next) continue;
            if (plan.offset) {
                // The two jobs write disjoint samples of the larger plane set.
                bytes -= std::min(bytesFor(*plan.old), bytesFor(*plan.next));
            } else if (plan.terminal) {
                // Check that the successor will fit before starting the fade.
                bytes += std::max(bytesFor(*plan.old), bytesFor(*plan.next)) - bytesFor(*plan.old);
            }
        }
        if (bytes > arena.CapacityBytes()) return false;
        auto* planes = arena.AllocFloatsHigh(static_cast<std::size_t>(bytes / sizeof(float)));
        if (!planes) return false;
        for (const auto& seat : m_renderSeats) {
            const auto& plan = seat.plan;
            if (!plan.old || !plan.next || !plan.offset) continue;
            plan.old->sharedPlaneBase = plan.next->sharedPlaneBase = planes;
            planes += std::max(bytesFor(*plan.old), bytesFor(*plan.next)) / sizeof(float);
        }
        for (auto& slot : m_slots) {
            if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
            auto& ctx = slot.render;
            if (!ctx.plannedRender || ctx.sharedPlaneBase) continue;
            ctx.sharedPlaneBase = planes;
            planes += bytesFor(ctx) / sizeof(float);
        }
    }
    for (auto& seat : m_renderSeats) {
        const auto& plan = seat.plan;
        if (plan.offset == UINT32_MAX) continue;
        auto* old = plan.old;
        auto* next = plan.next;
        if (old) {
            if (plan.terminal) {
                if (!old->fading) {
                    old->displaced = true;
                    old->fading = true;
                    old->fadeTotalFrames = plan.offset ? plan.offset : blockFrames;
                    old->fadeDoneFrames = 0;
                    old->fadeStartOffsetInBlock = 0;
                }
                // An immediate untimed request waits one bounded fade. Hard
                // starts without room for a fade are refused during planning.
                if (!plan.offset) continue;
            }
            if (plan.offset) old->renderUntil = plan.offset;
            else old->virtualized = true;
            if (old->dynamicVoice) old->elapsedVirtual = true;
        }
        if (next) {
            if (next->dynamicVoice) {
                auto& slot = m_slots[static_cast<std::uint32_t>(plan.request)];
                const auto index = static_cast<std::uint32_t>(&seat - m_renderSeats.data());
                if (next->plannedSeat != index) {
                    // Only a denied request can donate its seat. Keep both
                    // published claims intact until the whole batch fits.
                    auto& origin = m_renderSeats[next->plannedSeat];
                    seat.requested.store(plan.request, std::memory_order_release);
                    slot.renderSeat.store(index, std::memory_order_release);
                    auto request = plan.request;
                    origin.requested.compare_exchange_strong(request,
                        origin.current.load(std::memory_order_relaxed), std::memory_order_acq_rel);
                    next->plannedSeat = index;
                }
                next->mediaDecoder = slot.preparedDecoder;
                slot.preparedDecoder = nullptr;
            }
            if (next->streamPressureWait)
                CommitStreamResume(plan.request, m_slots[static_cast<std::uint32_t>(plan.request)],
                                   plan.cursor, blockIndex);
            if (next->elapsedVirtual) {
                auto& slot = m_slots[static_cast<std::uint32_t>(plan.request)];
                auto expected = Elapsed::Returning;
                slot.elapsed.compare_exchange_strong(expected, Elapsed::Live, std::memory_order_acq_rel);
                next->elapsedVirtual = false;
                next->returnFramesLeft = UINT64_MAX;
                if (!next->firstBlock && !next->streamRing) {
                    auto& rs = next->resampler;
                    const auto distance = rs.readIndex - kResampleHistoryPad;
                    const auto history = std::min<std::uint64_t>(distance, kResampleHistoryPad);
                    rs.writeIndex = rs.readIndex - history;
                    MapLoopedSourceFrame(next->sourceActivationStartFrame, next->sourceActivationLoopsRemaining,
                        distance - history, next->pcm.frames, next->loopStartFrame, next->loopEndFrame,
                        &next->srcCursor, &next->loopPassesRemaining);
                    if (!next->loopInfinite)
                        next->completedLoopPasses = next->sourceActivationLoopsRemaining - next->loopPassesRemaining;
                }
                // A change before the start gate opens must preserve the attack.
                if (!next->firstBlock) {
                    next->resyncFadeFrames = std::max(1u, m_sampleRate / 200u);
                    next->resyncFadeInDone = 0;
                }
            }
            next->waitingForRender = false;
            next->virtualized = false;
        }
        if (old && old->dynamicVoice && !next) {
            auto previous = seat.current.load(std::memory_order_relaxed);
            seat.requested.compare_exchange_strong(previous, 0, std::memory_order_acq_rel);
        }
        seat.current.store(plan.request, std::memory_order_release);
        if (next && next->dynamicVoice)
            m_slots[static_cast<std::uint32_t>(plan.request)].dynamic.store(
                DynamicState::Live, std::memory_order_release);
    }
    if (m_dynamicScheduling && transfer) {
        const auto peak = m_dynamicHighWater.load(std::memory_order_relaxed);
        if (peak < m_renderCapacity) {
            const auto active = ActiveCount();
            if (active > peak) m_dynamicHighWater.store(active, std::memory_order_relaxed);
        }
    }
    return true;
}

std::uint32_t VoicePool::SlotAllowance() const noexcept {
    const auto limit = Capacity();
    if (m_slots.ConstructedCount() <= limit) return limit;
    // A return to a legacy pack shrinks only the claim window. Sources
    // already installed above it (including scheduled ones) still own
    // capacity. ActiveCount includes those sources but not silent clocks.
    const auto reserved = ActiveCount();
    return reserved < limit ? limit - reserved : 0;
}

bool VoicePool::HasFreeSlot() const {
    if (!SlotAllowance()) return false;
    const auto limit = Capacity();
    if (m_slots.ConstructedCount() < limit) return true;
    for (std::uint32_t i = 0; i < limit; ++i)
        if (CanClaimSlot(m_slots[i])) return true;
    return false;
}

std::uint32_t VoicePool::AvailableSlotCount() const {
    const auto limit = Capacity();
    std::uint32_t count = limit;
    for (std::uint32_t i = 0; i < std::min(limit, m_slots.ConstructedCount()); ++i)
        if (!CanClaimSlot(m_slots[i])) --count;
    return std::min(count, SlotAllowance());
}

bool VoicePool::FreeSlotGeneration(std::uint32_t slot,
                                   std::uint32_t* outGeneration) const {
    if (slot >= Capacity() || outGeneration == nullptr) return false;
    if (slot >= m_slots.ConstructedCount()) {
        *outGeneration = 1;
        return true;
    }
    if (!CanClaimSlot(m_slots[slot]) || !SlotAllowance()) return false;
    *outGeneration =
        m_slots[slot].generation.load(std::memory_order_relaxed);
    return true;
}

VnResult VoicePool::CheckCapacityForPlay() {
    if (HasFreeSlot()) return VN_OK;
    // Count the refusal exactly as Play() would: the probe stands in for
    // the claim in the logic side's refusal ordering.
    ++m_noVoiceRefusals;
    return VN_NO_VOICE;
}

bool VoicePool::IsAlive(VnVoiceHandle handle) const noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    if (handle == 0 || index >= m_slots.size()) return false;
    const auto& slot = m_slots[index];
    const auto state = slot.state.load(std::memory_order_acquire);
    return state != SlotState::Free && state != SlotState::Quarantined &&
        slot.generation.load(std::memory_order_acquire) ==
            static_cast<std::uint32_t>(handle >> 32);
}

VnResult VoicePool::CheckLive(VnVoiceHandle handle) {
    if (!IsAlive(handle)) {
        ++m_staleHandleHits;
        return VN_STALE_HANDLE;
    }
    return VN_OK;
}

void VoicePool::ApplyTimelineGatedPlay(
    VnVoiceHandle handle, VnVoiceHandle sourceIdentity,
    std::uint64_t sourceStartFrame, std::uint64_t packedArmToken,
    std::uint64_t blockIndex) {
    Slot* slot = SlotFor(handle);
    if (slot != nullptr &&
        slot->state.load(std::memory_order_acquire) == SlotState::Claimed) {
        slot->render.timelineGated = true;
        slot->render.timelineArmSlot =
            static_cast<std::uint32_t>(packedArmToken);
        slot->render.timelineArmGeneration =
            static_cast<std::uint32_t>(packedArmToken >> 32);
        if (m_timelineArms != nullptr) {
            const TimelineArmTable::Row* row = m_timelineArms->RowAt(
                slot->render.timelineArmSlot);
            if (row != nullptr &&
                row->identity.load(std::memory_order_acquire) ==
                    packedArmToken) {
                slot->render.timelineParentGroup = row->parentGroup;
                slot->render.timelineGroupMemberIndex = row->memberIndex;
            }
        }
    }
    ApplyPlay(handle, sourceIdentity, sourceStartFrame, blockIndex);
}

// Before the timeline resolves its start gates either owner may render.
// Each seat therefore reserves the larger of the two plane sets. Rows
// without a seat keep their clocks but never allocate cascade scratch.
void VoicePool::BudgetRenderSeats(std::uint32_t blockFrames) const noexcept {
    if (!m_renderSeats.Capacity()) return;
    for (const auto& slot : m_slots) {
        slot.renderBytes = 0;
        slot.budgetIncludesTimeline = false;
    }
    const auto source = [this](VnVoiceHandle handle) -> const Slot* {
        const auto i = static_cast<std::uint32_t>(handle);
        if (!handle || i >= m_slots.size()) return nullptr;
        const auto& slot = m_slots[i];
        return IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) &&
            !slot.clockOnly.load(std::memory_order_relaxed) &&
            slot.generation.load(std::memory_order_relaxed) == handle >> 32 ? &slot : nullptr;
    };
    for (const auto& seat : m_renderSeats) {
        auto* current = source(seat.current.load(std::memory_order_relaxed));
        auto* next = source(seat.Requested());
        const auto* owner = current ? current : next;
        if (!owner) continue;
        const auto charge = [=, this](const Slot* slot) {
            const auto& ctx = slot->render;
            if (NeedsRenderPreflight() && ctx.timelineGated && !IsNull(ctx.authoredVoice.sound)) return;
            owner->renderBytes = std::max(owner->renderBytes,
                VoiceCascadeScratchBytes(ctx, blockFrames, m_mixChannels));
            owner->budgetIncludesTimeline |= ctx.timelineArmSlot != UINT32_MAX &&
                ctx.timelineArmGeneration != 0;
        };
        charge(owner);
        if (current && next && current != next) charge(next);
    }
}

std::uint64_t VoicePool::RenderBytes(const Slot& slot, std::uint32_t blockFrames) const noexcept {
    if (slot.clockOnly.load(std::memory_order_relaxed)) return 0;
    // Timeline admission precedes the final start window. Charge existing
    // sources here, then reserve the actual winning set in CommitRenderGrants.
    // Charging every provisional leaf could prevent any decision at all.
    if (!Managed() && NeedsRenderPreflight() && slot.render.timelineGated &&
        !IsNull(slot.render.authoredVoice.sound)) return 0;
    return m_renderSeats.Capacity() ? slot.renderBytes :
        VoiceCascadeScratchBytes(slot.render, blockFrames, m_mixChannels);
}

std::uint64_t VoicePool::ScratchBytesBeforeTimeline(
    std::uint32_t blockFrames) const noexcept {
    BudgetRenderSeats(blockFrames);
    std::uint64_t requiredBytes = 0;
    std::uint64_t requiredThroughLastTimeline = 0;
    for (const Slot& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
            continue;
        }
        const VoiceRenderContext& render = slot.render;
        requiredBytes += RenderBytes(slot, blockFrames);
        if (slot.budgetIncludesTimeline || (render.timelineArmSlot != UINT32_MAX &&
            render.timelineArmGeneration != 0)) {
            requiredThroughLastTimeline = requiredBytes;
        }
    }
    return requiredThroughLastTimeline;
}

std::uint64_t VoicePool::TimelineScratchBytes(
    std::uint32_t blockFrames) const noexcept {
    BudgetRenderSeats(blockFrames);
    std::uint64_t requiredBytes = 0;
    for (const Slot& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
            continue;
        }
        const VoiceRenderContext& render = slot.render;
        if (!slot.budgetIncludesTimeline && (render.timelineArmSlot == UINT32_MAX ||
            render.timelineArmGeneration == 0)) {
            continue;
        }
        requiredBytes += RenderBytes(slot, blockFrames);
    }
    return requiredBytes;
}

bool VoicePool::AdmitTimelineQuantum(
    std::uint32_t arenaAvailableBytes,
    std::uint32_t blockFrames) const noexcept {
    return ScratchBytesBeforeTimeline(blockFrames) <= arenaAvailableBytes;
}

bool VoicePool::AdmitTimelineQuantum(
    std::uint32_t arenaAvailableBytes, std::uint32_t blockFrames,
    const DecisionTable* decisions,
    const ScratchDecisionState* currentSlices,
    std::uint32_t currentSliceCount,
    const std::uint32_t* controlRenderGenerations,
    std::uint32_t controlRenderCount) const noexcept {
    const bool decisionScratch = decisions != nullptr && currentSlices != nullptr;
    if (!decisionScratch && (controlRenderGenerations == nullptr || controlRenderCount == 0)) {
        return AdmitTimelineQuantum(arenaAvailableBytes, blockFrames);
    }
    BudgetRenderSeats(blockFrames);
    std::uint64_t requiredBytes = 0;
    std::uint64_t requiredThroughLastTimeline = 0;
    for (std::uint32_t renderSlot = 0; renderSlot < m_slots.size();
         ++renderSlot) {
        const Slot& slot = m_slots[renderSlot];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
            continue;
        }
        const VoiceRenderContext& render = slot.render;
        const bool controlTarget = controlRenderGenerations != nullptr &&
            renderSlot < controlRenderCount && controlRenderGenerations[renderSlot] != 0 &&
            controlRenderGenerations[renderSlot] == slot.generation.load(std::memory_order_relaxed);
        bool exclude = false;
        if (decisionScratch && !controlTarget && render.timelineGated && render.timelineParentGroup.Valid() &&
            render.timelineArmSlot != UINT32_MAX &&
            render.timelineArmGeneration != 0 && m_timelineArms != nullptr) {
            const std::uint32_t renderGeneration =
                slot.generation.load(std::memory_order_relaxed);
            const TimelineArmToken token{
                render.timelineArmSlot, render.timelineArmGeneration,
                renderSlot, renderGeneration};
            TimelineArmObservation arm{};
            DecisionCommittedSnapshot decision{};
            const DecisionToken parent =
                render.timelineParentGroup.decision;
            if (m_timelineArms->Observe(token, &arm) &&
                arm.state == ArmState::CancelRequested &&
                arm.memberIndex == render.timelineGroupMemberIndex &&
                arm.parentGroup.decision.slot == parent.slot &&
                arm.parentGroup.decision.generation == parent.generation &&
                decisions->CaptureCommitted(parent, &decision) &&
                (decision.audioState == AudioGroupState::Invalidated ||
                 decision.audioState == AudioGroupState::DeadlineInvalidated ||
                 decision.audioState ==
                     AudioGroupState::PostStartInvalidated ||
                 decision.audioState ==
                     AudioGroupState::PostStartDeadlineInvalidated)) {
                const auto* end = currentSlices + currentSliceCount;
                const auto* found = std::lower_bound(currentSlices, end, parent.slot,
                    [](const auto& slice, std::uint32_t slot) { return slice.decision.slot < slot; });
                const bool sliceClaimed = found != end && found->decision.slot == parent.slot &&
                    found->decision.generation == parent.generation && found->currentSliceClaimed;
                exclude = !sliceClaimed;
            }
        }
        if (exclude) {
            continue;
        }
        requiredBytes += RenderBytes(slot, blockFrames);
        if (controlTarget || slot.budgetIncludesTimeline || (render.timelineArmSlot != UINT32_MAX &&
            render.timelineArmGeneration != 0)) {
            requiredThroughLastTimeline = requiredBytes;
        }
    }
    return requiredThroughLastTimeline <= arenaAvailableBytes;
}

void VoicePool::BeginTimelineQuantum(std::uint64_t quantumIndex) noexcept {
    assert(!m_timelineQuantumOpen);
    m_timelineQuantumOpen = true;
    for (Slot& slot : m_slots) {
        auto state = slot.state.load(std::memory_order_acquire);
        if (state == SlotState::Rendering) {
            auto expected = state;
            if (!slot.state.compare_exchange_strong(expected, SlotState::TimelineCallbackHeld,
                std::memory_order_acq_rel, std::memory_order_acquire)) continue;
            state = SlotState::TimelineCallbackHeld;
        }
        if (!IsAudioRenderingState(state)) continue;
        VoiceEventSpan& span = slot.render.timelineEvents;
        assert(slot.timelineProvenMask == 0);
        span.quantumIndex = quantumIndex;
        span.renderGeneration = slot.generation.load(std::memory_order_relaxed);
        span.eventCount = 0;
        slot.timelinePageEventCount = 0;
        slot.timelineLaneEventCount = 0;
        ++slot.timelineReservationEpoch;
        slot.timelineReservedMask = 0;
        slot.timelineFilledMask = 0;
        std::fill(std::begin(slot.timelineReservationCounts),
                  std::end(slot.timelineReservationCounts), 0);
    }
}

bool VoicePool::TimelineBindingValid(
    std::uint32_t renderSlot, std::uint32_t renderGeneration) const noexcept {
    if (renderSlot >= m_slots.size()) {
        return false;
    }
    const Slot& slot = m_slots[renderSlot];
    const SlotState state = slot.state.load(std::memory_order_relaxed);
    return (IsAudioRenderingState(state) || state == SlotState::Claimed) &&
           slot.generation.load(std::memory_order_relaxed) == renderGeneration;
}

bool VoicePool::PrepareSourceExit(VnVoiceHandle handle, FrontierSourceExitVoice& binding) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || slot->state.load(std::memory_order_acquire) != SlotState::Prepared ||
        binding.source == nullptr || !binding.release.Valid() || binding.release.slot != binding.renderSlot ||
        ReleaseObserved(binding.release) || binding.attached || binding.next != nullptr ||
        binding.renderSlot != static_cast<std::uint32_t>(handle) ||
        binding.renderGeneration != static_cast<std::uint32_t>(handle >> 32)) return false;
    binding.next = slot->render.sourceExits;
    slot->render.sourceExits = &binding;
    binding.attached = true;
    return true;
}

bool VoicePool::ValidateSourceExit(const FrontierSourceExit& source, const FrontierGroupBinding& group) const noexcept {
    if (source.decisions == nullptr || !source.source.Valid() ||
        source.stopFrame < source.fadeStartFrame || source.stopFrame == UINT64_MAX ||
        source.fadeElapsedFrames > UINT64_MAX - (source.stopFrame - source.fadeStartFrame) ||
        (source.fadeElapsedFrames != 0 && (!source.fade || source.stopFrame == source.fadeStartFrame)) ||
        source.fadeStartFrame != group.transition.audibleFrame ||
        !source.decisions->IsFrontierSliceDependencyFor(source.dependency, group, source.source)) return false;
    for (std::size_t index = 0; index < source.initialVoices.size(); ++index) {
        const auto* binding = source.initialVoices[index];
        if (binding == nullptr || binding->source != &source || binding->renderGeneration == 0 ||
            binding->renderSlot >= m_slots.ConstructedCount() || !binding->release.Valid() ||
            binding->release.slot != binding->renderSlot || binding->attached || binding->next != nullptr) return false;
        for (std::size_t prior = 0; prior < index; ++prior)
            if (source.initialVoices[prior]->renderSlot == binding->renderSlot &&
                source.initialVoices[prior]->renderGeneration == binding->renderGeneration) return false;
        const auto& slot = m_slots[binding->renderSlot];
        if (ReleaseObserved(binding->release)) continue;
        if (slot.generation.load(std::memory_order_acquire) != binding->renderGeneration) return false;
        const auto state = slot.state.load(std::memory_order_acquire);
        if (!IsAudioRenderingState(state) && state != SlotState::VariableStartWaiting &&
            state != SlotState::Free && state != SlotState::Quarantined) return false;
    }
    return true;
}

void VoicePool::ApplySourceExit(const FrontierSourceExit& source) noexcept {
    for (auto* binding : source.initialVoices) {
        auto& slot = m_slots[binding->renderSlot];
        const auto state = slot.state.load(std::memory_order_relaxed);
        if (ReleaseObserved(binding->release) ||
            slot.generation.load(std::memory_order_relaxed) != binding->renderGeneration ||
            (!IsAudioRenderingState(state) && state != SlotState::VariableStartWaiting)) continue;
        binding->next = slot.render.sourceExits;
        slot.render.sourceExits = binding;
        binding->attached = true;
    }
}

void VoicePool::FinalizeTimelineQuantum(std::uint64_t quantumIndex) noexcept {
    for (Slot& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
        assert(slot.timelineProvenMask == 0);
        auto& span = slot.render.timelineEvents;
        if (span.quantumIndex != quantumIndex) continue;
        const auto existingCutoff = SelectAuthoredRootStop(span, m_blockFrames,
            slot.render.authoredRootStopFrame, slot.render.authoredRootStopControl.Stop().authoredStopOperation);
        auto** link = &slot.render.sourceExits;
        while (*link != nullptr) {
            auto& binding = **link;
            const auto& source = *binding.source;
            const auto status = source.decisions == nullptr ? FrontierSliceDependencyStatus::Rejected :
                source.decisions->ReadFrontierSliceDependency(source.dependency);
            if (status == FrontierSliceDependencyStatus::Rejected) {
                *link = binding.next;
                binding.next = nullptr;
                binding.active = false;
                binding.detachedAudioSequence.store(quantumIndex + 1u, std::memory_order_release);
                continue;
            }
            binding.active = status == FrontierSliceDependencyStatus::Applied;
            if (binding.active && source.stop && source.stopFrame < existingCutoff.frame &&
                source.stopFrame < slot.render.authoredRootStopFrame) {
                // The original transition dependency authorizes this cutoff.
                // It is not an authored root-stop operation or a new claim.
                slot.render.authoredRootStopFrame = source.stopFrame;
                slot.render.authoredRootStopControl = VoiceTimelineEvent{TimelineEventKind::Stop};
                slot.render.authoredRootStopControl.authoredRootStop = true;
                slot.render.authoredRootStopControl.authoredFadeOutCandidate = source.fade;
            }
            link = &binding.next;
        }
        // Fixed Page and lane slots share a stable sort without allocating.
        for (std::uint32_t current = 1; current < span.eventCount; ++current) {
            const auto event = span.events[current];
            auto position = current;
            while (position != 0) {
                const auto& prior = span.events[position - 1];
                if (prior.offset < event.offset ||
                    (prior.offset == event.offset && !(event.order < prior.order))) break;
                span.events[position] = prior;
                --position;
            }
            span.events[position] = event;
        }
        // Every serial claim is complete here. Merge only actual eligible stops,
        // including stops from another Page/lane, before any worker reads guards.
        const auto cutoff = SelectAuthoredRootStop(span, m_blockFrames,
            slot.render.authoredRootStopFrame,
            slot.render.authoredRootStopControl.Stop().authoredStopOperation);
        if (cutoff.frame != UINT64_MAX) {
            for (std::uint32_t index = 0; index < span.eventCount; ++index) {
                auto& guard = span.events[index].frontierProof;
                if (guard.state != FrontierEventState::Legacy &&
                    guard.Eligible(quantumIndex, span.renderGeneration) &&
                    cutoff.frame < guard.cutoffFrame) {
                    guard.cutoffFrame = cutoff.frame;
                    guard.cutoffOperation = cutoff.operation;
                }
            }
        }
        ++slot.timelineReservationEpoch;
    }
    m_timelineQuantumOpen = false;
    if (!m_originalSourceCallbackOpen) ReturnTimelineCallbackStorage();
}

void VoicePool::ReturnTimelineCallbackStorage() noexcept {
    for (auto& slot : m_slots) {
        if (slot.state.load(std::memory_order_acquire) != SlotState::TimelineCallbackHeld) continue;
        auto expected = SlotState::TimelineCallbackHeld;
        (void)slot.state.compare_exchange_strong(expected, SlotState::Rendering,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }
}

bool VoicePool::CanAppendTimelineEvents(
    std::uint32_t renderSlot, std::uint32_t renderGeneration,
    std::uint64_t quantumIndex, std::uint32_t eventCount) const noexcept {
    if (renderSlot >= m_slots.size() ||
        eventCount > kTimelineMaxEventsPerVoiceQuantum) {
        return false;
    }
    const Slot& slot = m_slots[renderSlot];
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
        slot.generation.load(std::memory_order_relaxed) != renderGeneration) {
        return false;
    }
    const VoiceEventSpan& span = slot.render.timelineEvents;
    return span.quantumIndex == quantumIndex &&
           span.renderGeneration == renderGeneration &&
           span.eventCount <= kTimelineMaxCombinedEventsPerVoiceQuantum &&
           slot.timelinePageEventCount <= kTimelineMaxEventsPerVoiceQuantum &&
           eventCount <= kTimelineMaxEventsPerVoiceQuantum - slot.timelinePageEventCount &&
           eventCount <= kTimelineMaxCombinedEventsPerVoiceQuantum - span.eventCount;
}

bool VoicePool::AppendTimelineEvent(
    std::uint32_t renderSlot, std::uint32_t renderGeneration,
    std::uint64_t quantumIndex, const VoiceTimelineEvent& event) noexcept {
    if (renderSlot >= m_slots.size()) {
        return false;
    }
    Slot& slot = m_slots[renderSlot];
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
        slot.generation.load(std::memory_order_relaxed) != renderGeneration) {
        return false;
    }
    VoiceEventSpan& span = slot.render.timelineEvents;
    if (span.quantumIndex != quantumIndex ||
        span.renderGeneration != renderGeneration ||
        span.eventCount >= kTimelineMaxCombinedEventsPerVoiceQuantum ||
        slot.timelinePageEventCount >= kTimelineMaxEventsPerVoiceQuantum) {
        return false;
    }
    span.events[span.eventCount++] = event;
    ++slot.timelinePageEventCount;
    return true;
}

bool VoicePool::ReserveTimelineEvents(
    std::uint32_t renderSlot, std::uint32_t renderGeneration,
    std::uint64_t quantumIndex, std::uint32_t count,
    VoiceTimelineReservation* out) noexcept {
    static_assert(kTimelineMaxCombinedEventsPerVoiceQuantum < 32);
    if (out == nullptr || count == 0 ||
        !CanAppendTimelineEvents(renderSlot, renderGeneration, quantumIndex, count)) return false;
    auto& slot = m_slots[renderSlot];
    auto& span = slot.render.timelineEvents;
    const auto first = span.eventCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& event = span.events[first + i];
        event = {};
        event.frontierProof.state = FrontierEventState::Pending;
        event.frontierProof.quantum = quantumIndex;
        event.frontierProof.renderGeneration = renderGeneration;
    }
    slot.timelineReservedMask |= ((1u << count) - 1u) << first;
    slot.timelineReservationCounts[first] = static_cast<std::uint8_t>(count);
    span.eventCount += count;
    slot.timelinePageEventCount += count;
    *out = {renderSlot, renderGeneration, quantumIndex,
        slot.timelineReservationEpoch, first, count};
    return true;
}

bool VoicePool::ReserveLaneTimelineEvents(
    std::uint32_t renderSlot, std::uint32_t renderGeneration,
    std::uint64_t quantumIndex, std::uint32_t count,
    VoiceTimelineReservation* out) noexcept {
    if (out == nullptr || count == 0 || renderSlot >= m_slots.size() ||
        count > kTimelineMaxLaneEventsPerVoiceQuantum) return false;
    auto& slot = m_slots[renderSlot];
    auto& span = slot.render.timelineEvents;
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
        slot.generation.load(std::memory_order_relaxed) != renderGeneration ||
        span.quantumIndex != quantumIndex || span.renderGeneration != renderGeneration ||
        slot.timelineLaneEventCount > kTimelineMaxLaneEventsPerVoiceQuantum ||
        count > kTimelineMaxLaneEventsPerVoiceQuantum - slot.timelineLaneEventCount ||
        span.eventCount > kTimelineMaxCombinedEventsPerVoiceQuantum ||
        count > kTimelineMaxCombinedEventsPerVoiceQuantum - span.eventCount) return false;
    const auto first = span.eventCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& event = span.events[first + i];
        event = {};
        event.frontierProof.state = FrontierEventState::Pending;
        event.frontierProof.quantum = quantumIndex;
        event.frontierProof.renderGeneration = renderGeneration;
    }
    slot.timelineReservedMask |= ((1u << count) - 1u) << first;
    slot.timelineReservationCounts[first] = static_cast<std::uint8_t>(count);
    span.eventCount += count;
    slot.timelineLaneEventCount += count;
    *out = {renderSlot, renderGeneration, quantumIndex,
        slot.timelineReservationEpoch, first, count};
    return true;
}

VoicePool::Slot* VoicePool::ResolveTimelineReservation(
    const VoiceTimelineReservation& reservation) noexcept {
    if (reservation.renderSlot >= m_slots.size() || reservation.count == 0 ||
        reservation.first >= kTimelineMaxCombinedEventsPerVoiceQuantum ||
        reservation.count > kTimelineMaxCombinedEventsPerVoiceQuantum - reservation.first) return nullptr;
    auto& slot = m_slots[reservation.renderSlot];
    const auto& span = slot.render.timelineEvents;
    const auto mask = ((1u << reservation.count) - 1u) << reservation.first;
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
        slot.generation.load(std::memory_order_relaxed) != reservation.renderGeneration ||
        slot.timelineReservationEpoch != reservation.epoch ||
        slot.timelineReservationCounts[reservation.first] != reservation.count ||
        span.quantumIndex != reservation.quantum ||
        span.renderGeneration != reservation.renderGeneration ||
        span.eventCount < reservation.first + reservation.count ||
        (slot.timelineReservedMask & mask) != mask) return nullptr;
    return &slot;
}

bool VoicePool::StageReservedTimelineEvent(const VoiceTimelineReservation& reservation,
    std::uint32_t index, const VoiceTimelineEvent& event,
    const FrontierEntryReceiptRef& entry, const FrontierDueOperationRef& operation) noexcept {
    auto* slot = ResolveTimelineReservation(reservation);
    const auto& guard = event.frontierProof;
    if (slot == nullptr || index >= reservation.count ||
        guard.state != FrontierEventState::Pending || !entry.Valid() ||
        !operation.Valid() || guard.quantum != reservation.quantum ||
        guard.renderGeneration != reservation.renderGeneration) return false;
    const auto position = reservation.first + index;
    const auto mask = 1u << position;
    auto& destination = slot->render.timelineEvents.events[position];
    if ((slot->timelineFilledMask & mask) != 0 ||
        destination.frontierProof.state != FrontierEventState::Pending) return false;
    destination = event;
    destination.frontierProof.origin_ = FrozenFrontierEventProof::Origin::Page;
    slot->timelineFilledMask |= mask;
    return true;
}

bool VoicePool::ProveTimelineReservation(const VoiceTimelineReservation& reservation,
    VoiceTimelineReservationProof* out) noexcept {
    auto* slot = ResolveTimelineReservation(reservation);
    if (slot == nullptr || out == nullptr || out->events_ != nullptr) return false;
    const auto mask = ((1u << reservation.count) - 1u) << reservation.first;
    if ((slot->timelineFilledMask & mask) != mask ||
        (slot->timelineProvenMask & mask) != 0) return false;
    auto* events = slot->render.timelineEvents.events + reservation.first;
    for (std::uint32_t i = 0; i < reservation.count; ++i) {
        if (events[i].frontierProof.state != FrontierEventState::Pending) return false;
    }
    out->events_ = events;
    out->count_ = reservation.count;
    out->claims_ = &slot->timelineProvenMask;
    out->mask_ = mask;
    slot->timelineProvenMask |= mask;
    return true;
}

bool VoicePool::MatchesHeldLaneStart(std::uint32_t renderSlot,
    std::uint32_t renderGeneration, std::uint64_t quantum,
    const VoiceTimelineEvent& expected, const VoiceTimelineReservationProof& proof,
    const TimelineArmTable::LaneAudioProof& arm,
    const VariableTimelineInitializerProof& initializer) noexcept {
    if (renderSlot >= m_slots.size() || !proof.Valid() || proof.count_ != 1u ||
        expected.Kind() != TimelineEventKind::Start || proof.mask_ == 0u ||
        (proof.mask_ & (proof.mask_ - 1u)) != 0u) return false;
    const auto& slot = m_slots[renderSlot];
    const auto& span = slot.render.timelineEvents;
    if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) ||
        slot.generation.load(std::memory_order_acquire) != renderGeneration ||
        span.renderGeneration != renderGeneration || span.quantumIndex != quantum ||
        proof.claims_ != &slot.timelineProvenMask ||
        (slot.timelineProvenMask & proof.mask_) != proof.mask_ ||
        (slot.timelineFilledMask & proof.mask_) != proof.mask_ ||
        (slot.timelineReservedMask & proof.mask_) != proof.mask_) return false;
    std::uint32_t index = 0;
    while (index < kTimelineMaxCombinedEventsPerVoiceQuantum &&
        (proof.mask_ & (1u << index)) == 0u) ++index;
    if (index >= span.eventCount || proof.events_ != &span.events[index] ||
        slot.timelineReservationCounts[index] != 1u) return false;
    const auto& actual = *proof.events_;
    if (actual.Kind() != expected.Kind() || actual.offset != expected.offset ||
        !(actual.order == expected.order) || actual.frame != 0u || actual.endFrame != 0u ||
        actual.authoredRootStop || actual.authoredFadeOutCandidate ||
        actual.envelopeCurve != nullptr || actual.value != 0u || actual.firstOutputDeferred ||
        actual.frontierProof.state != FrontierEventState::Pending ||
        actual.frontierProof.origin_ != FrozenFrontierEventProof::Origin::Lane ||
        actual.frontierProof.quantum != quantum ||
        actual.frontierProof.renderGeneration != renderGeneration) return false;
    VariableTimelineInitializerProof fresh;
    if (!ProveTimelineVariableInitializer(renderSlot, renderGeneration, arm, &fresh)) return false;
    return fresh.Valid() == initializer.Valid() &&
        (!fresh.Valid() || (fresh.row_ == initializer.row_ &&
            fresh.nativeHandle_ == initializer.nativeHandle_ &&
            fresh.commands_ == initializer.commands_ && fresh.commandCount_ == initializer.commandCount_ &&
            fresh.order_.frame == initializer.order_.frame &&
            fresh.order_.sequence == initializer.order_.sequence &&
            fresh.order_.ordinal == initializer.order_.ordinal));
}

bool VoicePool::StageReservedLaneTimelineEvent(
    const VoiceTimelineReservation& reservation, std::uint32_t index,
    const VoiceTimelineEvent& event) noexcept {
    auto* slot = ResolveTimelineReservation(reservation);
    const auto& guard = event.frontierProof;
    if (slot == nullptr || index >= reservation.count ||
        guard.state != FrontierEventState::Pending ||
        guard.origin_ == FrozenFrontierEventProof::Origin::Page || guard.quantum != reservation.quantum ||
        guard.renderGeneration != reservation.renderGeneration) return false;
    const auto position = reservation.first + index;
    const auto mask = 1u << position;
    auto& destination = slot->render.timelineEvents.events[position];
    if ((slot->timelineFilledMask & mask) != 0 ||
        destination.frontierProof.state != FrontierEventState::Pending) return false;
    destination = event;
    destination.frontierProof.origin_ = FrozenFrontierEventProof::Origin::Lane;
    slot->timelineFilledMask |= mask;
    return true;
}

bool VoicePool::RejectTimelineReservation(const VoiceTimelineReservation& reservation) noexcept {
    auto* slot = ResolveTimelineReservation(reservation);
    if (slot == nullptr) return false;
    const auto mask = ((1u << reservation.count) - 1u) << reservation.first;
    if ((slot->timelineProvenMask & mask) != 0) return false;
    auto* events = slot->render.timelineEvents.events + reservation.first;
    for (std::uint32_t i = 0; i < reservation.count; ++i) {
        if (events[i].frontierProof.state != FrontierEventState::Pending) return false;
    }
    for (std::uint32_t i = 0; i < reservation.count; ++i)
        events[i].frontierProof.state = FrontierEventState::Rejected;
    return true;
}

void VoicePool::ApplyProvenTimelineReservation(VoiceTimelineReservationProof& proof,
    std::uint64_t cutoffFrame, AuthoredStopOperationIdentity cutoff) noexcept {
    for (std::uint32_t i = 0; i < proof.count_; ++i) {
        auto& guard = proof.events_[i].frontierProof;
        guard.cutoffFrame = cutoffFrame;
        guard.cutoffOperation = cutoff;
        guard.state = FrontierEventState::Applied;
    }
    proof.Release();
}

void VoicePool::RejectProvenTimelineReservation(VoiceTimelineReservationProof& proof) noexcept {
    assert(proof.Valid());
    for (std::uint32_t index = 0; index < proof.count_; ++index)
        proof.events_[index].frontierProof.state = FrontierEventState::Rejected;
    proof.Release();
}

void VoicePool::ApplyProvenLaneTimelineReservation(
    VoiceTimelineReservationProof& proof) noexcept {
    for (std::uint32_t i = 0; i < proof.count_; ++i)
        proof.events_[i].frontierProof.state = FrontierEventState::LaneApplied;
    proof.Release();
}

bool VoicePool::CancelTimelineBinding(
    std::uint32_t renderSlot, std::uint32_t renderGeneration) noexcept {
    return CancelTimelineBindingImpl(renderSlot, renderGeneration, ReleaseThread::Logic);
}

bool VoicePool::CancelTimelineBindingImpl(std::uint32_t renderSlot,
    std::uint32_t renderGeneration, ReleaseThread thread) noexcept {
    if (renderSlot >= m_slots.size()) {
        return false;
    }
    Slot& slot = m_slots[renderSlot];
    if (slot.state.load(std::memory_order_acquire) == SlotState::OriginalCallbackHeld) return false;
    if (slot.generation.load(std::memory_order_relaxed) != renderGeneration) {
        return false;
    }
    const SlotState state = slot.state.load(std::memory_order_acquire);
    if (state == SlotState::Claimed) {
        SlotState expected = SlotState::Claimed;
        if (!slot.state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
            std::memory_order_acq_rel, std::memory_order_acquire)) return false;
        if (slot.generation.load(std::memory_order_acquire) != renderGeneration ||
            slot.timelineProvenMask != 0) {
            slot.state.store(SlotState::Claimed, std::memory_order_release);
            return false;
        }
        ReleaseSlot(slot, thread);
        return true;
    }
    if (state == SlotState::Rendering) {
        if (const auto hook = m_cancelTimelineReadHook.exchange(nullptr, std::memory_order_acq_rel))
            hook(m_cancelTimelineReadContext.load(std::memory_order_acquire));
        SlotState expected = SlotState::Rendering;
        if (!slot.state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
            std::memory_order_acq_rel, std::memory_order_acquire)) return false;
        if (slot.generation.load(std::memory_order_acquire) != renderGeneration ||
            slot.timelineProvenMask != 0 || !slot.render.timelineGated) {
            slot.state.store(SlotState::Rendering, std::memory_order_release);
            return false;
        }
        ReleaseSlot(slot, thread);
        return true;
    }
    return state == SlotState::Free;
}

bool VoicePool::CancelTimelineBindingFromAudio(
    std::uint32_t renderSlot, std::uint32_t renderGeneration) noexcept {
    if (renderSlot >= m_slots.size()) return false;
    auto& slot = m_slots[renderSlot];
    if (slot.state.load(std::memory_order_acquire) == SlotState::TimelineCallbackHeld) {
        if ((!m_originalSourceCallbackOpen && !m_timelineQuantumOpen) ||
            slot.generation.load(std::memory_order_acquire) != renderGeneration ||
            slot.timelineProvenMask != 0 || !slot.render.timelineGated) return false;
        auto expected = SlotState::TimelineCallbackHeld;
        if (!slot.state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
            std::memory_order_acq_rel, std::memory_order_acquire)) return false;
        ReleaseSlot(slot, ReleaseThread::Audio);
        return true;
    }
    if (slot.state.load(std::memory_order_acquire) != SlotState::OriginalCallbackHeld)
        return CancelTimelineBindingImpl(renderSlot, renderGeneration, ReleaseThread::Audio);
    // This native callback owns the installed body and its pre-existing actor.
    // Logic callers retain the generic refusal; no callback loan returns here.
    const auto& lease = m_originalCallbackStorage[renderSlot];
    if (!m_originalSourceCallbackOpen ||
        slot.generation.load(std::memory_order_acquire) != renderGeneration ||
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyCallbackReader) == 0 ||
        !lease.storageHeld || !lease.actor.Valid() || lease.bodyMarker == 0 ||
        lease.bodyMarker != slot.originalBodyMarker ||
        !OriginalSourceSubmissionRegistry::SameToken(lease.arm, slot.originalBodyArm) ||
        lease.arm.renderSlot != renderSlot || lease.arm.renderGeneration != renderGeneration ||
        !slot.installedOriginalSource.Valid() ||
        !slot.originalBodyInstallationCompleted.load(std::memory_order_acquire) ||
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) != 0 ||
        slot.timelineProvenMask != 0 || !slot.render.timelineGated ||
        slot.render.timelineArmSlot != lease.arm.slot ||
        slot.render.timelineArmGeneration != lease.arm.generation) return false;
    auto expected = SlotState::OriginalCallbackHeld;
    if (!slot.state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
        std::memory_order_acq_rel, std::memory_order_acquire)) return false;
    ReleaseSlot(slot, ReleaseThread::Audio);
    return true;
}

OriginalSourceLifetimePin::OriginalSourceLifetimePin(
    OriginalSourceLifetimePin&& other) noexcept { *this = std::move(other); }
OriginalSourceLifetimePin& OriginalSourceLifetimePin::operator=(
    OriginalSourceLifetimePin&& other) noexcept {
    if (this != &other) {
        Release();
        owner_ = std::exchange(other.owner_, nullptr);
        row_ = std::exchange(other.row_, nullptr);
        token_ = std::exchange(other.token_, {});
        marker_ = std::exchange(other.marker_, 0);
    }
    return *this;
}
bool OriginalSourceLifetimePin::Borrow(OriginalSourceLifetimePin* out) const noexcept {
    return owner_ != nullptr && owner_->BorrowOriginal(*this, out);
}
void OriginalSourceLifetimePin::Release() noexcept {
    if (owner_ != nullptr) owner_->ReleaseOriginal(*this);
}
OriginalSourceMutationActor::OriginalSourceMutationActor(
    OriginalSourceMutationActor&& other) noexcept { *this = std::move(other); }
OriginalSourceMutationActor& OriginalSourceMutationActor::operator=(
    OriginalSourceMutationActor&& other) noexcept {
    if (this != &other) {
        Release();
        lifetime_ = std::move(other.lifetime_);
        catalogSibling_ = std::move(other.catalogSibling_);
        catalogFallback_ = std::exchange(other.catalogFallback_, false);
        borrowedMode_ = std::exchange(other.borrowedMode_, 0);
        wrote_ = std::exchange(other.wrote_, false);
        callbackStanding_ = std::exchange(other.callbackStanding_, false);
    }
    return *this;
}
bool OriginalSourceMutationActor::Borrow(OriginalSourceMutationActor* out) const noexcept {
    return lifetime_.owner_ != nullptr && lifetime_.owner_->BorrowActor(*this, out);
}
bool OriginalSourceMutationActor::BeforeFirstWrite() noexcept {
    return lifetime_.owner_ != nullptr && lifetime_.owner_->ActorBeforeFirstWrite(*this);
}
void OriginalSourceMutationActor::Release() noexcept {
    if (lifetime_.owner_ != nullptr) lifetime_.owner_->ReturnActor(*this);
}

OriginalSourceInstallationLoan::OriginalSourceInstallationLoan(
    OriginalSourceInstallationLoan&& other) noexcept { *this = std::move(other); }

OriginalSourceInstallationLoan& OriginalSourceInstallationLoan::operator=(
    OriginalSourceInstallationLoan&& other) noexcept {
    if (this != &other) {
        Release();
        owner_ = std::exchange(other.owner_, nullptr);
        token_ = std::exchange(other.token_, {});
        marker_ = std::exchange(other.marker_, 0);
    }
    return *this;
}
bool OriginalSourceInstallationLoan::Matches(const void* actualSubmission,
    TimelineArmToken token, VnVoiceHandle sourceIdentity) const noexcept {
    return owner_ != nullptr && owner_->MatchesInstallationForSource(*this, actualSubmission,
        token, sourceIdentity);
}
void OriginalSourceInstallationLoan::Release() noexcept {
    if (owner_ != nullptr) owner_->ReleaseInstallationLoan(*this);
}
bool OriginalSourceInstallationLoan::BorrowMutationForFirstWrite(OriginalSourceMutationActor* out) const noexcept {
    return owner_ != nullptr && owner_->BorrowInstallationMutation(*this, out, true);
}

VoicePool::OriginalSourceBodyLifetimePin::OriginalSourceBodyLifetimePin(
    OriginalSourceBodyLifetimePin&& other) noexcept { *this = std::move(other); }
VoicePool::OriginalSourceBodyLifetimePin& VoicePool::OriginalSourceBodyLifetimePin::operator=(
    OriginalSourceBodyLifetimePin&& other) noexcept {
    if (this != &other) {
        Release();
        pool_ = std::exchange(other.pool_, nullptr);
        slot_ = std::exchange(other.slot_, UINT32_MAX);
        arm_ = std::exchange(other.arm_, {});
        marker_ = std::exchange(other.marker_, 0);
    }
    return *this;
}
bool VoicePool::OriginalSourceBodyLifetimePin::Borrow(OriginalSourceBodyLifetimePin* out) const noexcept {
    return pool_ != nullptr && pool_->BorrowOriginalSourceBody(*this, out);
}
void VoicePool::OriginalSourceBodyLifetimePin::Release() noexcept {
    if (pool_ != nullptr) pool_->ReleaseOriginalSourceBody(*this);
}

bool VoicePool::CanIssueOriginalSourceBody(const PreparedCommitProof& proof,
    const OriginalSourceBodyLifetimePin* out) const noexcept {
    if (out == nullptr || out->Valid() || proof.pool_ != this || !proof.Valid() ||
        m_originalBodyShutdown || m_originalBodyMarkerExhausted || m_nextOriginalBodyMarker == 0)
        return false;
    const auto& slot = *proof.slot_;
    return slot.state.load(std::memory_order_acquire) == SlotState::PreparedCommitHeld &&
        slot.originalBodyMarker == 0 &&
        slot.originalBodyLifetime.load(std::memory_order_acquire) == 0 &&
        !slot.pendingOriginalSource.Valid() && !slot.installedOriginalSource.Valid() &&
        slot.releaseSequence.load(std::memory_order_acquire) != UINT64_MAX;
}
void VoicePool::IssueOriginalSourceBody(const PreparedCommitProof& proof,
    TimelineArmToken arm, VnVoiceHandle sourceIdentity,
    OriginalSourceInstallationLoan&& installation, OriginalSourceBodyLifetimePin* out) noexcept {
    assert(CanIssueOriginalSourceBody(proof, out) && installation.Valid() && sourceIdentity != 0 &&
        proof.OriginalPreparedHandle() == OriginalSourceSubmissionRegistry::RenderOf(arm));
    auto& slot = *proof.slot_;
    const auto issued = TryIssue(&m_nextOriginalBodyMarker, &m_originalBodyMarkerExhausted);
    assert(issued.status == IssueStatus::Ok);
    slot.originalBodyMarker = issued.value;
    slot.originalBodyArm = arm;
    slot.originalBodySourceIdentity = sourceIdentity;
    slot.originalBodyReleaseTarget = slot.releaseSequence.load(std::memory_order_acquire) + 1u;
    slot.originalBodyInstallationCompleted.store(false, std::memory_order_relaxed);
    slot.pendingOriginalSource = std::move(installation);
    slot.originalBodyLifetime.store(1u, std::memory_order_release);
    out->pool_ = this;
    out->slot_ = arm.renderSlot;
    out->arm_ = arm;
    out->marker_ = issued.value;
}
bool VoicePool::MatchesPreparedOriginalSourceBody(const OriginalSourceBodyLifetimePin& original,
    const PreparedCommitProof& preparation, const PreparedCommitInput& expected,
    const OriginalSourceInstallationLoan** actualPending) const noexcept {
    return expected.completionProgress != nullptr &&
        MatchesPreparedOriginalSourceStorage(original, preparation, expected, actualPending);
}
bool VoicePool::MatchesPreparedOriginalSourceStorage(const OriginalSourceBodyLifetimePin& original,
    const PreparedCommitProof& preparation, const PreparedCommitInput& expected,
    const OriginalSourceInstallationLoan** actualPending) const noexcept {
    if (actualPending == nullptr || !MatchesOriginalSourceBody(original) || preparation.pool_ != this ||
        preparation.slot_ != &m_slots[original.slot_] || !preparation.Valid() ||
        expected.renderHandle != OriginalSourceSubmissionRegistry::RenderOf(original.arm_) ||
        preparation.OriginalPreparedHandle() != expected.renderHandle ||
        (expected.sourceTerminal == nullptr
            ? expected.sourceTerminalToken.slot != UINT32_MAX || expected.sourceTerminalToken.generation != 0
            : !expected.sourceTerminalToken.Valid()) ||
        (expected.streamRing == nullptr
            ? expected.streamRingToken != 0 || expected.streamGeneration != 0
            : expected.streamRingToken == 0 || expected.streamGeneration == 0)) return false;
    const auto& slot = *preparation.slot_;
    const auto& render = slot.render;
    PreparedRoutingV1 routing{};
    const auto release = slot.releaseSequence.load(std::memory_order_acquire);
    if (slot.state.load(std::memory_order_acquire) != SlotState::PreparedCommitHeld ||
        slot.generation.load(std::memory_order_acquire) != original.arm_.renderGeneration ||
        !slot.pendingOriginalSource.Valid() || slot.installedOriginalSource.Valid() ||
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) != 0 ||
        release == UINT64_MAX || slot.originalBodyReleaseTarget != release + 1u ||
        !expected.originalRelease.Valid() || expected.originalRelease.slot != original.slot_ ||
        expected.originalRelease.targetSequence != slot.originalBodyReleaseTarget ||
        render.sourceTerminal != expected.sourceTerminal ||
        render.sourceTerminalToken.slot != expected.sourceTerminalToken.slot ||
        render.sourceTerminalToken.generation != expected.sourceTerminalToken.generation ||
        render.completionProgress != expected.completionProgress ||
        render.completionOccurrence.slot != expected.completionOccurrence.slot ||
        render.completionOccurrence.generation != expected.completionOccurrence.generation ||
        render.completionRenderGeneration != expected.completionRenderGeneration ||
        render.playbackFactsRevision != expected.playbackFactsRevision ||
        (expected.completionProgress == nullptr
            ? expected.completionOccurrence.slot != 0 || expected.completionOccurrence.generation != 0 ||
                expected.completionRenderGeneration != 0 || expected.playbackFactsRevision != 0
            : expected.completionOccurrence.generation == 0 ||
                expected.completionRenderGeneration != original.arm_.renderGeneration || expected.playbackFactsRevision == 0) ||
        render.streamRing != expected.streamRing ||
        slot.streamRingToken.load(std::memory_order_acquire) != expected.streamRingToken ||
        (expected.streamRing != nullptr && expected.streamRing->generation.load(std::memory_order_acquire) != expected.streamGeneration) ||
        !CapturePreparedRoutingV1(expected.renderHandle, &routing) || routing != expected.routing) return false;
    *actualPending = &slot.pendingOriginalSource;
    return true;
}

bool VoicePool::MatchesOriginalSourceBody(const OriginalSourceBodyLifetimePin& original) const noexcept {
    if (original.pool_ != this || original.slot_ >= m_slots.size() || original.marker_ == 0)
        return false;
    const auto& slot = m_slots[original.slot_];
    return slot.originalBodyMarker == original.marker_ &&
        OriginalSourceSubmissionRegistry::SameToken(slot.originalBodyArm, original.arm_) &&
        original.arm_.renderSlot == original.slot_ &&
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyPinMask) != 0;
}
bool VoicePool::IsOriginalSourceBodyLifetimePinFor(const OriginalSourceBodyLifetimePin& original,
    TimelineArmToken arm, VnVoiceHandle sourceIdentity) const noexcept {
    return MatchesOriginalSourceBody(original) &&
        OriginalSourceSubmissionRegistry::SameToken(original.arm_, arm) && sourceIdentity != 0 &&
        m_slots[original.slot_].originalBodySourceIdentity == sourceIdentity;
}
bool VoicePool::IsOriginalSourceBodyCurrent(const OriginalSourceBodyLifetimePin& original) const noexcept {
    if (!MatchesOriginalSourceBody(original)) return false;
    const auto& slot = m_slots[original.slot_];
    return slot.originalBodyInstallationCompleted.load(std::memory_order_acquire) &&
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) == 0 &&
        IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) &&
        slot.generation.load(std::memory_order_acquire) == original.arm_.renderGeneration &&
        slot.releaseSequence.load(std::memory_order_acquire) < slot.originalBodyReleaseTarget;
}
bool VoicePool::MatchesOriginalSourceRetirementPair(const OriginalVoiceOwner& owner,
    const OriginalSourceBodyLifetimePin& body) const noexcept {
    return owner.pool_ == this && owner.Valid() && owner.releaseTarget_ != 0 &&
        MatchesOriginalSourceBody(body) && body.slot_ == static_cast<std::uint32_t>(owner.handle_) &&
        body.arm_.renderGeneration == static_cast<std::uint32_t>(owner.handle_ >> 32) &&
        m_slots[body.slot_].originalBodyReleaseTarget == owner.releaseTarget_;
}
void VoicePool::RequestOriginalSourceBodyRetirement(const OriginalSourceBodyLifetimePin& body) noexcept {
    assert(MatchesOriginalSourceBody(body));
    m_slots[body.slot_].originalBodyRetirementRequest.store(body.marker_, std::memory_order_release);
}

bool VoicePool::CaptureOriginalSourceRetirementIdentity(const OriginalVoiceOwner& owner,
    const OriginalSourceBodyLifetimePin& body, VoiceReleaseObserver* release,
    SourceTerminalToken* terminal) const noexcept {
    if (release == nullptr || terminal == nullptr ||
        !MatchesOriginalSourceRetirementPair(owner, body) || !IsOriginalSourceBodyCurrent(body)) return false;
    const auto& render = m_slots[body.slot_].render;
    const auto* source = render.sourceTerminal;
    if (source == nullptr && !render.sourceTerminalToken.Valid()) {
        *release = {body.slot_, owner.releaseTarget_};
        *terminal = {};
        return true;
    }
    if (source == nullptr || !render.sourceTerminalToken.Valid() || !source->occupied ||
        source->generation != render.sourceTerminalToken.generation || source->render != owner.handle_ ||
        source->release.slot != body.slot_ || source->release.targetSequence != owner.releaseTarget_) return false;
    *release = source->release;
    *terminal = render.sourceTerminalToken;
    return true;
}

bool VoicePool::CanReturnUnpublishedOriginalSourceBodyStorage(const OriginalSourceBodyLifetimePin& body,
    const OriginalSourceInstallationLoan** installation) const noexcept {
    if (installation == nullptr || !MatchesOriginalSourceBody(body)) return false;
    const auto& slot = m_slots[body.slot_];
    const auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    if ((lifetime & kOriginalBodyPinMask) != 1u || (lifetime & kOriginalBodyDisposed) == 0 ||
        (lifetime & (kOriginalBodyLoanReturned | kOriginalBodyReturnClaimed |
            kOriginalBodyCallbackReader)) != 0 ||
        !slot.pendingOriginalSource.Valid() || slot.installedOriginalSource.Valid()) return false;
    *installation = &slot.pendingOriginalSource;
    return true;
}
bool VoicePool::CanReturnPublishedOriginalSourceBodyStorage(const OriginalVoiceOwner& owner,
    const OriginalSourceBodyLifetimePin& body, VoiceReleaseObserver release,
    const OriginalSourceInstallationLoan** installation) const noexcept {
    if (installation == nullptr || !MatchesOriginalSourceRetirementPair(owner, body) ||
        !release.Valid() || release.slot != body.slot_ || release.targetSequence != owner.releaseTarget_ ||
        !OriginalVoiceReleased(owner) || !ReleaseObserved(release)) return false;
    const auto& slot = m_slots[body.slot_];
    const auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    if ((lifetime & kOriginalBodyPinMask) == 0 || (lifetime & kOriginalBodyDisposed) == 0 ||
        (lifetime & (kOriginalBodyLoanReturned | kOriginalBodyReturnClaimed |
            kOriginalBodyCallbackReader)) != 0 ||
        slot.pendingOriginalSource.Valid() == slot.installedOriginalSource.Valid()) return false;
    // Cancellation before installation keeps the pending association.
    // Extra storage loans retain their own episode after this holder returns.
    *installation = slot.installedOriginalSource.Valid()
        ? &slot.installedOriginalSource : &slot.pendingOriginalSource;
    return true;
}

bool VoicePool::ConsumeOriginalSourceBodyRetirement(Slot& slot, std::uint64_t blockIndex) noexcept {
    if (slot.state.load(std::memory_order_acquire) != SlotState::OriginalCallbackHeld) return false;
    const auto marker = slot.originalBodyRetirementRequest.load(std::memory_order_acquire);
    if (marker == 0 || marker != slot.originalBodyMarker) return false;
    const auto index = static_cast<std::size_t>(&slot - m_slots.data());
    const auto& lease = m_originalCallbackStorage[index];
    if (!lease.storageHeld || !lease.actor.Valid() || lease.bodyMarker != marker ||
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyCallbackReader) == 0 ||
        !OriginalSourceSubmissionRegistry::SameToken(lease.arm, slot.originalBodyArm) ||
        !slot.installedOriginalSource.Valid()) return false;
    return slot.installedOriginalSource.owner_->RetireRequestedInstalledSource(
        slot.installedOriginalSource, blockIndex);
}
bool VoicePool::BorrowOriginalSourceBody(const OriginalSourceBodyLifetimePin& original,
    OriginalSourceBodyLifetimePin* out) noexcept {
    if (out == nullptr || out->Valid() || !MatchesOriginalSourceBody(original)) return false;
    auto& slot = m_slots[original.slot_];
    auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    for (;;) {
        const auto count = lifetime & kOriginalBodyPinMask;
        if (count == 0 || count == kOriginalBodyPinMask || (lifetime & kOriginalBodyLoanReturned) != 0)
            return false;
        if (slot.originalBodyLifetime.compare_exchange_weak(lifetime, lifetime + 1u,
            std::memory_order_acq_rel, std::memory_order_acquire)) break;
    }
    out->pool_ = this;
    out->slot_ = original.slot_;
    out->arm_ = original.arm_;
    out->marker_ = original.marker_;
    return true;
}
void VoicePool::ReleaseOriginalSourceBody(OriginalSourceBodyLifetimePin& original) noexcept {
    const bool matches = MatchesOriginalSourceBody(original);
    assert(matches);
    if (!matches) return;
    auto& slot = m_slots[original.slot_];
    const auto previous = slot.originalBodyLifetime.fetch_sub(1u, std::memory_order_acq_rel);
    assert((previous & kOriginalBodyPinMask) != 0 && (previous & kOriginalBodyLoanReturned) == 0);
    if ((previous & kOriginalBodyPinMask) == 1u &&
        (previous & (kOriginalBodyDisposed | kOriginalBodyCallbackReader)) == kOriginalBodyDisposed)
        ReturnOriginalSourceInstallation(slot);
    original.pool_ = nullptr;
    original.slot_ = UINT32_MAX;
    original.arm_ = {};
    original.marker_ = 0;
}
void VoicePool::AcquireOriginalCallbackStorage(Slot& slot,
    const SourceCommandInstallProof* installation) noexcept {
    auto state = slot.state.load(std::memory_order_acquire);
    if (installation != nullptr) {
        // Only the actual exclusive native installation proof can hand off.
        assert(installation->pool_ == this && installation->slot_ == &slot &&
            installation->Valid() && installation->begun_ &&
            state == SlotState::CommandInstallHeld);
    } else {
        auto expected = SlotState::Rendering;
        if (!slot.state.compare_exchange_strong(expected, SlotState::OriginalCallbackHeld,
                std::memory_order_acq_rel, std::memory_order_acquire)) return;
        state = SlotState::OriginalCallbackHeld;
    }
    // No body marker, installed loan or payload was read before native ownership.
    if (slot.originalBodyMarker == 0) {
        if (state == SlotState::OriginalCallbackHeld)
            slot.state.store(slot.render.timelineGated
                ? SlotState::TimelineCallbackHeld : SlotState::Rendering, std::memory_order_release);
        return;
    }
    const auto index = static_cast<std::size_t>(&slot - m_slots.data());
    auto& lease = m_originalCallbackStorage[index];
    assert(!lease.storageHeld &&
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyCallbackReader) == 0);
    assert(slot.installedOriginalSource.Valid() &&
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) == 0);
    slot.originalBodyLifetime.fetch_or(kOriginalBodyCallbackReader, std::memory_order_acq_rel);
    lease.bodyMarker = slot.originalBodyMarker;
    lease.arm = slot.originalBodyArm;
    lease.storageHeld = true;
    const bool borrowed = slot.installedOriginalSource.BorrowMutationForFirstWrite(&lease.actor);
    assert(borrowed);
    if (borrowed) {
        const bool wrote = lease.actor.BeforeFirstWrite();
        assert(wrote);
        (void)wrote;
    }
}

void VoicePool::ReturnOriginalCallbackStorage(Slot& slot,
    OriginalCallbackStorageLease& lease) noexcept {
    assert(lease.storageHeld &&
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyCallbackReader) != 0);
    // Clear the reusable holder before any last native Return can publish reuse.
    auto actor = std::move(lease.actor);
    lease.arm = {};
    lease.bodyMarker = 0;
    lease.storageHeld = false;
    // All native payload users have finished. Restore a surviving render slot
    // while the real storage reader still excludes any physical reuse.
    auto expected = SlotState::OriginalCallbackHeld;
    (void)slot.state.compare_exchange_strong(expected, SlotState::Rendering,
        std::memory_order_acq_rel, std::memory_order_acquire);
    actor.Release();
    // Body returns and callback exit share one modification order, so the last
    // user observes all preceding exits before claiming the installation.
    const auto previous = slot.originalBodyLifetime.fetch_and(~kOriginalBodyCallbackReader,
        std::memory_order_acq_rel);
    assert((previous & kOriginalBodyCallbackReader) != 0);
    if ((previous & (kOriginalBodyDisposed | kOriginalBodyPinMask)) == kOriginalBodyDisposed)
        ReturnOriginalSourceInstallation(slot);
    // No Slot or Source payload access follows the final installation Return.
}

void VoicePool::ReturnOriginalSourceInstallation(Slot& slot) noexcept {
    auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    for (;;) {
        if ((lifetime & kOriginalBodyDisposed) == 0 ||
            (lifetime & (kOriginalBodyPinMask | kOriginalBodyCallbackReader)) != 0 ||
            (lifetime & (kOriginalBodyReturnClaimed | kOriginalBodyLoanReturned)) != 0) return;
        if (slot.originalBodyLifetime.compare_exchange_weak(lifetime,
                lifetime | kOriginalBodyReturnClaimed, std::memory_order_acq_rel,
                std::memory_order_acquire)) break;
    }
    // Last foreign Body Return may race callback last use. Only this actual
    // native claim winner returns the installation association.
    assert(!(slot.pendingOriginalSource.Valid() && slot.installedOriginalSource.Valid()));
    slot.pendingOriginalSource.Release();
    slot.installedOriginalSource.Release();
    slot.originalBodyLifetime.fetch_or(kOriginalBodyLoanReturned, std::memory_order_release);
}
void VoicePool::CompleteOriginalSourceBodyDisposition(Slot& slot) noexcept {
    if (slot.originalBodyMarker == 0) return;
    slot.originalBodyInstallationCompleted.store(false, std::memory_order_release);
    const auto previous = slot.originalBodyLifetime.fetch_or(kOriginalBodyDisposed,
        std::memory_order_acq_rel);
    if ((previous & (kOriginalBodyDisposed | kOriginalBodyPinMask | kOriginalBodyCallbackReader)) == 0)
        ReturnOriginalSourceInstallation(slot);
}
void VoicePool::ResetOriginalSourceBodyForReuse(Slot& slot) noexcept {
    const auto lifetime = slot.originalBodyLifetime.load(std::memory_order_acquire);
    assert((lifetime & (kOriginalBodyPinMask | kOriginalBodyCallbackReader)) == 0 &&
        (slot.originalBodyMarker == 0 || (lifetime & kOriginalBodyLoanReturned) != 0) &&
        !slot.pendingOriginalSource.Valid() && !slot.installedOriginalSource.Valid());
    slot.originalBodyMarker = 0;
    slot.originalBodyRetirementRequest.store(0, std::memory_order_relaxed);
    slot.originalBodyArm = {};
    slot.originalBodySourceIdentity = 0;
    slot.originalBodyReleaseTarget = 0;
    slot.originalBodyInstallationCompleted.store(false, std::memory_order_relaxed);
    slot.originalBodyLifetime.store(0, std::memory_order_relaxed);
}
void VoicePool::ShutdownOriginalSourceBodiesAfterQuiescence() noexcept {
    // Unbind can return without joining an offline thread set. Stop is the
    // actual thread join, and the lifecycle owner has already stopped callback.
    m_workers.Stop();
    m_music.EndQuantum();
    m_originalBodyShutdown = true;
    ShutdownEffectChainUpdates();
    for (auto& slot : m_slots) CompleteOriginalSourceBodyDisposition(slot);
    EndAudioBlock();
    for (auto& slot : m_slots) slot.nativeVariableStart = {};
    m_nativeVariableStartAuthority = {};
    m_timelineVariableStartAuthority = {};
    for (auto& slot : m_slots) ClearFirstOutput(slot);
    m_firstOutputCommandConsumer = nullptr;
    m_firstOutputCommandContext = nullptr;
}

VoicePool::SourceCommandInstallProof::SourceCommandInstallProof(
    SourceCommandInstallProof&& other) noexcept { *this = std::move(other); }

VoicePool::SourceCommandInstallProof& VoicePool::SourceCommandInstallProof::operator=(
    SourceCommandInstallProof&& other) noexcept {
    if (this != &other) {
        Release();
        assert(other.pool_ == nullptr || other.pool_->m_commandMetadataProof != &other);
        pool_ = std::exchange(other.pool_, nullptr);
        slot_ = std::exchange(other.slot_, nullptr);
        source_ = std::exchange(other.source_, nullptr);
        release_ = other.release_;
        block_ = other.block_;
        originalBodyMarker_ = std::exchange(other.originalBodyMarker_, 0);
        begun_ = std::exchange(other.begun_, false);
    }
    return *this;
}

void VoicePool::SourceCommandInstallProof::Release() noexcept {
    if (slot_ == nullptr) return;
    assert(pool_ != nullptr && pool_->m_commandMetadataProof != this &&
        slot_->state.load(std::memory_order_acquire) == SlotState::CommandInstallHeld);
    // Only an untouched pre-Pop proof may roll back. An interrupted installed
    // source is physically disposed by this actual exclusive owner.
    if (begun_) pool_->ReleaseSlot(*slot_, ReleaseThread::Audio);
    else slot_->state.store(SlotState::Claimed, std::memory_order_release);
    slot_ = nullptr;
    pool_ = nullptr;
    source_ = nullptr;
    originalBodyMarker_ = 0;
    begun_ = false;
}

VoicePool::SourceCommandMetadataAccess::SourceCommandMetadataAccess(
    SourceCommandInstallProof& proof, bool enabled) noexcept {
    if (!enabled || !proof.Valid()) return;
    assert(proof.begun_ && proof.source_->Valid() && proof.pool_->m_commandMetadataProof == nullptr);
    pool_ = proof.pool_;
    pool_->m_commandMetadataProof = &proof;
}

void VoicePool::SourceCommandMetadataAccess::Release() noexcept {
    if (pool_ != nullptr) pool_->m_commandMetadataProof = nullptr;
    pool_ = nullptr;
}

VoicePool::SourceCommandInstallStatus VoicePool::ProveSourceCommandInstallation(
    const TimelineArmTable::SourceCommandRowProof& source,
    SourceCommandInstallProof* out, const OriginalVoiceOwner* original) noexcept {
    using Status = SourceCommandInstallStatus;
    if (!source.Valid() || source.IsCancellation() || source.CompletionSequence() != 0 ||
        source.Owner() != m_timelineArms || out == nullptr || out->Valid())
        return Status::NotClaimed;
    const auto token = source.Token();
    if (token.renderSlot >= m_slots.size()) return Status::NotClaimed;
    auto& slot = m_slots[token.renderSlot];
    SlotState expected = SlotState::Claimed;
    if (!slot.state.compare_exchange_strong(expected, SlotState::CommandInstallHeld,
        std::memory_order_acq_rel, std::memory_order_acquire))
        return expected == SlotState::CommandInstallHeld || expected == SlotState::ReleaseHeld
            ? Status::DeferredInstallation : Status::NotClaimed;
    const auto release = slot.releaseSequence.load(std::memory_order_acquire);
    if (slot.generation.load(std::memory_order_acquire) != token.renderGeneration ||
        release == UINT64_MAX ||
        (source.OriginalSourceSubmission() != nullptr && original == nullptr) ||
        (original != nullptr && (original->pool_ != this || !original->Valid() ||
            original->handle_ != MakeHandle(token.renderSlot, token.renderGeneration) ||
            original->releaseTarget_ == 0 || release != original->releaseTarget_ - 1u)) ||
        (slot.originalBodyMarker != 0 &&
            (!slot.pendingOriginalSource.Valid() || slot.installedOriginalSource.Valid() ||
                !slot.pendingOriginalSource.Matches(source.OriginalSourceSubmission(), token,
                    slot.originalBodySourceIdentity) ||
                !OriginalSourceSubmissionRegistry::SameToken(slot.originalBodyArm, token) ||
                slot.originalBodyReleaseTarget != release + 1u ||
                (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) != 0))) {
        slot.state.store(SlotState::Claimed, std::memory_order_release);
        return Status::NotClaimed;
    }
    out->pool_ = this;
    out->slot_ = &slot;
    out->source_ = &source;
    out->release_ = {token.renderSlot, release + 1u};
    out->originalBodyMarker_ = slot.originalBodyMarker;
    out->begun_ = false;
    return Status::Ready;
}

void VoicePool::BeginSourceCommandInstallation(SourceCommandInstallProof& proof,
    VnVoiceHandle sourceIdentity, std::uint64_t sourceStartFrame,
    std::uint64_t blockIndex) noexcept {
    assert(proof.Valid() && proof.source_->Valid() && !proof.begun_);
    auto& render = proof.slot_->render;
    const auto token = proof.source_->Token();
    if (proof.originalBodyMarker_ != 0) {
        assert(proof.slot_->originalBodyMarker == proof.originalBodyMarker_ &&
            proof.slot_->originalBodySourceIdentity == sourceIdentity &&
            proof.slot_->pendingOriginalSource.Matches(proof.source_->OriginalSourceSubmission(), token,
                proof.slot_->originalBodySourceIdentity) &&
            !proof.slot_->installedOriginalSource.Valid());
        // Pre-owned factory association moves; this cannot allocate or Borrow.
        proof.slot_->installedOriginalSource = std::move(proof.slot_->pendingOriginalSource);
    }
    render.timelineGated = true;
    render.timelineArmSlot = token.slot;
    render.timelineArmGeneration = token.generation;
    render.timelineParentGroup = proof.source_->Parent();
    render.timelineGroupMemberIndex = proof.source_->MemberIndex();
    proof.pool_->InitializePlay(*proof.slot_, sourceIdentity, sourceStartFrame, blockIndex);
    proof.block_ = blockIndex;
    proof.begun_ = true;
}

void VoicePool::FinishSourceCommandInstallation(SourceCommandInstallProof& proof) noexcept {
    assert(proof.Valid() && proof.begun_ && proof.source_->Valid() &&
        proof.source_->CompletionSequence() == proof.block_ + 1u &&
        proof.pool_->m_commandMetadataProof == nullptr);
    if (proof.originalBodyMarker_ != 0) {
        assert(proof.slot_->originalBodyMarker == proof.originalBodyMarker_ &&
            proof.slot_->installedOriginalSource.Matches(proof.source_->OriginalSourceSubmission(),
                proof.source_->Token(), proof.slot_->originalBodySourceIdentity));
        proof.slot_->originalBodyInstallationCompleted.store(true, std::memory_order_release);
        if (proof.pool_->m_originalSourceCallbackOpen)
            proof.pool_->AcquireOriginalCallbackStorage(*proof.slot_, &proof);
    }
    const auto installedState =
        (proof.slot_->originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyCallbackReader) != 0
        ? SlotState::OriginalCallbackHeld : SlotState::Rendering;
    proof.slot_->state.store(installedState, std::memory_order_release);
    proof.originalBodyMarker_ = 0;
    proof.slot_ = nullptr;
    proof.pool_ = nullptr;
    proof.source_ = nullptr;
    proof.begun_ = false;
}

bool VoicePool::AbortClaimedVoice(VnVoiceHandle handle) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr) return false;
    SlotState expected = SlotState::Claimed;
    if (!slot->state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
        std::memory_order_acq_rel, std::memory_order_acquire)) return false;
    if (slot->generation.load(std::memory_order_acquire) !=
        static_cast<std::uint32_t>(handle >> 32)) {
        slot->state.store(SlotState::Claimed, std::memory_order_release);
        return false;
    }
    ReleaseSlot(*slot, ReleaseThread::Logic);
    return true;
}

bool VoicePool::CommitPreparedVoice(VnVoiceHandle handle) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || slot->state.load(std::memory_order_acquire) != SlotState::Prepared) {
        return false;
    }
    SlotState expected = SlotState::Prepared;
    const auto committedState = slot->nativeVariableStart.cut.Valid()
        ? SlotState::VariableStartClaimed : SlotState::Claimed;
    if (!slot->state.compare_exchange_strong(
            expected, committedState, std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return false;
    }
    const std::uint32_t active = ActiveCount();
    if (active > m_highWater) {
        m_highWater = active;
    }
    return true;
}

std::size_t VoicePool::PreparedSignalPathRows(std::uint32_t count) const noexcept {
    std::size_t rows = 0;
    for (std::uint32_t i = 0; i < std::min(count, m_slots.ConstructedCount()); ++i)
        rows += m_slots[i].signalPathStorage.size();
    return rows;
}

bool VoicePool::BindPreparedSignalPath(VnVoiceHandle handle,
    std::span<const PlaybackPathRow> rows) noexcept {
    if (memguard::IsAudioTagged()) return false;
    auto* slot = SlotFor(handle);
    if (slot == nullptr || rows.size() > UINT32_MAX) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Prepared && state != SlotState::Claimed) return false;
    const auto member = [](const PlaybackPathRow& row) {
        return row.rowKind == ResolvedPlayablePathRowKindV1::Definition &&
            row.propertyFingerprint != 0 &&
            (row.contentPropertyKind == playableproperties::ContentPropertyKindV1::Sound ||
             row.contentPropertyKind == playableproperties::ContentPropertyKindV1::Container);
    };
    const auto count = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), member));
    try {
        if (slot->signalPathStorage.capacity() < count || slot->signalNodeStorage.capacity() < count) {
            std::vector<PlaybackPathRow> path(count);
            std::vector<std::uint32_t> nodes(count);
            m_signalPathStorageBytes -= slot->signalPathStorage.capacity() * sizeof(PlaybackPathRow) +
                slot->signalNodeStorage.capacity() * sizeof(std::uint32_t);
            slot->signalPathStorage.swap(path);
            slot->signalNodeStorage.swap(nodes);
            m_signalPathStorageBytes += slot->signalPathStorage.capacity() * sizeof(PlaybackPathRow) +
                slot->signalNodeStorage.capacity() * sizeof(std::uint32_t);
        }
        slot->signalPathStorage.resize(count);
        slot->signalNodeStorage.resize(count);
        std::copy_if(rows.begin(), rows.end(), slot->signalPathStorage.begin(), member);
        slot->render.signalPath = slot->signalPathStorage;
        slot->render.signalNodeStorage = slot->signalNodeStorage;
        for (auto* registration = m_slotStorageRegistrations; registration != nullptr; registration = registration->next_)
            if (!registration->prepare_(registration->context_, m_slots.ConstructedCount())) return false;
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::VoiceSendStorage); return false; }
}

bool VoicePool::BindPreparedNativeReadCut(VnVoiceHandle handle,
    const VariableNativeStartIdentity& identity) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || slot->state.load(std::memory_order_acquire) != SlotState::Prepared ||
        !m_nativeVariableStartAuthority.Valid() || !identity.cut.Valid() ||
        identity.nativeHandle != handle || identity.transport == 0 || slot->originalBodyMarker != 0 ||
        slot->nativeVariableStart.cut.Valid() || slot->timelineVariableReadUse.Valid() || identity.sequence == 0 ||
        !BindPreparedFirstOutputOrder(handle,
            {identity.startFrame, identity.sequence, identity.executionOrdinalExclusive})) return false;
    slot->nativeVariableStart = identity;
    return true;
}

bool VoicePool::BindPreparedTimelineReadUse(VnVoiceHandle handle, VariableTimelineReadUseRef use,
    VariablePlaybackOrder order, bool pendingPlacement) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || !use.Valid() || !m_timelineVariableStartAuthority.Valid() ||
        slot->timelineVariableReadUse.Valid() || slot->nativeVariableStart.cut.Valid() ||
        !BindPreparedFirstOutputOrder(handle, order)) return false;
    slot->timelineVariableReadUse = use;
    slot->firstOutputOrderFinal = !pendingPlacement;
    return true;
}

bool VoicePool::ProveTimelineVariableInitializer(std::uint32_t renderSlot, std::uint32_t renderGeneration,
    const TimelineArmTable::PlainAudioProof& arm, VariableTimelineInitializerProof* out) noexcept {
    if (!HasTimelineVariableSourceRead(renderSlot, renderGeneration)) return true;
    const auto& slot = m_slots[renderSlot];
    if (m_timelineVariableStartAuthority.provePlain == nullptr ||
        m_timelineVariableStartAuthority.apply == nullptr || m_firstOutputCommandConsumer == nullptr) return false;
    const auto nativeHandle = (std::uint64_t{renderGeneration} << 32) | renderSlot;
    return m_timelineVariableStartAuthority.provePlain(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle, arm, out);
}

bool VoicePool::ProveTimelineVariableInitializer(std::uint32_t renderSlot, std::uint32_t renderGeneration,
    const TimelineArmTable::LaneAudioProof& arm, VariableTimelineInitializerProof* out) noexcept {
    if (!HasTimelineVariableSourceRead(renderSlot, renderGeneration)) return true;
    const auto& slot = m_slots[renderSlot];
    if (m_timelineVariableStartAuthority.proveLane == nullptr ||
        m_timelineVariableStartAuthority.apply == nullptr || m_firstOutputCommandConsumer == nullptr) return false;
    const auto nativeHandle = (std::uint64_t{renderGeneration} << 32) | renderSlot;
    return m_timelineVariableStartAuthority.proveLane(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle, arm, out);
}

bool VoicePool::ProveTimelineVariableInitializer(std::uint32_t renderSlot, std::uint32_t renderGeneration,
    const TimelineArmTable::BoundAudioProof& arm, VariableTimelineInitializerProof* out) noexcept {
    if (!HasTimelineVariableSourceRead(renderSlot, renderGeneration)) return true;
    const auto& slot = m_slots[renderSlot];
    if (m_timelineVariableStartAuthority.proveBound == nullptr ||
        m_timelineVariableStartAuthority.apply == nullptr || m_firstOutputCommandConsumer == nullptr) return false;
    const auto nativeHandle = (std::uint64_t{renderGeneration} << 32) | renderSlot;
    return m_timelineVariableStartAuthority.proveBound(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle, arm, out);
}

void VoicePool::ApplyTimelineVariableInitializer(VariableTimelineInitializerProof& proof) noexcept {
    if (!proof.Valid()) return;
    const auto renderSlot = static_cast<std::uint32_t>(proof.nativeHandle_);
    const auto renderGeneration = static_cast<std::uint32_t>(proof.nativeHandle_ >> 32);
    assert(HasTimelineVariableSourceRead(renderSlot, renderGeneration));
    auto& slot = m_slots[renderSlot];
    slot.firstOutputOrder = proof.order_;
    m_timelineVariableStartAuthority.apply(proof, m_firstOutputCommandContext, m_firstOutputCommandConsumer);
    slot.firstOutputOrderFinal = true;
    const auto base = static_cast<std::size_t>(renderSlot) * m_firstOutputStride;
    for (std::uint32_t index = 0; index < m_firstOutputStride; ++index) {
        auto& endpoint = m_firstOutputEndpoints[base + index];
        if (endpoint.valid && endpoint.order.frame <= slot.firstOutputOrder.frame &&
            (endpoint.order.sequence < slot.firstOutputOrder.sequence ||
             (endpoint.order.sequence == slot.firstOutputOrder.sequence &&
                endpoint.order.ordinal < slot.firstOutputOrder.ordinal))) endpoint.valid = false;
    }
    const auto weightBase = static_cast<std::size_t>(renderSlot) * kSelectionPathNodeCapacity;
    for (std::uint32_t index = 0; index < kSelectionPathNodeCapacity; ++index) {
        auto& endpoint = m_firstOutputWeights[weightBase + index];
        if (endpoint.valid && endpoint.order.frame <= slot.firstOutputOrder.frame &&
            (endpoint.order.sequence < slot.firstOutputOrder.sequence ||
             (endpoint.order.sequence == slot.firstOutputOrder.sequence &&
                endpoint.order.ordinal < slot.firstOutputOrder.ordinal))) endpoint.valid = false;
    }
    FinishTimelineVariableSourceRead(renderSlot, renderGeneration);
    proof.Reset();
}

bool VoicePool::ProveTimelineVariableInitializer(std::uint32_t renderSlot, std::uint32_t renderGeneration,
    const TimelineArmTable::AudioOperationClaim& arm, VariableTimelineInitializerProof* out) noexcept {
    if (!HasTimelineVariableSourceRead(renderSlot, renderGeneration)) return true;
    const auto& slot = m_slots[renderSlot];
    if (m_timelineVariableStartAuthority.proveOperation == nullptr ||
        m_timelineVariableStartAuthority.apply == nullptr || m_firstOutputCommandConsumer == nullptr) return false;
    const auto nativeHandle = (std::uint64_t{renderGeneration} << 32) | renderSlot;
    return m_timelineVariableStartAuthority.proveOperation(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle, arm, out);
}

VariableReadCutStatus VoicePool::TimelineEntryVariableSourcesStatus(
    const FrontierActivationDescriptor& descriptor) const noexcept {
    if (!descriptor.initialVariables.Valid()) return VariableReadCutStatus::Applied;
    if (m_timelineVariableStartAuthority.entryReady == nullptr) return VariableReadCutStatus::Failed;
    return m_timelineVariableStartAuthority.entryReady(m_timelineVariableStartAuthority.context, descriptor);
}

VariableReadCutStatus VoicePool::TimelineVariableSourcesStatus(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    if (renderSlot >= m_slots.size()) return VariableReadCutStatus::Failed;
    const auto& slot = m_slots[renderSlot];
    if (slot.generation.load(std::memory_order_acquire) != renderGeneration ||
        slot.state.load(std::memory_order_acquire) == SlotState::Free) return VariableReadCutStatus::Failed;
    if (!slot.timelineVariableReadUse.Valid()) return VariableReadCutStatus::Applied;
    if (!m_timelineVariableStartAuthority.Valid()) return VariableReadCutStatus::Failed;
    const auto nativeHandle = (std::uint64_t{renderGeneration} << 32) | renderSlot;
    return m_timelineVariableStartAuthority.ready(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle);
}

VariableReadCutStatus VoicePool::TimelineStreamStartStatus(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    if (renderSlot >= m_slots.size()) return VariableReadCutStatus::Failed;
    const auto& slot = m_slots[renderSlot];
    if (slot.generation.load(std::memory_order_acquire) != renderGeneration ||
        slot.state.load(std::memory_order_acquire) == SlotState::Free) return VariableReadCutStatus::Failed;
    const auto& render = slot.render;
    if (render.streamRing == nullptr) return VariableReadCutStatus::Applied;
    const auto token = slot.streamRingToken.load(std::memory_order_acquire);
    const auto& ring = *render.streamRing;
    if (token == 0 || token != render.streamRingToken ||
        ring.generation.load(std::memory_order_acquire) != static_cast<std::uint32_t>(token >> 32u) ||
        ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) return VariableReadCutStatus::Failed;
    const auto terminal = ring.TerminalReason();
    if (terminal == StreamTerminalReason::IntegrityAbort ||
        terminal == StreamTerminalReason::ProducerFailure) return VariableReadCutStatus::Failed;
    return ring.startPromoted.load(std::memory_order_acquire) &&
        (terminal == StreamTerminalReason::NaturalEnd ||
         ring.ReadAvailable() >= ring.PrebufferTarget(render.prebufferTargetFrames))
        ? VariableReadCutStatus::Applied : VariableReadCutStatus::Waiting;
}

bool VoicePool::TimelineStreamStartReady(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    return TimelineStreamStartStatus(renderSlot, renderGeneration) == VariableReadCutStatus::Applied;
}

VariableReadCutStatus VoicePool::TimelineStartSourcesStatus(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    if (!TimelineStreamStartReady(renderSlot, renderGeneration)) return VariableReadCutStatus::Failed;
    return TimelineVariableSourcesStatus(renderSlot, renderGeneration);
}

VariableReadCutStatus VoicePool::TimelineStartSourcesStatus(const TimelineArmTable& arms,
    TimelineArmToken arm, bool* waitingPublication) const noexcept {
    if (waitingPublication != nullptr) *waitingPublication = false;
    const auto variables = TimelineStartSourcesStatus(arm.renderSlot, arm.renderGeneration);
    if (variables == VariableReadCutStatus::Failed) return variables;
    if (!arms.SourcePublicationAccepted(arm)) {
        if (waitingPublication != nullptr) *waitingPublication = true;
        return VariableReadCutStatus::Waiting;
    }
    return variables;
}

bool VoicePool::PendingTimelineSourceMatchesArm(TimelineArmToken arm) const noexcept {
    if (!arm.Valid() || arm.renderSlot >= m_slots.size() || m_timelineArms == nullptr) return false;
    const auto& slot = m_slots[arm.renderSlot];
    const auto* binding = m_timelineArms->Resolve(arm);
    const auto state = slot.state.load(std::memory_order_acquire);
    if (binding == nullptr || binding->originalSourceSubmission == nullptr ||
        slot.generation.load(std::memory_order_acquire) != arm.renderGeneration ||
        (state != SlotState::Claimed && state != SlotState::CommandInstallHeld && !IsAudioRenderingState(state)) ||
        slot.originalBodyMarker == 0 || slot.originalBodyReleaseTarget == 0 ||
        slot.releaseSequence.load(std::memory_order_acquire) != slot.originalBodyReleaseTarget - 1u ||
        (slot.originalBodyLifetime.load(std::memory_order_acquire) & kOriginalBodyDisposed) != 0 ||
        !OriginalSourceSubmissionRegistry::SameToken(slot.originalBodyArm, arm)) return false;
    const bool pending = slot.pendingOriginalSource.Matches(binding->originalSourceSubmission, arm,
        slot.originalBodySourceIdentity);
    const bool installed = slot.installedOriginalSource.Matches(binding->originalSourceSubmission, arm,
        slot.originalBodySourceIdentity);
    return pending != installed;
}

bool VoicePool::PendingTimelineVariableReadMatchesArm(TimelineArmToken arm) const noexcept {
    if (!arm.Valid() || arm.renderSlot >= m_slots.size() ||
        m_timelineVariableStartAuthority.pendingArm == nullptr) return false;
    const auto& slot = m_slots[arm.renderSlot];
    if (slot.generation.load(std::memory_order_acquire) != arm.renderGeneration ||
        slot.state.load(std::memory_order_acquire) == SlotState::Free ||
        !slot.timelineVariableReadUse.Valid()) return false;
    const auto nativeHandle = (std::uint64_t{arm.renderGeneration} << 32) | arm.renderSlot;
    return m_timelineVariableStartAuthority.pendingArm(m_timelineVariableStartAuthority.context,
        slot.timelineVariableReadUse, nativeHandle, arm);
}

bool VoicePool::HasTimelineVariableSourceRead(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    return renderSlot < m_slots.size() &&
        m_slots[renderSlot].generation.load(std::memory_order_acquire) == renderGeneration &&
        m_slots[renderSlot].timelineVariableReadUse.Valid();
}

void VoicePool::FinishTimelineVariableSourceRead(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) noexcept {
    if (renderSlot < m_slots.size() &&
        m_slots[renderSlot].generation.load(std::memory_order_relaxed) == renderGeneration)
        m_slots[renderSlot].timelineVariableReadUse = {};
}

VariableTimelineReadUseRef VoicePool::TimelineVariableSourceRead(std::uint32_t renderSlot,
    std::uint32_t renderGeneration) const noexcept {
    return HasTimelineVariableSourceRead(renderSlot, renderGeneration)
        ? m_slots[renderSlot].timelineVariableReadUse : VariableTimelineReadUseRef{};
}

bool VoicePool::FinishNativeVariableStartInstallation(VnVoiceHandle handle) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr) return true;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::VariableStartWaiting) return state != SlotState::VariableStartClaimed;
    return m_nativeVariableStartAuthority.installed(m_nativeVariableStartAuthority.context,
                                                   slot->nativeVariableStart);
}

bool VoicePool::HasPendingNativeVariableStart(VnVoiceHandle handle) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    return state == SlotState::VariableStartClaimed || state == SlotState::VariableStartWaiting;
}

void VoicePool::RejectNativeVariableStart(VnVoiceHandle handle, NotificationQueue& notifications,
    std::uint64_t blockIndex) noexcept {
    if (HasPendingNativeVariableStart(handle))
        ApplyStop(handle, 0, 0, notifications, blockIndex);
}

bool VoicePool::FinishNativeVariableStart(Slot& slot, bool activated) noexcept {
    if (!slot.nativeVariableStart.cut.Valid()) return true;
    const auto identity = slot.nativeVariableStart;
    slot.nativeVariableStart = {};
    if (m_nativeVariableStartAuthority.finish(m_nativeVariableStartAuthority.context, identity, activated))
        return true;
    slot.nativeVariableStart = identity;
    return false;
}

void VoicePool::ActivatePendingNativeVariableStarts(NotificationQueue& notifications,
    std::uint64_t blockIndex) noexcept {
    for (auto& slot : m_slots) {
        if (slot.state.load(std::memory_order_acquire) != SlotState::VariableStartWaiting) continue;
        const auto identity = slot.nativeVariableStart;
        const auto status = m_nativeVariableStartAuthority.ready(m_nativeVariableStartAuthority.context, identity);
        if (status == VariableReadCutStatus::Waiting) continue;
        if (status == VariableReadCutStatus::Applied && FinishNativeVariableStart(slot, true)) {
            slot.state.store(SlotState::Rendering, std::memory_order_release);
            continue;
        }
        ApplyStop(identity.nativeHandle, 0, 0, notifications, blockIndex);
    }
}

bool VoicePool::BindPreparedFirstOutputOrder(VnVoiceHandle handle, VariablePlaybackOrder order) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || order.sequence == 0 ||
        slot->state.load(std::memory_order_acquire) != SlotState::Prepared ||
        slot->firstOutputPhase != FirstOutputPhase::Live || m_firstOutputCommandConsumer == nullptr ||
        !PrepareFirstOutputBacking(static_cast<std::uint32_t>(handle) + 1u)) return false;
    slot->firstOutputOrder = order;
    slot->firstOutputPhase = FirstOutputPhase::Prepared;
    return true;
}

bool VoicePool::FirstOutputProtected(const Slot& slot) noexcept {
    return slot.firstOutputPhase != FirstOutputPhase::Live;
}

std::size_t VoicePool::FirstOutputStorageBytes() const noexcept {
    return m_firstOutputEndpoints.RequestedBytes() + m_firstOutputWeights.RequestedBytes() +
        m_pendingTimelineVariableEvents.RequestedBytes() +
        m_slots.size() * (sizeof(VariablePlaybackOrder) + sizeof(FirstOutputPhase) +
            sizeof(VariableTimelineReadUseRef));
}

void VoicePool::ClearFirstOutput(Slot& slot) noexcept {
    slot.timelineVariableReadUse = {};
    slot.firstOutputOrder = {};
    slot.firstOutputOrderFinal = true;
    slot.firstOutputPhase = FirstOutputPhase::Live;
    if (!FirstOutputBackingReady(static_cast<std::uint32_t>(&slot - m_slots.data()) + 1u)) return;
    const auto base = static_cast<std::size_t>(&slot - m_slots.data()) * m_firstOutputStride;
    for (std::uint32_t index = 0; index < m_firstOutputStride; ++index) {
        auto& endpoint = m_firstOutputEndpoints[base + index];
        endpoint.valid = false;
    }
    const auto weightBase = static_cast<std::size_t>(&slot - m_slots.data()) * kSelectionPathNodeCapacity;
    for (std::uint32_t index = 0; index < kSelectionPathNodeCapacity; ++index) {
        auto& endpoint = m_firstOutputWeights[weightBase + index];
        endpoint.valid = false;
        endpoint.weightOwner = {};
        endpoint.weightRemoved = false;
    }
}

std::uint32_t VoicePool::FirstOutputCommandKey(const CommandRecord& command,
    VnVoiceHandle& handle) const noexcept {
    handle = 0;
    std::uint32_t key = UINT32_MAX;
    switch (command.opcode) {
    case kOpcodeSetVoiceVolume:
        if (command.flags != 0 && command.flags != kCommandFlagVariableWeightSegment) break;
        handle = command.payload.setVoiceVolume.handle;
        key = command.flags == kCommandFlagVariableWeightSegment ? 10u
            : command.payload.setVoiceVolume.outputOnly != 0 ? 1u : 0u;
        break;
    case kOpcodeSetVoicePitch:
        handle = command.payload.setVoicePitch.handle;
        key = 2;
        break;
    case kOpcodeSetVoiceFilter:
        handle = command.payload.setVoiceFilter.handle;
        if (command.payload.setVoiceFilter.filterKind < 2) key = 3 + command.payload.setVoiceFilter.filterKind;
        break;
    case kOpcodeSetVoiceLowShelf:
        handle = command.payload.setVoiceShelf.handle;
        if (command.payload.setVoiceShelf.shelfKind < 2) key = 5 + command.payload.setVoiceShelf.shelfKind;
        break;
    case kOpcodeSetVoicePan:
        handle = command.payload.setVoicePan.handle;
        key = 7;
        break;
    case kOpcodeSetVoiceSpatialScalar:
        handle = command.payload.setVoiceSpatialScalar.handle;
        if (command.payload.setVoiceSpatialScalar.kind < 2) key = 8 + command.payload.setVoiceSpatialScalar.kind;
        break;
    case kOpcodeSetVoiceEffectParam: {
        const bool compressor = command.flags == kCommandFlagPreparedCompressor;
        handle = compressor ? command.payload.setCompressorEffectParam.host : command.payload.setVoiceEffectParam.handle;
        const auto effectSlot = compressor ? command.payload.setCompressorEffectParam.slot : command.payload.setVoiceEffectParam.slot;
        const auto type = compressor ? command.payload.setCompressorEffectParam.effectType : command.payload.setVoiceEffectParam.effectType;
        if ((compressor && type != VN_EFFECT_COMPRESSOR) ||
            (!compressor && (command.flags != 0 || type == VN_EFFECT_COMPRESSOR))) break;
        const auto param = compressor ? 0u : command.payload.setVoiceEffectParam.paramIndex;
        if (effectSlot < m_fxSlotsPerVoice && param < kMaxEffectParamCount) {
            const auto physical = type == VN_EFFECT_THREE_BAND_TONE
                ? (param <= kToneParamLowShelfFreqHz ? 0u : param <= kToneParamPeakQ ? 1u : 2u) : param;
            key = kFirstOutputBuiltinEndpoints + effectSlot * kMaxEffectParamCount + physical;
        }
        break;
    }
    default:
        break;
    }
    return key;
}

void VoicePool::SupersedeDeferredFirstOutput(const CommandRecord& command,
    VnVoiceHandle initializingVoice) noexcept {
    VnVoiceHandle handle = 0;
    const auto key = FirstOutputCommandKey(command, handle);
    if (handle == initializingVoice) return;
    const auto* proof = m_commandMetadataProof;
    if (proof != nullptr && proof->Valid() && proof->pool_ == this && proof->begun_ &&
        proof->source_->Valid()) {
        const auto token = proof->source_->Token();
        if (static_cast<std::uint32_t>(handle) == token.renderSlot &&
            static_cast<std::uint32_t>(handle >> 32) == token.renderGeneration) return;
    }
    auto* slot = key == UINT32_MAX ? nullptr : SlotForCommandMetadata(handle);
    if (slot == nullptr || !FirstOutputProtected(*slot)) return;
    const auto base = static_cast<std::size_t>(slot - m_slots.data()) * m_firstOutputStride;
    m_firstOutputEndpoints[base + key].valid = false;
    if (command.opcode == kOpcodeSetVoicePan && command.payload.setVoicePan.hasWidth != 0)
        m_firstOutputEndpoints[base + 8].valid = false;
}

bool VoicePool::DeferVariableCommandUntilFirstOutput(const CommandRecord& command,
    VariablePlaybackOrder order, std::uint32_t targetRevision, VariableNativeEffectIdentity effect,
    VariableToneBandValues toneBand) noexcept {
    VnVoiceHandle handle = 0;
    const auto key = FirstOutputCommandKey(command, handle);
    auto* slot = SlotFor(handle);
    if (slot == nullptr || key == UINT32_MAX || !FirstOutputProtected(*slot)) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (!IsAudioRenderingState(state) && state != SlotState::Claimed &&
        state != SlotState::VariableStartClaimed && state != SlotState::VariableStartWaiting) return false;
    const auto& cut = slot->firstOutputOrder;
    if (slot->firstOutputOrderFinal && order.frame <= cut.frame && (order.sequence < cut.sequence ||
        (order.sequence == cut.sequence && order.ordinal < cut.ordinal))) return true;
    const auto base = static_cast<std::size_t>(slot - m_slots.data()) * m_firstOutputStride;
    auto& pending = m_firstOutputEndpoints[base + key];
    if (pending.valid && (order.frame < pending.order.frame ||
        (order.frame == pending.order.frame && (order.sequence < pending.order.sequence ||
            (order.sequence == pending.order.sequence && order.ordinal < pending.order.ordinal))))) return true;
    pending.valid = true;
    pending.order = order;
    pending.targetRevision = targetRevision;
    pending.nativeEffect = effect;
    pending.toneBand = toneBand;
    pending.command = command;
    if (command.opcode == kOpcodeSetVoicePan && command.payload.setVoicePan.hasWidth != 0) {
        pending.command.payload.setVoicePan.hasWidth = 0;
        CommandRecord width{};
        width.opcode = kOpcodeSetVoiceSpatialScalar;
        width.payload.setVoiceSpatialScalar.handle = handle;
        width.payload.setVoiceSpatialScalar.kind = kSpatialScalarKindWidth;
        width.payload.setVoiceSpatialScalar.value = command.payload.setVoicePan.width;
        (void)DeferVariableCommandUntilFirstOutput(width, order, targetRevision);
    }
    return true;
}

void VoicePool::ApplyDeferredEndpoints(Slot& slot, std::uint64_t through) noexcept {
    const auto base = static_cast<std::size_t>(&slot - m_slots.data()) * m_firstOutputStride;
    for (std::uint32_t index = 0; index < m_firstOutputStride; ++index) {
        auto& endpoint = m_firstOutputEndpoints[base + index];
        if (!endpoint.valid || endpoint.order.frame > through) continue;
        endpoint.valid = false;
        if (endpoint.nativeEffect.generation != 0) {
            const auto effectSlot = endpoint.command.flags == kCommandFlagPreparedCompressor
                ? endpoint.command.payload.setCompressorEffectParam.slot : endpoint.command.payload.setVoiceEffectParam.slot;
            if (effectSlot >= slot.render.fxSlotCount) continue;
            const auto& installed = slot.render.fxSlotEffectRef[effectSlot];
            if (installed.type != endpoint.nativeEffect.type || installed.poolIndex != endpoint.nativeEffect.poolIndex ||
                installed.generation != endpoint.nativeEffect.generation) continue;
        }
        if (endpoint.toneBand.valid) {
            const auto& command = endpoint.command.payload.setVoiceEffectParam;
            if (command.effectType != VN_EFFECT_THREE_BAND_TONE || command.slot >= slot.render.fxSlotCount ||
                slot.render.fxSlotEffectRef[command.slot].type != VN_EFFECT_THREE_BAND_TONE) continue;
            auto* tone = static_cast<ToneEffectState*>(slot.render.fxSlots[command.slot].state);
            if (tone == nullptr) continue;
            const auto& band = endpoint.toneBand;
            // The command installs one prepared section; its entire scalar image must match it.
            if (command.paramIndex <= kToneParamLowShelfFreqHz) {
                tone->lowShelfGainDb = band.gainDb;
                tone->lowShelfFreqHz = band.frequencyHz;
                tone->lowShelfEverActive = tone->lowShelfEverActive || band.gainDb != 0.0f;
            } else if (command.paramIndex <= kToneParamPeakQ) {
                tone->peakGainDb = band.gainDb;
                tone->peakFreqHz = band.frequencyHz;
                tone->peakQ = band.q;
                tone->peakEverActive = tone->peakEverActive || band.gainDb != 0.0f;
            } else {
                tone->highShelfGainDb = band.gainDb;
                tone->highShelfFreqHz = band.frequencyHz;
                tone->highShelfEverActive = tone->highShelfEverActive || band.gainDb != 0.0f;
            }
        }
        auto& command = endpoint.command;
        if (slot.render.firstBlock && command.flags == 0) {
            if (command.opcode == kOpcodeSetVoiceVolume) command.payload.setVoiceVolume.rampMs = 0;
            if (command.opcode == kOpcodeSetVoicePitch) command.payload.setVoicePitch.rampMs = 0;
        }
        m_firstOutputCommandConsumer(m_firstOutputCommandContext, command);
    }
}

void VoicePool::ApplyDeferredFirstOutput(Slot& slot) noexcept {
    if (slot.firstOutputPhase != FirstOutputPhase::FirstFolded) return;
    slot.firstOutputPhase = FirstOutputPhase::Live;
    ApplyDeferredEndpoints(slot, UINT64_MAX);
    const auto weightBase = static_cast<std::size_t>(&slot - m_slots.data()) * kSelectionPathNodeCapacity;
    for (std::uint32_t index = 0; index < kSelectionPathNodeCapacity; ++index) {
        auto& endpoint = m_firstOutputWeights[weightBase + index];
        if (!endpoint.valid) continue;
        endpoint.valid = false;
        if (endpoint.weightOwner.Valid()) {
            (void)slot.render.ApplyVariableWeightControl(endpoint.weightOwner, endpoint.weightSegment);
            if (endpoint.weightRemoved) {
                for (std::uint32_t weight = 0; weight < slot.render.variableWeightControlCount; ++weight) {
                    auto& binding = slot.render.variableWeightControls[weight];
                    if (binding.owner == endpoint.weightOwner &&
                        binding.segment.segmentGeneration == endpoint.weightSegment.segmentGeneration) {
                        binding.active = false;
                        break;
                    }
                }
            }
        }
    }
}

VoicePool::DeferredFirstOutputWeight* VoicePool::FindFirstOutputWeightEndpoint(
    Slot& slot, VariableWeightControlIdentity owner, bool create) noexcept {
    const auto base = static_cast<std::size_t>(&slot - m_slots.data()) * kSelectionPathNodeCapacity;
    const auto count = slot.render.variableWeightControlCount;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (slot.render.variableWeightControls[index].owner == owner)
            return &m_firstOutputWeights[base + index];
    }
    DeferredFirstOutputWeight* empty = nullptr;
    for (std::uint32_t index = count; index < kSelectionPathNodeCapacity; ++index) {
        auto& endpoint = m_firstOutputWeights[base + index];
        if (endpoint.weightOwner == owner) return &endpoint;
        if (!endpoint.weightOwner.Valid() && empty == nullptr) empty = &endpoint;
    }
    return create ? empty : nullptr;
}

void VoicePool::PrepareFirstOutput(Slot& slot) noexcept {
    if (!FirstOutputProtected(slot)) return;
    auto& span = slot.render.timelineEvents;
    // Music can arm a voice before its audible start. Fold published changes
    // through the actual opening of the gate into its initial parameter values.
    if (slot.firstOutputPhase == FirstOutputPhase::AwaitingFirstFold && slot.render.musicView.Valid()) {
        auto begin = span.quantumIndex * m_blockFrames;
        auto end = begin + m_blockFrames;
        bool terminal = false;
        slot.render.musicView.Window(begin, end, terminal);
        if (begin < end && begin > slot.firstOutputOrder.frame)
            ApplyDeferredEndpoints(slot, begin);
    }
    const auto cutoff = SelectAuthoredRootStop(span, m_blockFrames, slot.render.authoredRootStopFrame,
        slot.render.authoredRootStopControl.Stop().authoredStopOperation);
    const auto handle = MakeHandle(static_cast<std::uint32_t>(&slot - m_slots.data()),
        slot.generation.load(std::memory_order_relaxed));
    for (std::uint32_t index = 0; index < span.eventCount; ++index) {
        auto& event = span.events[index];
        if (event.Kind() != TimelineEventKind::VariableWeight || !event.Weight().variableWeightOwner.Valid() ||
            event.offset >= m_blockFrames || !TimelineEventPrecedesRootStop(span, index,
                m_blockFrames, cutoff, slot.render.authoredRootStopApplied)) continue;
        const auto& cut = slot.firstOutputOrder;
        const auto& order = event.order;
        const auto frame = event.frontierProof.state == FrontierEventState::Legacy
            ? span.quantumIndex * m_blockFrames + event.offset : order.executeFrame;
        const bool included = frame <= cut.frame && (order.logicCommitSequence < cut.sequence ||
            (order.logicCommitSequence == cut.sequence && order.executionOrdinal < cut.ordinal));
        if (!included) (void)ApplyOwnedVariableWeightSegment(handle, event.Weight().variableWeightOwner,
            event.Weight().variableWeight);
        event.firstOutputDeferred = true;
    }
}

VoicePool::PreparedCommitProof::PreparedCommitProof(PreparedCommitProof&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), slot_(std::exchange(other.slot_, nullptr)) {}

VoicePool::PreparedCommitProof& VoicePool::PreparedCommitProof::operator=(
    PreparedCommitProof&& other) noexcept {
    if (this != &other) {
        Release();
        pool_ = std::exchange(other.pool_, nullptr);
        slot_ = std::exchange(other.slot_, nullptr);
    }
    return *this;
}

VoicePool::PreparedCommitProof::~PreparedCommitProof() { Release(); }

void VoicePool::PreparedCommitProof::Release() noexcept {
    if (slot_ == nullptr) return;
    assert(pool_ != nullptr &&
        slot_->state.load(std::memory_order_acquire) == SlotState::PreparedCommitHeld);
    slot_->state.store(SlotState::Prepared, std::memory_order_release);
    slot_ = nullptr;
    pool_ = nullptr;
}

bool VoicePool::ProvePreparedCommit(const PreparedCommitInput& expected,
                                   PreparedCommitProof* out) noexcept {
    const auto index = static_cast<std::uint32_t>(expected.renderHandle);
    const auto generation = static_cast<std::uint32_t>(expected.renderHandle >> 32);
    if (out == nullptr || out->Valid() || expected.renderHandle == 0 || generation == 0 ||
        index >= m_slots.size() || !expected.originalRelease.Valid() ||
        expected.originalRelease.slot != index ||
        (expected.sourceTerminal == nullptr
            ? expected.sourceTerminalToken.slot != UINT32_MAX || expected.sourceTerminalToken.generation != 0
            : !expected.sourceTerminalToken.Valid()) ||
        (expected.completionProgress == nullptr
            ? expected.completionOccurrence.slot != 0 || expected.completionOccurrence.generation != 0 ||
              expected.completionRenderGeneration != 0 || expected.playbackFactsRevision != 0
            : expected.completionOccurrence.generation == 0 ||
              expected.completionRenderGeneration != generation || expected.playbackFactsRevision == 0) ||
        (expected.streamRing == nullptr
            ? expected.streamRingToken != 0 || expected.streamGeneration != 0
            : expected.streamRingToken == 0 || expected.streamGeneration == 0)) return false;
    auto& slot = m_slots[index];
    const auto release = slot.releaseSequence.load(std::memory_order_acquire);
    if (release == UINT64_MAX || release + 1u != expected.originalRelease.targetSequence ||
        slot.generation.load(std::memory_order_acquire) != generation) return false;
    SlotState prepared = SlotState::Prepared;
    if (!slot.state.compare_exchange_strong(prepared, SlotState::PreparedCommitHeld,
            std::memory_order_acq_rel, std::memory_order_acquire)) return false;
    const auto& render = slot.render;
    PreparedRoutingV1 routing{};
    const bool valid = slot.generation.load(std::memory_order_acquire) == generation &&
        slot.releaseSequence.load(std::memory_order_acquire) == release &&
        render.sourceTerminal == expected.sourceTerminal &&
        render.sourceTerminalToken.slot == expected.sourceTerminalToken.slot &&
        render.sourceTerminalToken.generation == expected.sourceTerminalToken.generation &&
        render.completionProgress == expected.completionProgress &&
        render.completionOccurrence.slot == expected.completionOccurrence.slot &&
        render.completionOccurrence.generation == expected.completionOccurrence.generation &&
        render.completionRenderGeneration == expected.completionRenderGeneration &&
        render.playbackFactsRevision == expected.playbackFactsRevision &&
        render.streamRing == expected.streamRing &&
        slot.streamRingToken.load(std::memory_order_acquire) == expected.streamRingToken &&
        (expected.streamRing == nullptr ||
            expected.streamRing->generation.load(std::memory_order_acquire) == expected.streamGeneration) &&
        CapturePreparedRoutingV1(expected.renderHandle, &routing) && routing == expected.routing;
    if (!valid) {
        slot.state.store(SlotState::Prepared, std::memory_order_release);
        return false;
    }
    out->pool_ = this;
    out->slot_ = &slot;
    return true;
}

void VoicePool::ConsumePreparedCommit(PreparedCommitProof&& proof) noexcept {
    assert(proof.Valid() && proof.pool_ != nullptr &&
        proof.slot_->state.load(std::memory_order_acquire) == SlotState::PreparedCommitHeld);
    proof.slot_->state.store(SlotState::Claimed, std::memory_order_release);
    const auto active = proof.pool_->ActiveCount();
    if (active > proof.pool_->m_highWater) proof.pool_->m_highWater = active;
    proof.slot_ = nullptr;
    proof.pool_ = nullptr;
}

VnVoiceHandle VoicePool::PreparedCommitProof::OriginalPreparedHandle() const noexcept {
    if (pool_ == nullptr || slot_ == nullptr) return 0;
    return MakeHandle(static_cast<std::uint32_t>(slot_ - pool_->m_slots.data()),
        slot_->generation.load(std::memory_order_acquire));
}

VoicePool::OriginalVoiceOwner::OriginalVoiceOwner(OriginalVoiceOwner&& other) noexcept {
    *this = std::move(other);
}

VoicePool::OriginalVoiceOwner& VoicePool::OriginalVoiceOwner::operator=(
    OriginalVoiceOwner&& other) noexcept {
    if (this != &other) {
        Release();
        pool_ = std::exchange(other.pool_, nullptr);
        handle_ = std::exchange(other.handle_, 0);
        releaseTarget_ = std::exchange(other.releaseTarget_, 0);
    }
    return *this;
}

void VoicePool::OriginalVoiceOwner::Release() noexcept {
    if (pool_ == nullptr) return;
    const auto previous = pool_->m_liveOriginalVoiceOwners.fetch_sub(1,
        std::memory_order_relaxed);
    assert(previous != 0);
    (void)previous;
    pool_ = nullptr;
    handle_ = 0;
    releaseTarget_ = 0;
}

bool VoicePool::IssueOriginalVoiceOwner(const PreparedCommitProof& preparation,
    OriginalVoiceOwner* out) noexcept {
    if (out == nullptr || out->Valid() || preparation.pool_ != this ||
        !preparation.Valid()) return false;
    auto& slot = *preparation.slot_;
    if (slot.state.load(std::memory_order_acquire) != SlotState::PreparedCommitHeld)
        return false;
    const auto released = slot.releaseSequence.load(std::memory_order_acquire);
    if (released == UINT64_MAX || slot.issuedOriginalReleaseTarget == released + 1u ||
        m_liveOriginalVoiceOwners.load(std::memory_order_relaxed) == UINT64_MAX)
        return false;
    const auto index = static_cast<std::uint32_t>(&slot - m_slots.data());
    const auto generation = slot.generation.load(std::memory_order_acquire);
    assert(index < m_slots.size() && generation != 0);
    slot.issuedOriginalReleaseTarget = released + 1u;
    out->handle_ = (static_cast<std::uint64_t>(generation) << 32) | index;
    out->releaseTarget_ = released + 1u;
    m_liveOriginalVoiceOwners.fetch_add(1, std::memory_order_relaxed);
    out->pool_ = this;
    return true;
}

VoicePool::OriginalVoiceDisposal VoicePool::TryDisposeOriginalTimelineVoice(
    const OriginalVoiceOwner& owner) noexcept {
    return TryDisposeOriginalTimelineVoiceImpl(owner, ReleaseThread::Audio);
}

VoicePool::OriginalVoiceDisposal VoicePool::TryDisposeOriginalTimelineVoiceFromLogic(
    const OriginalVoiceOwner& owner) noexcept {
    return TryDisposeOriginalTimelineVoiceImpl(owner, ReleaseThread::Logic);
}

VoicePool::OriginalVoiceDisposal VoicePool::TryDisposeOriginalTimelineVoiceImpl(
    const OriginalVoiceOwner& owner, ReleaseThread thread) noexcept {
    using Result = OriginalVoiceDisposal;
    const auto index = static_cast<std::uint32_t>(owner.handle_);
    if (owner.pool_ != this || !owner.Valid() || owner.releaseTarget_ == 0 ||
        index >= m_slots.size()) return Result::Refused;
    auto& slot = m_slots[index];
    if (slot.releaseSequence.load(std::memory_order_acquire) >= owner.releaseTarget_)
        return Result::AlreadyReleased;
    const auto state = slot.state.load(std::memory_order_acquire);
    if (state == SlotState::PreparedCommitHeld || state == SlotState::CommandInstallHeld ||
        state == SlotState::ReleaseHeld || state == SlotState::OriginalCallbackHeld ||
        state == SlotState::TimelineCallbackHeld) return Result::Deferred;
    if (state != SlotState::Claimed && state != SlotState::Rendering) return Result::Refused;
    auto expected = state;
    if (!slot.state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
        std::memory_order_acq_rel, std::memory_order_acquire)) return Result::Deferred;
    const auto released = slot.releaseSequence.load(std::memory_order_acquire);
    if (slot.generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(owner.handle_ >> 32) ||
        released != owner.releaseTarget_ - 1u || slot.timelineProvenMask != 0 ||
        (state == SlotState::Rendering && !slot.render.timelineGated)) {
        slot.state.store(state, std::memory_order_release);
        return released >= owner.releaseTarget_ ? Result::AlreadyReleased : Result::Refused;
    }
    ReleaseSlot(slot, thread);
    return Result::Released;
}

bool VoicePool::OriginalVoiceReleased(const OriginalVoiceOwner& owner) const noexcept {
    const auto index = static_cast<std::uint32_t>(owner.handle_);
    return owner.pool_ == this && owner.Valid() && owner.releaseTarget_ != 0 &&
        index < m_slots.size() &&
        m_slots[index].releaseSequence.load(std::memory_order_acquire) >= owner.releaseTarget_;
}

bool VoicePool::MatchesOriginalPreparedVoice(const OriginalVoiceOwner& original,
    const PreparedCommitProof& proof) const noexcept {
    if (original.pool_ != this || proof.pool_ != this || !original.Valid() ||
        !proof.Valid() || original.releaseTarget_ == 0) return false;
    const auto index = static_cast<std::uint32_t>(original.handle_);
    return index < m_slots.size() && proof.slot_ == &m_slots[index] &&
        proof.slot_->state.load(std::memory_order_acquire) == SlotState::PreparedCommitHeld &&
        proof.slot_->generation.load(std::memory_order_acquire) ==
            static_cast<std::uint32_t>(original.handle_ >> 32) &&
        proof.slot_->releaseSequence.load(std::memory_order_acquire) == original.releaseTarget_ - 1u;
}

// A private voice can fail after borrowing a decoded ring but before
// taking ownership. Only the matching loan may keep the unread samples.
static void ReleaseUnpublishedStream(StreamRing* ring) noexcept {
    if (music::MusicInstallScope::Borrowed(ring) || DeferredStreamBatch::Borrowed(ring))
        ring->observationRender.store(0, std::memory_order_release);
    else
        ring->Retire();
}

bool VoicePool::CancelPreparedVoice(VnVoiceHandle handle) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr ||
        slot->state.load(std::memory_order_acquire) != SlotState::Prepared) {
        return false;
    }
    CancelDynamicPreparation(*slot);
    if (slot->render.mediaDecoder != nullptr) {
        slot->render.mediaDecoder->Retire();
        slot->render.mediaDecoder = nullptr;
    }
    if (slot->render.pcm.useCount != nullptr) {
        slot->render.pcm.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (slot->render.streamRing != nullptr) {
        ReleaseUnpublishedStream(slot->render.streamRing);
        slot->render.streamRing = nullptr;
    }
    slot->streamRingToken.store(0, std::memory_order_release);
    slot->stagedCompletionProgress = nullptr;
    slot->stagedCompletionUpdate = {};
    slot->completionProgressStaged = false;
    slot->completionProgressTerminal = false;
    if (slot->render.sourceTerminal != nullptr)
        slot->render.sourceTerminal->bypassResult.store(
            SourceTerminalKind::Cancelled, std::memory_order_release);
    ReleaseVoiceSendSet(slot->render);
    WithdrawRender(*slot, handle);
    slot->render = VoiceRenderContext{};
    slot->nativeVariableStart = {};
    ClearFirstOutput(*slot);
    PublishRelease(*slot);
    CompleteOriginalSourceBodyDisposition(*slot);
    slot->state.store(SlotState::Free, std::memory_order_release);
    return true;
}

bool VoicePool::CancelOriginalPreparedVoice(const OriginalVoiceOwner& owner) noexcept {
    if (owner.pool_ != this || !owner.Valid() || owner.releaseTarget_ == 0) return false;
    if (OriginalVoiceReleased(owner)) return true;
    const auto index = static_cast<std::uint32_t>(owner.handle_);
    if (index >= m_slots.size()) return false;
    auto* slot = &m_slots[index];
    SlotState expected = SlotState::Prepared;
    if (!slot->state.compare_exchange_strong(expected, SlotState::ReleaseHeld,
            std::memory_order_acq_rel, std::memory_order_acquire)) return false;
    if (slot->generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(owner.handle_ >> 32) ||
        slot->releaseSequence.load(std::memory_order_acquire) != owner.releaseTarget_ - 1u) {
        slot->state.store(SlotState::Prepared, std::memory_order_release);
        return OriginalVoiceReleased(owner);
    }
    CancelDynamicPreparation(*slot);
    if (slot->render.mediaDecoder != nullptr) {
        slot->render.mediaDecoder->Retire();
        slot->render.mediaDecoder = nullptr;
    }
    if (slot->render.pcm.useCount != nullptr) {
        slot->render.pcm.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (slot->render.streamRing != nullptr) {
        ReleaseUnpublishedStream(slot->render.streamRing);
        slot->render.streamRing = nullptr;
    }
    slot->streamRingToken.store(0, std::memory_order_release);
    slot->stagedCompletionProgress = nullptr;
    slot->stagedCompletionUpdate = {};
    slot->completionProgressStaged = false;
    slot->completionProgressTerminal = false;
    if (slot->render.sourceTerminal != nullptr)
        slot->render.sourceTerminal->bypassResult.store(
            SourceTerminalKind::Cancelled, std::memory_order_release);
    ReleaseVoiceSendSet(slot->render);
    WithdrawRender(*slot, owner.handle_);
    slot->render = VoiceRenderContext{};
    slot->nativeVariableStart = {};
    ClearFirstOutput(*slot);
    PublishRelease(*slot);
    CompleteOriginalSourceBodyDisposition(*slot);
    slot->state.store(SlotState::Free, std::memory_order_release);
    return true;
}

#if HARKEN_ENGINE_DEV
void VoicePool::RefreshStreamObservationIdentity(VnVoiceHandle handle, std::uint32_t ledgerSlot) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr) return;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared &&
        state != SlotState::PreparedCommitHeld) return;
    monitor::CaptureStreamIdentity(ledgerSlot, handle, slot->streamObservation);
}
#endif

bool VoicePool::BindMonitorControl(VnVoiceHandle handle,
    const MonitorVoiceControlBinding& binding) noexcept {
#if HARKEN_ENGINE_DEV
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || !binding.Valid() || binding.render != handle) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared) return false;
    slot->monitorControl = binding;
#if HARKEN_ENGINE_DEV
    RefreshStreamObservationIdentity(handle, binding.ledgerSlot);
#endif
    return true;
#else
    return false;
#endif
}

bool VoicePool::BindSourceTerminal(VnVoiceHandle handle,
    SourceTerminalRecord* record, SourceTerminalToken token) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || record == nullptr || !token.Valid() ||
        !record->occupied || record->generation != token.generation ||
        record->render != handle || record->leaf == 0 || record->acceptedEpoch == 0 ||
        slot->render.sourceTerminal != nullptr) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared) return false;
    slot->render.sourceTerminal = record;
    slot->render.sourceTerminalToken = token;
    slot->render.sourceTerminalStreamGeneration = slot->render.streamRing != nullptr
        ? slot->render.streamRing->generation.load(std::memory_order_acquire) : 0;
    return true;
}

#if HARKEN_ENGINE_DEV
void VoicePool::PublishStreamObservation(Slot& slot, std::uint64_t blockIndex) noexcept {
    const auto& render = slot.render;
    if (render.streamRing == nullptr || !monitor::StreamObservationEnabled() ||
        blockIndex == UINT64_MAX || blockIndex > (UINT64_MAX - m_blockFrames) / m_blockFrames) return;
    const auto& ring = *render.streamRing;
    auto value = slot.streamObservation;
    value.flags = VN_MONITOR_STREAM_FACT_AUDIO;
    value.renderActivation = MakeHandle(static_cast<std::uint32_t>(&slot - m_slots.data()),
        slot.generation.load(std::memory_order_relaxed));
    value.sourceGeneration = ring.sourceGeneration;
    value.contentRevision = ring.contentRevision;
    value.ringToken = render.streamRingToken;
    value.ringReadIndex = ring.readIndex.load(std::memory_order_relaxed);
    value.ringWriteIndex = ring.writeIndex.load(std::memory_order_acquire);
    value.bufferedFrames = static_cast<std::uint32_t>(value.ringWriteIndex - value.ringReadIndex);
    value.prebufferTargetFrames = ring.PrebufferTarget(render.prebufferTargetFrames);
    value.audioBlock = blockIndex + 1;
    value.frameBegin = blockIndex * m_blockFrames;
    value.frameEnd = value.frameBegin + m_blockFrames;
    value.producedFrames = render.cascade.produced;
    value.starved = render.starvedThisBlock ? 1u : 0u;
    value.terminalReason = static_cast<std::uint32_t>(ring.TerminalReason());
    value.result = ring.TerminalReason() == StreamTerminalReason::IntegrityAbort ? VN_BAD_STREAM_FILE :
        ring.TerminalReason() == StreamTerminalReason::ProducerFailure ? VN_DEVICE_ERROR : VN_OK;
    value.replacementSerial = ring.appliedReplacementSerial.load(std::memory_order_relaxed);
    value.appliedFrame = ring.appliedFrame.load(std::memory_order_relaxed);
    if (value.appliedFrame == UINT64_MAX && render.streamRingToken == slot.streamObservation.ringToken &&
        m_timelineArms != nullptr && render.timelineArmGeneration != 0) {
        TimelineArmObservation arm{};
        const TimelineArmToken token{render.timelineArmSlot, render.timelineArmGeneration,
            static_cast<std::uint32_t>(value.renderActivation), static_cast<std::uint32_t>(value.renderActivation >> 32)};
        if (m_timelineArms->Observe(token, &arm) && arm.startedBlockSequence != 0)
            value.appliedFrame = arm.actualStartFrame;
    }
    const bool applied = render.timelineArmGeneration == 0
        ? render.streamGateOpen : value.appliedFrame != UINT64_MAX ||
            render.streamRingToken != slot.streamObservation.ringToken;
    value.state = value.result != VN_OK ? VN_PLAYBACK_READINESS_FAILED :
        applied && !slot.resyncLatched.load(std::memory_order_relaxed)
        ? VN_PLAYBACK_READINESS_APPLIED : VN_PLAYBACK_READINESS_PREPARING;
    (void)monitor::PublishStreamFact(value, true);
}
#endif

void VoicePool::PublishSourceTerminal(Slot& slot, std::uint64_t blockIndex) noexcept {
    auto& render = slot.render;
#if HARKEN_ENGINE_DEV
    const auto observedKind = render.monitorStoppedBeforeCascade
        ? SourceTerminalKind::Stop : render.stagedSourceTerminal;
    const auto observedOffset = render.monitorStoppedBeforeCascade ? 0u : render.stagedSourceTerminalOffset;
    if (observedKind == SourceTerminalKind::None || blockIndex == UINT64_MAX ||
        blockIndex > (UINT64_MAX - m_blockFrames) / m_blockFrames) return;
    if (!slot.monitorSourceTerminalPublished) {
        slot.monitorSourceTerminalPublished = true;
        if (slot.monitorControl.Valid()) {
            const bool timelineControl = observedKind == SourceTerminalKind::Stop &&
                render.monitorTimelineControlAdopted;
            (void)slot.monitorControl.receipt->TryPublish(slot.monitorControl,
                observedKind, blockIndex * m_blockFrames + observedOffset,
                timelineControl ? render.monitorAdoptedControlCause : MonitorControlCause{}, timelineControl);
        }
    }
#endif
    auto* record = render.sourceTerminal;
    if (record == nullptr || render.stagedSourceTerminal == SourceTerminalKind::None ||
        blockIndex == UINT64_MAX || blockIndex > (UINT64_MAX - m_blockFrames) / m_blockFrames ||
        !record->occupied || record->generation != render.sourceTerminalToken.generation ||
        record->render != MakeHandle(static_cast<std::uint32_t>(&slot - m_slots.data()),
            slot.generation.load(std::memory_order_relaxed)) ||
        record->completedSequence.load(std::memory_order_relaxed) != 0 ||
        record->bypassResult.load(std::memory_order_relaxed) != SourceTerminalKind::None)
        return;
    const bool limited = render.authoredVoice.limited &&
        render.stagedSourceTerminal == SourceTerminalKind::Stop;
    record->payload = {limited ? SourceTerminalKind::Natural : render.stagedSourceTerminal,
        blockIndex * m_blockFrames + render.stagedSourceTerminalOffset};
    record->completedSequence.store(blockIndex + 1u, std::memory_order_release);
}

void VoicePool::PublishPlaybackEnd(Slot& slot, std::uint64_t blockIndex) noexcept {
#if HARKEN_ENGINE_DEV
    const auto& render = slot.render;
    if (!slot.monitorControl.Valid() || render.streamParkActive ||
        render.stagedPlaybackEnd == SourceTerminalKind::None ||
        blockIndex == UINT64_MAX || blockIndex > (UINT64_MAX - m_blockFrames) / m_blockFrames) return;
    const bool timelineControl = render.stagedPlaybackEnd == SourceTerminalKind::Stop &&
        render.monitorTimelineControlAdopted;
    (void)slot.monitorControl.receipt->TryPublishEnd(slot.monitorControl, blockIndex + 1u,
        blockIndex * m_blockFrames + render.stagedPlaybackEndOffset, render.stagedPlaybackEnd,
        timelineControl ? render.monitorAdoptedControlCause : MonitorControlCause{}, timelineControl);
#endif
}

bool VoicePool::CapturePreparedCompletionProgress(const PreparedCommitProof& proof,
    const CompletionProgressRow** progress, OccurrenceToken* occurrence) const noexcept {
    if (!proof.Valid() || proof.pool_ != this || progress == nullptr || occurrence == nullptr ||
        proof.slot_->state.load(std::memory_order_acquire) != SlotState::PreparedCommitHeld) return false;
    *progress = proof.slot_->render.completionProgress;
    *occurrence = proof.slot_->render.completionOccurrence;
    return true;
}

bool VoicePool::BindCompletionProgress(
    VnVoiceHandle handle, CompletionProgressRow* row,
    OccurrenceToken occurrence,
    std::uint64_t playbackFactsRevision,
    std::uint64_t totalLogicalOutputFrames) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || row == nullptr || occurrence.generation == 0 ||
        playbackFactsRevision == 0 ||
        (slot->state.load(std::memory_order_acquire) != SlotState::Claimed &&
         slot->state.load(std::memory_order_acquire) != SlotState::Prepared)) {
        return false;
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(handle >> 32);
    CompletionProgressSnapshot snapshot{};
    if (!CaptureCompletionProgressExact(*row, occurrence, renderGeneration,
                                        &snapshot) ||
        snapshot.playbackFactsRevision != playbackFactsRevision) {
        return false;
    }
    slot->render.authoredVoice.predictedFrames = totalLogicalOutputFrames;
    slot->render.completionProgress = row;
    slot->render.completionOccurrence = occurrence;
    slot->render.completionRenderGeneration = renderGeneration;
    slot->render.playbackFactsRevision = playbackFactsRevision;
    return true;
}

void VoicePool::InitializePlay(Slot& slot, VnVoiceHandle sourceIdentity,
    std::uint64_t sourceStartFrame, std::uint64_t blockIndex) {
    if (slot.firstOutputPhase == FirstOutputPhase::Prepared)
        slot.firstOutputPhase = FirstOutputPhase::AwaitingFirstFold;
    VoiceRenderContext& render = slot.render;
    if (render.completionProgress != nullptr &&
        CatchUpCompletionProgressFirstRender(
            *render.completionProgress,
            render.completionOccurrence,
            render.completionRenderGeneration,
            render.playbackFactsRevision,
            blockIndex) != CompletionProgressPublishStatus::Ok) {
        slot.completionProgressTerminal = true;
    }
    render.dynamicSourceIdentity = sourceIdentity;
#if HARKEN_ENGINE_DEV
    slot.monitorPublicHandle.store(sourceIdentity, std::memory_order_release);
#endif
    // Seed the PCM read cursor before rendering begins. 0 is the original
    // "start at the file" behavior; a nonzero value (a parked voice's
    // virtual offset) starts the read there — a start frame inside the loop
    // region then wraps naturally. Stream voices decode from their ring
    // (their seek happened at activation), so this only touches PCM.
    if (render.streamRing == nullptr) {
        render.srcCursor = sourceStartFrame;
        render.sourceActivationStartFrame = sourceStartFrame;
        render.sourceActivationLoopsRemaining =
            render.loopPassesRemaining;
    }
}

void VoicePool::ApplyPlay(VnVoiceHandle handle, VnVoiceHandle sourceIdentity,
    std::uint64_t sourceStartFrame, std::uint64_t blockIndex) {
    Slot* slot = SlotFor(handle);
    const auto state = slot == nullptr ? SlotState::Free : slot->state.load(std::memory_order_acquire);
    if (state == SlotState::Claimed || state == SlotState::VariableStartClaimed) {
        InitializePlay(*slot, sourceIdentity, sourceStartFrame, blockIndex);
        slot->state.store(state == SlotState::VariableStartClaimed
            ? SlotState::VariableStartWaiting : m_originalSourceCallbackOpen && slot->render.timelineGated
                ? SlotState::TimelineCallbackHeld : SlotState::Rendering, std::memory_order_release);
    }
}

void VoicePool::FillSourceCursor(const Slot& slot, SlotState state,
    SourceCursorMirror::Row& row, std::uint64_t serial, bool captureParking) noexcept {
    if (!IsAudioRenderingState(state)) return;
    const auto& render = slot.render;
    const bool timelineSource = render.timelineArmSlot != UINT32_MAX &&
        render.timelineArmGeneration != 0;
    if (!captureParking && !timelineSource) return;
    row.sourceFrame = render.srcCursor;
    row.renderGeneration = slot.generation.load(std::memory_order_relaxed);
    row.loopPassesRemaining = render.loopPassesRemaining;
    row.active = true;
    row.exactTimingValid = timelineSource && render.streamRing == nullptr &&
        render.pcm.Valid() &&
        render.resampler.Profile() == ResampleProfile::LegacyCompatibility;
    row.awaitingStart = render.timelineGated;
    row.loopInfinite = render.loopInfinite;
    row.hasExitMarker = render.hasExitMarker;
    if (row.exactTimingValid) {
        auto& progress = row.progress;
        progress.sourceReadFrame = render.resampler.SourceFrame();
        progress.sourceStartFrame = render.sourceActivationStartFrame;
        progress.sourcePhase = {render.resampler.phaseHigh, render.resampler.phaseLow};
        progress.currentRatio = render.resampler.CurrentRatio();
        progress.targetRatio = render.resampler.TargetRatio();
        progress.rampStep = render.resampler.RampStep();
        progress.rampRemaining = render.resampler.RampFramesRemaining();
        progress.activationLoopsRemaining = render.sourceActivationLoopsRemaining;
    }
    row.publicationSerial = serial;
}

void VoicePool::FillSourceCursors(SourceCursorMirror::WriteView cursors,
                                bool captureParking) const {
    const auto count = std::min(cursors.count, m_slots.ConstructedCount());
    for (std::uint32_t i = 0; i < count; ++i) {
        const Slot& slot = m_slots[i];
        FillSourceCursor(slot, slot.state.load(std::memory_order_acquire),
            cursors.rows[i], cursors.serial, captureParking);
    }
}

VnResult VoicePool::CanApplySeek(
    VnVoiceHandle handle, std::uint32_t mode, std::int64_t frameValue,
    std::uint64_t* outSourceFrame,
    const StreamSeekHandoffSnapshot* stream) noexcept {
    if (outSourceFrame == nullptr) return VN_INVALID_ARG;
    Slot* slot = SlotFor(handle);
    if (slot == nullptr ||
        !IsAudioRenderingState(slot->state.load(std::memory_order_acquire))) {
        return VN_STALE_HANDLE;
    }
    const VoiceRenderContext& render = slot->render;
    if (render.phase != SourcePhase::Active) {
        return VN_STALE_HANDLE;
    }
    if (render.completionProgress != nullptr) {
        return VN_CAPABILITY_UNAVAILABLE;
    }
    if (render.streamPressureWait) {
        if (stream || mode != VN_ACTION_SEEK_ABSOLUTE || frameValue < 0 ||
            static_cast<std::uint64_t>(frameValue) > render.streamFrameCount ||
            render.streamActivationLoopsRemaining != 1) return VN_CAPABILITY_UNAVAILABLE;
        *outSourceFrame = static_cast<std::uint64_t>(frameValue);
        return VN_OK;
    }
    if (render.streamRing != nullptr) {
        if (stream == nullptr || mode != VN_ACTION_SEEK_ABSOLUTE ||
            frameValue < 0 ||
            static_cast<std::uint64_t>(frameValue) != stream->targetFrame ||
            stream->targetFrame > stream->frameCount ||
            render.streamRingToken != stream->expectedOldRingToken ||
            slot->streamRingToken.load(std::memory_order_acquire) !=
                stream->expectedOldRingToken ||
            render.streamRing->generation.load(std::memory_order_acquire) !=
                static_cast<std::uint32_t>(
                    stream->expectedOldRingToken >> 32u) ||
            stream->replacementRing == nullptr ||
            stream->replacementRing == render.streamRing ||
            stream->replacementRing->generation.load(
                std::memory_order_acquire) !=
                static_cast<std::uint32_t>(
                    stream->replacementRingToken >> 32u) ||
            stream->replacementRing->state.load(std::memory_order_acquire) !=
                StreamSlotState::Active ||
            render.pcm.sampleRate != stream->sourceSampleRate ||
            render.streamFrameCount != stream->frameCount) {
            return VN_CAPABILITY_UNAVAILABLE;
        }
        const StreamTerminalReason terminal =
            stream->replacementRing->TerminalReason();
        if ((terminal == StreamTerminalReason::IntegrityAbort ||
             terminal == StreamTerminalReason::ProducerFailure) ||
            (stream->replacementRing->ReadAvailable() <
                 stream->replacementRing->PrebufferTarget(stream->prebufferTargetFrames) &&
             terminal == StreamTerminalReason::None)) {
            return VN_DEVICE_ERROR;
        }
        *outSourceFrame = stream->targetFrame;
        return VN_OK;
    }
    if (stream != nullptr) return VN_INVALID_ARG;

    std::uint64_t target = 0;
    if (mode == VN_ACTION_SEEK_ABSOLUTE) {
        if (frameValue < 0) return VN_INVALID_ARG;
        target = static_cast<std::uint64_t>(frameValue);
        if (target > render.pcm.frames) return VN_INVALID_ARG;
    } else if (mode == VN_ACTION_SEEK_RELATIVE) {
        const std::uint64_t localSourceFrame =
            render.resampler.SourceFrame();
        const std::uint64_t audibleAdvance =
            localSourceFrame > kResampleHistoryPad
                ? localSourceFrame - kResampleHistoryPad
                : 0;
        std::uint64_t current = 0;
        std::uint32_t audibleLoopsRemaining = 0;
        MapLoopedSourceFrame(
            render.sourceActivationStartFrame,
            render.sourceActivationLoopsRemaining, audibleAdvance,
            render.pcm.frames, render.loopStartFrame, render.loopEndFrame,
            &current, &audibleLoopsRemaining);
        if (frameValue < 0) {
            const std::uint64_t magnitude =
                static_cast<std::uint64_t>(-(frameValue + 1)) + 1u;
            target = magnitude >= current ? 0 : current - magnitude;
        } else {
            const std::uint64_t delta =
                static_cast<std::uint64_t>(frameValue);
            target = delta >= render.pcm.frames -
                                  std::min(current, render.pcm.frames)
                         ? render.pcm.frames
                         : current + delta;
        }
    } else {
        return VN_INVALID_ARG;
    }

    *outSourceFrame = target;
    return VN_OK;
}

void VoicePool::CommitSeek(
    VnVoiceHandle handle, std::uint64_t sourceFrame,
    const StreamSeekHandoffSnapshot* stream) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || !IsAudioRenderingState(slot->state.load(std::memory_order_acquire))) return;
    assert(slot != nullptr);
    assert(IsAudioRenderingState(slot->state.load(std::memory_order_relaxed)));
    VoiceRenderContext& render = slot->render;
    const ResampleQuality quality = render.resampler.quality;
    if (stream != nullptr) {
        SwitchStreamRing(static_cast<std::uint32_t>(handle), *slot, sourceFrame, *stream);
        return;
    }
    assert(render.streamRing == nullptr);

    // Reset discards prefetched wraps. Preserve the passes still owed at the
    // consumed position, using the same source-time mapping as relative Seek.
    const std::uint64_t localSourceFrame = render.resampler.SourceFrame();
    const std::uint64_t audibleAdvance = localSourceFrame > kResampleHistoryPad
        ? localSourceFrame - kResampleHistoryPad : 0;
    std::uint64_t audibleSourceFrame = 0;
    std::uint32_t audibleLoopsRemaining = 0;
    if (!render.streamPressureWait)
        MapLoopedSourceFrame(render.sourceActivationStartFrame,
            render.sourceActivationLoopsRemaining, audibleAdvance,
            render.pcm.frames, render.loopStartFrame, render.loopEndFrame,
            &audibleSourceFrame, &audibleLoopsRemaining);
    else audibleLoopsRemaining = 1;
    if (audibleLoopsRemaining > render.loopPassesRemaining) {
        const auto discardedPasses = audibleLoopsRemaining - render.loopPassesRemaining;
        assert(render.completedLoopPasses >= discardedPasses);
        render.completedLoopPasses -= discardedPasses;
    }
    render.loopPassesRemaining = audibleLoopsRemaining;

    const double currentRatio = render.resampler.CurrentRatio();
    const double targetRatio = render.resampler.TargetRatio();
    const std::uint32_t rampRemaining =
        render.resampler.RampFramesRemaining();
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(handle);
    float* rings[kMaxChannels] = {};
    for (std::uint32_t ch = 0; ch < render.pcm.channelCount; ++ch) {
        rings[ch] = m_ringStorage[ch][slotIndex].data();
    }
    render.resampler.Reset(rings, render.pcm.channelCount,
                           quality, currentRatio, m_tables,
                           render.resampler.Profile(),
                           render.resampler.professional ? render.resampler.professional->tables : nullptr,
                           render.resampler.professional);
    if (rampRemaining != 0 && targetRatio != currentRatio) {
        render.resampler.UpdateRatio(targetRatio, rampRemaining);
    }
    if (render.streamPressureWait) {
        auto& wait = slot->streamWait;
        render.streamActivationStartFrame = render.streamFeedActivationStartFrame = sourceFrame;
        render.streamActivationLoopsRemaining = render.streamFeedActivationLoopsRemaining = 1;
        render.streamGateOpen = true;
        render.starvedThisBlock = false;
        render.starveCooldownRemaining = 0;
        render.srcCursor = sourceFrame;
        if (render.dynamicVoice) render.returnFramesLeft = UINT64_MAX;
        wait.position.store(sourceFrame, std::memory_order_relaxed);
        wait.revision.fetch_add(1, std::memory_order_release);
        return;
    }
    if (sourceFrame >= render.loopEndFrame &&
        (render.loopInfinite || render.loopPassesRemaining > 1)) {
        render.loopInfinite = false;
        render.loopPassesRemaining = 1;
    }
    render.srcCursor = sourceFrame;
    render.sourceActivationStartFrame = sourceFrame;
    render.sourceActivationLoopsRemaining = render.loopPassesRemaining;
}

void VoicePool::SwitchStreamRing(std::uint32_t slotIndex, Slot& slot,
    std::uint64_t sourceFrame, const StreamSeekHandoffSnapshot& stream) noexcept {
    VoiceRenderContext& render = slot.render;
    assert(render.streamRing != nullptr);
    StreamRing* oldRing = render.streamRing;
    const double currentRatio = render.resampler.CurrentRatio();
    const double targetRatio = render.resampler.TargetRatio();
    const std::uint32_t rampRemaining = render.resampler.RampFramesRemaining();
    float* rings[kMaxChannels] = {};
    for (std::uint32_t ch = 0; ch < render.pcm.channelCount; ++ch) {
        rings[ch] = m_ringStorage[ch][slotIndex].data();
    }
    render.resampler.Reset(rings, render.pcm.channelCount,
                           render.resampler.quality, currentRatio, m_tables,
                           render.resampler.Profile(),
                           render.resampler.professional ? render.resampler.professional->tables : nullptr,
                           render.resampler.professional);
    if (rampRemaining != 0 && targetRatio != currentRatio) {
        render.resampler.UpdateRatio(targetRatio, rampRemaining);
    }
    render.streamRing = stream.replacementRing;
    render.streamRingToken = stream.replacementRingToken;
    render.streamActivationStartFrame = sourceFrame;
    render.streamFeedActivationStartFrame = sourceFrame;
    render.streamFrameCount = stream.frameCount;
    render.streamLoopStartFrame = 0;
    render.streamLoopEndFrame = stream.frameCount;
    render.streamActivationLoopsRemaining = 1;
    render.streamFeedActivationLoopsRemaining = 1;
    render.streamGateOpen = true;
    render.starvedThisBlock = false;
    render.starveCooldownRemaining = 0;
    render.sourceTerminalStreamGeneration =
        static_cast<std::uint32_t>(stream.replacementRingToken >> 32u);
    stream.replacementRing->observationRender.store(
        MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed)), std::memory_order_release);
    slot.streamRingToken.store(stream.replacementRingToken,
                               std::memory_order_release);
    oldRing->Retire();
}

bool VoicePool::EnableStreamResync(VnVoiceHandle handle) noexcept {
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || slot->render.streamRing == nullptr) return false;
    const SlotState state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Claimed && state != SlotState::Prepared) return false;
    VoiceRenderContext& render = slot->render;
    render.resyncOnStarve = true;
    render.resyncFadeFrames = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u,
        (static_cast<std::uint64_t>(VoiceRenderContext::kStreamResyncFadeMs) * m_sampleRate + 999u) / 1000u));
    render.resyncFadeInDone = render.resyncFadeFrames;
    slot->resyncSerial.store(0, std::memory_order_relaxed);
    slot->resyncLatched.store(false, std::memory_order_relaxed);
    slot->resyncRequestToken.store(0, std::memory_order_relaxed);
    slot->resyncRequestSerial.store(0, std::memory_order_relaxed);
    slot->resyncEnabled.store(true, std::memory_order_release);
    return true;
}

bool VoicePool::ReadStreamResync(VnVoiceHandle handle,
                                 StreamResyncView* out) const noexcept {
    if (out == nullptr || handle == 0) return false;
    const std::uint32_t index = static_cast<std::uint32_t>(handle);
    if (index >= m_slots.size()) return false;
    const Slot& slot = m_slots[index];
    if (slot.generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(handle >> 32u) ||
        slot.state.load(std::memory_order_acquire) == SlotState::Free ||
        !slot.resyncEnabled.load(std::memory_order_acquire)) {
        return false;
    }
    out->handle = handle;
    out->serial = slot.resyncSerial.load(std::memory_order_acquire);
    // A cleared latch acknowledges the handoff's final audio-side use.
    // Pair with its release before logic may recycle the applied ticket.
    out->latched = slot.resyncLatched.load(std::memory_order_acquire);
    out->mappable = slot.resyncMappable.load(std::memory_order_relaxed);
    out->ratio = std::bit_cast<double>(slot.resyncRatioBits.load(std::memory_order_relaxed));
    out->timelineAnchor = slot.resyncTimelineAnchor.load(std::memory_order_relaxed);
    out->sourceAnchor = slot.resyncSourceAnchor.load(std::memory_order_relaxed);
    out->endFrame = slot.resyncEndFrame.load(std::memory_order_relaxed);
    return true;
}

bool VoicePool::PostStreamResync(VnVoiceHandle handle, std::uint64_t serial,
    std::uint64_t ticket, std::uint64_t token, std::uint64_t frame) noexcept {
    if (handle == 0 || token == 0) return false;
    const std::uint32_t index = static_cast<std::uint32_t>(handle);
    if (index >= m_slots.size()) return false;
    Slot& slot = m_slots[index];
    if (slot.generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(handle >> 32u) ||
        !slot.resyncEnabled.load(std::memory_order_acquire)) {
        return false;
    }
    slot.resyncRequestSerial.store(serial, std::memory_order_relaxed);
    slot.resyncRequestTicket.store(ticket, std::memory_order_relaxed);
    slot.resyncRequestFrame.store(frame, std::memory_order_relaxed);
    slot.resyncRequestToken.store(token, std::memory_order_release);
    return true;
}

void VoicePool::ServiceStreamResync(std::uint32_t slotIndex, Slot& slot,
                                    std::uint32_t blockFrames) noexcept {
    VoiceRenderContext& render = slot.render;
    if (!render.resyncLatched || m_streamSeekHandoffs == nullptr) return;
    const auto terminal = render.streamRing->TerminalReason();
    if (terminal == StreamTerminalReason::ProducerFailure || terminal == StreamTerminalReason::IntegrityAbort) return;
    // The anchor is only valid while its rate stays fixed. A later pitch
    // change cannot be integrated from a single source/timeline anchor.
    render.resyncMappable = render.resyncMappable &&
        render.resampler.CurrentRatio() == render.resyncRatio &&
        render.resampler.TargetRatio() == render.resyncRatio &&
        render.resampler.RampFramesRemaining() == 0;
    const std::uint64_t serial = slot.resyncSerial.load(std::memory_order_relaxed);
    const std::uint64_t token = slot.resyncRequestToken.load(std::memory_order_acquire);
    if (token != 0 && token != render.resyncPendingToken &&
        slot.resyncRequestSerial.load(std::memory_order_relaxed) == serial) {
        render.resyncPendingToken = token;
        render.resyncPendingTicket = slot.resyncRequestTicket.load(std::memory_order_relaxed);
        render.resyncPendingFrame = slot.resyncRequestFrame.load(std::memory_order_relaxed);
    }
    if (render.resyncPendingToken == 0 || render.resyncPendingToken != token) return;
    const std::uint64_t blockStart = render.timelineEvents.quantumIndex * blockFrames;
    const std::uint64_t frame = render.resyncPendingFrame;
    if (frame >= blockStart && frame - blockStart >= blockFrames) return;
    const VnVoiceHandle handle =
        MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed));
    StreamSeekHandoffSnapshot stream{};
    bool ready = render.resyncMappable && frame >= blockStart && render.phase == SourcePhase::Active &&
        m_streamSeekHandoffs->CanApply(token, render.resyncPendingTicket, handle, &stream) &&
        stream.replacementRing != render.streamRing &&
        render.streamRingToken == stream.expectedOldRingToken &&
        render.pcm.sampleRate == stream.sourceSampleRate &&
        render.streamFrameCount == stream.frameCount;
    if (ready) {
        const StreamTerminalReason terminal = stream.replacementRing->TerminalReason();
        ready = terminal == StreamTerminalReason::NaturalEnd ||
            (terminal == StreamTerminalReason::None &&
             stream.replacementRing->ReadAvailable() >= stream.replacementRing->PrebufferTarget(stream.prebufferTargetFrames));
    }
    if (ready) {
        stream.replacementRing->appliedReplacementSerial.store(serial, std::memory_order_relaxed);
        stream.replacementRing->appliedFrame.store(frame, std::memory_order_relaxed);
        stream.replacementRing->appliedAudioBlock.store(render.timelineEvents.quantumIndex + 1,
            std::memory_order_release);
        SwitchStreamRing(slotIndex, slot, stream.targetFrame, stream);
        const bool applied = m_streamSeekHandoffs->MarkApplied(token, render.resyncPendingTicket);
        assert(applied);
        (void)applied;
        render.resyncSwitchFrame = frame;
        render.resyncPendingToken = 0;
        // Clear the consumed token before acknowledging: logic may then write
        // the next request's metadata while its new token is still unpublished.
        slot.resyncRequestToken.store(0, std::memory_order_relaxed);
        slot.resyncLatched.store(false, std::memory_order_release);
        return;
    }
    // Missed: the ring is released and the logic side is asked again.
    (void)m_streamSeekHandoffs->CancelFromAudio(token, render.resyncPendingTicket);
    render.resyncPendingToken = 0;
    slot.resyncRequestToken.store(0, std::memory_order_relaxed);
    slot.resyncMappable.store(render.resyncMappable, std::memory_order_relaxed);
    slot.resyncSerial.store(serial + 1u, std::memory_order_release);
}

void VoicePool::PublishStreamResync(Slot& slot) noexcept {
    VoiceRenderContext& render = slot.render;
    if (!render.resyncLatchedThisBlock) return;
    render.resyncLatchedThisBlock = false;
    slot.resyncMappable.store(render.resyncMappable, std::memory_order_relaxed);
    slot.resyncRatioBits.store(std::bit_cast<std::uint64_t>(render.resyncRatio),
                               std::memory_order_relaxed);
    slot.resyncTimelineAnchor.store(render.resyncTimelineAnchor, std::memory_order_relaxed);
    slot.resyncSourceAnchor.store(render.resyncSourceAnchor, std::memory_order_relaxed);
    slot.resyncEndFrame.store(render.resyncEndFrame, std::memory_order_relaxed);
    slot.resyncLatched.store(true, std::memory_order_relaxed);
    slot.resyncSerial.store(slot.resyncSerial.load(std::memory_order_relaxed) + 1u,
                            std::memory_order_release);
}

void VoicePool::ApplyStop(VnVoiceHandle handle, std::uint32_t fadeMs,
                          std::uint32_t fadeFrames,
                          NotificationQueue& notifications,
                          std::uint64_t blockIndex, std::uint32_t mode,
                          VnVoiceHandle publicHandle,
                          std::uint64_t parkRequestSequence) {
    Slot* slot = SlotFor(handle);
    if (mode == kStopModeStreamPark) {
        const std::uint32_t slotIndex =
            static_cast<std::uint32_t>(handle);
        if (slotIndex >= m_streamParkMailboxes.size()) {
            return;
        }
        const StreamParkMailbox& mailbox =
            m_streamParkMailboxes[slotIndex];
        const StreamParkMailboxState mailboxState =
            mailbox.state.load(std::memory_order_acquire);
        if ((mailboxState != StreamParkMailboxState::Reserved &&
             mailboxState != StreamParkMailboxState::Cancelled) ||
            mailbox.outcome.renderHandle != handle ||
            mailbox.outcome.publicHandle != publicHandle ||
            mailbox.outcome.requestSequence != parkRequestSequence) {
            return;
        }
        if (slot == nullptr || slot->render.streamRing == nullptr) {
            FinishStreamPark(slotIndex, nullptr,
                             StreamParkDisposition::StaleRender);
            return;
        }
        VoiceRenderContext& render = slot->render;
        render.streamParkPublicHandle = publicHandle;
        render.streamParkRequestSequence = parkRequestSequence;
        StreamTerminalReason terminal = StreamTerminalReason::None;
        if (!render.streamRing->TryClaimPark(&terminal)) {
            const StreamParkDisposition disposition =
                ParkDispositionForTerminalReason(terminal);
            FinishStreamPark(slotIndex, slot, disposition);
            return;
        }
        if (!render.streamGateOpen) {
            StreamParkMailbox& mutableMailbox =
                m_streamParkMailboxes[slotIndex];
            if (mutableMailbox.outcome.token.IsValid()) {
                ReleaseStreamParkToken(
                    mutableMailbox.outcome.token,
                    StreamParkTokenState::TransactionOwned);
                mutableMailbox.outcome.token = {};
            }
            FinishStreamPark(slotIndex, slot,
                             StreamParkDisposition::ResumeReady);
            return;
        }
        render.streamParkActive = true;
        render.fading = true;
        render.fadeTotalFrames =
            fadeFrames == 0 ? m_blockFrames : fadeFrames;
        render.fadeDoneFrames = 0;
        return;
    }
    if (slot == nullptr) {
        return; // the voice ended between enqueue and apply: benign no-op
    }
    // An unstarted source has no tail to fade. Cancel its pending handoff
    // before render planning can start a fade on the incumbent.
    // An elapsed source that is already silent has no ramp to render.
    // Do not pin its return capacity for an arbitrarily long StopAll fade.
    if (slot->nativeVariableStart.cut.Valid() || FirstOutputProtected(*slot) ||
        (slot->render.virtualized && slot->render.elapsedVirtual) ||
        (slot->render.firstBlock && (slot->render.waitingForRender ||
            slot->elapsed.load(std::memory_order_acquire) != Elapsed::Live))) fadeMs = fadeFrames = 0;
    ClearFirstOutput(*slot);
    // Resolve the fade length in frames. A caller may specify it directly in
    // frames (the steal declick, bounded to one block regardless of block
    // size) or in milliseconds (the public Vn_Stop contract); frames win when
    // set. Milliseconds round up so a short positive fade is never zero-length.
    std::uint64_t frames = fadeFrames;
    if (fadeFrames == 0 && fadeMs != 0) {
        frames =
            (static_cast<std::uint64_t>(fadeMs) * m_sampleRate + 999) / 1000;
    }
    if (frames == 0) {
        // An API stop cannot replace a previously adopted timeline cause.
#if HARKEN_ENGINE_DEV
        slot->render.monitorControlAdopted = true;
#endif
        slot->render.stagedSourceTerminal = SourceTerminalKind::Stop;
        slot->render.stagedSourceTerminalOffset = 0;
        slot->render.stagedPlaybackEnd = SourceTerminalKind::Stop;
        slot->render.stagedPlaybackEndOffset = 0;
        PublishSourceTerminal(*slot, blockIndex);
        PublishPlaybackEnd(*slot, blockIndex);
        // An immediate cut has no ramp, so it reports as a plain ended
        // voice; stopped-by-fade is reserved for a ramp reaching zero.
#if HARKEN_ENGINE_DEV
        NoteMonitorVoiceRetired(slot->render.dynamicSourceIdentity);
#endif
        m_dynamicRoutes.InvalidateVoiceTap(
            slot->render.dynamicSourceIdentity);
        if (m_timelineArms != nullptr &&
            slot->render.timelineArmSlot != UINT32_MAX) {
            const TimelineArmTable::Row* row =
                m_timelineArms->RowAt(slot->render.timelineArmSlot);
            const std::uint64_t identity =
                row == nullptr
                    ? 0
                    : row->identity.load(std::memory_order_acquire);
            if (static_cast<std::uint32_t>(identity) ==
                    slot->render.timelineArmSlot &&
                static_cast<std::uint32_t>(identity >> 32) ==
                    slot->render.timelineArmGeneration) {
                const TimelineArmToken token{
                    slot->render.timelineArmSlot,
                    slot->render.timelineArmGeneration,
                    static_cast<std::uint32_t>(handle),
                    static_cast<std::uint32_t>(handle >> 32)};
                (void)m_timelineArms->Tombstone(token, blockIndex);
            }
        }
        ReleaseSlot(*slot, ReleaseThread::Audio);
        notifications.Push(
            MakeVoiceNotification(VN_NOTIFY_VOICE_ENDED, handle, blockIndex));
        return;
    }
    if (!slot->render.fading) {
        // An API stop cannot replace a previously adopted timeline cause.
#if HARKEN_ENGINE_DEV
        slot->render.monitorControlAdopted = true;
#endif
        slot->render.fading = true;
        slot->render.fadeTotalFrames = frames;
        slot->render.fadeDoneFrames = 0;
    }
    // A second stop while fading keeps the first ramp: deterministic and
    // never lengthens an already-armed fade.
}

bool VoicePool::ReserveStreamPark(VnVoiceHandle renderHandle,
                                  VnVoiceHandle publicHandle,
                                  std::uint64_t requestSequence,
                                  ResampleProfile profile) {
    const std::uint32_t slotIndex =
        static_cast<std::uint32_t>(renderHandle);
    if (slotIndex >= m_streamParkMailboxes.size() ||
        SlotFor(renderHandle) == nullptr) {
        return false;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[slotIndex];
    if (mailbox.state.load(std::memory_order_acquire) !=
        StreamParkMailboxState::Empty) {
        return false;
    }
    mailbox.outcome = StreamParkOutcome{};
    mailbox.outcome.renderHandle = renderHandle;
    mailbox.outcome.publicHandle = publicHandle;
    mailbox.outcome.requestSequence = requestSequence;
    if (profile != ResampleProfile::LegacyCompatibility &&
        profile != ResampleProfile::Professional44148) {
        mailbox.outcome = StreamParkOutcome{};
        return false;
    }
    mailbox.outcome.token = ReserveStreamParkToken();
    if (!mailbox.outcome.token.IsValid()) {
        mailbox.outcome = StreamParkOutcome{};
        return false;
    }
    ++m_pendingStreamParkMailboxes;
    mailbox.state.store(StreamParkMailboxState::Reserved,
                        std::memory_order_release);
    return true;
}

void VoicePool::AbortStreamParkReservation(
    VnVoiceHandle renderHandle, VnVoiceHandle publicHandle,
    std::uint64_t requestSequence) {
    const std::uint32_t slotIndex =
        static_cast<std::uint32_t>(renderHandle);
    if (slotIndex >= m_streamParkMailboxes.size()) {
        return;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[slotIndex];
    if (mailbox.state.load(std::memory_order_acquire) ==
            StreamParkMailboxState::Reserved &&
        mailbox.outcome.renderHandle == renderHandle &&
        mailbox.outcome.publicHandle == publicHandle &&
        mailbox.outcome.requestSequence == requestSequence) {
        if (mailbox.outcome.token.IsValid()) {
            ReleaseStreamParkToken(
                mailbox.outcome.token,
                StreamParkTokenState::TransactionOwned);
        }
        mailbox.state.store(StreamParkMailboxState::Empty,
                            std::memory_order_release);
        --m_pendingStreamParkMailboxes;
    }
}

StreamParkCancelResult VoicePool::CancelStreamPark(
    VnVoiceHandle renderHandle, VnVoiceHandle publicHandle,
    std::uint64_t requestSequence) {
    const std::uint32_t slotIndex =
        static_cast<std::uint32_t>(renderHandle);
    if (slotIndex >= m_streamParkMailboxes.size()) {
        return StreamParkCancelResult::Missing;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[slotIndex];
    StreamParkMailboxState state =
        mailbox.state.load(std::memory_order_acquire);
    if (state == StreamParkMailboxState::Empty ||
        mailbox.outcome.renderHandle != renderHandle ||
        mailbox.outcome.publicHandle != publicHandle ||
        mailbox.outcome.requestSequence != requestSequence) {
        return StreamParkCancelResult::Missing;
    }
    if (state == StreamParkMailboxState::Published) {
        return StreamParkCancelResult::Published;
    }
    if (state == StreamParkMailboxState::Cancelled) {
        return StreamParkCancelResult::Cancelled;
    }
    if (mailbox.state.compare_exchange_strong(
            state, StreamParkMailboxState::Cancelled,
            std::memory_order_acq_rel, std::memory_order_acquire)) {
        return StreamParkCancelResult::Cancelled;
    }
    return state == StreamParkMailboxState::Published
               ? StreamParkCancelResult::Published
               : state == StreamParkMailboxState::Cancelled
                     ? StreamParkCancelResult::Cancelled
                     : StreamParkCancelResult::Missing;
}

bool VoicePool::ConsumeStreamParkOutcome(std::uint32_t renderSlot,
                                         StreamParkOutcome* out,
                                         bool* outCancelled) {
    if (renderSlot >= m_streamParkMailboxes.size() || out == nullptr ||
        outCancelled == nullptr) {
        return false;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[renderSlot];
    if (mailbox.state.load(std::memory_order_acquire) !=
        StreamParkMailboxState::Published) {
        return false;
    }
    *out = mailbox.outcome;
    *outCancelled = mailbox.outcome.cancelled;
    mailbox.state.store(StreamParkMailboxState::Empty,
                        std::memory_order_release);
    --m_pendingStreamParkMailboxes;
    if (out->token.IsValid()) {
        StreamParkTokenSlot* token = ResolveStreamParkToken(
            out->token, StreamParkTokenState::Published);
        if (!*outCancelled &&
            out->disposition == StreamParkDisposition::ResumeReady &&
            token != nullptr) {
            token->state.store(StreamParkTokenState::ParkOwned,
                               std::memory_order_release);
        } else {
            ReleaseStreamParkToken(
                out->token, StreamParkTokenState::Published);
            out->token = {};
        }
    }
    return true;
}

bool VoicePool::ConsumeStreamParkOutcomeExact(
    VnVoiceHandle renderHandle, VnVoiceHandle publicHandle,
    std::uint64_t requestSequence, StreamParkOutcome* out,
    bool* outCancelled) {
    const std::uint32_t slotIndex =
        static_cast<std::uint32_t>(renderHandle);
    if (slotIndex >= m_streamParkMailboxes.size() || out == nullptr ||
        outCancelled == nullptr) {
        return false;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[slotIndex];
    if (mailbox.state.load(std::memory_order_acquire) !=
            StreamParkMailboxState::Published ||
        mailbox.outcome.renderHandle != renderHandle ||
        mailbox.outcome.publicHandle != publicHandle ||
        mailbox.outcome.requestSequence != requestSequence) {
        return false;
    }
    *out = mailbox.outcome;
    *outCancelled = mailbox.outcome.cancelled;
    mailbox.state.store(StreamParkMailboxState::Empty,
                        std::memory_order_release);
    --m_pendingStreamParkMailboxes;
    if (out->token.IsValid()) {
        StreamParkTokenSlot* token = ResolveStreamParkToken(
            out->token, StreamParkTokenState::Published);
        if (!*outCancelled &&
            out->disposition == StreamParkDisposition::ResumeReady &&
            token != nullptr) {
            token->state.store(StreamParkTokenState::ParkOwned,
                               std::memory_order_release);
        } else {
            ReleaseStreamParkToken(
                out->token, StreamParkTokenState::Published);
            out->token = {};
        }
    }
    return true;
}

void VoicePool::DiscardAllStreamParkMailboxes() {
    for (StreamParkMailbox& mailbox : m_streamParkMailboxes) {
        const StreamParkMailboxState state =
            mailbox.state.load(std::memory_order_acquire);
        if (mailbox.outcome.token.IsValid()) {
            if (state == StreamParkMailboxState::Published) {
                ReleaseStreamParkToken(
                    mailbox.outcome.token,
                    StreamParkTokenState::Published);
            } else if (state == StreamParkMailboxState::Reserved ||
                       state == StreamParkMailboxState::Cancelled) {
                ReleaseStreamParkToken(
                    mailbox.outcome.token,
                    StreamParkTokenState::TransactionOwned);
            }
        }
        mailbox.state.store(StreamParkMailboxState::Empty,
                            std::memory_order_release);
    }
    m_pendingStreamParkMailboxes = 0;
    for (StreamParkTokenSlot& token : m_streamParkTokens) {
        token.state.store(StreamParkTokenState::Free,
                          std::memory_order_release);
    }
}

StreamParkTokenRef VoicePool::ReserveStreamParkToken() {
    if (memguard::IsAudioTagged()) return {};
    for (std::uint32_t index = 0;
         index < m_streamParkTokens.Capacity(); ++index) {
        if (!m_streamParkTokens.ConstructThrough(index + 1u)) return {};
        StreamParkTokenSlot& slot = m_streamParkTokens[index];
        StreamParkTokenState expected = StreamParkTokenState::Free;
        if (!slot.state.compare_exchange_strong(
                expected, StreamParkTokenState::TransactionOwned,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            continue;
        }
        ++slot.generation;
        if (slot.generation == 0)
            slot.generation = 1;
        slot.payload = StreamParkToken{};
        return {index, slot.generation};
    }
    return {};
}

VoicePool::StreamParkTokenSlot* VoicePool::ResolveStreamParkToken(
    StreamParkTokenRef ref, StreamParkTokenState expected) {
    if (!ref.IsValid() || ref.index >= m_streamParkTokens.size())
        return nullptr;
    StreamParkTokenSlot& slot = m_streamParkTokens[ref.index];
    if (slot.generation != ref.generation ||
        slot.state.load(std::memory_order_acquire) != expected) {
        return nullptr;
    }
    return &slot;
}

void VoicePool::ReleaseStreamParkToken(
    StreamParkTokenRef ref, StreamParkTokenState expected) {
    StreamParkTokenSlot* slot =
        ResolveStreamParkToken(ref, expected);
    if (slot == nullptr)
        return;
    slot->state.store(StreamParkTokenState::Free,
                      std::memory_order_release);
}

const StreamParkToken* VoicePool::ResolveParkOwnedToken(
    StreamParkTokenRef ref) const {
    if (!ref.IsValid() || ref.index >= m_streamParkTokens.size())
        return nullptr;
    const StreamParkTokenSlot& slot = m_streamParkTokens[ref.index];
    if (slot.generation != ref.generation ||
        slot.state.load(std::memory_order_acquire) !=
            StreamParkTokenState::ParkOwned) {
        return nullptr;
    }
    return &slot.payload;
}

void VoicePool::ReleaseParkOwnedToken(StreamParkTokenRef ref) {
    ReleaseStreamParkToken(ref, StreamParkTokenState::ParkOwned);
}

void VoicePool::BeginMusicAudio(std::uint64_t first, std::uint32_t frames) noexcept {
    struct Batch {
        VoicePool& voices;
        std::uint64_t first;
        std::uint32_t frames;
    } batch{*this, first, frames};
    using Fault = music::MusicAudioFault;
    m_music.BeginQuantum(first, frames, [](void* context, VnVoiceHandle handle, std::uint64_t at) noexcept {
        auto& [voices, begin, count] = *static_cast<Batch*>(context);
        const auto* slot = voices.SlotFor(handle);
        if (!slot || !IsAudioRenderingState(slot->state.load(std::memory_order_acquire))) return Fault::Unavailable;
        const auto& ctx = slot->render;
        const auto& events = ctx.timelineEvents;
        const auto stop = SelectAuthoredRootStop(events, count, ctx.authoredRootStopFrame);
        if (ctx.phase == SourcePhase::Done || ctx.mediaDecodeFailed || stop.frame <= at ||
            (ctx.timelineStopPending && ctx.timelineStopFrame <= at)) return Fault::Unavailable;
        if (ctx.streamRing && !ctx.streamGateOpen &&
            !voices.TimelineStreamStartReady(static_cast<std::uint32_t>(handle),
                                             static_cast<std::uint32_t>(handle >> 32u))) return Fault::Unavailable;
        if (!ctx.timelineGated)
            return !ctx.firstBlock || begin + ctx.startOffsetFrames <= at ? Fault::None : Fault::Deadline;
        for (std::uint32_t index = 0; index < events.eventCount; ++index) {
            const auto& event = events.events[index];
            if (event.Kind() == TimelineEventKind::Start && begin + event.offset <= at &&
                TimelineEventPrecedesRootStop(events, index, count, stop, ctx.authoredRootStopApplied)) return Fault::None;
        }
        return Fault::Deadline;
    }, &batch);
}

void VoicePool::BeginAudioBlock(std::uint64_t blockIndex) {
    assert(!m_originalSourceCallbackOpen);
    m_limits.BeginBlock();
    m_originalSourceCallbackOpen = true;
    ResetStreamParkCaptureBudget();
    for (Slot& slot : m_slots) {
        const auto state = slot.state.load(std::memory_order_acquire);
        if (state != SlotState::Rendering) continue;
        // Competing logic ReleaseHeld wins or this actual callback holds the
        // native slot. A stale sampled Rendering state grants no metadata use.
        AcquireOriginalCallbackStorage(slot);
        if (ConsumeOriginalSourceBodyRetirement(slot, blockIndex)) continue;
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire))) continue;
        ApplyDeferredFirstOutput(slot);
        slot.stagedCompletionProgress = nullptr;
        slot.stagedCompletionUpdate = {};
        slot.completionProgressStaged = false;
        slot.completionProgressTerminal = false;
    }
}

void VoicePool::EndAudioBlock() noexcept {
    const auto constructed = m_slots.ConstructedCount();
    for (std::size_t index = 0; index < constructed; ++index) {
        auto& lease = m_originalCallbackStorage[index];
        if (!lease.storageHeld) continue;
        auto& slot = m_slots[index];
        // A timed-out worker still owns native render payload. Only Stop's
        // actual join permits its reader and Source actor to Return.
        if (!m_originalBodyShutdown &&
            slot.state.load(std::memory_order_acquire) == SlotState::Quarantined) continue;
        ReturnOriginalCallbackStorage(slot, lease);
    }
    ReturnTimelineCallbackStorage();
    m_originalSourceCallbackOpen = false;
}

bool VoicePool::StageCompletionProgress(
    Slot& slot, std::uint64_t blockIndex,
    std::uint32_t sourceOutputFrames) noexcept {
    VoiceRenderContext& render = slot.render;
    if (render.completionProgress == nullptr) {
        return true;
    }
    if (blockIndex == UINT64_MAX) {
        slot.completionProgressTerminal = true;
        return false;
    }
    CompletionProgressBlockUpdate update{};
    update.occurrence = render.completionOccurrence;
    update.renderGeneration = render.completionRenderGeneration;
    update.sourceOutputFramesThisBlock = sourceOutputFrames;
    update.resamplerSourceFrame = render.resampler.SourceFrame();
    update.resamplerSourceFraction = render.resampler.SourceFraction();
    update.resamplerPhaseHigh = render.resampler.phaseHigh;
    update.resamplerPhaseLow = render.resampler.phaseLow;
    update.currentRatio = render.resampler.CurrentRatio();
    update.targetRatio = render.resampler.TargetRatio();
    update.rampStep = render.resampler.RampStep();
    update.rampRemaining = render.resampler.RampFramesRemaining();
    update.sourceFeedCursor = render.srcCursor;
    update.loopStartFrame = render.loopStartFrame;
    update.loopEndFrame = render.loopEndFrame;
    update.completedLoopPasses = render.completedLoopPasses;
    update.loopsRemaining = render.loopPassesRemaining;
    update.logicalSourceExhausted = render.resampler.Exhausted();
    update.loopInfinite = render.loopInfinite ? 1 : 0;
    update.hasExitMarker = render.hasExitMarker ? 1 : 0;
    update.playbackFactsRevision = render.playbackFactsRevision;
    update.completedThroughBlockSequence = blockIndex + 1u;
    ResamplerAdvanceState advance{};
    advance.sourcePhase = {update.resamplerPhaseHigh, update.resamplerPhaseLow};
    advance.currentRatio = update.currentRatio;
    advance.targetRatio = update.targetRatio;
    advance.rampStep = update.rampStep;
    advance.rampRemaining = update.rampRemaining;
    advance.loopStartFrame = render.loopStartFrame;
    advance.loopEndFrame = render.loopEndFrame;
    advance.pcmFrameCount = render.pcm.frames;
    advance.sourceStartFrame = render.loopStartFrame;
    SetResamplerConsumedPosition(&advance, render.sourceActivationStartFrame,
        render.sourceActivationLoopsRemaining, update.resamplerSourceFrame > kResampleHistoryPad
            ? update.resamplerSourceFrame - kResampleHistoryPad : 0);
    advance.loopInfinite = render.loopInfinite;
    advance.hasExitMarker = render.hasExitMarker;
    advance.exitMarkerSourceFrame = render.exitMarkerSourceFrame;
    CompletionProgressSnapshot current{};
    if (CaptureCompletionProgress(*render.completionProgress, &current) &&
        current.occurrence.slot == render.completionOccurrence.slot &&
        current.occurrence.generation ==
            render.completionOccurrence.generation &&
        current.renderGeneration == render.completionRenderGeneration) {
        advance.logicalOutputFramesProduced =
            current.logicalOutputFramesProduced + sourceOutputFrames;
    }
    (void)ComputeNextResamplerBoundaries(
        advance, &update.nextLoopEndOutputFrame,
        &update.nextExitMarkerOutputFrame);
    slot.stagedCompletionProgress = render.completionProgress;
    slot.stagedCompletionUpdate = update;
    slot.completionProgressStaged = true;
    return true;
}

void VoicePool::StageCompletionProgressForSilentBlock(
    std::uint64_t blockIndex) noexcept {
    for (Slot& slot : m_slots) {
        if (IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
            (void)StageCompletionProgress(slot, blockIndex, 0);
        }
    }
}

bool VoicePool::PublishCompletionProgress(
    std::uint64_t blockIndex, SourceCursorMirror::WriteView cursors,
    bool captureParking) noexcept {
    bool success = blockIndex != UINT64_MAX;
    std::uint32_t index = 0;
    for (Slot& slot : m_slots) {
        const auto state = slot.state.load(std::memory_order_acquire);
        if (index < cursors.count)
            FillSourceCursor(slot, state, cursors.rows[index], cursors.serial, captureParking);
        ++index;
        if (state == SlotState::Prepared || state == SlotState::PreparedCommitHeld) continue;
        if (slot.completionProgressTerminal) {
            success = false;
        }
        if (!slot.completionProgressStaged) {
            continue;
        }
        if (blockIndex == UINT64_MAX ||
            slot.stagedCompletionUpdate.completedThroughBlockSequence !=
                blockIndex + 1u ||
            PublishCompletionProgressBlock(
                *slot.stagedCompletionProgress,
                slot.stagedCompletionUpdate) !=
                CompletionProgressPublishStatus::Ok) {
            success = false;
        }
        slot.completionProgressStaged = false;
    }
    return success;
}

void VoicePool::ResetStreamParkCaptureBudget() {
    m_streamParkCaptureBytesThisBlock = 0;
}

void VoicePool::ApplySetVolume(VnVoiceHandle handle, float volumeDb,
                               std::uint32_t rampMs, bool outputOnly) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return; // stale in flight: benign no-op
    }
    VoiceRenderContext& render = slot->render;
    float linear = 0.0f;
    if (!TryVolumeGainFromDb(volumeDb, &linear)) {
        ++m_invalidVolumeApplies;
        return;
    }
    const auto rampFrames = GainTransitionFrames(rampMs, m_sampleRate, !render.firstBlock);
    if (outputOnly) {
        render.outputGain.Set(linear, rampFrames);
        return;
    }
    // Use actual produced samples, preserving pre-render initialization.
    // Do not round N up to a whole block. A re-set restarts from current.
    render.gain.Set(linear, rampFrames);
}

bool VoicePool::ApplyVariableWeightSegment(
    VnVoiceHandle handle,
    const WeightSegmentV1& segment) noexcept {
    Slot* slot = SlotForCommandMetadata(handle);
    float validated = 0.0f;
    if (slot == nullptr ||
        !ResolveWeightSegment(segment, segment.startFrame, &validated)) {
        return false;
    }
    VoiceRenderContext& render = slot->render;
    if (render.variableWeightControlCount != 0 || (render.variableWeightActive &&
        segment.segmentGeneration <=
            render.variableWeightSegment.segmentGeneration)) {
        return false;
    }
    render.variableWeightSegment = segment;
    render.variableWeightActive = true;
    return true;
}

bool VoicePool::ApplyOwnedVariableWeightSegment(VnVoiceHandle handle,
    VariableWeightControlIdentity owner, const WeightSegmentV1& segment) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr) return false;
    if (!FirstOutputProtected(*slot)) return slot->render.ApplyVariableWeightControl(owner, segment);
    float checked = 0.0f;
    if (!owner.Valid() || !ResolveWeightSegment(segment, segment.startFrame, &checked)) return false;
    for (std::uint32_t index = 0; index < slot->render.variableWeightControlCount; ++index) {
        const auto& binding = slot->render.variableWeightControls[index];
        if (binding.owner == owner && (!binding.active ||
            segment.segmentGeneration <= binding.segment.segmentGeneration)) return false;
    }
    auto* endpoint = FindFirstOutputWeightEndpoint(*slot, owner, true);
    if (endpoint == nullptr || (endpoint->valid && (endpoint->weightRemoved ||
        segment.segmentGeneration <= endpoint->weightSegment.segmentGeneration))) return false;
    *endpoint = {};
    endpoint->valid = true;
    endpoint->weightOwner = owner;
    endpoint->weightSegment = segment;
    return true;
}

bool VoicePool::PrepareVariableWeightControls(VnVoiceHandle handle,
    const VariableWeightControlBinding* bindings, std::uint32_t count) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || slot->state.load(std::memory_order_acquire) != SlotState::Prepared ||
        (bindings == nullptr && count != 0) || count > kSelectionPathNodeCapacity ||
        slot->render.variableWeightControlCount != 0 || slot->render.variableWeightActive) return false;
    for (std::uint32_t index = 0; index < count; ++index) {
        float checked = 0.0f;
        if (!bindings[index].owner.Valid() || !ResolveWeightSegment(bindings[index].segment,
                bindings[index].segment.startFrame, &checked)) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (bindings[prior].owner == bindings[index].owner) return false;
    }
    if (count != 0 && slot->render.variableWeightControls.empty()) {
        const auto slotIndex = static_cast<std::uint32_t>(handle);
        if (!PrepareVariableWeightBacking(slotIndex)) return false;
        slot->render.variableWeightControls = m_variableWeightStorage[slotIndex];
    }
    for (std::uint32_t index = 0; index < count; ++index)
        slot->render.variableWeightControls[index] = {bindings[index].owner, bindings[index].segment, true,
            slot->render.pendingImmediateWeightRebase ? bindings[index].segment.segmentGeneration : 0u,
            1.0 / static_cast<double>(bindings[index].segment.endFrame - bindings[index].segment.startFrame - 1u)};
    slot->render.variableWeightControlCount = count;
    if (slot->render.pendingImmediateWeightRebase)
        slot->render.pendingImmediateWeightCount = count;
    return true;
}

bool VoicePool::RemoveOwnedVariableWeightSegment(VnVoiceHandle handle,
    VariableWeightControlIdentity owner, std::uint32_t expectedGeneration) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || !owner.Valid()) return false;
    auto& render = slot->render;
    if (FirstOutputProtected(*slot)) {
        auto* endpoint = FindFirstOutputWeightEndpoint(*slot, owner, false);
        if (endpoint != nullptr && endpoint->valid) {
            if (endpoint->weightRemoved || endpoint->weightSegment.segmentGeneration != expectedGeneration) return false;
            endpoint->weightRemoved = true;
            return true;
        }
        for (std::uint32_t index = 0; index < render.variableWeightControlCount; ++index) {
            const auto& binding = render.variableWeightControls[index];
            if (binding.owner != owner) continue;
            if (!binding.active || binding.segment.segmentGeneration != expectedGeneration) return false;
            assert(endpoint != nullptr);
            *endpoint = {};
            endpoint->valid = true;
            endpoint->weightOwner = owner;
            endpoint->weightSegment = binding.segment;
            endpoint->weightRemoved = true;
            return true;
        }
        return false;
    }
    for (std::uint32_t index = 0; index < render.variableWeightControlCount; ++index) {
        auto& binding = render.variableWeightControls[index];
        if (binding.owner != owner) continue;
        if (!binding.active || binding.segment.segmentGeneration != expectedGeneration) return false;
        // Retain the generation tombstone so a delayed update cannot restore it.
        binding.active = false;
        return true;
    }
    return false;
}

void VoicePool::ApplySetPitch(VnVoiceHandle handle, double ratio,
                              std::uint32_t rampMs) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    if (rampMs == 0) {
        render.resampler.UpdateRatio(ratio * render.rateScale, 0);
        return;
    }
    const std::uint64_t rampFrames =
        (static_cast<std::uint64_t>(rampMs) * m_sampleRate + 999) / 1000;
    const std::uint32_t frames =
        rampFrames > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(rampFrames);
    render.resampler.UpdateRatio(ratio * render.rateScale, frames);
}

void VoicePool::ApplySetFilter(VnVoiceHandle handle,
                               std::uint32_t filterKind, bool enable,
                               float frequencyHz, float q,
                               const BiquadCoeffs& coeffs,
                               std::uint32_t tailFrames,
                               std::uint32_t transitionFrames) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    const bool lowpass = (filterKind == kFilterKindLowpass);
    if (!lowpass && filterKind != kFilterKindHighpass) {
        return; // unknown section: cannot be produced by this API vintage
    }
    bool& enabled = lowpass ? render.lpfEnabled : render.hpfEnabled;
    BiquadCoeffs& storedCoeffs =
        lowpass ? render.lpfCoeffs : render.hpfCoeffs;
    std::uint32_t& storedTailFrames =
        lowpass ? render.lpfTailFrames : render.hpfTailFrames;
    BiquadTransitionState<kMaxChannels>& transition =
        lowpass ? render.lpfTransition : render.hpfTransition;
    BiquadParameterGlide& glide =
        lowpass ? render.lpfGlide : render.hpfGlide;
    if (render.firstBlock) {
        // Only the very first install may snap: before the voice has rendered a
        // block there is no live section to zipper. A later zero-ramp retune is
        // a smoothed crossfade below, not an instantaneous coefficient swap.
        const bool wasEnabled = enabled;
        enabled = enable;
        if (enable) {
            storedCoeffs = coeffs;
            storedTailFrames = tailFrames;
            glide.Snap(frequencyHz, q, 0.0f);
        } else {
            storedTailFrames = 0;
            glide.active = false;
        }
        transition.Reset();
        BiquadState* states = lowpass ? render.lpfState : render.hpfState;
        if (!wasEnabled && enable) {
            for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
                states[ch].Reset();
            }
        }
        return;
    }
    const PostEffectTailContribution contribution =
        lowpass ? PostEffectTailContribution::Lowpass
                : PostEffectTailContribution::Highpass;
    QueueVoiceTailSuffixRearm(
        render, TailContributionPositionAfterEffects(render.fxSlotCount,
                                                      contribution));
    // A zero-length ramp on a live section falls back to the smoothing contract
    // (5-20 ms), never a hard swap; an explicit ramp keeps its own length.
    const std::uint32_t effectiveFrames =
        transitionFrames == 0 ? BiquadSmoothingFrames(m_sampleRate)
                              : transitionFrames;
    if (transitionFrames != 0 && !transition.transitioning && enabled &&
        enable) {
        // Steady-state wet->wet retune with an explicit ramp: morph the
        // coefficients continuously in the stable parameter domain. Guarded on
        // no crossfade being mid-flight — a glide run in parallel with a
        // transition would fight it for the section's coefficients, and a
        // disable crossfade still reads enabled==true until it completes, so an
        // unguarded fast path would silently drop the re-enable request.
        transition.targetCoeffs = coeffs;
        transition.targetTailFrames = tailFrames;
        glide.Retarget(frequencyHz, q, 0.0f, transitionFrames);
        return;
    }
    // A crossfade is mid-flight, the enabled state changes, or the ramp is
    // zero: hand the latest request to the transition machinery, which coalesces
    // to pending-latest, and keep the glide out of the way — an enable seeds its
    // parameter position for a later steady-state retune; a disable parks it.
    if (enable) {
        glide.Snap(frequencyHz, q, 0.0f);
    } else {
        glide.active = false;
    }
    RequestBiquadTransition(transition, enabled, storedCoeffs, tailFrames,
                            enable, coeffs, effectiveFrames);
}

void VoicePool::ApplySetPosition(VnVoiceHandle handle, float x, float y,
                                 float z) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    slot->render.positionX = x;
    slot->render.positionY = y;
    slot->render.positionZ = z;
}

void VoicePool::ApplySetPan(VnVoiceHandle handle, float pan, float gain0,
                            float gain1, std::uint32_t channel0,
                            std::uint32_t channel1, float pan2d) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    render.pan = (pan < -1.0f) ? -1.0f : (pan > 1.0f) ? 1.0f : pan;
    render.pan2d = std::clamp(pan2d, -1.0f, 1.0f);
    render.spatialMatrixDirty = true;
    render.panGain0 = gain0;
    render.panGain1 = gain1;
    render.panChannel0 = channel0;
    render.panChannel1 = channel1;
    if (render.pcm.channelCount > 2) {
        const StereoBalance balance = DeriveStereoBalance(render.pan2d);
        if (render.firstBlock) {
            render.balanceLeftTransition.SnapTo(balance.left);
            render.balanceRightTransition.SnapTo(balance.right);
        } else {
            const auto frames = BiquadSmoothingFrames(m_sampleRate);
            render.balanceLeftTransition.Retarget(balance.left, frames);
            render.balanceRightTransition.Retarget(balance.right, frames);
        }
    }
}

void VoicePool::ApplySetWidth(VnVoiceHandle handle, float width) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    const float clamped =
        (width < 0.0f) ? 0.0f : (width > 1.0f) ? 1.0f : width;
    render.width = clamped;
    render.spatialMatrixDirty = true;
}

void VoicePool::ApplySetSpatializationMix(VnVoiceHandle handle, float mix) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    const float clamped =
        (mix < 0.0f) ? 0.0f : (mix > 1.0f) ? 1.0f : mix;
    render.spatializationMix = clamped;
    render.spatialMatrixDirty = true;
}

void VoicePool::ApplySetShelf(VnVoiceHandle handle,
                              std::uint32_t shelfKind, bool enable,
                              float frequencyHz, float q, float gainDb,
                              const BiquadCoeffs& coeffs,
                              std::uint32_t tailFrames,
                              std::uint32_t transitionFrames) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    VoiceRenderContext& render = slot->render;
    const bool lowShelf = shelfKind == kShelfKindLow;
    if (!lowShelf && shelfKind != kShelfKindHigh) {
        return;
    }
    bool& enabled =
        lowShelf ? render.shelfEnabled : render.highShelfEnabled;
    BiquadCoeffs& storedCoeffs =
        lowShelf ? render.shelfCoeffs : render.highShelfCoeffs;
    std::uint32_t& storedTailFrames =
        lowShelf ? render.shelfTailFrames : render.highShelfTailFrames;
    BiquadState* states =
        lowShelf ? render.shelfState : render.highShelfState;
    BiquadTransitionState<kMaxChannels>& transition =
        lowShelf ? render.shelfTransition : render.highShelfTransition;
    BiquadParameterGlide& glide =
        lowShelf ? render.shelfGlide : render.highShelfGlide;
    if (render.firstBlock) {
        // Only the very first install may snap: before the voice has rendered a
        // block there is no live section to zipper. A later zero-ramp retune is
        // a smoothed crossfade below, not an instantaneous coefficient swap.
        const bool wasEnabled = enabled;
        enabled = enable;
        if (enable) {
            storedCoeffs = coeffs;
            storedTailFrames = tailFrames;
            glide.Snap(frequencyHz, q, gainDb);
        } else {
            storedTailFrames = 0;
            glide.active = false;
        }
        transition.Reset();
        if (!wasEnabled && enable) {
            for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
                states[ch].Reset();
            }
        }
        return;
    }
    QueueVoiceTailSuffixRearm(
        render, TailContributionPositionAfterEffects(
                    render.fxSlotCount,
                    lowShelf ? PostEffectTailContribution::Shelf
                             : PostEffectTailContribution::HighShelf));
    // A zero-length ramp on a live section falls back to the smoothing contract
    // (5-20 ms), never a hard swap; an explicit ramp keeps its own length.
    const std::uint32_t effectiveFrames =
        transitionFrames == 0 ? BiquadSmoothingFrames(m_sampleRate)
                              : transitionFrames;
    if (transitionFrames != 0 && !transition.transitioning && enabled &&
        enable) {
        // Steady-state wet->wet retune with an explicit ramp: morph the
        // coefficients continuously in the stable parameter domain. Guarded on
        // no crossfade being mid-flight — a glide run in parallel with a
        // transition would fight it for the section's coefficients, and a
        // disable crossfade still reads enabled==true until it completes, so an
        // unguarded fast path would silently drop the re-enable request.
        transition.targetCoeffs = coeffs;
        transition.targetTailFrames = tailFrames;
        glide.Retarget(frequencyHz, q, gainDb, transitionFrames);
        return;
    }
    // A crossfade is mid-flight, the enabled state changes, or the ramp is
    // zero: hand the latest request to the transition machinery, which coalesces
    // to pending-latest, and keep the glide out of the way — an enable seeds its
    // parameter position for a later steady-state retune; a disable parks it.
    if (enable) {
        glide.Snap(frequencyHz, q, gainDb);
    } else {
        glide.active = false;
    }
    RequestBiquadTransition(transition, enabled, storedCoeffs, tailFrames,
                            enable, coeffs, effectiveFrames);
}

void VoicePool::ApplySetVoiceEffectBypass(VnVoiceHandle handle,
                                          std::uint32_t slot,
                                          std::uint32_t bypass,
                                          std::uint32_t action,
                                          std::uint32_t expectedEffectType) {
    Slot* s = SlotForCommandMetadata(handle);
    if (s == nullptr) {
        return; // stale in flight: benign no-op
    }
    VoiceRenderContext& render = s->render;
    if (slot >= render.fxSlotCount) {
        return; // out-of-range for this voice's chain: nothing to toggle
    }
    if (action == kEffectActionReset) {
        if (render.fxSlotEffectRef[slot].type == expectedEffectType &&
            expectedEffectType == VN_EFFECT_COMPRESSOR &&
            render.fxSlots[slot].reset != nullptr) {
            render.fxSlots[slot].reset(render.fxSlots[slot].state);
        }
        return;
    }
    // Target 1 = fully dry (bypassed), 0 = fully wet (active).
    const float target = (bypass != 0) ? 1.0f : 0.0f;
    const bool enablingLimiter =
        target == 0.0f && render.fxBypassTarget[slot] == 1.0f &&
        render.fxSlotEffectRef[slot].type == VN_EFFECT_LIMITER;
    render.fxBypassTarget[slot] = target;
    if (render.fxSlots[slot].process == nullptr) {
        // An empty slot is skipped in the cascade before any ramp could
        // settle, so settle it here at the moment the command applies:
        // otherwise the ramp would linger and, once an effect is installed
        // into the slot later, leak a wet->dry crossfade on that first block
        // despite this earlier bypass. Settling at apply (not in the render
        // loop) also holds when an effect is installed before the next
        // render, since no intervening block is needed.
        render.fxBypassMix[slot] = target;
        render.fxBypassRamping[slot] = false;
        return;
    }
    if (enablingLimiter && render.fxSlots[slot].reset != nullptr) {
        // The frozen Limiter contract starts bypass-to-enable with clean gain
        // reduction while retaining its parameters.
        render.fxSlots[slot].reset(render.fxSlots[slot].state);
    }
    // Occupied slot: arm a one-block crossfade only when the target differs
    // from the settled mix, so setting the state a slot already holds is a
    // no-op and never restarts a ramp.
    render.fxBypassRamping[slot] = (target != render.fxBypassMix[slot]);
}

void VoicePool::ApplySetVoiceEffect(VnVoiceHandle handle, std::uint32_t slot,
                                    std::uint32_t effectType,
                                    std::uint32_t poolIndex,
                                    std::uint64_t poolGeneration) {
    (void)ApplyOwnedVoiceEffect(handle, slot, {effectType, poolIndex, poolGeneration});
}

bool VoicePool::ApplyOwnedVoiceEffect(VnVoiceHandle handle, std::uint32_t slot,
    const EffectInstanceRef& incoming) {
    void* incomingState = m_effectBank.LiveStateFor(incoming);
    if (incomingState == nullptr) { return false; }
    Slot* s = SlotForCommandMetadata(handle);
    if (s == nullptr) {
        // The voice ended between the logic-side Set and this apply: the
        // instance was acquired but never installed, so retire it here or it
        // would leak (the audio thread never frees; the logic side reclaims).
        return m_effectBank.Retire(incoming);
    }
    VoiceRenderContext& render = s->render;
    if (slot >= render.fxSlotCount) {
        // Out of range for this voice (validated logic-side; defensive):
        // retire the unused instance rather than drop it.
        return m_effectBank.Retire(incoming);
    }
    // In-place replace: whatever this slot held is retired for reclamation.
    if (render.fxSlotEffectRef[slot].type != kEffectTypeNone) {
        if (!m_effectBank.Retire(render.fxSlotEffectRef[slot])) return false;
    }
    render.fxSlots[slot] =
        BuildEffect(incoming.type, incomingState);
    render.fxSlotEffectRef[slot] = incoming;
    // The slot keeps its settled bypass mix: installing into a slot that was
    // bypassed (mix 1) yields a dry output from the first block, matching the
    // empty-slot settle-at-apply rule.
    return true;
}

void VoicePool::ApplyClearVoiceEffect(VnVoiceHandle handle,
                                      std::uint32_t slot) {
    (void)ApplyOwnedClearVoiceEffect(handle, slot);
}

bool VoicePool::ApplyOwnedClearVoiceEffect(VnVoiceHandle handle, std::uint32_t slot) {
    Slot* s = SlotForCommandMetadata(handle);
    if (s == nullptr) {
        return true; // Its effects already belong to the physical release tail.
    }
    VoiceRenderContext& render = s->render;
    if (slot >= render.fxSlotCount) {
        return true;
    }
    if (render.fxSlotEffectRef[slot].type != kEffectTypeNone) {
        // Retire the instance and empty the slot; its tail is cut here (not
        // drained). If a drain is already in progress, the cascade recomputes
        // the voice's aggregate tail from the still-occupied slots on its next
        // block, so removing this slot immediately drops its contribution to
        // the remaining life (down to the surviving slots, or to Done when it
        // was the only one keeping the voice alive).
        if (!m_effectBank.Retire(render.fxSlotEffectRef[slot])) return false;
        render.fxSlots[slot] = InsertEffect{};
        render.fxSlotEffectRef[slot] = EffectInstanceRef{};
    }
    // Settle any in-progress bypass ramp to its target and keep the target, so
    // the cleared slot behaves exactly like a never-occupied one (matching the
    // empty-slot settle-at-apply rule).
    render.fxBypassMix[slot] = render.fxBypassTarget[slot];
    render.fxBypassRamping[slot] = false;
    return true;
}

void VoicePool::ApplySetVoiceEffectParam(VnVoiceHandle handle,
                                         std::uint32_t slot,
                                         std::uint32_t paramIndex,
                                         float value,
                                         std::uint32_t effectType,
                                         const BiquadCoeffs& coeffs,
                                         std::uint32_t tailFrames,
                                         std::uint32_t transitionFrames) {
    Slot* s = SlotForCommandMetadata(handle);
    if (s == nullptr) {
        return;
    }
    VoiceRenderContext& render = s->render;
    if (slot >= render.fxSlotCount) {
        return;
    }
    if (render.fxSlotEffectRef[slot].type != effectType) {
        return;
    }
    InsertEffect& fx = render.fxSlots[slot];
    if (fx.process == nullptr) {
        return; // empty slot: nothing to parameterize
    }
    if (effectType == VN_EFFECT_THREE_BAND_TONE) {
        QueueVoiceTailSuffixRearm(render, slot);
        ToneApplyPreparedParam(fx.state, paramIndex, value, coeffs,
                               tailFrames);
    } else if (effectType == VN_EFFECT_FEEDBACK_DELAY) {
        QueueVoiceTailSuffixRearm(render, slot);
        DelayApplyPreparedParam(fx.state, paramIndex, value,
                                transitionFrames);
    } else if (effectType == VN_EFFECT_GAIN) {
        QueueVoiceTailSuffixRearm(render, slot);
        GainApplyPreparedParam(fx.state, coeffs.b0, transitionFrames);
    } else if (effectType == VN_EFFECT_LIMITER) {
        QueueVoiceTailSuffixRearm(render, slot);
        LimiterRequestPreparedParam(fx.state, paramIndex, coeffs.b0,
                                    transitionFrames);
    } else if (effectType == VN_EFFECT_COMPRESSOR) {
        // Compressor vectors require their dedicated nine-float transport.
        // A generic command is incomplete and therefore fails closed.
        return;
    } else {
        if (fx.setParam == nullptr) {
            return;
        }
        QueueVoiceTailSuffixRearm(render, slot);
        fx.setParam(fx.state, paramIndex, value);
    }
}

void VoicePool::ApplySetVoiceCompressorParameters(
    VnVoiceHandle handle, std::uint32_t slot,
    std::uint32_t effectType,
    const CompressorPreparedParameters& prepared,
    std::uint32_t transitionFrames) {
    if (effectType != VN_EFFECT_COMPRESSOR) {
        return;
    }
    Slot* s = SlotForCommandMetadata(handle);
    if (s == nullptr) {
        return;
    }
    VoiceRenderContext& render = s->render;
    if (slot >= render.fxSlotCount ||
        render.fxSlotEffectRef[slot].type != effectType) {
        return;
    }
    InsertEffect& fx = render.fxSlots[slot];
    if (fx.process == nullptr) {
        return;
    }
    QueueVoiceTailSuffixRearm(render, slot);
    CompressorRequestPreparedParameters(
        static_cast<CompressorState*>(fx.state), prepared,
        transitionFrames);
}

void VoicePool::ApplyBusTombstones(const std::uint8_t* alive,
                                   const std::uint32_t* parents,
                                   std::uint32_t slotCount,
                                   const std::uint32_t* generations,
                                   const std::uint32_t* migrationTargets) {
    if (alive == nullptr || parents == nullptr || slotCount == 0) {
        return; // no slot-aware plan installed yet: nothing tombstoned
    }
    // Nearest alive ancestor through the plan's parents. The master (index
    // 0) is never tombstoned, so the walk terminates; the guard bounds a
    // corrupt chain defensively at the master.
    const auto migrate = [alive, parents,
                          slotCount](std::uint32_t bus) -> std::uint32_t {
        std::uint32_t cursor = bus;
        for (std::uint32_t guard = 0; guard <= slotCount; ++guard) {
            if (cursor >= slotCount || alive[cursor] != 0) {
                return cursor < slotCount ? cursor : 0;
            }
            const std::uint32_t parent = parents[cursor];
            if (parent == cursor || parent >= slotCount) {
                return 0;
            }
            cursor = parent;
        }
        return 0;
    };
    for (Slot& slot : m_slots) {
        const SlotState state = slot.state.load(std::memory_order_relaxed);
        if (!IsAudioRenderingState(state) && state != SlotState::VariableStartWaiting) {
            // Claimed contexts remain logic-thread-owned until ApplyPlay
            // publishes them; touching one here would race its construction.
            continue;
        }
        // Rendering is entered by ApplyPlay on this audio thread and is never
        // written by the logic thread. The relaxed load is only this thread's
        // state observation; render-context access stays within its ownership.
        VoiceRenderContext& ctx = slot.render;
        if (ctx.busIndex < slotCount &&
            (alive[ctx.busIndex] == 0 ||
             (generations != nullptr &&
              ctx.busGeneration != generations[ctx.busIndex]))) {
            ctx.busIndex =
                migrationTargets != nullptr
                    ? migrationTargets[ctx.busIndex]
                    : migrate(ctx.busIndex);
            if (ctx.busIndex >= slotCount ||
                alive[ctx.busIndex] == 0) {
                ctx.busIndex = migrate(ctx.busIndex);
            }
            if (generations != nullptr) {
                ctx.busGeneration = generations[ctx.busIndex];
            }
        }
        for (std::uint32_t s = 0; s < ctx.voiceSends.size(); ++s) {
            VoiceSendSlot& send = ctx.voiceSends[s];
            if (send.active && send.targetBusIndex < slotCount &&
                (alive[send.targetBusIndex] == 0 ||
                 (generations != nullptr &&
                  send.targetBusGeneration !=
                      generations[send.targetBusIndex]))) {
                send = VoiceSendSlot{};
                if (ctx.voiceSendActiveCount > 0) {
                    --ctx.voiceSendActiveCount;
                }
            }
        }
    }
}

bool VoicePool::UsesRemovedSignalNodes(const SignalRenderPlan& previous,
    const SignalRenderPlan& next, std::span<std::uint32_t> scratch) const noexcept {
    for (const auto& slot : m_slots) {
        const auto state = slot.state.load(std::memory_order_relaxed);
        if (!IsAudioRenderingState(state) && state != SlotState::VariableStartWaiting) continue;
        const auto count = previous.MatchMember(slot.render.signalPath, scratch);
        if (count == UINT32_MAX) return true;
        for (std::uint32_t i = 0; i < count; ++i)
            if (!next.ContainsNodeDefinition(previous, scratch[i])) return true;
    }
    return false;
}

void VoicePool::MarkPhysicalBusUsers(BusTree& buses) const noexcept {
    const bool singleBus = buses.AudioBusCount() == 1;
    for (const auto& slot : m_slots) {
        const auto state = slot.state.load(std::memory_order_relaxed);
        if (!IsAudioRenderingState(state) && state != SlotState::VariableStartWaiting) continue;
        const auto& render = slot.render;
        // Once the sole installed bus is marked, no other voice or send can add an observation.
        if (buses.NoteAudioBusUser({render.busIndex, render.busGeneration}) && singleBus) return;
        for (const auto& send : render.voiceSends) {
            if (send.active && buses.NoteAudioBusUser({send.targetBusIndex, send.targetBusGeneration}) &&
                singleBus) return;
        }
    }
}

VnResult VoicePool::PrepareVoiceSendSet(VnVoiceHandle handle,
    std::span<const VoiceSendDefinition> definitions, bool resetEdited,
    std::uint32_t editedSlot, VoiceSendSet** out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = nullptr;
    DrainVoiceSendSets();
    // Future render generations may reserve backing before committing a steal.
    // Adoption still validates the exact live/prepared host identity.
    if (handle == 0 || static_cast<std::uint32_t>(handle) >= Capacity() ||
        static_cast<std::uint32_t>(handle >> 32) == 0) return VN_STALE_HANDLE;
    try {
        if (definitions.size() > UINT32_MAX ||
            definitions.size() > UINT64_MAX - m_retainedVoiceSends) return VN_DEVICE_ERROR;
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        auto set = std::make_unique<VoiceSendSet>();
        set->host = handle;
        set->resetEdited = resetEdited;
        set->editedSlot = editedSlot;
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        set->definitions.assign(definitions.begin(), definitions.end());
        std::sort(set->definitions.begin(), set->definitions.end(),
            [](const auto& a, const auto& b) { return a.slot < b.slot; });
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        set->states.resize(definitions.size());
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        auto routes = std::make_shared<std::vector<VoiceSendRoute>>();
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        routes->reserve(definitions.size());
        for (std::size_t i = 0; i < set->definitions.size(); ++i) {
            const auto& definition = set->definitions[i];
            float gain = 0;
            if (!TryVolumeGainFromDb(definition.levelDb, &gain) || (i != 0 && set->definitions[i - 1].slot == definition.slot))
                return VN_INVALID_ARG;
            auto& state = set->states[i];
            state.active = true;
            state.targetBusIndex = definition.targetBusIndex;
            state.targetBusGeneration = definition.targetBusGeneration;
            state.gain.Set(gain);
            routes->push_back({true, definition.targetBusIndex, definition.targetBusGeneration,
                definition.slot, definition.incarnation});
        }
        set->preparedRoutes = std::move(routes);
        auto* prepared = set.get();
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VoiceSendStorage);
        m_voiceSendSets.push_back(std::move(set));
        m_retainedVoiceSends += definitions.size();
        *out = prepared;
        return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::VoiceSendStorage);
        return VN_DEVICE_ERROR;
    }
}

void VoicePool::ReleaseVoiceSendSet(VoiceRenderContext& render) noexcept {
    auto* set = render.voiceSendSet;
    render.voiceSendSet = nullptr;
    render.voiceSends = {};
    render.voiceSendActiveCount = 0;
    if (set != nullptr) set->phase.store(VoiceSendSet::Phase::Complete, std::memory_order_release);
}

bool VoicePool::InstallPreparedVoiceSendSet(VnVoiceHandle handle, VoiceSendSet& set) noexcept {
    auto* slot = SlotFor(handle);
    if (slot == nullptr || set.host != handle ||
        set.phase.load(std::memory_order_acquire) != VoiceSendSet::Phase::Preparing) return false;
    const auto state = slot->state.load(std::memory_order_acquire);
    if (state != SlotState::Prepared && state != SlotState::Claimed) return false;
    ReleaseVoiceSendSet(slot->render);
    slot->render.voiceSendSet = &set;
    slot->render.voiceSends = set.states;
    slot->render.voiceSendActiveCount = static_cast<std::uint32_t>(set.states.size());
    set.phase.store(VoiceSendSet::Phase::Active, std::memory_order_release);
    return true;
}

void VoicePool::ApplyVoiceSendSet(VoiceSendSet& set, const BusTree& buses) noexcept {
    if (set.phase.load(std::memory_order_acquire) != VoiceSendSet::Phase::Queued) return;
    auto* slot = SlotForCommandMetadata(set.host);
    if (slot == nullptr) {
        set.phase.store(VoiceSendSet::Phase::Complete, std::memory_order_release);
        return;
    }
    auto& render = slot->render;
    const auto* prior = render.voiceSendSet;
    std::size_t old = 0;
    std::uint32_t active = 0;
    for (std::size_t i = 0; i < set.definitions.size(); ++i) {
        const auto& definition = set.definitions[i];
        auto& target = set.states[i];
        if (prior != nullptr) {
            while (old < prior->definitions.size() && prior->definitions[old].slot < definition.slot) ++old;
            if (old < prior->definitions.size()) {
                const auto& previous = prior->definitions[old];
                if (previous.slot == definition.slot && previous.incarnation == definition.incarnation &&
                    previous.targetBusIndex == definition.targetBusIndex &&
                    previous.targetBusGeneration == definition.targetBusGeneration &&
                    !(set.resetEdited && set.editedSlot == definition.slot)) target = prior->states[old];
            }
        }
        if (!buses.AudioRefMatches({definition.targetBusIndex, definition.targetBusGeneration}))
            target.active = false;
        active += target.active;
    }
    ReleaseVoiceSendSet(render);
    render.voiceSendSet = &set;
    render.voiceSends = set.states;
    render.voiceSendActiveCount = active;
    set.phase.store(VoiceSendSet::Phase::Active, std::memory_order_release);
}

void VoicePool::CancelVoiceSendSet(VoiceSendSet& set) noexcept {
    // Only unpublished candidates may be cancelled by the logic producer.
    assert(set.phase.load(std::memory_order_acquire) == VoiceSendSet::Phase::Preparing);
    set.phase.store(VoiceSendSet::Phase::Complete, std::memory_order_release);
}

void VoicePool::DrainVoiceSendSets() noexcept {
    std::erase_if(m_voiceSendSets, [&](const auto& set) {
        if (set->phase.load(std::memory_order_acquire) != VoiceSendSet::Phase::Complete) return false;
        m_retainedVoiceSends -= set->definitions.size();
        return true;
    });
}

VoiceSendSlot* VoicePool::FindVoiceSend(VoiceRenderContext& render, std::uint32_t label, std::uint64_t incarnation) noexcept {
    const auto* set = render.voiceSendSet;
    if (set == nullptr) return nullptr;
    const auto found = std::lower_bound(set->definitions.begin(), set->definitions.end(), label,
        [](const auto& definition, auto value) { return definition.slot < value; });
    return found != set->definitions.end() && found->slot == label &&
        (incarnation == 0 || found->incarnation == incarnation)
        ? &render.voiceSends[static_cast<std::size_t>(found - set->definitions.begin())] : nullptr;
}

void VoicePool::ApplySetVoiceSend(VnVoiceHandle handle, std::uint32_t sendSlot,
                                  std::uint32_t targetBusIndex,
                                  float levelDb,
                                  std::uint32_t targetBusGeneration) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return; // stale in flight: benign no-op
    }
    auto* found = FindVoiceSend(slot->render, sendSlot);
    if (found == nullptr) return;
    VoiceSendSlot& send = *found;
    const bool wasActive = send.active;
    send = VoiceSendSlot{};
    send.active = true;
    send.targetBusIndex = targetBusIndex;
    send.targetBusGeneration = targetBusGeneration;
    // The initial level snaps (no fictitious prior value), exactly like a
    // voice's first gain at play.
    send.gain.Set(DbToLinear(levelDb));
    if (!wasActive) {
        ++slot->render.voiceSendActiveCount;
    }
}

void VoicePool::ApplyClearVoiceSend(VnVoiceHandle handle,
                                    std::uint32_t sendSlot, std::uint64_t incarnation) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    auto* found = FindVoiceSend(slot->render, sendSlot, incarnation);
    if (found == nullptr) return;
    VoiceSendSlot& send = *found;
    if (send.active) {
        send = VoiceSendSlot{};
        if (slot->render.voiceSendActiveCount > 0) {
            --slot->render.voiceSendActiveCount;
        }
    }
    if (slot->render.voiceSendActiveCount == 0) ReleaseVoiceSendSet(slot->render);
}

void VoicePool::ApplySetVoiceSendLevel(VnVoiceHandle handle,
                                       std::uint32_t sendSlot, float levelDb,
                                       std::uint32_t rampMs, std::uint64_t incarnation) {
    Slot* slot = SlotForCommandMetadata(handle);
    if (slot == nullptr) {
        return;
    }
    auto* found = FindVoiceSend(slot->render, sendSlot, incarnation);
    if (found == nullptr) return;
    VoiceSendSlot& send = *found;
    if (!send.active) {
        return; // no-op on an empty slot (the API refuses this logic-side)
    }
    const float linear = DbToLinear(levelDb);
    send.gain.Set(linear, GainTransitionFrames(rampMs, m_sampleRate,
        !slot->render.firstBlock));
}

VoicePool::RenderAllResult VoicePool::RenderAll(
    BlockArena& arena, const BusRenderView& busPlanes, std::uint32_t blockFrames,
    NotificationQueue& notifications, std::uint64_t blockIndex,
    std::uint64_t jobDeadlineAt, std::uint64_t sourceFrameBegin, SignalRenderPlan* signals, BusTree* signalBuses) {
    RenderAllResult outcome;
    const bool collective = signals != nullptr && (signals->HasContent() || signals->UsesActualRouting());
    const auto prepareSource = [&](std::uint32_t i, Slot& slot) {
        slot.render.musicView = m_music.View(MakeHandle(i, slot.generation.load(std::memory_order_relaxed)));
        ServiceStreamResync(i, slot, blockFrames);
        PrepareFirstOutput(slot);
    };
    const auto advanceVirtual = [&](std::uint32_t index, Slot& slot) {
        auto& render = slot.render;
        render.signalMemberActive = false;
        render.signalNodeCount = 0;
#if HARKEN_ENGINE_DEV
        render.monitorPreChainFrames = 0;
#endif
        PrepareVoiceCascade(render, arena, blockFrames, m_mixChannels);
        if (slot.firstOutputPhase == FirstOutputPhase::AwaitingFirstFold &&
            render.logicalSourceOutputFramesThisBlock)
            slot.firstOutputPhase = FirstOutputPhase::FirstFolded;
        m_dynamicRoutes.PublishVoiceTap(render.dynamicSourceIdentity, nullptr, 0, 0, 0);
        (void)StageCompletionProgress(slot, blockIndex, render.logicalSourceOutputFramesThisBlock);
        PublishSourceTerminal(slot, blockIndex);
        HandleVoiceLifecycle(index, slot, render.lastResult, notifications, blockIndex);
    };
    if (m_deferredJobCount == 0) {
        PlanRenderGrants(blockFrames, collective);
        PlanVoiceLimits(blockFrames, blockIndex);
        const auto prepareRouting = [&](bool planned) {
            if (!signals) return true;
            const auto match = [&](VoiceRenderContext& render) {
                render.signalNodeCount = signals->MatchMember(render.signalPath, render.signalNodeStorage);
                assert(render.signalNodeCount != UINT32_MAX);
                if (render.signalNodeCount == UINT32_MAX) render.signalNodeCount = 0;
                render.signalMemberActive = render.signalNodeCount != 0;
            };
            std::size_t pathRows = 0;
            std::uint64_t sendCount = 0;
            std::uint32_t members = 0;
            bool singleStageMembers = true;
            if (collective) for (auto& slot : m_slots) {
                if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
                auto& render = slot.render;
                const bool active = planned ? render.plannedRender : !render.virtualized;
                if ((Managed() || NeedsRenderPreflight()) && !active) {
                    render.signalMemberActive = false;
                    render.signalNodeCount = 0;
                    continue;
                }
                match(render);
                if (!render.signalMemberActive) continue;
                pathRows += render.signalNodeCount;
                sendCount += render.voiceSendActiveCount;
                m_signalMemberImages[members++] = {nullptr, &render.outputGain,
                    render.signalNodeStorage.first(render.signalNodeCount), 0, 0, &render, 0};
                singleStageMembers &= render.signalNodeCount <= 1;
            }
            // A full-block fade is irreversible. Budget the larger routing
            // footprint and signal image now, but process only the current owner.
            std::uint64_t extraEdges = 0;
            if (collective && planned) for (const auto& seat : m_renderSeats) {
                const auto& plan = seat.plan;
                if (!plan.terminal || plan.offset != 0) continue;
                match(*plan.next);
                singleStageMembers &= plan.next->signalNodeCount <= 1;
                const auto edges = [](const VoiceRenderContext& render) {
                    return render.signalMemberActive ?
                        1ull + render.signalNodeCount + render.voiceSendActiveCount : 0ull;
                };
                const auto oldEdges = edges(*plan.old);
                const auto newEdges = edges(*plan.next);
                if (newEdges > oldEdges) extraEdges += newEdges - oldEdges;
            }
            signals->PrepareFinalOutputs({m_signalMemberImages.data(), members});
            signals->SelectPreparedSoundRouting(singleStageMembers);
            if (signalBuses) signals->SelectPreparedBusRouting(*signalBuses);
            return !signals->NeedsBlockRouting() || (signalBuses &&
                signals->ReserveRouting(*signalBuses, arena, members, pathRows, sendCount + extraEdges));
        };
        if (!arena.TryLowReservation([&] {
                return prepareRouting(true) && CommitRenderGrants(arena, blockFrames, blockIndex);
            })) {
            FinishPressureYields(false);
            m_limits.Reset();
            // A submitted timeline Start is a one-shot event. After the
            // executor consumes it, waiting for the next span would leak
            // the gate forever. End the missed source without touching the
            // incumbent. Future and explicitly deferred starts still wait.
            for (std::uint32_t index = 0; index < m_slots.size(); ++index) {
                auto& slot = m_slots[index];
                if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
                auto& render = slot.render;
                // An independent virtual start uses neither the failed
                // grant nor any route. Keep synchronized groups atomic.
                if (render.virtualized && !render.waitingForRender &&
                    !render.timelineParentGroup.Valid()) continue;
                const auto& span = render.timelineEvents;
                if (!render.timelineGated || span.quantumIndex != blockIndex ||
                    span.renderGeneration != slot.generation.load(std::memory_order_relaxed)) continue;
                const auto stop = SelectAuthoredRootStop(span, blockFrames, render.authoredRootStopFrame,
                    render.authoredRootStopControl.Stop().authoredStopOperation);
                for (std::uint32_t i = 0; i < span.eventCount; ++i) {
                    const auto& event = span.events[i];
                    if (event.Kind() != TimelineEventKind::Start || event.offset >= blockFrames ||
                        !TimelineEventGuardEligible(span, i)) continue;
                    const bool cancelled = !TimelineEventPrecedesRootStop(
                        span, i, blockFrames, stop, render.authoredRootStopApplied);
                    render.authoredRootStopApplied |= cancelled;
                    render.phase = SourcePhase::Done;
                    render.lastResult = {0, SourcePhase::Done};
                    render.stagedSourceTerminal = render.stagedPlaybackEnd =
                        cancelled ? SourceTerminalKind::Stop : SourceTerminalKind::Capacity;
                    const auto begin = blockIndex * blockFrames;
                    render.stagedSourceTerminalOffset = render.stagedPlaybackEndOffset = cancelled ?
                        static_cast<std::uint32_t>(stop.frame > begin ? stop.frame - begin : 0) : event.offset;
                    render.logicalSourceOutputFramesThisBlock = 0;
                    (void)StageCompletionProgress(slot, blockIndex, 0);
                    PublishSourceTerminal(slot, blockIndex);
                    HandleVoiceLifecycle(index, slot, render.lastResult, notifications, blockIndex);
                    break;
                }
            }
            // No ownership change was published. Rebuild from the live
            // incumbents after removing any consumed one-shot starts.
            if (!prepareRouting(false)) {
                outcome.signalFailed = true;
                signals->Invalidate();
                // No real voice can render this block. Independent virtual
                // sources still own their timeline events and deadlines.
                for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
                    auto& slot = m_slots[i];
                    if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
                        !slot.render.virtualized || slot.render.waitingForRender) continue;
                    prepareSource(i, slot);
                    advanceVirtual(i, slot);
                }
                return outcome;
            }
        } else {
            CommitVoiceLimits(notifications, blockIndex);
        }
    }
    const auto beginEffects = [&](VoiceRenderContext& render) {
        render.fxChainTransitionThisBlock = false;
        for (std::uint32_t slot = 0; slot < render.fxSlotCount; ++slot) {
            if (render.fxSlotEffectRef[slot].type == VN_EFFECT_LIMITER &&
                render.fxSlots[slot].state != nullptr) {
                LimiterBeginRender(*static_cast<LimiterState*>(render.fxSlots[slot].state),
                                   blockIndex, sourceFrameBegin);
            }
            render.compressorParamTransitionThisBlock[slot] = false;
            render.compressorBypassTransitionThisBlock[slot] = false;
            if (render.fxSlotEffectRef[slot].type !=
                VN_EFFECT_COMPRESSOR) {
                continue;
            }
            auto* state = static_cast<CompressorState*>(
                render.fxSlots[slot].state);
            render.compressorParamTransitionThisBlock[slot] =
                state != nullptr &&
                state->parameterTransitionFramesRemaining != 0;
            render.compressorBypassTransitionThisBlock[slot] =
                render.fxBypassRamping[slot];
            CompressorBeginBlock(state);
        }
    };
    const auto finishLimiters = [](VoiceRenderContext& render) {
        for (std::uint32_t s = 0; s < render.fxSlotCount; ++s) {
            if (render.fxSlotEffectRef[s].type == VN_EFFECT_LIMITER &&
                render.fxSlots[s].state != nullptr) {
                LimiterFinishRender(*static_cast<LimiterState*>(render.fxSlots[s].state),
                    render.cascade.offset,
                    render.cascade.runnable ? render.cascade.produced : 0);
                if (render.fxChainTransitionThisBlock)
                    static_cast<LimiterState*>(render.fxSlots[s].state)->gainReduction.status =
                        LimiterGainReductionStatus::ChainTransition;
            }
        }
    };
    const auto publishCompressors =
        [&](std::uint32_t slotIndex, Slot& slot) {
            VoiceRenderContext& render = slot.render;
            const VnVoiceHandle renderHandle = MakeHandle(
                slotIndex,
                slot.generation.load(std::memory_order_relaxed));
            for (std::uint32_t effectSlot = 0;
                 effectSlot < render.fxSlotCount; ++effectSlot) {
                const EffectInstanceRef& ref =
                    render.fxSlotEffectRef[effectSlot];
                if (ref.type != VN_EFFECT_COMPRESSOR) {
                    continue;
                }
                const auto* state = static_cast<const CompressorState*>(
                    render.fxSlots[effectSlot].state);
                if (state == nullptr) {
                    continue;
                }
                CompressorRuntimePayload payload{};
                payload.hostIdentity = renderHandle;
                payload.blockEpoch = blockIndex;
                payload.detectorNonFiniteCount =
                    state->telemetry.detectorNonFiniteCount;
                payload.detectorSaturationCount =
                    state->telemetry.detectorSaturationCount;
                payload.hostScope = VN_EFFECT_HOST_SCOPE_VOICE;
                payload.hostDenseIndex = slotIndex;
                payload.effectSlot = effectSlot;
                const bool bypassed =
                    render.fxBypassRamping[effectSlot]
                        ? render.fxBypassTarget[effectSlot] >= 1.0f
                        : render.fxBypassMix[effectSlot] >= 1.0f;
                if (bypassed) {
                    payload.stateFlags |=
                        kCompressorRuntimeBypassed;
                }
                if (render.compressorBypassTransitionThisBlock[
                        effectSlot]) {
                    payload.stateFlags |=
                        kCompressorRuntimeBypassTransition;
                }
                if (render.compressorParamTransitionThisBlock[
                        effectSlot] ||
                    state->parameterTransitionFramesRemaining != 0) {
                    payload.stateFlags |=
                        kCompressorRuntimeParamTransition;
                }
                if (state->telemetry.resetThisBlock) {
                    payload.stateFlags |=
                        kCompressorRuntimeResetThisBlock;
                }
                if (state->telemetry.resetBridgeActive) {
                    payload.stateFlags |=
                        kCompressorRuntimeResetBridge;
                }
                payload.transitionFramesRemaining =
                    state->parameterTransitionFramesRemaining;
                payload.mainInputPeakLinear =
                    state->telemetry.mainInputPeak;
                payload.detectorPeakLinear =
                    state->telemetry.detectorPeak;
                payload.outputPeakLinear =
                    state->telemetry.outputPeak;
                payload.maxGainReductionDb =
                    state->telemetry.maxGainReductionDb;
                payload.endGainReductionDb =
                    state->telemetry.endGainReductionDb;
                m_effectBank.PublishCompressorRuntime(ref, payload);
            }
        };
    // The real prefix owns the detector input. The virtual suffix can
    // finish the source in this same quantum, after the tap is committed.
    const auto publishVoiceTap = [&](const VoiceRenderContext& render) {
        if (render.lastResult.phase == SourcePhase::Done) return;
        const auto& cascade = render.cascade;
        m_dynamicRoutes.PublishVoiceTap(render.dynamicSourceIdentity,
            cascade.runnable ? cascade.scratch : nullptr,
            cascade.runnable ? render.pcm.channelCount : 0,
            cascade.runnable ? cascade.offset : 0,
            cascade.runnable ? cascade.produced : 0);
    };
    const bool workerReserved = m_deferredJobCount != 0 || m_workers.TryReserveBatch();
    if (m_deferredJobCount == 0 && !workerReserved && !collective) {
        // Clear prior signal membership while visiting the actual render work.
        // Ordinary rendering needs no separate full-slot preparation pass.
        for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
            Slot& slot = m_slots[i];
            // Relaxed: Rendering is entered and left only on this (audio)
            // thread, so the render loop always observes its own transitions.
            if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
                continue;
            }
            slot.render.signalNodeCount = 0;
            slot.render.signalMemberActive = false;
            prepareSource(i, slot);
            if (slot.render.virtualized) {
                advanceVirtual(i, slot);
                continue;
            }
            beginEffects(slot.render);
#if HARKEN_ENGINE_DEV
            slot.render.monitorRenderSlot = i;
            slot.render.monitorRenderGeneration =
                slot.generation.load(std::memory_order_relaxed);
            if (!slot.render.monitorPreChain[0] && m_monitorPreChainPrepared.load(std::memory_order_acquire))
                BindMonitorPreChainBacking(i);
            slot.render.monitorPreChainFrames = 0;
#endif
            slot.render.dynamicVoiceTapActive =
                m_dynamicRoutes.HasVoiceTap(slot.render.dynamicSourceIdentity);
            // Pass the full bus-major plane base: the cascade folds into the
            // voice's own bus and scatters its sends into their target buses
            // from the same base.
            RenderVoiceBlock(
                slot.render, arena, busPlanes, blockFrames, m_mixChannels,
                m_mixLayout, sourceFrameBegin, m_monoStereoMix);
            if (slot.firstOutputPhase == FirstOutputPhase::AwaitingFirstFold &&
                slot.render.cascade.runnable && slot.render.cascade.produced > 0)
                slot.firstOutputPhase = FirstOutputPhase::FirstFolded;
            publishVoiceTap(slot.render);
            finishLimiters(slot.render);
            FinishEffectChainTransition(slot);
            publishCompressors(i, slot);
#if HARKEN_ENGINE_DEV
            PublishStreamObservation(slot, blockIndex);
#endif
            FinishRenderHandoff(slot.render, blockFrames);
            (void)StageCompletionProgress(
                slot, blockIndex,
                slot.render.logicalSourceOutputFramesThisBlock);
            PublishSourceTerminal(slot, blockIndex);
            HandleVoiceLifecycle(i, slot, slot.render.lastResult, notifications, blockIndex);
        }
        return outcome;
    }

    // Job-parallel path (renderWorkerCount > 0). Three phases realize the §8.2
    // determinism invariant:
    //   1. Serial pre-pass, slot order: reserve every rendering voice's cascade
    //      scratch from the one shared arena and collect the job list. The
    //      arena is a bump allocator, so doing all reservations here keeps
    //      dispatch allocation-free and the high-water mark identical to serial
    //      (same allocation set, order-independent peak).
    //   2. Parallel: run the independent per-voice cascades across the worker
    //      pool. Each cascade touches only its own context and scratch.
    //   3. Serial join, slot order: fold each voice into the bus planes and run
    //      its lifecycle. The float reduction into the shared planes happens in
    //      fixed slot order regardless of which worker produced which cascade,
    //      so the mix is byte-identical to the serial path at any worker count.
    std::uint32_t jobCount = m_deferredJobCount;
    if (jobCount == 0) {
        for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
            Slot& slot = m_slots[i];
            if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) {
                continue;
            }
            if (!collective) {
                slot.render.signalNodeCount = 0;
                slot.render.signalMemberActive = false;
            }
            prepareSource(i, slot);
            if (slot.render.virtualized) {
                advanceVirtual(i, slot);
                continue;
            }
            beginEffects(slot.render);
#if HARKEN_ENGINE_DEV
            slot.render.monitorRenderSlot = i;
            slot.render.monitorRenderGeneration =
                slot.generation.load(std::memory_order_relaxed);
            if (!slot.render.monitorPreChain[0] && m_monitorPreChainPrepared.load(std::memory_order_acquire))
                BindMonitorPreChainBacking(i);
            slot.render.monitorPreChainFrames = 0;
#endif
            slot.render.dynamicVoiceTapActive =
                m_dynamicRoutes.HasVoiceTap(slot.render.dynamicSourceIdentity);
            const SignalMemberImage preparedImage{nullptr, &slot.render.outputGain,
                slot.render.signalNodeStorage.first(slot.render.signalNodeCount), 0, 0, &slot.render, 0};
            const bool readOnlyImage = collective && slot.render.signalMemberActive && signals->ReadOnlyImage(preparedImage);
            PrepareVoiceCascade(slot.render, arena, blockFrames, m_mixChannels, readOnlyImage, m_mixLayout);
            m_jobSlots[jobCount] = i;
            m_jobGenerations[jobCount] =
                slot.generation.load(std::memory_order_relaxed);
            ++jobCount;
        }

        if (jobCount > 0) {
            m_jobQuantumIndex = blockIndex;
            m_jobBlockFrames = blockFrames;
            m_jobSourceFrameBegin = sourceFrameBegin;
            RenderWorkerPool::RunResult batch{};
            if (workerReserved) {
                batch = m_workers.RunUntil(jobCount, &VoicePool::CascadeThunk, this, jobDeadlineAt);
            } else {
                for (std::uint32_t job = 0; job < jobCount; ++job) RunCascadeJob(job);
            }
            if (batch.busyPeakTicks > m_workerBusyPeakTicks) {
                m_workerBusyPeakTicks = batch.busyPeakTicks;
            }
            outcome.batchDeferred = batch.deferred && batch.unfinishedJobs != 0;
            outcome.overrunTicks = batch.overrunTicks;
            outcome.pendingVoices = batch.unfinishedJobs;
        } else if (workerReserved) {
            m_workers.CancelReservedBatch();
        }

    } else {
        outcome.batchDeferred = !m_workers.PendingJobsCompleted();
    }
    if (outcome.batchDeferred) {
        m_deferredJobCount = jobCount;
        return outcome;
    }
    m_deferredJobCount = 0;

    if (collective) {
        std::uint32_t members = 0;
        for (std::uint32_t j = 0; j < jobCount; ++j) {
            auto& render = m_slots[m_jobSlots[j]].render;
            if (!render.signalMemberActive || !render.cascade.runnable) continue;
            if (!PrepareVoiceSignalImage(render, blockFrames, m_mixChannels, m_mixLayout, sourceFrameBegin)) {
                outcome.signalFailed = true;
                break;
            }
            std::uint32_t silentChannels = 0;
            if (m_mixChannels > 2) {
                for (std::uint32_t ch = 0; ch < m_mixChannels; ++ch) {
                    std::uint32_t prior = 0;
                    for (; prior < ch; ++prior)
                        if (render.cascade.tap[prior] == render.cascade.tap[ch]) break;
                    if (prior < ch ? (silentChannels & (1u << prior)) != 0 :
                        SignalPlaneIsSilent(render.cascade.tap[ch] + render.cascade.offset, render.cascade.produced))
                        silentChannels |= 1u << ch;
                }
            }
            m_signalMemberImages[members++] = {render.cascade.tap, &render.outputGain,
                render.signalNodeStorage.first(render.signalNodeCount),
                render.cascade.offset, render.cascade.produced, &render, silentChannels};
        }
        if (!outcome.signalFailed && signals->NeedsBlockRouting())
            outcome.signalFailed = signalBuses == nullptr || !signals->BuildRouting(
                {m_signalMemberImages.data(), members}, *signalBuses);
        if (outcome.signalFailed || !signals->ProcessContent({m_signalMemberImages.data(), members})) {
            outcome.signalFailed = true;
            signals->Invalidate();
            // Cascades already consumed time. Drop their output, retain their
            // completion/tail facts, and never retry receiver state in this block.
            for (std::uint32_t j = 0; j < jobCount; ++j)
                m_slots[m_jobSlots[j]].render.cascade.produced = 0;
        }
    }

    std::uint32_t signalMember = 0;
    std::uint32_t foldedUntil = 0;
    for (std::uint32_t j = 0; j < jobCount; ++j) {
        const std::uint32_t i = m_jobSlots[j];
        Slot& slot = m_slots[i];
        publishVoiceTap(slot.render);
        if (slot.render.cascade.runnable) {
            std::uint32_t silentChannels = 0;
            const double* signalGains = nullptr;
            if (collective && !outcome.signalFailed && slot.render.signalMemberActive) {
                assert(m_signalMemberImages[signalMember].voice == &slot.render);
                const auto& member = m_signalMemberImages[signalMember++];
                silentChannels = member.silentChannels;
                signalGains = signals->FinalOutputGain(member);
            }
            if (j >= foldedUntil && collective && !outcome.signalFailed &&
                slot.render.signalMemberActive && j + 4 <= jobCount) {
                const auto first = signalMember - 1;
                bool eligible = true;
                const double* gains[4]{};
                for (std::uint32_t n = 0; n < 4; ++n) {
                    const auto& candidate = m_slots[m_jobSlots[j + n]].render;
                    if (!candidate.cascade.runnable || !candidate.signalMemberActive ||
                        !candidate.cascade.signalImageReady || candidate.cascade.produced == 0 ||
                        candidate.voiceSendActiveCount != 0 ||
                        candidate.busIndex != slot.render.busIndex ||
                        candidate.busGeneration != slot.render.busGeneration ||
                        candidate.cascade.offset != slot.render.cascade.offset ||
                        candidate.cascade.produced != slot.render.cascade.produced) {
                        eligible = false;
                        break;
                    }
                    const auto& member = m_signalMemberImages[first + n];
                    if (member.voice != &candidate || member.silentChannels != silentChannels) {
                        eligible = false;
                        break;
                    }
                    gains[n] = signals->FinalOutputGain(member);
                }
                if (eligible) {
                    FoldFourSignalImages(std::span<const SignalMemberImage, 4>{m_signalMemberImages.data() + first, 4},
                                         gains, busPlanes, m_mixChannels);
                    foldedUntil = j + 4;
                }
            }
            if (j < foldedUntil) slot.render.outputGain.Advance(slot.render.cascade.produced);
            else FoldVoiceIntoBuses(slot.render, busPlanes, blockFrames,
                                    m_mixChannels, m_mixLayout, sourceFrameBegin, m_monoStereoMix, silentChannels, signalGains);
            if (slot.firstOutputPhase == FirstOutputPhase::AwaitingFirstFold &&
                slot.render.cascade.produced > 0) slot.firstOutputPhase = FirstOutputPhase::FirstFolded;
        }
        finishLimiters(slot.render);
        FinishEffectChainTransition(slot);
        publishCompressors(i, slot);
#if HARKEN_ENGINE_DEV
        PublishStreamObservation(slot, m_jobQuantumIndex);
#endif
        FinishRenderHandoff(slot.render, blockFrames);
        (void)StageCompletionProgress(
            slot, blockIndex,
            slot.render.logicalSourceOutputFramesThisBlock);
        PublishSourceTerminal(slot, blockIndex);
        // A pre-pass that declined (gate closed or arena shortfall) still left
        // ctx.lastResult carrying {0, phase}, so the lifecycle reads uniformly.
        HandleVoiceLifecycle(i, slot, slot.render.lastResult, notifications,
                             blockIndex);
    }
    return outcome;
}

void VoicePool::QuarantineSlot(std::uint32_t slotIndex, Slot& slot,
                               NotificationQueue& notifications,
                               std::uint64_t blockIndex) {
    const VnVoiceHandle handle = MakeHandle(
        slotIndex, slot.generation.load(std::memory_order_relaxed));
    ClearFirstOutput(slot);
    // Deliberately not ReleaseSlot. Every step that call makes hands something
    // back to another thread while a writer may still be using it: dropping the
    // PCM use count lets the logic side unregister a buffer the cascade is
    // reading, retiring the stream ring lets the streaming thread detach and
    // reuse the slot, and pushing the effect refs onto the retire queue lets a
    // later voice receive an instance whose state is mid-write. The pooled
    // instances stay out of circulation for the rest of the session; the cost is
    // recorded rather than traded away.
    //
    // The generation still advances, so the public handle classifies as stale
    // exactly as it would for an ended voice, and no later command can reach
    // this render context.
    // A stranded writer keeps this true native installation loan until join.
    slot.originalBodyInstallationCompleted.store(false, std::memory_order_release);
#if HARKEN_ENGINE_DEV
    NoteMonitorVoiceRetired(
        slot.monitorPublicHandle.load(std::memory_order_relaxed));
#endif
    std::uint32_t next =
        slot.generation.load(std::memory_order_relaxed) + 1;
    if (next == 0) {
        next = 1;
    }
    slot.generation.store(next, std::memory_order_relaxed);
    slot.state.store(SlotState::Quarantined, std::memory_order_release);
    m_completed.fetch_add(1, std::memory_order_relaxed);
    // The host is told the voice ended, because from its side it did. Counting
    // it as completed keeps that count and the notification stream agreeing.
    notifications.Push(MakeVoiceNotification(VN_NOTIFY_VOICE_ENDED, handle,
                                             blockIndex));
}

void VoicePool::PublishLiveRouteSilence() {
    for (Slot& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
            slot.render.phase == SourcePhase::Done) {
            continue;
        }
        m_dynamicRoutes.PublishVoiceTap(
            slot.render.dynamicSourceIdentity, nullptr, 0, 0, 0);
    }
}

void VoicePool::RunCascadeJob(std::uint32_t jobIndex) {
    Slot& slot = m_slots[m_jobSlots[jobIndex]];
    if (slot.generation.load(std::memory_order_acquire) !=
        m_jobGenerations[jobIndex]) {
        return;
    }
    VoiceRenderContext& ctx = slot.render;
    ctx.mediaRenderThread = RenderWorkerPool::CurrentRenderThread();
    if (ctx.timelineEvents.eventCount != 0 &&
        (ctx.timelineEvents.renderGeneration != m_jobGenerations[jobIndex] ||
         ctx.timelineEvents.quantumIndex != m_jobQuantumIndex)) {
        return;
    }
    if (ctx.cascade.runnable) {
#if HARKEN_ENGINE_DEV
        ctx.monitorRenderSlot = m_jobSlots[jobIndex];
        ctx.monitorRenderGeneration = m_jobGenerations[jobIndex];
#endif
        RunVoiceCascade(ctx, m_jobBlockFrames);
    }
}

void VoicePool::CascadeThunk(void* userData, std::uint32_t jobIndex) {
    static_cast<VoicePool*>(userData)->RunCascadeJob(jobIndex);
}

void VoicePool::HandleVoiceLifecycle(std::uint32_t slotIndex, Slot& slot,
                                     const StageResult& result,
                                     NotificationQueue& notifications,
                                     std::uint64_t blockIndex) {
    PublishStreamResync(slot);
    // Record the transition before a same-block terminal can release the
    // source. Counters must survive both delayed updates and queue overflow.
    auto& render = slot.render;
    if (render.authoredVoice.limited && render.authoredVoice.keepClock &&
        render.fading && render.fadeDoneFrames >= render.fadeTotalFrames &&
        result.phase == SourcePhase::Active) KeepNominalClock(slot);
    if (!slot.clockOnly.load(std::memory_order_relaxed) &&
        render.reportedVirtual != render.virtualized && !render.firstBlock &&
        !render.waitingForRender && !render.displaced && !render.timelineGated) {
        render.reportedVirtual = render.virtualized;
        auto& counter = render.virtualized ? m_residentParks : m_residentReturns;
        counter.fetch_add(1, std::memory_order_relaxed);
        if (!render.playableOwned) {
            const auto handle = MakeHandle(slotIndex, slot.generation.load(std::memory_order_relaxed));
            notifications.Push(MakeVoiceNotification(
                render.virtualized ? VN_NOTIFY_VOICE_PARKED : VN_NOTIFY_VOICE_RETURNED,
                handle, blockIndex));
        }
    }
    if (render.virtualized && !slot.clockOnly.load(std::memory_order_relaxed)) {
        CaptureStreamWait(slotIndex, slot);
        if (render.dynamicVoice && slot.dynamic.load(std::memory_order_relaxed) == DynamicState::Live) {
            // A split seat uses the decoder through the last sample of the
            // outgoing prefix. Only its epilogue may offer another return.
            if (render.mediaDecoder) {
                render.mediaDecoder->Retire();
                render.mediaDecoder = nullptr;
            }
            slot.dynamic.store(DynamicState::Virtual, std::memory_order_release);
        }
    }
    if ((result.phase == SourcePhase::Draining ||
         result.phase == SourcePhase::Done) &&
        m_timelineArms != nullptr &&
        slot.render.timelineArmSlot != UINT32_MAX) {
        const TimelineArmTable::Row* row =
            m_timelineArms->RowAt(slot.render.timelineArmSlot);
        const std::uint64_t identity =
            row == nullptr
                ? 0
                : row->identity.load(std::memory_order_acquire);
        if (static_cast<std::uint32_t>(identity) ==
                slot.render.timelineArmSlot &&
            static_cast<std::uint32_t>(identity >> 32) ==
                slot.render.timelineArmGeneration) {
            const TimelineArmToken token{
                slot.render.timelineArmSlot,
                slot.render.timelineArmGeneration, slotIndex,
                slot.generation.load(std::memory_order_relaxed)};
            const std::uint64_t completionSequence =
                blockIndex == UINT64_MAX ? UINT64_MAX : blockIndex + 1u;
            (void)m_timelineArms->AcknowledgeLogicalComplete(
                token, completionSequence);
        }
    }
    if (slot.render.streamParkActive) {
        if (!slot.render.cascade.runnable &&
            result.phase != SourcePhase::Done) {
            AdvanceStreamParkDeadline(slotIndex, slot, m_blockFrames);
            return;
        }
        if (result.phase == SourcePhase::Done) {
            FinishStreamPark(slotIndex, &slot,
                             StreamParkDisposition::ResumeReady);
            return;
        }
    }
    if (slot.render.streamRing != nullptr &&
        result.phase == SourcePhase::Active) {
        // Cooldown runs every rendered block (starved or not), and the
        // decrement happens BEFORE the emission check, so continuous
        // starvation emits notifications exactly m_starvationCooldownBlocks
        // blocks apart: emit at block N with the cooldown reloaded, reach zero
        // again at block N + cooldown, emit there. Recovery (a full block
        // produced) simply leaves the flag false; a later underrun emits as
        // soon as the cooldown has lapsed.
        if (slot.render.starveCooldownRemaining > 0) {
            --slot.render.starveCooldownRemaining;
        }
        if (slot.render.starvedThisBlock &&
            slot.render.starveCooldownRemaining == 0) {
            ++m_voiceStarved;
            slot.render.starveCooldownRemaining = m_starvationCooldownBlocks;
            notifications.Push(MakeVoiceNotification(
                VN_NOTIFY_VOICE_STARVED,
                MakeHandle(slotIndex,
                           slot.generation.load(std::memory_order_relaxed)),
                blockIndex));
        }
    }
    if (result.phase == SourcePhase::Done) {
        PublishPlaybackEnd(slot, blockIndex);
        if (m_timelineArms != nullptr &&
            slot.render.timelineArmSlot != UINT32_MAX) {
            const TimelineArmTable::Row* row =
                m_timelineArms->RowAt(slot.render.timelineArmSlot);
            const std::uint64_t identity =
                row == nullptr
                    ? 0
                    : row->identity.load(std::memory_order_acquire);
            if (static_cast<std::uint32_t>(identity) ==
                    slot.render.timelineArmSlot &&
                static_cast<std::uint32_t>(identity >> 32) ==
                    slot.render.timelineArmGeneration) {
                const TimelineArmToken token{
                    slot.render.timelineArmSlot,
                    slot.render.timelineArmGeneration, slotIndex,
                    slot.generation.load(std::memory_order_relaxed)};
                if (slot.render.musicTerminal != SourceTerminalKind::None ||
                    (slot.render.timelineGated && (slot.render.authoredRootStopApplied ||
                    slot.render.authoredVoice.limited || slot.render.stagedPlaybackEnd == SourceTerminalKind::Capacity))) {
                    // A future music leaf or an authored Stop can end a voice
                    // before Start. Its arm must first enter CancelRequested.
                    // Keep the native owner silent if a producer is still
                    // holding that exact row. Retry after the next reader cut.
                    if (slot.render.timelineGated) (void)m_timelineArms->RequestCancel(token);
                    ArmState state{};
                    if (!m_timelineArms->Tombstone(token, blockIndex) &&
                        m_timelineArms->State(token, &state) && state != ArmState::Tombstoned)
                        return;
                } else (void)m_timelineArms->Tombstone(token, blockIndex);
            }
        }
        // A fade ramp that reached zero reports stopped-by-fade and nothing
        // else; every other completion is a plain ended voice.
        const bool fadedOut =
            slot.render.fading &&
            slot.render.fadeDoneFrames >= slot.render.fadeTotalFrames;
        const VnVoiceHandle handle = MakeHandle(
            slotIndex, slot.generation.load(std::memory_order_relaxed));
#if HARKEN_ENGINE_DEV
        NoteMonitorVoiceRetired(slot.render.dynamicSourceIdentity);
#endif
        const bool displaced = slot.render.displaced &&
            slot.render.stagedPlaybackEnd == SourceTerminalKind::Capacity;
        if (displaced) m_terminalDisplacements.fetch_add(1, std::memory_order_relaxed);
        if (slot.render.returnTimedOut) m_returnTimeouts.fetch_add(1, std::memory_order_relaxed);
        ReleaseSlot(slot, ReleaseThread::Audio);
        notifications.Push(MakeVoiceNotification(
            displaced ? VN_NOTIFY_VOICE_STOLEN : fadedOut ? VN_NOTIFY_VOICE_STOPPED_BY_FADE : VN_NOTIFY_VOICE_ENDED,
            handle, blockIndex));
    }
}

void VoicePool::FinishStreamPark(std::uint32_t slotIndex, Slot* slot,
                                 StreamParkDisposition disposition) {
    if (slotIndex >= m_streamParkMailboxes.size()) {
        return;
    }
    StreamParkMailbox& mailbox = m_streamParkMailboxes[slotIndex];
    const StreamParkMailboxState initialState =
        mailbox.state.load(std::memory_order_acquire);
    if (initialState != StreamParkMailboxState::Reserved &&
        initialState != StreamParkMailboxState::Cancelled) {
        return;
    }
    const bool cancelledAtEntry =
        initialState == StreamParkMailboxState::Cancelled;
    if (slot != nullptr) {
        const VnVoiceHandle renderHandle = MakeHandle(
            slotIndex,
            slot->generation.load(std::memory_order_relaxed));
        if (mailbox.outcome.renderHandle != renderHandle ||
            mailbox.outcome.publicHandle !=
                slot->render.streamParkPublicHandle ||
            mailbox.outcome.requestSequence !=
                slot->render.streamParkRequestSequence) {
            return;
        }
        if (disposition == StreamParkDisposition::ResumeReady &&
            !cancelledAtEntry) {
            StreamParkTokenSlot* tokenSlot = nullptr;
            if (mailbox.outcome.token.IsValid()) {
                if (m_streamParkCaptureBytesThisBlock >
                    kStreamParkCaptureBudgetBytes -
                        kStreamParkTokenBytes) {
                    return;
                }
                tokenSlot = ResolveStreamParkToken(
                    mailbox.outcome.token,
                    StreamParkTokenState::TransactionOwned);
                if (tokenSlot == nullptr)
                    return;
            }
            StreamTerminalReason terminal = StreamTerminalReason::None;
            if (!slot->render.streamRing->TryCommitPark(&terminal)) {
                disposition = ParkDispositionForTerminalReason(terminal);
            } else if (tokenSlot != nullptr) {
                StreamParkToken& token = tokenSlot->payload;
                token.channelCount =
                    slot->render.pcm.channelCount;
                token.profile =
                    slot->render.resampler.Profile();
                token.ringGeneration =
                    slot->render.streamRing->generation.load(
                        std::memory_order_relaxed);
                token.activationFrame =
                    slot->render.streamActivationStartFrame;
                token.activationLoopsRemaining =
                    slot->render.streamActivationLoopsRemaining;
                const std::uint64_t audibleAdvance =
                    slot->render.resampler.SourceFrame() >
                            kResampleHistoryPad
                        ? slot->render.resampler.SourceFrame() -
                              kResampleHistoryPad
                        : 0;
                MapLoopedSourceFrame(
                    token.activationFrame,
                    token.activationLoopsRemaining,
                    audibleAdvance,
                    slot->render.streamFrameCount,
                    slot->render.streamLoopStartFrame,
                    slot->render.streamLoopEndFrame,
                    &token.audibleFrame,
                    &token.audibleLoopsRemaining);
                const std::uint64_t feedAdvance =
                    slot->render.streamRing->readIndex.load(
                        std::memory_order_relaxed);
                MapLoopedSourceFrame(
                    slot->render.streamFeedActivationStartFrame,
                    slot->render.streamFeedActivationLoopsRemaining,
                    feedAdvance,
                    slot->render.streamFrameCount,
                    slot->render.streamLoopStartFrame,
                    slot->render.streamLoopEndFrame,
                    &token.feedFrame,
                    &token.feedLoopsRemaining);
                token.gateOpen = slot->render.streamGateOpen;
                if (!slot->render.resampler.CaptureParkState(
                        &token.resampler)) {
                    disposition =
                        StreamParkDisposition::IntegrityAbort;
                } else {
                    token.usedBytes = static_cast<std::uint32_t>(
                        sizeof(StreamParkToken) -
                        sizeof(ResamplerParkState) +
                        token.resampler.usedBytes);
                    mailbox.outcome.sourceFrame = token.feedFrame;
                    mailbox.outcome.loopsRemaining =
                        token.feedLoopsRemaining;
                    m_streamParkCaptureBytesThisBlock +=
                        kStreamParkTokenBytes;
                    m_streamParkCaptureBytesPeak = std::max(
                        m_streamParkCaptureBytesPeak,
                        m_streamParkCaptureBytesThisBlock);
                }
            } else {
                const std::uint64_t advance =
                    slot->render.resampler.SourceFrame() >
                            kResampleHistoryPad
                        ? slot->render.resampler.SourceFrame() -
                              kResampleHistoryPad
                        : 0;
                MapLoopedSourceFrame(
                    slot->render.streamActivationStartFrame,
                    slot->render.streamActivationLoopsRemaining,
                    advance, slot->render.streamFrameCount,
                    slot->render.streamLoopStartFrame,
                    slot->render.streamLoopEndFrame,
                    &mailbox.outcome.sourceFrame,
                    &mailbox.outcome.loopsRemaining);
            }
        }
        m_dynamicRoutes.InvalidateVoiceTap(
            slot->render.dynamicSourceIdentity);
        ReleaseSlot(*slot, ReleaseThread::Audio);
    }
    if (mailbox.outcome.token.IsValid()) {
        StreamParkTokenSlot* token = ResolveStreamParkToken(
            mailbox.outcome.token,
            StreamParkTokenState::TransactionOwned);
        if (token != nullptr) {
            token->state.store(StreamParkTokenState::Published,
                               std::memory_order_release);
        }
    }
    mailbox.outcome.disposition = disposition;
    mailbox.outcome.cancelled = false;
    StreamParkMailboxState expected = StreamParkMailboxState::Reserved;
    if (mailbox.state.compare_exchange_strong(
            expected, StreamParkMailboxState::Published,
            std::memory_order_release, std::memory_order_acquire)) {
        return;
    }
    if (expected == StreamParkMailboxState::Cancelled) {
        mailbox.outcome.cancelled = true;
        mailbox.state.store(StreamParkMailboxState::Published,
                            std::memory_order_release);
    }
}

void VoicePool::AdvanceStreamParkDeadline(std::uint32_t slotIndex, Slot& slot,
                                          std::uint32_t silentFrames) {
    VoiceRenderContext& render = slot.render;
    if (!render.streamParkActive || !render.fading) {
        return;
    }
    const std::uint64_t left =
        render.fadeTotalFrames - render.fadeDoneFrames;
    render.fadeDoneFrames += std::min<std::uint64_t>(left, silentFrames);
    if (render.fadeDoneFrames >= render.fadeTotalFrames) {
        FinishStreamPark(slotIndex, &slot,
                         StreamParkDisposition::ResumeReady);
    }
}

void VoicePool::AdvanceArenaSilentStreamParks(std::uint32_t blockFrames) {
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        Slot& slot = m_slots[i];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed)) ||
            !slot.render.streamParkActive) {
            continue;
        }
        AdvanceStreamParkDeadline(i, slot, blockFrames);
    }
}

void VoicePool::GatherSnapshot(SnapshotPayload& out) const {
    std::uint32_t rendering = 0;
    const std::uint32_t reported =
        static_cast<std::uint32_t>(std::min<std::size_t>(
            m_slots.Capacity(), kSnapshotMaxVoices));
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        const Slot& slot = m_slots[i];
        // The snapshot describes the RENDERED block, so only Rendering
        // slots contribute: their render context is owned by the audio
            // side (ApplyPlay entered Rendering after the context was fully
            // built; ReleaseSlot leaves it on this same thread), which makes
        // the phase and tap reads race-free here. A Claimed slot still
        // belongs to the logic thread mid-play and rendered nothing this
        // block — it stays INACTIVE until its first block renders. The
        // acquire pairs with the play command's publication so a
        // Rendering observation also observes the initialized context.
        const bool installed = IsAudioRenderingState(slot.state.load(std::memory_order_acquire));
        const bool isRendering = installed && !slot.render.virtualized;
        if (isRendering) {
            ++rendering;
        }
        std::uint32_t observedState = kVoiceSnapshotInactive;
        if (isRendering) {
            if (slot.render.phase == SourcePhase::Active) {
                observedState = slot.render.streamRing != nullptr && !slot.render.streamGateOpen
                    ? kVoiceSnapshotPreparing : kVoiceSnapshotActive;
            } else if (slot.render.phase == SourcePhase::Draining) {
                observedState = kVoiceSnapshotDraining;
            }
        }
        // A virtual source still has a live playback path. Only the DSP
        // snapshot excludes it from the active render count and signal taps.
        const auto playbackState = installed && (slot.render.timelineGated || slot.render.waitingForRender)
            ? kVoiceSnapshotPreparing : installed && slot.render.virtualized &&
              slot.render.phase == SourcePhase::Active ? kVoiceSnapshotActive : observedState;
        slot.renderedState.store(
            (static_cast<std::uint64_t>(slot.generation.load(std::memory_order_relaxed)) << 32)
                | playbackState, std::memory_order_release);
        if (i >= reported) {
            continue;
        }
        VoiceSnapshotRow& entry = out.voices[i];
        entry.handle = i;
        if (!isRendering) {
            entry.state = kVoiceSnapshotInactive;
            entry.tapPostResample = 0.0f;
            entry.tapPostFx = 0.0f;
            entry.tapPostFilter = 0.0f;
            entry.tapPostGain = 0.0f;
            continue;
        }
        entry.state = observedState;
        entry.tapPostResample = slot.render.tapPostResample;
        entry.tapPostFx = slot.render.tapPostFx;
        entry.tapPostFilter = slot.render.tapPostFilter;
        entry.tapPostGain = slot.render.tapPostGain;
    }
    for (std::uint32_t i = m_slots.ConstructedCount(); i < reported; ++i) {
        out.voices[i] = VoiceSnapshotRow{};
        out.voices[i].handle = i;
        out.voices[i].state = kVoiceSnapshotInactive;
    }
    for (std::uint32_t i = reported; i < kSnapshotMaxVoices; ++i) {
        out.voices[i] = VoiceSnapshotRow{};
    }
    // Rendering slots only: the count matches the block this payload
    // describes, and pending (Claimed) voices become visible exactly when
    // they first render.
    out.activeVoiceCount = rendering;
    // Audio-thread-owned running total; the payload carries it so the
    // logic-side capture never reads pool internals across threads.
    out.voiceStarvedCount = m_voiceStarved;
}

std::uint32_t VoicePool::RenderedState(VnVoiceHandle handle) const noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    if (handle == 0 || index >= m_slots.size()) return kVoiceSnapshotInactive;
    const auto observed = m_slots[index].renderedState.load(std::memory_order_acquire);
    return (observed >> 32) == (handle >> 32)
        ? static_cast<std::uint32_t>(observed) : kVoiceSnapshotInactive;
}

bool VoicePool::CapturePreparedRoutingV1(VnVoiceHandle handle,
                                         PreparedRoutingV1* out,
                                         std::span<const PlaybackPathRow>* path) const noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    const auto generation = static_cast<std::uint32_t>(handle >> 32);
    if (out == nullptr || handle == 0 || index >= m_slots.size()) return false;
    const auto& slot = m_slots[index];
    const auto state = slot.state.load(std::memory_order_acquire);
    if ((state != SlotState::Prepared && state != SlotState::PreparedCommitHeld) ||
        slot.generation.load(std::memory_order_acquire) != generation) return false;
    PreparedRoutingV1 captured{};
    captured.busIndex = slot.render.busIndex;
    captured.busGeneration = slot.render.busGeneration;
    captured.sendSet = slot.render.voiceSendSet;
    if (captured.sendSet != nullptr) captured.sends = captured.sendSet->preparedRoutes;
    const auto routes = captured.SendRoutes();
    if (routes.size() != slot.render.voiceSends.size()) return false;
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < routes.size(); ++i) {
        const auto& send = slot.render.voiceSends[i];
        const auto& route = routes[i];
        if (send.active != route.active || (send.active &&
            (send.targetBusIndex != route.busIndex || send.targetBusGeneration != route.busGeneration))) return false;
        count += send.active;
    }
    if (count != slot.render.voiceSendActiveCount) return false;
    *out = captured;
    if (path != nullptr) *path = slot.render.signalPath;
    return true;
}

bool VoicePool::CanCommitPreparedRoutingMigrationV1(VnVoiceHandle handle,
    const PreparedRoutingV1& expected, const PreparedRoutingV1& next) const noexcept {
    const auto index = static_cast<std::uint32_t>(handle);
    if (handle == 0 || index >= m_slots.size() ||
        m_slots[index].state.load(std::memory_order_acquire) != SlotState::Prepared) return false;
    PreparedRoutingV1 current{};
    if (!CapturePreparedRoutingV1(handle, &current) || !(current == expected) ||
        next.busIndex == UINT32_MAX || next.busGeneration == 0) return false;
    const auto before = expected.SendRoutes();
    const auto after = next.SendRoutes();
    if (next.sendSet != expected.sendSet || before.size() != after.size()) return false;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (after[i].active || !before[i].active) {
            if (!(after[i] == before[i])) return false;
        } else if (after[i].busIndex != before[i].busIndex ||
            after[i].busGeneration != before[i].busGeneration ||
            after[i].slot != before[i].slot || after[i].incarnation != before[i].incarnation) return false;
    }
    return true;
}

void VoicePool::CommitPreparedRoutingMigrationV1(VnVoiceHandle handle,
    const PreparedRoutingV1& expected, const PreparedRoutingV1& next) noexcept {
    if (!CanCommitPreparedRoutingMigrationV1(handle, expected, next)) return;
    assert(CanCommitPreparedRoutingMigrationV1(handle, expected, next));
    auto& render = m_slots[static_cast<std::uint32_t>(handle)].render;
    render.busIndex = next.busIndex;
    render.busGeneration = next.busGeneration;
    const auto before = expected.SendRoutes();
    const auto after = next.SendRoutes();
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (before[i].active && !after[i].active) {
            assert(render.voiceSendActiveCount != 0);
            render.voiceSends[i] = {};
            --render.voiceSendActiveCount;
        }
    }
    if (render.voiceSendSet != nullptr) render.voiceSendSet->preparedRoutes = next.sends;

}

void VoicePool::AudioDiscardLimiterGainReduction(std::uint64_t epoch) {
    if (m_deferredJobCount != 0) return;
    for (auto& slot : m_slots) {
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
        auto& render = slot.render;
        for (std::uint32_t s = 0; s < render.fxSlotCount; ++s) {
            if (render.fxSlotEffectRef[s].type != VN_EFFECT_LIMITER ||
                render.fxSlots[s].state == nullptr) continue;
            auto& state = *static_cast<LimiterState*>(render.fxSlots[s].state);
            if (state.gainReduction.renderEpoch == epoch) LimiterFinishRender(state, 0, 0);
        }
    }
}

bool VoicePool::AudioReadLimiterGainReduction(VnVoiceHandle handle, std::uint32_t effectSlot,
    const EffectInstanceRef& expected, std::uint64_t epoch,
    std::uint64_t sourceFrameBegin, LimiterGainReduction& out) {
    out = {};
    if (m_deferredJobCount != 0) return false;
    Slot* slot = SlotFor(handle);
    if (slot == nullptr || !IsAudioRenderingState(slot->state.load(std::memory_order_relaxed)) ||
        effectSlot >= slot->render.fxSlotCount) return false;
    return CopyLimiterGainReduction(slot->render.fxSlots[effectSlot],
        slot->render.fxSlotEffectRef[effectSlot], expected, epoch, sourceFrameBegin, out);
}

VoiceRenderContext* VoicePool::Resolve(VnVoiceHandle handle) {
    Slot* slot = SlotFor(handle);
    return slot != nullptr ? &slot->render : nullptr;
}

std::uint32_t VoicePool::OccupiedRenderCount() const noexcept {
    if (!m_renderSeats.Capacity()) return ActiveCount();
    std::uint32_t count = 0;
    for (const auto& seat : m_renderSeats) count += SeatOwner(seat) != 0;
    return count;
}

std::uint32_t VoicePool::ActiveCount() const {
    std::uint32_t count = 0;
    if (m_renderSeats.Capacity()) {
        for (const auto& seat : m_renderSeats) {
            auto owner = SeatOwner(seat);
            if (owner && DynamicStatus(owner) == DynamicState::Queued) {
                owner = seat.current.load(std::memory_order_acquire);
                if (!IsAlive(owner)) continue;
            }
            if (owner && m_slots[static_cast<std::uint32_t>(owner)].elapsed.load(
                    std::memory_order_acquire) == Elapsed::Live) ++count;
        }
        return count;
    }
    for (const Slot& slot : m_slots) {
        // Relaxed: this is an observational counter (snapshot/high-water
        // accounting), not a synchronization point.
        if (slot.state.load(std::memory_order_relaxed) != SlotState::Free &&
            !slot.clockOnly.load(std::memory_order_acquire)) {
            ++count;
        }
    }
    return count;
}

VoicePool::Slot* VoicePool::SlotFor(VnVoiceHandle handle) {
    // Out-of-range slot, freed slot, and generation mismatch are treated
    // identically: the handle is stale. Callers on the logic thread get
    // an ADVISORY answer — the voice can end on the audio thread right
    // after this returns; the acquire loads only guarantee a coherent
    // reading of the two liveness fields, and the check-then-act window
    // is closed by the audio side treating dead handles as no-ops.
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(handle);
    const std::uint32_t generation =
        static_cast<std::uint32_t>(handle >> 32);
    if (slotIndex >= m_slots.size()) {
        return nullptr;
    }
    Slot& slot = m_slots[slotIndex];
    const SlotState state = slot.state.load(std::memory_order_acquire);
    // A quarantined slot is as unreachable as a freed one, and for a stronger
    // reason: its render context may have a writer this thread cannot see, so
    // resolving a handle to it would hand that context to a caller. The
    // generation bump at quarantine already makes every outstanding handle
    // mismatch; this keeps that true even across a generation wrap.
    if (state == SlotState::Free || state == SlotState::Quarantined ||
        state == SlotState::PreparedCommitHeld ||
        state == SlotState::CommandInstallHeld || state == SlotState::ReleaseHeld ||
        slot.generation.load(std::memory_order_acquire) != generation) {
        return nullptr;
    }
    return &slot;
}

VoicePool::Slot* VoicePool::SlotForCommandMetadata(VnVoiceHandle handle) {
    const auto* proof = m_commandMetadataProof;
    if (proof != nullptr && proof->Valid() && proof->pool_ == this && proof->begun_ &&
        proof->source_->Valid()) {
        const auto token = proof->source_->Token();
        if (static_cast<std::uint32_t>(handle) == token.renderSlot &&
            static_cast<std::uint32_t>(handle >> 32) == token.renderGeneration &&
            proof->slot_->state.load(std::memory_order_acquire) == SlotState::CommandInstallHeld)
            return proof->slot_;
    }
    return SlotFor(handle);
}

#if HARKEN_ENGINE_DEV
void VoicePool::NoteMonitorVoiceRetired(VnVoiceHandle publicHandle) noexcept {
    if (publicHandle == 0 || !harken::monitor::AudioLiveArmed()) {
        return;
    }
    const std::uint64_t publicGeneration =
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(publicHandle >> 32));
    harken::monitor::NoteExactInstanceRetired(
        VN_MONITOR_TAP_VOICE_PRE_CHAIN, publicHandle, publicGeneration);
    harken::monitor::NoteExactInstanceRetired(
        VN_MONITOR_TAP_VOICE_POST_CHAIN, publicHandle, publicGeneration);
}
#endif

void VoicePool::ReleaseSlot(Slot& slot, ReleaseThread thread) {
    RetireDynamic(slot);
    ReleaseEffectChainTransition(slot, thread);
    ReleaseVoiceSendSet(slot.render);
    ClearFirstOutput(slot);
    const bool nativeFinished = FinishNativeVariableStart(slot, false);
    assert(nativeFinished);
    (void)nativeFinished;
#if defined(HARKEN_TEST_VOICE_RELEASE_HOOK)
    if (slot.state.load(std::memory_order_acquire) == SlotState::ReleaseHeld) {
        if (const auto hook = m_releaseHeldHookForTest.exchange(nullptr, std::memory_order_acq_rel))
            hook(m_releaseHeldContextForTest.load(std::memory_order_relaxed));
    }
#endif
    // Bypass paths have an explicit cancellation result, never inferred EOF.
    if (slot.render.sourceTerminal != nullptr &&
        slot.render.sourceTerminal->completedSequence.load(std::memory_order_relaxed) == 0) {
        slot.render.sourceTerminal->bypassResult.store(
            slot.render.streamParkActive ? SourceTerminalKind::Parked : SourceTerminalKind::Cancelled,
            std::memory_order_release);
    }
    slot.render.sourceTerminal = nullptr;
    slot.render.sourceTerminalToken = {};
#if HARKEN_ENGINE_DEV
    slot.monitorPublicHandle.store(0, std::memory_order_relaxed);
#endif
    if (slot.render.mediaDecoder != nullptr) {
        slot.render.mediaDecoder->Retire();
        slot.render.mediaDecoder = nullptr;
    }
    if (slot.render.pcm.useCount != nullptr) {
        slot.render.pcm.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (slot.render.streamRing != nullptr) {
        // Give the stream slot back without touching any logic-side
        // structure: Retired is the audio thread's entire contact surface.
        // The release store publishes this thread's final ring reads (the
        // consumed read index) to the streaming thread, which detaches the
        // slot and returns it to Free.
        slot.render.streamRing->Retire();
        slot.render.streamRing = nullptr;
    }
    slot.streamRingToken.store(0, std::memory_order_release);
    // Retire every effect the voice still holds so the logic side reclaims the
    // pooled instances — otherwise a voice ending with effects installed would
    // leak them (the audio thread never frees). Cleared slots already read as
    // empty here, so only live installs are retired.
    for (std::uint32_t s = 0; s < slot.render.fxSlotCount; ++s) {
        if (slot.render.fxSlotEffectRef[s].type != kEffectTypeNone) {
            if (thread == ReleaseThread::Audio) {
                const bool retired = m_effectBank.Retire(slot.render.fxSlotEffectRef[s]);
                assert(retired && "effect retirement lane must hold every assigned row");
                (void)retired;
            } else {
                // ReleaseHeld excludes readers of this slot. Logic must not
                // become a second producer of the audio retirement ring.
                m_effectBank.Recycle(slot.render.fxSlotEffectRef[s]);
            }
            slot.render.fxSlotEffectRef[s] = EffectInstanceRef{};
        }
    }
    // Generation bumps first, then Free publishes with release. A logic-
    // side reader between the two stores sees a generation mismatch;
    // after both, a Free slot — either way the handle classifies as
    // stale, so the store order is benign for liveness. The release on
    // the state store is what hands this slot's render memory back to
    // the logic thread (paired with the acquire in the free-slot scan).
    std::uint32_t next =
        slot.generation.load(std::memory_order_relaxed) + 1;
    if (next == 0) {
        // Generation 0 would let slot 0 mint handle 0; skipping it keeps
        // "handle 0 is never valid" structural across wraparound.
        next = 1;
    }
    PublishRelease(slot);
    slot.generation.store(next, std::memory_order_relaxed);
    CompleteOriginalSourceBodyDisposition(slot);
    slot.clockOnly.store(false, std::memory_order_relaxed);
    slot.state.store(SlotState::Free, std::memory_order_release);
    m_completed.fetch_add(1, std::memory_order_relaxed);
}

} // namespace harken
