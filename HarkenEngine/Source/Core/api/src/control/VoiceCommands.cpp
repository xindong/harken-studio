#include "VoiceCommands.h"
#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceAdmission.h"
#include "VoiceControl.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::VoiceCommands {

VnResult CommitVoiceStart(VnVoiceHandle handle) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallCommitVoiceStart).U64(handle);
    // The commit performs a Render admission, so drain first for the reason a
    // direct play does: a slot freed by a published park outcome must not carry
    // an occupied mailbox into the next admission on that slot.
    DrainStreamParkMailboxes(*engine);
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Pending) {
        // A live or parked voice has already started, so there is no install to
        // publish; a stale handle names nothing. Neither is a retryable state,
        // and neither is reported as one.
        return (resolved.kind == harken::VoiceLedger::HandleKind::Stale)
                   ? VN_STALE_HANDLE
                   : VN_INVALID_ARG;
    }
    harken::PendingStartRecord& rec =
        engine->pendingStarts[resolved.ledgerSlot];
    if (!rec.active || !rec.stagedInstall) {
        // A pending start that is not a staged install is the deferred pass's:
        // it is waiting on its own onset or on a stolen slot, and publishing it
        // from here would land a start nobody staged.
        return VN_INVALID_ARG;
    }
    // Releasing the hold hands the record to the shared admit-then-publish
    // path, so a committed start and a deferred one emit the same run of
    // records — there is one publication shape, not two.
    rec.stagedInstall = false;
    const PendingStartOutcome outcome =
        ServicePendingRenderRequest(*engine, resolved.ledgerSlot);
    VnResult result = VN_OK;
    switch (outcome) {
    case PendingStartOutcome::Started:
    case PendingStartOutcome::StealArmed:
    case PendingStartOutcome::Parked:
        break;
    case PendingStartOutcome::NotDue:
        // Committed, and gated only by its own resolved onset: the deferred
        // pass lands it at that frame, through the same publication path.
        break;
    case PendingStartOutcome::Ended:
        result = VN_STALE_HANDLE;
        break;
    case PendingStartOutcome::NoStream:
        result = VN_NO_STREAM;
        break;
    case PendingStartOutcome::DeviceError:
        result = VN_DEVICE_ERROR;
        break;
    case PendingStartOutcome::CompletionGuarded:
        result = VN_BACKPRESSURE;
        break;
    case PendingStartOutcome::NoRender:
    case PendingStartOutcome::BankBlocked:
    case PendingStartOutcome::QueueFull:
    case PendingStartOutcome::BatchTooLarge:
    case PendingStartOutcome::Unavailable:
        // Deterministic admission failure. Deliberately not VN_BACKPRESSURE
        // even when the shortfall is the command queue: that contract promises
        // the identical call succeeds after a block drains, which only serves a
        // caller free to wait. This one is mid-install and holds a voice whose
        // properties are already staged, so it rolls back instead of retrying.
        result = VN_NO_VOICE;
        break;
    case PendingStartOutcome::InvalidInput:
        result = VN_INVALID_ARG;
        break;
    case PendingStartOutcome::UnknownProfile:
        result = VN_UNKNOWN_ID;
        break;
    }
    if (result != VN_OK) {
        // Put the hold back so the refusal leaves the install exactly as it
        // was — staged, silent, and cancellable. Without it the deferred pass
        // would start a voice the caller was just told it did not get.
        harken::PendingStartRecord& after =
            engine->pendingStarts[resolved.ledgerSlot];
        if (after.active && after.publicHandle == handle) {
            after.stagedInstall = true;
        }
    }
    return result;
}

static VnResult StopVoiceObserved(VnVoiceHandle handle, uint32_t fadeMs,
                                  const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallStop).U64(handle).U32(fadeMs);
    // A pending-start voice (deferred by a steal) owns no render slot: stopping
    // it cancels the deferred start entirely rather than issuing an audio stop.
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        CancelPendingStart(*engine, resolved.ledgerSlot, fadeMs, cause);
        return VN_OK;
    }
    // A parked voice holds no render slot: end its ledger entry directly.
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        EndParkedVoice(*engine, resolved.ledgerSlot, handle, fadeMs, cause);
        return VN_OK;
    }
    // Otherwise resolve to the render-slot handle (0 for a stale public handle)
    // and validate render liveness — CheckLive reports the same benign
    // VN_STALE_HANDLE (with the counter) for a stale ledger handle or a live
    // voice that ended in flight. Commands carry the render handle.
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const VnResult guard = GuardCompletionMutation(*engine, handle);
    if (guard != VN_OK) {
        return guard;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeStop;
    command.payload.stop.handle = render;
    command.payload.stop.fadeMs = fadeMs;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->ledger.MarkTerminating(render, cause);
    (void)engine->commands.TryPush(command); // space verified above
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult Stop(VnVoiceHandle handle, uint32_t fadeMs) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopVoice);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetLogicalVoice, handle);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopVoiceObserved(handle, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopVoice, result,
        harken::monitor::kEntityVoice, {}, handle, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
}

} // namespace harken_api::VoiceCommands
