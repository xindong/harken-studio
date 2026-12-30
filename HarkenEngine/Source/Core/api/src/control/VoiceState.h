#pragma once

#include "../EngineFrontierOwnerLedger.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MeterBlockRing.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/SourceCursorMirror.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/param/EmitterTable.h"
#include "harken/param/ParamSystem.h"
#include "harken/param/Spatializer.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace harken {
// Logic-side mirror of one voice->bus send slot: whether it is active, the
// dense target bus index, and the last-set level. It mirrors the audio-thread
// send state so a park can capture a voice's sends, a pending start can stage
// them, and a return can replay them. Bus destruction removes tombstoned
// targets from every live, pending, and parked mirror before replay. Levels
// replay as a snap (a returned voice starts fresh at its virtual offset).
// Logic thread only.


// Staging for a voice whose start was deferred — by a steal (the pool was
// full when the raw voice start was requested, so a victim was told to stop and this voice
// waits for the freed slot), by a resolved container onset delay (the play
// is fully resolved but its start is due at a later frame), or by a staged
// install that waits for its caller's explicit commit. The record holds
// everything needed to issue the compiled play once its gates open, plus any
// per-voice state the caller set while the voice was pending — all applied at
// start so the deferred voice behaves as if it had started at its intended
// moment. One record per ledger slot; `active` marks the slots currently
// pending. Logic thread only.
struct PendingStartRecord {
    bool active = false;
    VnVoiceHandle publicHandle = 0;
    // Frame-clock gate for an onset-deferred start: the start is not issued
    // before the logic frame clock reaches this frame (0 = no time gate, the
    // steal-deferred case). Set from the resolved container path's summed
    // effective delay, tick-quantized by the same ms-to-frames arithmetic as
    // delayed Action Steps.
    std::uint64_t dueFrame = 0;
    // A staged install holds the record out of the deferred-start service
    // entirely: the caller is still installing per-voice state, and only its
    // explicit commit may publish the start. Cleared by that commit; a
    // rejected commit restores it, so a refusal leaves the install exactly as
    // it was and the deferred pass never starts a voice behind the caller's
    // back.
    bool stagedInstall = false;

    // Compiled play inputs.
    bool isStream = false;
    PCMView view;                       // PCM source (isStream == false)
    VnSoundId soundId{};              // registered PCM or stream Sound id
    std::uint64_t loopStartFrame = 0;
    std::uint64_t loopEndFrame = 0;
    std::uint32_t loopCount = 1;
    float baseVolumeDb = 0.0f;
    float outputBusVolumeDb = 0.0f;
    double ratio = 1.0;
    // Selected once from source and mix facts at play acceptance. Deferred
    // start, parking, and return inherit it; pitch updates never reselect it.
    ResampleProfile resampleProfile =
        ResampleProfile::LegacyCompatibility;
    std::uint32_t busIndex = 0;
    std::uint32_t busGeneration = 0;
    bool spatialized = false;
    SpatialSourceState source;
    std::uint32_t priority = 128;
    VnEmitterHandle emitterHandle = 0;  // emitter to attach at deferred start
    VnSoundId originPlayable{};       // Sound id named by a raw start or an Action
                                        // Step; the key matched by a stop Step
    bool heldPcmRef = false;            // a use-count reference held while pending
    // Stream source (isStream == true): the registration pinned against
    // unregistration while pending, released at start or cancel.
    std::uint32_t streamFileIndex = 0;
    StreamManager::StreamFacts streamFacts{};
    bool heldStreamRef = false;
    // A stream-slot reservation (Engine::pendingStreamReservations) is held for
    // this pending stream start until it claims a slot or is cancelled.
    bool heldStreamReservation = false;

    // Per-voice state staged while pending, replayed at start.
    bool hasVolume = false;
    float volumeDb = 0.0f;
    bool hasPitch = false;
    double pitchRatio = 1.0;
    bool hasPosition = false;
    float setPosX = 0.0f;
    float setPosY = 0.0f;
    float setPosZ = 0.0f;
    bool hasAttenuation = false;
    VnAttenuationId attenuationId{};
    std::uint64_t attenuationGeneration = 0;
    bool hasDistanceScale = false;
    float distanceScale = 1.0f;
    bool hasSpatializationMix = false;
    float spatializationMix = 1.0f;
    bool hasPan = false;
    float pan = 0.0f;
    bool hasWidth = false;
    float width = 0.0f;
    bool hasLowpass = false;
    float lowpassCutoffHz = 0.0f;
    float lowpassQ = kToneDefaultQ;
    std::uint32_t lowpassRampMs = 0;
    bool hasHighpass = false;
    float highpassCutoffHz = 0.0f;
    float highpassQ = kToneDefaultQ;
    std::uint32_t highpassRampMs = 0;
    struct StagedEffect {
        EffectObjectIdentity identity{};
        bool set = false;
        bool ownsInstance = false;
        std::uint32_t type = 0;      // VnEffectType
        std::uint32_t poolIndex = 0; // acquired+configured instance
        std::uint64_t poolGeneration = 0;
        // Committed parameter values in canonical per-type index order, mirrored
        // as they are set so a directly-parked deferred voice can reconstruct the
        // effect on return without reading the (recycled) instance state.
        std::array<float, kMaxEffectParamCount> params{};
    };
    std::array<StagedEffect, kMaxFxSlotsPerVoice> effects{};
    std::array<EffectParamTargetStore::PreparedSeedToken,
               kMaxFxSlotsPerVoice>
        preparedSeedTokens{};
    VnVoiceHandle preparedSeedRenderHandle = 0;
    bool effectSeedsPrepared = false;
    // Per-slot bypass target, staged independent of the effect install so it
    // persists across a clear and applies to a slot bypassed while empty —
    // matching the live/parked per-slot bypass. Applied at the deferred start
    // before the effect installs (an empty slot settles directly to the target;
    // a later install keeps the settled mix, so no wet block leaks).
    std::array<bool, kMaxFxSlotsPerVoice> effectBypass{};
    bool hasTonePreset = false;
    VoiceTonePreset tonePreset{};
    // Per-voice Sends staged while pending; one prepared set is adopted at
    // the deferred start without per-Send commands. A voice receives
    // nothing, so sends never create a cycle and need no re-validation here.
    VoiceSendConfigs voiceSends{};
    PreparedVoiceSends preparedSends{};

    // The resolved attachment set PINNED at play acceptance:
    // identities, never curve copies, so a Replace between acceptance and onset is live and the
    // first audible block uses the new curve. Attaching or detaching
    // after acceptance does not alter this set. At onset the pinned
    // entries instantiate on the new voice and their resolved initial
    // targets publish in the SAME admitted batch as the start command.
    struct PinnedBinding {
        VnObjectId bindingId{};
        VnObjectId attachmentObjectId{};
    };
    std::vector<PinnedBinding> pinnedBindings;
    std::uint32_t pinnedBindingCount = 0;
    std::vector<ParamSystem::PreparedBindingToken> preparedBindings;
    std::shared_ptr<const std::vector<VnBindingId>> recipeBindingStorage;
    std::span<const VnBindingId> recipeBindingIds{};
    std::uint32_t recipeBindingCount = 0;
    // Worst-case publication demand reserved at acceptance for the pinned
    // set's unique targets (section 10.4 moved to the earliest failure
    // point): the onset's instance binds consume it (release-then-regrow,
    // net zero), a cancel releases it, and a direct park transfers it to
    // the ParkRecord's hold — so the onset itself can no longer fail the
    // capacity gate.
    std::uint32_t pinnedReservedTargets = 0;

    void Reset() { *this = PendingStartRecord{}; }
};

// The logic-side facts needed to reconstruct a voice's Play — retained per
// Render slot at start for PCM audibility return and M9 stream pressure
// waiting. Cleared when a slot's voice ends. Logic thread only.
struct VoicePlayFacts {
    // A resident source retains its original completion receiver and bindings.
    bool timelineSource = false;
    bool canVirtualize = false;
    bool canWaitForStream = false;
    // Keep the reason on the source generation. Authored constraints do
    // not change while it is alive. Live taps and inserts are checked again
    // at each audibility decision.
    enum class ElapsedPolicy : std::uint8_t {
        Disabled, UnsupportedSource, Music, Synchronized, Insert, NoReturnWindow, ShortStreamBuffer, Eligible
    };
    ElapsedPolicy elapsedPolicy = ElapsedPolicy::Disabled;
    bool AllowsElapsedPark() const noexcept { return elapsedPolicy == ElapsedPolicy::Eligible; }
    std::uint32_t dynamicFrameLimit = 0;
    bool CanBufferReturn(const EngineConfig& config, double pitch,
                         std::uint32_t installedFrames = 0) const noexcept {
        const auto scale = double(sourceSampleRate) / config.mixRate.SampleRate();
        // Fixed legacy rings reserve a full extra block before detaching.
        if (!dynamicFrameLimit)
            return StreamReadWindow(pitch * scale, config.blockFrames, 2) <= std::bit_ceil(config.streamRingFrames);
        const auto limit = installedFrames ? std::min(installedFrames, dynamicFrameLimit) : dynamicFrameLimit;
        return StreamReadWindow(pitch * scale, config.blockFrames) <= limit;
    }
    static std::uint32_t PlanStreamWindow(const EngineConfig& config, std::uint32_t rate,
                                          std::uint32_t limit, double pitch) noexcept {
        if (!config.dynamicVoiceScheduling || !limit) return 0;
        const auto scale = double(rate) / config.mixRate.SampleRate();
        if (StreamReadWindow(pitch * scale, config.blockFrames) > limit) return 0;
        // Leave headroom for a live change to 4x. A later cold preparation
        // also accounts for the current resolved rate if it is higher.
        const auto desired = StreamReadWindow(std::max(4.0, pitch) * scale, config.blockFrames, 2);
        return static_cast<std::uint32_t>(std::min<double>(limit, desired));
    }
    std::uint32_t DynamicWindowFrames(const EngineConfig& config, double pitch) const noexcept {
        return PlanStreamWindow(config, sourceSampleRate, dynamicFrameLimit, pitch);
    }
    void SetElapsedPolicy(const EngineConfig& config, bool streamed, std::uint64_t frames,
                          bool music, bool synchronized, bool hasInsert) noexcept {
        if (!config.elapsedVoiceParkEnabled) elapsedPolicy = ElapsedPolicy::Disabled;
        else if (music) elapsedPolicy = ElapsedPolicy::Music;
        else if (synchronized) elapsedPolicy = ElapsedPolicy::Synchronized;
        else if (hasInsert) elapsedPolicy = ElapsedPolicy::Insert;
        else if (!frames || resampleProfile != ResampleProfile::LegacyCompatibility)
            elapsedPolicy = ElapsedPolicy::UnsupportedSource;
        else if (streamed && !config.streamReturnWindowFrames) elapsedPolicy = ElapsedPolicy::NoReturnWindow;
        else if (streamed && !CanBufferReturn(config, basePitchRatio)) elapsedPolicy = ElapsedPolicy::ShortStreamBuffer;
        else elapsedPolicy = ElapsedPolicy::Eligible;
    }
    bool belowThreshold = false;
    bool resourcePressure = false;
    bool virtualReported = false;
    bool valid = false;
    VnVoiceHandle renderHandle = 0;
    VnSoundId originPlayable{};   // the Sound id the play named
    VnSoundId leaf{};             // registered PCM or stream Sound id
    bool isStream = false;
    PCMView view;                   // PCM source (isStream == false)
    std::uint32_t streamFileIndex = 0;
    std::uint32_t busIndex = 0;
    std::uint32_t busGeneration = 0;
    std::uint64_t loopStartFrame = 0;
    std::uint64_t loopEndFrame = 0;
    std::uint32_t loopCount = 0;    // immutable authored pass count
    bool hasExitMarker = false;
    std::uint64_t exitMarkerSourceFrame = 0;
    float baseVolumeDb = 0.0f;
    float outputBusVolumeDb = 0.0f;
    double basePitchRatio = 1.0;
    // Immutable processing contract retained across Render slot lifetimes.
    ResampleProfile resampleProfile =
        ResampleProfile::LegacyCompatibility;
    std::uint32_t sourceSampleRate = 0;
    std::uint64_t sourceFrameCount = 0; // for virtual one-shot end
    std::uint32_t priority = 128;       // steal priority, for return-time steal
    bool hasTonePreset = false;
    VoiceTonePreset tonePreset{};
    std::shared_ptr<const std::vector<VnBindingId>> recipeBindingStorage;
    std::span<const VnBindingId> recipeBindingIds{};
    std::uint32_t recipeBindingCount = 0;
};

// Logic-owned observation data. Extended paths retain their backing across slot reuse.
struct EnginePlaybackPathStorage {
    std::uint64_t voiceInstance = 0;
    VnObjectId soundId{};
    VnObjectId outputBusId{};
    std::uint32_t pathRowCount = 0;
    std::uint32_t allocatedPathRows = 0;
    PlaybackPathRow firstPathRow{};
    std::unique_ptr<PlaybackPathRow[]> pathRows;
    std::uint32_t sendCount = 0;
    std::vector<TimelineVoiceSendInstall> sends;

    bool PreparePath(std::size_t count, std::size_t sendRows = 0) noexcept {
        if (memguard::IsAudioTagged() || count > UINT32_MAX) return false;
        try {
            sends.resize(sendRows);
            if (count <= 1 || count <= allocatedPathRows) return true;
            detail::LogicAllocCheckpoint(detail::LogicAllocSite::PlaybackPathStorage);
            const auto capacity = std::max(count, static_cast<std::size_t>(kPlaybackPathRowCapacity));
            auto next = std::make_unique<PlaybackPathRow[]>(capacity);
            if (pathRowCount > 1) std::copy_n(pathRows.get(), pathRowCount, next.get());
            pathRows = std::move(next);
            allocatedPathRows = static_cast<std::uint32_t>(capacity);
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return false;
        }
        return true;
    }

    void AssignPath(std::span<const PlaybackPathRow> rows) noexcept {
        assert(rows.size() <= 1 || (pathRows && rows.size() <= allocatedPathRows));
        pathRowCount = static_cast<std::uint32_t>(rows.size());
        if (pathRowCount == 1) firstPathRow = rows.front();
        if (pathRowCount > 1) std::copy(rows.begin(), rows.end(), pathRows.get());
    }

    std::span<const PlaybackPathRow> Rows() const noexcept {
        return {pathRowCount > 1 ? pathRows.get() : &firstPathRow, pathRowCount};
    }

    PlaybackPathObservation Capture() const noexcept {
        PlaybackPathObservation observation{};
        observation.voiceInstance = voiceInstance;
        observation.soundId = soundId;
        observation.outputBusId = outputBusId;
        const auto rows = Rows();
        if (rows.size() <= kPlaybackPathRowCapacity) {
            observation.path.rowCount = pathRowCount;
            std::copy(rows.begin(), rows.end(), observation.path.rows);
        } else {
            observation.extended = rows;
        }
        observation.sendCount = sendCount;
        observation.sends = std::span<const TimelineVoiceSendInstall>(sends).first(sendCount);
        return observation;
    }
};

// A parked voice's full replay + timeline state, indexed by ledger slot (like
// pendingStarts). Holds the play facts, the captured spatial + parameter state
// re-applied on return, and the frozen non-spatial audibility contribution.
// PCM parking advances virtualCursor. Stream waiting keeps an exact feed
// frontier in streamResumeFrame; a professional park token additionally owns
// the audible resampler state. Logic thread only.
// One voice-effect slot's configuration captured at park and re-staged on
// return: the type, its committed parameters, and its bypass. Re-staging
// acquires a fresh pool instance (clean DSP state - the spec's "fresh start at
// the virtual offset"), so only the configuration, never the internal filter/
// delay memory, is carried across a park.
struct CapturedEffect {
    EffectObjectIdentity identity{};
    std::uint32_t slot = 0;
    std::uint32_t type = kEffectTypeNone;
    std::array<float, kMaxEffectParamCount> params{};
};

struct ParkRecord {
    enum class State : std::uint8_t {
        PcmResumeReady = 0,
        StreamAckPending = 1,
        StreamResumeReady = 2
    };

    bool active = false;
    State state = State::PcmResumeReady;
    VoicePlayFacts facts;
    std::uint64_t streamResumeFrame = 0; // exact producer feed frontier for a
                                         // professional token; legacy restart
                                         // checkpoint otherwise
    double virtualCursor = 0.0;         // source frames, fractional accumulate
    std::uint64_t lastAdvanceFrame = 0; // service frame of the last virtual
                                        // timeline advance
    double resolvedPitchCents = 0.0;    // pitch cents at park EXCLUDING the
                                        // definition-backed instance term
                                        // (base + API-direct + raw-binding
                                        // contributions); adjusted by
                                        // API-direct deltas while parked
    double resolvedPitchRatio = 1.0;    // wire-clamped ratio of the cents
                                        // above PLUS the live instance pitch
                                        // term — recomputed each tick so the
                                        // virtual cursor advances at the
                                        // CURRENT resolved pitch (section 5.6)
    std::uint32_t loopsRemaining = 0;   // finite-loop passes left (0 = n/a)
    double frozenNonSpatialDb = 0.0f;    // metricAtPark - attenuationAtPark -
                                        // instance volume term at park (the
                                        // frozen non-instance remainder)
    // Live definition-backed contribution terms, re-evaluated every tick
    // from bindingInstances against the current definition revisions and
    // current scoped Variable values (section 5.6): the volume term feeds
    // the parked audibility metric, the pitch term the virtual cursor.
    double instanceVolumeDb = 0.0f;
    double instancePitchCents = 0.0;
    VnEmitterHandle stateEmitter = 0;
    Spatializer::SpatialVoiceState spatial;
    std::vector<ParamSystem::ApiDirectState> apiDirect;
    // Raw (definition-less) curve-copy bindings — the M1 engine-internal
    // wiring, unchanged. The public system's instances are NOT here.
    std::vector<ParamSystem::BindingState> bindings;
    // Binding instance IDENTITIES (bindingId + attachment identity),
    // never curve copies — the section-5.6 amendment of the M3 frozen-
    // copy shape. Return re-applies them by identity, so a replaced
    // curve is live on the returned voice's first block.
    std::vector<ParamSystem::InstanceState> bindingInstances;
    std::vector<ParamSystem::PreparedBindingToken> preparedBindings;
    // Section-10.4 worst-case demand HELD while parked: the instance
    // entries leave the parameter table at park (their identities live
    // above), but a parked logical voice still owns its instances, so
    // their unique-target demand stays reserved here — released when the
    // parked voice ends, consumed by the return's re-binds (which grow
    // back into exactly this room, so a return's instance re-application
    // cannot fail the capacity gate). A detach while parked leaves the
    // hold conservatively high until return or end.
    std::uint32_t instanceReservedTargets = 0;
    std::vector<CapturedEffect> effects; // voice-effect config re-staged on return
    // Fresh effect instances pre-acquired before a return publishes a steal
    // claim. They remain logic-owned until the exact claimed Render slot is
    // available, then transfer to the returned voice's command batch.
    std::array<EffectInstanceRef, kMaxFxSlotsPerVoice> returnEffectRefs{};
    std::array<EffectParamTargetStore::PreparedSeedToken,
               kMaxFxSlotsPerVoice>
        returnSeedTokens{};
    std::uint32_t returnEffectCount = 0;
    VnVoiceHandle returnPreparedRenderHandle = 0;
    bool returnEffectsPrepared = false;
    std::shared_ptr<const std::vector<VnBindingId>> recipeBindingStorage;
    std::span<const VnBindingId> recipeBindingIds{};
    std::uint32_t recipeBindingCount = 0;
    // The render handle the voice held at park. Effect-parameter binding apply-
    // instances (VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) keep their pool slots across
    // the park as a held reservation, still keyed by this stale handle; the
    // return retargets them to the fresh render slot by it, and a park-end
    // reclaims them by it. Set at every park; a harmless no-op for a voice that
    // held no effect-parameter binding (no instance rows match it).
    VnVoiceHandle parkedRenderHandle = 0;
    // Per-slot bypass target, captured independent of the effects list so it
    // persists across a park exactly as the live per-slot bypass does — a slot
    // bypassed while empty stays bypassed when an effect is later installed into
    // it (whether that install is live, staged, or on a parked voice).
    std::array<bool, kMaxFxSlotsPerVoice> effectBypass{};
    // Per-voice sends captured at park and re-applied on return (each active
    // slot re-issues a set-voice-send). Bus destruction clears captured slots
    // that target its tombstoned cascade before a return can replay them.
    VoiceSendConfigs voiceSends{};
    PreparedVoiceSends preparedSends{};
    bool heldPcmRef = false;            // a PCM use-count ref held while parked
    bool heldStreamRef = false;
    std::uint64_t streamParkRequestSequence = 0;
    StreamParkTokenRef streamParkToken{};
};
} // namespace harken
