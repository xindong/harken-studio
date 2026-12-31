#include <harken/HarkenDevelopment.h>
#include "harken/core/PreviewEffectChain.h"

#include "HarkenApiInternal.h"
#include "PreviewMusicProject.h"
#include "TimelineControl.h"
#include "Engine.h"
#include "container/MusicRuntime.h"
#include "schedule/TimelineWorker.h"
#include "ProjectGenerationTransaction.h"
#include "MonitorRequestObservation.h"

#include <cstdint>

#if !defined(HARKEN_DEVELOPMENT_PREVIEW)
#error "HARKEN_DEVELOPMENT_PREVIEW must be defined to 1 or 0"
#endif

namespace {

constexpr bool kGateOpen = HARKEN_DEVELOPMENT_PREVIEW != 0;
constexpr std::uint64_t kPreviewHandleTag = std::uint64_t{1} << 63;

bool ValidKind(std::uint32_t kind) noexcept {
    return kind <= VN_PREVIEW_PLAYABLE_KIND_SEGMENT;
}

harken::PlayableKindV1 ToKind(std::uint32_t kind) noexcept {
    return static_cast<harken::PlayableKindV1>(kind);
}

unsigned MonitorContentKind(std::uint32_t kind) noexcept {
    switch (kind) {
        case VN_PREVIEW_PLAYABLE_KIND_SOUND: return VN_MONITOR_CONTENT_SOUND;
        case VN_PREVIEW_PLAYABLE_KIND_CONTAINER: return VN_MONITOR_CONTENT_CONTAINER;
        case VN_PREVIEW_PLAYABLE_KIND_TRACK: return VN_MONITOR_CONTENT_TRACK;
        case VN_PREVIEW_PLAYABLE_KIND_SEGMENT: return VN_MONITOR_CONTENT_SEGMENT;
        default: return VN_MONITOR_CONTENT_UNKNOWN;
    }
}

VnPreviewPlayableHandle ToPreviewHandle(
    harken::PlayableInstanceHandle handle) noexcept {
    return handle | kPreviewHandleTag;
}

bool ToInternalHandle(VnPreviewPlayableHandle handle,
                      harken::PlayableInstanceHandle* out) noexcept {
    if (out == nullptr || (handle & kPreviewHandleTag) == 0) {
        return false;
    }
    const std::uint64_t internal = handle & ~kPreviewHandleTag;
    if (internal == 0) {
        return false;
    }
    *out = internal;
    return true;
}

VnPreviewResult MapStart(harken::PlayableStartStatus status) noexcept {
    switch (status) {
        case harken::PlayableStartStatus::Accepted:
            return VN_PREVIEW_OK;
        case harken::PlayableStartStatus::InvalidInput:
            return VN_PREVIEW_INVALID_ARG;
        case harken::PlayableStartStatus::UnknownPlayable:
        case harken::PlayableStartStatus::MediaMismatch:
            return VN_PREVIEW_UNKNOWN_ID;
        case harken::PlayableStartStatus::Capacity:
            return VN_PREVIEW_NO_VOICE;
        case harken::PlayableStartStatus::Backpressure:
            return VN_PREVIEW_BACKPRESSURE;
        case harken::PlayableStartStatus::CapabilityUnavailable:
            return VN_PREVIEW_NOT_SUPPORTED;
        case harken::PlayableStartStatus::OutOfMemory:
        case harken::PlayableStartStatus::RuntimeRecreateRequired:
        case harken::PlayableStartStatus::NotInitialized:
            return VN_PREVIEW_HOST_ERROR;
        case harken::PlayableStartStatus::GenerationConflict:
            return VN_PREVIEW_REVISION_CONFLICT;
    }
    return VN_PREVIEW_HOST_ERROR;
}

VnPreviewResult MapControl(harken::PlayableControlStatus status) noexcept {
    switch (status) {
        case harken::PlayableControlStatus::Ok:
            return VN_PREVIEW_OK;
        case harken::PlayableControlStatus::InvalidHandle:
            return VN_PREVIEW_UNKNOWN_HANDLE;
        case harken::PlayableControlStatus::StaleHandle:
            return VN_PREVIEW_STALE_HANDLE;
        case harken::PlayableControlStatus::Backpressure:
            return VN_PREVIEW_BACKPRESSURE;
        case harken::PlayableControlStatus::NotInitialized:
            return VN_PREVIEW_HOST_ERROR;
    }
    return VN_PREVIEW_HOST_ERROR;
}

VnPreviewResult MapReset(harken::PlayableResetStatus status) noexcept {
    switch (status) {
        case harken::PlayableResetStatus::Ok:
            return VN_PREVIEW_OK;
        case harken::PlayableResetStatus::InvalidInput:
            return VN_PREVIEW_INVALID_ARG;
        case harken::PlayableResetStatus::UnknownPlayable:
            return VN_PREVIEW_UNKNOWN_ID;
        case harken::PlayableResetStatus::Backpressure:
            return VN_PREVIEW_BACKPRESSURE;
        case harken::PlayableResetStatus::CapabilityUnavailable:
            return VN_PREVIEW_NOT_SUPPORTED;
        case harken::PlayableResetStatus::RuntimeRecreateRequired:
        case harken::PlayableResetStatus::NotInitialized:
            return VN_PREVIEW_HOST_ERROR;
    }
    return VN_PREVIEW_HOST_ERROR;
}

}

extern "C" {

VnResult VnPreview_SetVoiceEffectChain(uint64_t voiceInstance,
    const VnPreviewVoiceEffectChainV1* chain) {
    if (!kGateOpen) return VN_NOT_INITIALIZED;
    if (chain == nullptr || chain->structSize != sizeof(*chain) ||
        chain->entryCount > VN_PREVIEW_EFFECT_CHAIN_CAPACITY) return VN_INVALID_ARG;
    std::array<harken::PreviewEffectChainEntry, VN_PREVIEW_EFFECT_CHAIN_CAPACITY> entries{};
    for (std::uint32_t i = 0; i < chain->entryCount; ++i) {
        const auto& source = chain->entries[i];
        if (source.bypass > 1) return VN_INVALID_ARG;
        entries[i] = {source.effectId, source.effectType, source.bypass != 0,
            source.ceilingDb, source.releaseMs};
    }
    return harken::SetPreviewVoiceEffectChain(voiceInstance, {entries.data(), chain->entryCount});
}



VnPreviewResult VnPreview_CapturePlaybackPaths(
    VnPreviewPlaybackPathV1* outPaths, uint32_t capacity, uint32_t* requiredCount) {
    if (requiredCount != nullptr) *requiredCount = 0;
    if (!kGateOpen) return VN_PREVIEW_DEVELOPMENT_API_DISABLED;
    if (requiredCount == nullptr || (capacity != 0 && outPaths == nullptr))
        return VN_PREVIEW_INVALID_ARG;
    static_assert(VN_PREVIEW_PATH_ROW_CAPACITY == harken::kPlaybackPathRowCapacity);
    struct Capture {
        VnPreviewPlaybackPathV1* paths;
        uint32_t capacity;
        uint32_t count;
        bool overflow = false;
    } capture{outPaths, capacity, 0};
    const bool available = harken::ObserveCurrentPlaybackPaths(
        [](const harken::PlaybackPathObservation& source, void* context) {
            auto& result = *static_cast<Capture*>(context);
            const uint32_t index = result.count++;
            if (source.sendCount > VN_PREVIEW_PATH_SEND_CAPACITY ||
                source.Rows().size() > VN_PREVIEW_PATH_ROW_CAPACITY) {
                result.overflow = true;
                return;
            }
            if (index >= result.capacity) return;
            auto& path = result.paths[index];
            path = {};
            path.structSize = sizeof(path);
            path.voiceInstance = source.voiceInstance;
            path.soundId = source.soundId;
            path.outputBusId = source.outputBusId;
            path.rowCount = source.path.rowCount;
            path.sendCount = source.sendCount;
            for (uint32_t row = 0; row < path.rowCount; ++row) {
                path.rows[row].stableId = source.path.rows[row].stableId;
                path.rows[row].occurrenceOrdinal = source.path.rows[row].occurrenceOrdinal;
            }
            for (uint32_t send = 0; send < path.sendCount; ++send) {
                path.sends[send].targetBusId = source.sends[send].targetBusId;
                path.sends[send].levelDb = source.sends[send].levelDb;
            }
        }, &capture);
    if (!available) return VN_PREVIEW_HOST_ERROR;
    *requiredCount = capture.count;
    return capture.overflow || capture.count > capacity ? VN_PREVIEW_RESULT_CAPACITY : VN_PREVIEW_OK;
}

VnPreviewResult VnPreview_CapturePlaybackPathsV2(
    VnPreviewPlaybackPathV2* outPaths, uint32_t capacity, uint32_t* requiredCount,
    VnPreviewPlaybackSendV1* outSends, uint64_t sendCapacity, uint64_t* requiredSendCount) {
    if (requiredCount != nullptr) *requiredCount = 0;
    if (requiredSendCount != nullptr) *requiredSendCount = 0;
    if (!kGateOpen) return VN_PREVIEW_DEVELOPMENT_API_DISABLED;
    if (requiredCount == nullptr || requiredSendCount == nullptr ||
        (capacity != 0 && outPaths == nullptr) || (sendCapacity != 0 && outSends == nullptr) ||
        sendCapacity > SIZE_MAX / sizeof(VnPreviewPlaybackSendV1)) return VN_PREVIEW_INVALID_ARG;
    struct Capture {
        VnPreviewPlaybackPathV2* paths;
        VnPreviewPlaybackSendV1* sends;
        uint32_t capacity;
        uint64_t sendCapacity;
        uint32_t count = 0;
        uint64_t sendCount = 0;
        bool overflow = false;
    } capture{outPaths, outSends, capacity, sendCapacity};
    const bool available = harken::ObserveCurrentPlaybackPaths(
        [](const harken::PlaybackPathObservation& source, void* context) {
            auto& result = *static_cast<Capture*>(context);
            const auto index = result.count++;
            const auto offset = result.sendCount;
            result.sendCount += source.sendCount;
            if (source.Rows().size() > VN_PREVIEW_PATH_ROW_CAPACITY) {
                result.overflow = true;
                return;
            }
            if (index >= result.capacity) return;
            auto& path = result.paths[index];
            path = {};
            path.structSize = sizeof(path);
            path.voiceInstance = source.voiceInstance;
            path.soundId = source.soundId;
            path.outputBusId = source.outputBusId;
            path.rowCount = source.path.rowCount;
            path.sendOffset = offset;
            path.sendCount = source.sendCount;
            for (uint32_t row = 0; row < path.rowCount; ++row) {
                path.rows[row].stableId = source.path.rows[row].stableId;
                path.rows[row].occurrenceOrdinal = source.path.rows[row].occurrenceOrdinal;
            }
            if (result.sendCount > result.sendCapacity) return;
            for (uint32_t send = 0; send < path.sendCount; ++send) {
                auto& target = result.sends[offset + send];
                target = {};
                target.targetBusId = source.sends[send].targetBusId;
                target.levelDb = source.sends[send].levelDb;
            }
        }, &capture);
    if (!available) return VN_PREVIEW_HOST_ERROR;
    *requiredCount = capture.count;
    *requiredSendCount = capture.sendCount;
    return capture.overflow || capture.count > capacity || capture.sendCount > sendCapacity
        ? VN_PREVIEW_RESULT_CAPACITY : VN_PREVIEW_OK;
}

static VnPreviewResult PlayPlayable(
    const VnPreviewPlayPlayableDescV2* desc, const int64_t* position,
    VnPreviewPlayableHandle* outHandle) {
    harken::detail::TimelineControlScope control;
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::StudioPreview,
        VN_MONITOR_OPERATION_PLAY_PREVIEW);
    harken::monitor::RequestObservation observation(request);
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    if (!kGateOpen) {
        harken::RecordPreviewPlayPlayable(
            false, 0, 0, {}, 0, 0, 0,
            VN_PREVIEW_DEVELOPMENT_API_DISABLED, 0, 0);
        return observation.Returned(VN_PREVIEW_DEVELOPMENT_API_DISABLED);
    }
    if (desc == nullptr || outHandle == nullptr) {
        harken::RecordPreviewPlayPlayable(
            false, desc == nullptr ? 0 : desc->structSize, 0, {}, 0, 0, 0,
            VN_PREVIEW_INVALID_ARG, 0, 0);
        return observation.Returned(VN_PREVIEW_INVALID_ARG);
    }
    if (desc->structSize != sizeof(VnPreviewPlayPlayableDescV2)) {
        harken::RecordPreviewPlayPlayable(
            false, desc->structSize, 0, {}, 0, 0, 0,
            VN_PREVIEW_STRUCT_SIZE_MISMATCH, 0, 0);
        return observation.Returned(VN_PREVIEW_STRUCT_SIZE_MISMATCH);
    }
    observation.TargetContent(desc->stableId, MonitorContentKind(desc->playableKind));
    observation.Submitted();
    if (!ValidKind(desc->playableKind) || desc->stableId == VnObjectId{} ||
        desc->flags != 0 || desc->reserved0 != 0) {
        harken::RecordPreviewPlayPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0,
            VN_PREVIEW_INVALID_ARG, 0, 0);
        return observation.Returned(VN_PREVIEW_INVALID_ARG);
    }
    try {
        auto* engine = harken::ActiveEngineForProjectGenerationV1();
        const auto kind = ToKind(desc->playableKind);
        const bool music = engine && harken::PreviewMusicProject::Active(*engine);
        if (position && kind == harken::PlayableKindV1::Sound && *position < 0)
            return observation.Returned(VN_PREVIEW_INVALID_ARG);
        if (position && !music && kind != harken::PlayableKindV1::Sound)
            return observation.Returned(MapStart(harken::PlayableStartStatus::CapabilityUnavailable));
        VnActionFiringHandle firing = 0;
        const auto result = music
            ? harken::PreviewMusicProject::Submit(*engine, kind, desc->stableId,
                  desc->emitterHandle, request, harken::ActionOpcodeV1::Play, position, &firing)
            : harken::StartCurrentPlayableByIdentity(kind, desc->stableId, desc->emitterHandle, request,
                  position ? static_cast<std::uint64_t>(*position) : 0);
        const VnPreviewResult mapped = MapStart(result.status);
        if (mapped == VN_PREVIEW_OK) {
            harken::detail::ArmTimelineWorker();
            *outHandle = ToPreviewHandle(result.instance);
            observation.TargetValidated();
            harken::detail::CaptureMonitorAcceptedRequest(
                observation, VN_MONITOR_SUBJECT_PLAYABLE, result.instance);
        }
        // Direct auditions bypass PostAction journaling. Associate the firing
        // with this exact instance before any subsequent controls.
        harken::RecordPreviewPlayPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0, mapped,
            mapped == VN_PREVIEW_OK ? desc->playableKind : 0,
            mapped == VN_PREVIEW_OK ? *outHandle : 0, position, firing);
        return observation.Returned(mapped);
    } catch (...) {
        harken::RecordPreviewPlayPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0,
            VN_PREVIEW_HOST_ERROR, 0, 0);
        return observation.Returned(VN_PREVIEW_HOST_ERROR);
    }
}

VnPreviewResult VnPreview_PlayPlayableAtPosition(
    const VnPreviewPlayPlayableDescV2* desc, int64_t positionFrame, VnPreviewPlayableHandle* outHandle) {
    return PlayPlayable(desc, &positionFrame, outHandle);
}

VnPreviewResult VnPreview_PlayPlayable(
    const VnPreviewPlayPlayableDescV2* desc, VnPreviewPlayableHandle* outHandle) {
    return PlayPlayable(desc, nullptr, outHandle);
}

VnPreviewResult VnPreview_QueryPlayableFiring(VnPreviewPlayableHandle handle,
                                              VnActionFiringHandle* outFiring) {
    if (outFiring) *outFiring = 0;
    if (!kGateOpen) return VN_PREVIEW_DEVELOPMENT_API_DISABLED;
    harken::PlayableInstanceHandle instance = 0;
    if (!outFiring || !ToInternalHandle(handle, &instance)) return VN_PREVIEW_INVALID_ARG;

    harken::detail::TimelineControlScope gate;
    auto* engine = harken::ActiveEngineForProjectGenerationV1();
    if (!engine) return VN_PREVIEW_HOST_ERROR;
    harken::PlayableControlState state{};
    const auto result = MapControl(harken::QueryPlayable(*engine, instance, &state));
    if (result != VN_PREVIEW_OK) return result;
    if (!engine->musicSession) return VN_PREVIEW_NOT_SUPPORTED;
    if (state.lifecycle != harken::PlayableControlLifecycle::Preparing &&
        state.lifecycle != harken::PlayableControlLifecycle::Active) return VN_PREVIEW_STALE_HANDLE;
    // The same object can be playing more than once. Match the exact root
    // of a Preview-owned firing, never an authored Action or a sibling.
    for (const auto firing : engine->musicSession->auditions) {
        harken::ActionFiringStepResult step{};
        if (!engine->actionFirings.CaptureStep(firing, 0, &step) ||
            step.producedPlayableInstance != instance) continue;
        harken::ActionFiringSnapshot snapshot{};
        if (!engine->actionFirings.Capture(firing, &snapshot) ||
            snapshot.state != harken::ActionFiringState::Active) return VN_PREVIEW_STALE_HANDLE;
        *outFiring = firing;
        return VN_PREVIEW_OK;
    }
    return VN_PREVIEW_NOT_SUPPORTED;
}

VnPreviewResult VnPreview_ResetPlayable(
    const VnPreviewResetPlayableDescV2* desc) {
    harken::detail::TimelineControlScope control;
    if (!kGateOpen) {
        harken::RecordPreviewResetPlayable(
            false, 0, 0, {}, 0, 0, 0,
            VN_PREVIEW_DEVELOPMENT_API_DISABLED);
        return VN_PREVIEW_DEVELOPMENT_API_DISABLED;
    }
    if (desc == nullptr) {
        harken::RecordPreviewResetPlayable(
            false, 0, 0, {}, 0, 0, 0, VN_PREVIEW_INVALID_ARG);
        return VN_PREVIEW_INVALID_ARG;
    }
    if (desc->structSize != sizeof(VnPreviewResetPlayableDescV2)) {
        harken::RecordPreviewResetPlayable(
            false, desc->structSize, 0, {}, 0, 0, 0,
            VN_PREVIEW_STRUCT_SIZE_MISMATCH);
        return VN_PREVIEW_STRUCT_SIZE_MISMATCH;
    }
    if (!ValidKind(desc->playableKind) || desc->stableId == VnObjectId{} ||
        desc->flags != 0 || desc->reserved0 != 0) {
        harken::RecordPreviewResetPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0,
            VN_PREVIEW_INVALID_ARG);
        return VN_PREVIEW_INVALID_ARG;
    }
    try {
        auto* engine = harken::ActiveEngineForProjectGenerationV1();
        const auto kind = ToKind(desc->playableKind);
        const auto mapped = engine && harken::PreviewMusicProject::Active(*engine)
            ? MapStart(harken::PreviewMusicProject::Submit(*engine, kind, desc->stableId,
                  desc->emitterHandle, {}, harken::ActionOpcodeV1::Reset).status)
            : MapReset(harken::ResetCurrentPlayableByIdentity(kind, desc->stableId, desc->emitterHandle));
        harken::RecordPreviewResetPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0, mapped);
        return mapped;
    } catch (...) {
        harken::RecordPreviewResetPlayable(
            true, desc->structSize, desc->playableKind, desc->stableId,
            desc->emitterHandle, desc->flags, desc->reserved0,
            VN_PREVIEW_HOST_ERROR);
        return VN_PREVIEW_HOST_ERROR;
    }
}

VnPreviewResult VnPreview_StopPlayable(VnPreviewPlayableHandle handle,
                                       uint32_t fadeMs) {
    harken::detail::TimelineControlScope control;
    const harken::MonitorControlCause cause{harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::StudioPreview,
        VN_MONITOR_OPERATION_STOP_PREVIEW)};
    harken::monitor::RequestObservation observation(cause.request);
    observation.TargetHandle(VN_MONITOR_TARGET_PREVIEW_PLAYABLE, handle);
    observation.Submitted();
    if (!kGateOpen) {
        harken::RecordPreviewStopPlayable(
            handle, fadeMs, VN_PREVIEW_DEVELOPMENT_API_DISABLED);
        return observation.Returned(VN_PREVIEW_DEVELOPMENT_API_DISABLED);
    }
    harken::PlayableInstanceHandle internal = 0;
    if (!ToInternalHandle(handle, &internal)) {
        harken::RecordPreviewStopPlayable(
            handle, fadeMs, VN_PREVIEW_INVALID_ARG);
        return observation.Returned(VN_PREVIEW_INVALID_ARG);
    }
    try {
        const VnPreviewResult mapped =
            MapControl(harken::StopCurrentPlayable(internal, fadeMs, cause));
        harken::RecordPreviewStopPlayable(handle, fadeMs, mapped);
        if (mapped == VN_PREVIEW_OK) observation.TargetValidated();
        return observation.Returned(mapped);
    } catch (...) {
        harken::RecordPreviewStopPlayable(
            handle, fadeMs, VN_PREVIEW_HOST_ERROR);
        return observation.Returned(VN_PREVIEW_HOST_ERROR);
    }
}

VnPreviewResult VnPreview_QueryPlayable(VnPreviewPlayableHandle handle,
                                        VnPreviewPlayableStateV2* outState) {
    harken::detail::TimelineControlScope control;
    if (!kGateOpen) {
        harken::RecordPreviewQueryPlayable(
            handle, false, 0, VN_PREVIEW_DEVELOPMENT_API_DISABLED, nullptr);
        return VN_PREVIEW_DEVELOPMENT_API_DISABLED;
    }
    if (outState == nullptr) {
        harken::RecordPreviewQueryPlayable(
            handle, false, 0, VN_PREVIEW_INVALID_ARG, nullptr);
        return VN_PREVIEW_INVALID_ARG;
    }
    if (outState->structSize != sizeof(VnPreviewPlayableStateV2)) {
        harken::RecordPreviewQueryPlayable(
            handle, false, outState->structSize,
            VN_PREVIEW_STRUCT_SIZE_MISMATCH, nullptr);
        return VN_PREVIEW_STRUCT_SIZE_MISMATCH;
    }
    harken::PlayableInstanceHandle internal = 0;
    if (!ToInternalHandle(handle, &internal)) {
        harken::RecordPreviewQueryPlayable(
            handle, true, outState->structSize, VN_PREVIEW_INVALID_ARG,
            nullptr);
        return VN_PREVIEW_INVALID_ARG;
    }
    try {
        harken::PlayableControlState state{};
        const VnPreviewResult mapped =
            MapControl(harken::QueryCurrentPlayable(internal, &state));
        if (mapped != VN_PREVIEW_OK) {
            harken::RecordPreviewQueryPlayable(
                handle, true, outState->structSize, mapped, nullptr);
            return mapped;
        }
        VnPreviewPlayableStateV2 output{};
        output.structSize = sizeof(output);
        output.playableKind = static_cast<std::uint32_t>(state.kind);
        output.lifecycle = static_cast<std::uint32_t>(state.lifecycle);
        output.reason = static_cast<std::uint32_t>(state.reason);
        output.stableId = state.stableId;
        auto* engine = harken::ActiveEngineForProjectGenerationV1();
        output.worldGeneration = engine && harken::PreviewMusicProject::Active(*engine)
            ? harken::PreviewMusicProject::WorldGeneration(*engine, state.worldGeneration)
            : state.worldGeneration;
        output.acceptedLogicTicket = state.acceptedLogicTicket;
        output.lastAppliedBlockSequence = state.lastAppliedBlockSequence;
        output.childLiveCount = state.childLiveCount;
        output.childAudibleRetiringCount =
            state.childAudibleRetiringCount;
        output.pendingFutureCount = state.pendingFutureCount;
        *outState = output;
        harken::RecordPreviewQueryPlayable(
            handle, true, outState->structSize, VN_PREVIEW_OK, &state);
        return VN_PREVIEW_OK;
    } catch (...) {
        harken::RecordPreviewQueryPlayable(
            handle, true, outState->structSize, VN_PREVIEW_HOST_ERROR,
            nullptr);
        return VN_PREVIEW_HOST_ERROR;
    }
}

}
