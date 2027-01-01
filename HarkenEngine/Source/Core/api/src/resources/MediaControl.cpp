#include "MediaControl.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../SignalPublication.h"
#include "../control/Audibility.h"
#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceAdmission.h"
#include "PackAdmission.h"
#include "ReloadObservation.h"

#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/Utf8Path.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken {

WorldInstallResult InstallContainerWorldV1(
    Engine& engine, const ContainerWorldInstallViewV1& install,
    CurrentWorldTraceOwnerV1 traceOwner) noexcept {
    VariableOperationScope variableOperation(
        traceOwner == CurrentWorldTraceOwnerV1::Internal ? &engine : nullptr);
    harken::monitor::IdentityMutationScope identityMutation;
    try {
        const bool valid = ValidateCurrentWorldV1(install) == WorldInstallStatus::Ok;
        if (valid && (!engine.params.PrepareVariableStorage(install.variableCount) ||
                      !engine.PrepareQueueSelectionStorage(install))) {
            throw harken::detail::LogicPreparationFailure{};
        }
        const bool signalOnly = valid && engine.variables.SignalOnlyWorld(install);
        const auto attemptInstall = [&](bool admitted) {
            // Validation, idempotence and refusal must not reserve a topology command.
            if (!valid || (!admitted && !signalOnly) || engine.variables.SemanticIdenticalWorld(install))
                return engine.variables.InstallWithReplacementAdmission(install, admitted);

            WorldInstallResult failed{};
            failed.priorGeneration = engine.variables.CurrentWorldGeneration();
            failed.status = WorldInstallStatus::GenerationExhausted;
            if (failed.priorGeneration == UINT64_MAX && !signalOnly) return failed;
            const auto generation = failed.priorGeneration + (signalOnly ? 0 : 1);
            PreparedSignalPublication signals;
            failed.status = PrepareWorldSignals(engine, install, generation, nullptr, signals);
            if (failed.status != WorldInstallStatus::Ok) return failed;
            PrivateSignalTopology topology(engine);
            if (!topology.Prepare(signals)) {
                failed.status = WorldInstallStatus::Backpressure;
                return failed;
            }

            // The bank is the final fallible step. No drain or callback may run
            // between accepting it and publishing the matching signal topology.
            auto installed = engine.variables.InstallWithReplacementAdmission(install, true);
            if (installed.status == WorldInstallStatus::Ok && !installed.idempotent) {
                assert(installed.resultGeneration == generation);
                CommitSignals(engine, signals);
                topology.Commit();
            }
            return installed;
        };

        const bool hasConsumers = HasCurrentWorldPlayableConsumers(engine);
        auto result = attemptInstall(!hasConsumers);
        const bool drainConsumers = hasConsumers && !signalOnly && result.status == WorldInstallStatus::Backpressure;
        bool stillDraining = false;
        if (drainConsumers) {
            AdvanceCurrentWorldReplacementDrain(engine);
            (void)CancelActionDeferredForWorldReplacement(engine, result.priorGeneration);
            stillDraining = HasCurrentWorldPlayableConsumers(engine);
            if (!stillDraining) result = attemptInstall(true);
        }

        const bool replaced = result.status == WorldInstallStatus::Ok &&
            result.resultGeneration != result.priorGeneration;
        if (replaced) {
            (void)CancelActionDeferredForWorldReplacement(engine, result.priorGeneration);
            engine.queueCheckpoints.ClearWorld(result.priorGeneration);
        }
        // Idempotent and signal-only calls leave a prior closure intact. The
        // variable bank independently fences slices that have not retired yet.
        if (drainConsumers || replaced) {
            engine.currentWorldReplacementAdmissionClosed = stillDraining;
            engine.variables.SetEngineAdmissionClosed(stillDraining);
        }
        if (replaced) {
            ObserveMonitorCurrentWorld(result.resultGeneration);
            ReclaimRetiredSelectionMemory(engine);
            engine.variables.ProjectCurrentWorld(engine.params, engine.emitters, engine.bindings, engine.busTargets);
        }
        engine.statefulCallSeen = true;
        if (engine.trace == nullptr || !harken::tracing::Active(engine.trace.get())) {
            engine.traceOriginWorldProbeOnly =
                engine.traceOriginWorldProbeOnly &&
                result.status == WorldInstallStatus::Ok;
        }
        if (traceOwner == CurrentWorldTraceOwnerV1::Internal &&
            engine.trace != nullptr && harken::tracing::Active(engine.trace.get())) {
            const std::uint32_t encoding =
                result.status == WorldInstallStatus::Ok ? 0u : 1u;
            harken::tracing::RecordCurrentWorldInstall(engine.trace.get(), install, result, encoding);
        }
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::VariableValueStorage);
        WorldInstallResult result{};
        result.status = WorldInstallStatus::Capacity;
        result.priorGeneration = engine.variables.CurrentWorldGeneration();
        if (traceOwner == CurrentWorldTraceOwnerV1::Internal &&
            engine.trace != nullptr && harken::tracing::Active(engine.trace.get())) {
            harken::tracing::RecordCurrentWorldInstall(engine.trace.get(), install, result, 1);
        }
        return result;
    }
}

WorldInstallResult InstallContainerWorldV1(
    const ContainerWorldInstallViewV1& install) noexcept {
    Engine* engine = detail::ActiveEngine();
    if (engine == nullptr) {
        WorldInstallResult result{};
        result.status = WorldInstallStatus::Backpressure;
        return result;
    }
    return InstallContainerWorldV1(*engine, install);
}

} // namespace harken

namespace harken_api::MediaControl {

/* Media registration mutates logic-side state only, so it reaches the
 * registry directly; playback and bus volume travel through the command
 * queue and take effect when the audio side applies them at a block
 * boundary. Bus creation is a logic-side structural operation into
 * preallocated storage. */

VnResult RegisterPCM(VnSoundId soundId, const VnPCMDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterPCM)
        .ObjectId(soundId)
        .PcmDesc(desc);
    try {
        return engine->registry.RegisterPCM(soundId, desc);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult UnregisterPCM(VnSoundId soundId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallUnregisterPCM).ObjectId(soundId);
    const harken::PCMView current = engine->registry.Lookup(soundId);
    if (!current.Valid()) {
        return VN_UNKNOWN_ID;
    }
    if (CurrentPcmGenerationTouchesGuardedVoice(*engine,
                                                current.useCount)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    return engine->registry.UnregisterPCM(soundId);
}

VnResult LoadCurrentWorld(const VnCurrentWorldLoadDesc* desc,
                             VnCurrentWorldLoadReport* outReport) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        if (outReport == nullptr ||
            outReport->structSize != sizeof(VnCurrentWorldLoadReport)) {
            return VN_INVALID_ARG;
        }
        std::memset(reinterpret_cast<std::uint8_t*>(outReport) +
                        sizeof(outReport->structSize),
                    0, sizeof(*outReport) - sizeof(outReport->structSize));
        outReport->structSize = sizeof(*outReport);
        const auto refuse = [outReport](VnCurrentWorldLoadStatus status,
                                        VnResult result) {
            outReport->status = status;
            outReport->result = harken::detail::NormalizeApiResult(result);
            return outReport->result;
        };

        std::filesystem::path path;
        if (desc == nullptr ||
            desc->structSize != sizeof(VnCurrentWorldLoadDesc) ||
            desc->flags != 0 || desc->utf8Path == nullptr ||
            desc->utf8Path[0] == '\0' ||
            !harken::TryMakeUtf8Path(desc->utf8Path, &path)) {
            return refuse(VN_CURRENT_WORLD_LOAD_INVALID_ARGUMENT,
                          VN_INVALID_ARG);
        }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return refuse(VN_CURRENT_WORLD_LOAD_NOT_INITIALIZED,
                          VN_NOT_INITIALIZED);
        }
        harken::VariableOperationScope variableOperation(engine);
        if (engine->packComposition.Authority() ==
            harken::PackAuthorityMode::Pack) {
            return refuse(VN_CURRENT_WORLD_LOAD_SEMANTIC_INVALID,
                          VN_AUTHORITY_CONFLICT);
        }
        outReport->priorGeneration =
            engine->variables.CurrentWorldGeneration();
        engine->statefulCallSeen = true;

        const auto mapArtifactStatus =
            [outReport](harken::CurrentWorldLoadStatusV1 status) {
                outReport->status = static_cast<VnCurrentWorldLoadStatus>(
                    status);
                switch (status) {
                case harken::CurrentWorldLoadStatusV1::Ok:
                    outReport->result = harken::detail::NormalizeApiResult(VN_OK);
                    break;
                case harken::CurrentWorldLoadStatusV1::InvalidArgument:
                    outReport->result = harken::detail::NormalizeApiResult(VN_INVALID_ARG);
                    break;
                case harken::CurrentWorldLoadStatusV1::IoError:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_IO_ERROR);
                    break;
                case harken::CurrentWorldLoadStatusV1::CapabilityUnavailable:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CAPABILITY_UNAVAILABLE);
                    break;
                case harken::CurrentWorldLoadStatusV1::Capacity:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
                    break;
                case harken::CurrentWorldLoadStatusV1::Backpressure:
                    outReport->result = harken::detail::NormalizeApiResult(VN_BACKPRESSURE);
                    break;
                case harken::CurrentWorldLoadStatusV1::RuntimeRecreateRequired:
                    outReport->result = harken::detail::NormalizeApiResult(VN_RUNTIME_RECREATE_REQUIRED);
                    break;
                case harken::CurrentWorldLoadStatusV1::NotInitialized:
                    outReport->result = harken::detail::NormalizeApiResult(VN_NOT_INITIALIZED);
                    break;
                default:
                    outReport->result = harken::detail::NormalizeApiResult(VN_BAD_CURRENT_WORLD);
                    break;
                }
                return outReport->result;
            };
        const auto finishUnavailable =
            [&](harken::CurrentWorldLoadStatusV1 status) {
                const VnResult result = mapArtifactStatus(status);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::Unavailable,
                    harken::TraceCurrentWorldCaptureDispositionV1::None,
                    false, false, 0, 0, nullptr, 0);
                return result;
            };

        if (engine->callbackDispatchDepth != 0) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::Backpressure);
        }

        std::error_code fileError;
        const std::uintmax_t fileBytes =
            std::filesystem::file_size(path, fileError);
        if (fileError || fileBytes > UINT64_MAX) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::IoError);
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::IoError);
        }

        std::array<std::uint8_t, harken::kCurrentWorldArtifactHeaderBytes>
            artifactHeader{};
        if (fileBytes < artifactHeader.size()) {
            input.read(reinterpret_cast<char*>(artifactHeader.data()),
                       static_cast<std::streamsize>(fileBytes));
            const std::size_t capturedBytes =
                static_cast<std::size_t>(input.gcount());
            const harken::CurrentWorldLoadStatusV1 status =
                capturedBytes == fileBytes || input.eof()
                    ? harken::CurrentWorldLoadStatusV1::Truncated
                    : harken::CurrentWorldLoadStatusV1::IoError;
            const VnResult result = mapArtifactStatus(status);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                status == harken::CurrentWorldLoadStatusV1::Truncated
                    ? harken::TraceCurrentWorldCaptureDispositionV1::
                          EndOfFileAfterPrefix
                    : harken::TraceCurrentWorldCaptureDispositionV1::
                          IoErrorAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), capturedBytes);
            return result;
        }
        input.read(reinterpret_cast<char*>(artifactHeader.data()),
                   static_cast<std::streamsize>(artifactHeader.size()));
        if (input.gcount() !=
            static_cast<std::streamsize>(artifactHeader.size())) {
            const harken::CurrentWorldLoadStatusV1 status =
                input.eof() ? harken::CurrentWorldLoadStatusV1::Truncated
                            : harken::CurrentWorldLoadStatusV1::IoError;
            const VnResult result = mapArtifactStatus(status);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                status == harken::CurrentWorldLoadStatusV1::Truncated
                    ? harken::TraceCurrentWorldCaptureDispositionV1::
                          EndOfFileAfterPrefix
                    : harken::TraceCurrentWorldCaptureDispositionV1::
                          IoErrorAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(),
                static_cast<std::size_t>(input.gcount()));
            return result;
        }

        harken::CurrentWorldArtifactHeaderV1 header{};
        const harken::CurrentWorldLoadStatusV1 headerStatus =
            harken::InspectCurrentWorldArtifactHeaderV1(
                artifactHeader.data(), artifactHeader.size(),
                static_cast<std::uint64_t>(fileBytes), header);
        outReport->bodyBytes = header.bodyBytes;
        outReport->bodyChecksum = header.bodyChecksum;
        if (headerStatus != harken::CurrentWorldLoadStatusV1::Ok) {
            if (headerStatus == harken::CurrentWorldLoadStatusV1::TooLarge ||
                headerStatus == harken::CurrentWorldLoadStatusV1::SizeMismatch) {
                const VnResult result = mapArtifactStatus(headerStatus);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::RawAttempt,
                    headerStatus == harken::CurrentWorldLoadStatusV1::TooLarge
                        ? harken::TraceCurrentWorldCaptureDispositionV1::
                              HeaderOnlyTooLarge
                        : harken::TraceCurrentWorldCaptureDispositionV1::
                              HeaderOnlySizeMismatch,
                    true, false, static_cast<std::uint64_t>(fileBytes), 0,
                    artifactHeader.data(), artifactHeader.size());
                return result;
            }
            const VnResult result = mapArtifactStatus(headerStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    EndOfFileAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }

        std::vector<std::uint8_t> body;
        try {
            if (header.bodyBytes != 0) {
                harken::detail::LogicAllocCheckpoint(
                    harken::detail::LogicAllocSite::CurrentWorldArtifactBody);
            }
            body.resize(static_cast<std::size_t>(header.bodyBytes));
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            const VnResult result = mapArtifactStatus(
                harken::CurrentWorldLoadStatusV1::Capacity);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CapacityFailureAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }
        if (!body.empty()) {
            input.read(reinterpret_cast<char*>(body.data()),
                       static_cast<std::streamsize>(body.size()));
            if (input.gcount() != static_cast<std::streamsize>(body.size())) {
                const harken::CurrentWorldLoadStatusV1 status =
                    input.eof() ? harken::CurrentWorldLoadStatusV1::Truncated
                                : harken::CurrentWorldLoadStatusV1::IoError;
                const VnResult result = mapArtifactStatus(status);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::RawAttempt,
                    status == harken::CurrentWorldLoadStatusV1::Truncated
                        ? harken::TraceCurrentWorldCaptureDispositionV1::
                              EndOfFileAfterPrefix
                        : harken::TraceCurrentWorldCaptureDispositionV1::
                              IoErrorAfterPrefix,
                    true, false, static_cast<std::uint64_t>(fileBytes), 0,
                    artifactHeader.data(), artifactHeader.size(),
                    body.data(), static_cast<std::size_t>(input.gcount()));
                return result;
            }
        }

        std::uint64_t wholeArtifactHash = harken::Fnv1a64(
            artifactHeader.data(), artifactHeader.size());
        wholeArtifactHash = harken::Fnv1a64(
            body.data(), body.size(), wholeArtifactHash);
        harken::CurrentWorldBodyImage image;
        const harken::CurrentWorldLoadStatusV1 bodyStatus =
            harken::DecodeCurrentWorldArtifactBodyV1(
                header, body.data(), body.size(), image);
        if (bodyStatus == harken::CurrentWorldLoadStatusV1::Ok ||
            bodyStatus == harken::CurrentWorldLoadStatusV1::SemanticInvalid) {
            outReport->runtimeSemanticFingerprint =
                image.ProductionView()->identity.runtimeSemanticFingerprint;
            outReport->capabilityMask = image.ProductionView()->identity.capabilityMask;
        }
        if (bodyStatus == harken::CurrentWorldLoadStatusV1::Capacity) {
            const VnResult result = mapArtifactStatus(bodyStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CapacityFailureAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }
        if (bodyStatus != harken::CurrentWorldLoadStatusV1::Ok) {
            const VnResult result = mapArtifactStatus(bodyStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CompleteArtifact,
                true, true, static_cast<std::uint64_t>(fileBytes),
                wholeArtifactHash, artifactHeader.data(),
                artifactHeader.size(), body.data(), body.size());
            return result;
        }
        const auto finishCanonical =
            [&](harken::CurrentWorldLoadStatusV1 status) {
                const VnResult result = mapArtifactStatus(status);
                if (header.bodyVintage == harken::kCurrentWorldShippingBodyVintage) {
                    RecordCurrentWorldLoadTrace(
                        engine, desc->utf8Path, result, *outReport,
                        harken::TraceCurrentWorldImageTagV1::CanonicalV6Body,
                        harken::TraceCurrentWorldCaptureDispositionV1::CanonicalBody,
                        true, true, static_cast<std::uint64_t>(fileBytes),
                        wholeArtifactHash, body.data(), body.size());
                } else {
                    RecordCurrentWorldLoadTrace(
                        engine, desc->utf8Path, result, *outReport,
                        harken::TraceCurrentWorldImageTagV1::CanonicalArtifact,
                        harken::TraceCurrentWorldCaptureDispositionV1::CompleteArtifact,
                        true, true, static_cast<std::uint64_t>(fileBytes),
                        wholeArtifactHash, artifactHeader.data(), artifactHeader.size(),
                        body.data(), body.size());
                }
                return result;
            };

        const harken::WorldInstallResult install =
            harken::InstallContainerWorldV1(
                *engine, *image.ProductionView(),
                harken::CurrentWorldTraceOwnerV1::OuterCall98);
        switch (install.status) {
        case harken::WorldInstallStatus::Ok:
            outReport->resultGeneration = install.resultGeneration;
            if (install.resultGeneration != install.priorGeneration) {
                const VnResult authority =
                    engine->packComposition.EnterDirectWorldAuthority();
                if (authority != VN_OK) {
                    return refuse(VN_CURRENT_WORLD_LOAD_SEMANTIC_INVALID,
                                  authority);
                }
                harken::ActionDefinitionOwnerStamp oldCooldownOwner{};
                oldCooldownOwner.kind =
                    harken::ActionDefinitionOwnerKind::World;
                oldCooldownOwner.revision = outReport->priorGeneration;
                (void)engine->actionCooldowns.RemoveOwner(
                    oldCooldownOwner);
            }
            return finishCanonical(harken::CurrentWorldLoadStatusV1::Ok);
        case harken::WorldInstallStatus::InvalidFormat:
        case harken::WorldInstallStatus::InvalidWorld:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::SemanticInvalid);
        case harken::WorldInstallStatus::Capacity:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::Capacity);
        case harken::WorldInstallStatus::CapabilityUnavailable:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::CapabilityUnavailable);
        case harken::WorldInstallStatus::GenerationExhausted:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::RuntimeRecreateRequired);
        case harken::WorldInstallStatus::Backpressure:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::Backpressure);
        }
        return finishCanonical(
            harken::CurrentWorldLoadStatusV1::SemanticInvalid);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        if (outReport != nullptr &&
            outReport->structSize == sizeof(VnCurrentWorldLoadReport)) {
            outReport->status = VN_CURRENT_WORLD_LOAD_CAPACITY;
            outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
        }
        return harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
    }
}

static VnResult LoadPackObserved(const VnPackDesc* desc,
                          VnPackHandle* outHandle) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (outHandle == nullptr) {
        TraceStateful(engine, harken::kTraceCallLoadPack).MarkUnreplayable();
        return VN_INVALID_ARG;
    }
    harken::CanonicalSetScope scope(*engine);
    if (desc != nullptr && desc->structSize == sizeof(VnPackLoadDesc)) {
        const auto* load = reinterpret_cast<const VnPackLoadDesc*>(desc);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallLoadPack);
        const bool provider =
            (load->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0;
        const bool root = (load->flags & VN_PACK_LOAD_FLAG_ROOT) != 0;
        harken::JournalCanonicalPackFileRef(trace, *engine, *load);
        const std::uint32_t providerTag = provider ? 2u : (root ? 1u : 0u);
        VnPackHandle handle = 0;
        const VnResult result =
            harken::LoadCanonicalPack(*engine, load, &handle);
        *outHandle = handle;
        if (engine->trace == nullptr || !harken::tracing::Active(engine->trace.get())) return result;
        std::uint64_t packStableId = load->packStableId;
        std::uint64_t contentRevision = 0;
        const std::vector<harken::PackDependencyEdge>* incomingEdges = nullptr;
        if (result == VN_OK && handle != 0) {
            if (const auto* owner = harken::FindPublishedOwner(engine->packComposition.Published(), handle)) {
                packStableId = owner->packStableId;
                contentRevision = owner->contentRevision;
                incomingEdges = &owner->dependencyEdges;
            }
        }
        JournalCanonicalPackVintage2(
            trace, *engine, packStableId, contentRevision, 0,
            providerTag, incomingEdges,
            handle, true);
        return result;
    }
    auto trace = TraceStateful(engine, harken::kTraceCallLoadPack);
    trace.PackDesc(desc);
    if (desc == nullptr || desc->structSize != sizeof(VnPackDesc) || desc->utf8Path == nullptr)
        return VN_INVALID_ARG;
    VnResult result = VN_DEVICE_ERROR;
    try {
        result = harken::LoadPackFile(*engine, desc->utf8Path, outHandle);
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    }
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        const auto reported = harken::detail::NormalizeApiResult(result);
        trace.U32(harken::kTraceCompactPackLoadFeature).U32(harken::kTraceCompactPackLoadVintage)
            .U32(static_cast<std::uint32_t>(reported)).U64(reported == VN_OK ? *outHandle : 0);
    }
    return result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult UnloadPackWithFlags(VnPackHandle handle,
                                    std::uint32_t flags,
                                    std::uint16_t traceCallId) {
    try {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    // A published set can coexist with independent compatibility handles.
    const auto* published = engine->packComposition.Published();
    const auto* owner = harken::FindPublishedOwner(published, handle);
    if (owner && published->setActivated) {
        const auto revision = published->ledger.setRevision;
        const auto result = harken::UnloadCanonicalPack(*engine, handle, flags);
        auto trace = TraceStateful(engine, harken::kTraceCallUnloadPackV2);
        const auto* after = engine->packComposition.Published();
        trace.U32(1).U64(handle).U32(flags).U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U64(revision).U64(after != nullptr ? after->ledger.setRevision : 0);
        return result;
    }
    harken::TraceCallScribe unloadTrace =
        TraceStateful(engine, traceCallId);
    unloadTrace.U64(handle);
    if (traceCallId == harken::kTraceCallUnloadPackEx) {
        unloadTrace.U32(flags);
    }
    try {
        /* Logic-bearing packs unload through the section-19 path. Resident
         * packs unwind only when their capability set is reversible and no
         * foreign references or loaded consumers remain; content packs unwind
         * symmetrically. Compact media providers share the consumer gate
         * before their synchronous media-only unload. */
        if (owner) {
            const auto packStableId = owner->packStableId;
            const auto contentRevision = owner->contentRevision;
            const VnResult result =
                harken::UnloadCanonicalPack(*engine, handle, flags);
            JournalCanonicalPackVintage2(unloadTrace, *engine, packStableId,
                                         contentRevision, 0, 0,
                                         nullptr, 0, false);
            return result;
        }
        if (engine->logicPacks.RecordFor(handle) != nullptr) {
            return harken::UnloadPackV2(*engine, handle);
        }
        if (engine->packs.Entries(handle) != nullptr &&
            PackProviderHasConsumer(*engine, handle)) {
            return VN_IN_USE;
        }
        if (engine->packs.Entries(handle) != nullptr &&
            PackCurrentMediaTouchesGuardedVoice(*engine, handle)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        return engine->packs.Unload(handle, engine->registry);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult UnloadPack(VnPackHandle handle) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    const auto result = UnloadPackWithFlags(handle, 0, harken::kTraceCallUnloadPack);
    harken::monitor::ObserveOperation(harken::monitor::kOperationUnloadPack, result,
                                     harken::monitor::kEntityNone, {}, handle);
    return result;
}

VnResult UnloadPackEx(VnPackHandle handle, std::uint32_t flags) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    const auto result = (flags & ~VN_PACK_UNLOAD_REFUSE_IF_USED) != 0
        ? VN_INVALID_ARG : UnloadPackWithFlags(handle, flags, harken::kTraceCallUnloadPackEx);
    harken::monitor::ObserveOperation(harken::monitor::kOperationUnloadPack, result,
                                     harken::monitor::kEntityNone, {}, handle, flags);
    return result;
}

VnResult ActivateCanonicalPackSetV1(
    const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    if (harken::detail::CanonicalSetMutationBlocked()) {
        return VN_IN_USE;
    }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) {
            return VN_NOT_INITIALIZED;
        }
        if (engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        return harken::ActivateCanonicalPackSetV1(*engine, desc, outReport);
}

VnResult UnloadCanonicalPackSetV1(
    const VnCanonicalPackSetUnloadDescV1* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) {
        return VN_IN_USE;
    }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) {
            return VN_NOT_INITIALIZED;
        }
        if (engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        return harken::UnloadCanonicalPackSetV1(*engine, desc);
}

VnResult ActivateCanonicalPackSetV2(
    const VnCanonicalPackSetActivationDescV2* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    try {
        auto* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        return harken::ActivateCanonicalPackSetV2(*engine, desc, outReport);
    } catch (const std::length_error&) {
        return VN_PACK_RESIDENT_CAPACITY;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult ReplacePCM(VnSoundId soundId, const VnPCMDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplacePCM)
        .ObjectId(soundId)
        .PcmDesc(desc);
    try {
        SweepRetiredGenerations(*engine);
        // Class discipline: the id must name registered PCM. An id held by a
        // stream or container never matches the PCM registry, so the registry's
        // own VN_UNKNOWN_ID covers the cross-class refusal too.
        harken::PCMRegistry::PreparedReplaceToken prepared;
        const VnResult valid =
            engine->registry.PrepareReplacePCM(soundId, desc, &prepared);
        if (valid != VN_OK) {
            return NoteHotReload(*engine, valid, harken::kHotReloadClassPCM,
                                 soundId);
        }
        if (CurrentPcmGenerationTouchesGuardedVoice(
                *engine, prepared.GenerationIdentity())) {
            engine->commands.NoteBackpressure();
            return NoteHotReload(*engine, VN_BACKPRESSURE,
                                 harken::kHotReloadClassPCM, soundId);
        }
        return NoteHotReload(
            *engine, engine->registry.CommitPreparedReplacePCM(&prepared),
            harken::kHotReloadClassPCM, soundId);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return NoteHotReload(*engine, VN_DEVICE_ERROR,
                             harken::kHotReloadClassPCM, soundId);
    }
}

VnResult ReplacePack(VnPackHandle handle, const VnPackDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::CanonicalSetScope scope(*engine);
    harken::TraceCallScribe replaceTrace =
        TraceStateful(engine, harken::kTraceCallReplacePack);
    replaceTrace.U64(handle);
    try {
        if (desc != nullptr && desc->structSize == sizeof(VnPackLoadDesc)) {
            const auto* load = reinterpret_cast<const VnPackLoadDesc*>(desc);
            const bool provider =
                (load->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0;
            const bool root = (load->flags & VN_PACK_LOAD_FLAG_ROOT) != 0;
            harken::JournalCanonicalPackFileRef(replaceTrace, *engine, *load);
            SweepRetiredGenerations(*engine);
            const VnResult result = NoteHotReload(
                *engine,
                harken::ReplaceCanonicalPack(*engine, handle, load),
                harken::kHotReloadClassPack, handle);
            if (engine->trace == nullptr || !harken::tracing::Active(engine->trace.get())) return result;
            std::uint64_t packStableId = load->packStableId;
            std::uint64_t contentRevision = 0;
            const std::vector<harken::PackDependencyEdge>* incomingEdges = nullptr;
            if (const auto* owner = harken::FindPublishedOwner(engine->packComposition.Published(), handle)) {
                packStableId = owner->packStableId;
                contentRevision = owner->contentRevision;
                incomingEdges = &owner->dependencyEdges;
            }
            JournalCanonicalPackVintage2(
                replaceTrace, *engine, packStableId, contentRevision,
                0, provider ? 2u : (root ? 1u : 0u),
                incomingEdges, handle,
                false);
            return result;
        }
        replaceTrace.PackDesc(desc);
        if (desc == nullptr || desc->structSize != sizeof(VnPackDesc) ||
            desc->utf8Path == nullptr) {
            return NoteHotReload(*engine, VN_INVALID_ARG,
                                 harken::kHotReloadClassPack, handle);
        }
        SweepRetiredGenerations(*engine);
        // A logic-bearing pack replaces through the staged-revision path
        // (section 19.5): whole-revision staging at this call, activation at
        // the fixed Vn_Update phase, per-kind semantics from the table.
        // Media-only v1 packs keep their call-return activation below as
        // vintage-specific compatibility.
        if (engine->logicPacks.RecordFor(handle) != nullptr) {
            return NoteHotReload(*engine,
                                 harken::ReplacePackV2(*engine, handle,
                                                      desc->utf8Path),
                                 harken::kHotReloadClassPack, handle);
        }
        const auto check = engine->packs.CheckReplace(handle);
        if (check != VN_OK)
            return NoteHotReload(*engine, check, harken::kHotReloadClassPack, handle);
        harken::PackTable::MediaFile media;
        const auto read = harken::PrepareSinglePackInput(*engine, [&] {
            return harken::PackTable::ReadMediaFile(desc->utf8Path, media);
        });
        if (read != VN_OK)
            return NoteHotReload(*engine, read, harken::kHotReloadClassPack, handle);
        harken::VariableOperationScope variableOperation(engine);
        harken::PackTable::PreparedReplaceToken prepared;
        const VnResult valid = engine->packs.PrepareReplace(
            handle, std::move(media), engine->registry, nullptr, nullptr, &prepared);
        if (valid != VN_OK) {
            return NoteHotReload(*engine, valid,
                                 harken::kHotReloadClassPack, handle);
        }
        if (PackReplacementRemovesMedia(*engine, handle, prepared.Media()) &&
            PackProviderHasConsumer(*engine, handle)) {
            return NoteHotReload(*engine, VN_IN_USE,
                                 harken::kHotReloadClassPack, handle);
        }
        if (PackCurrentMediaTouchesGuardedVoice(*engine, handle)) {
            engine->commands.NoteBackpressure();
            return NoteHotReload(*engine, VN_BACKPRESSURE,
                                 harken::kHotReloadClassPack, handle);
        }
        return NoteHotReload(
            *engine,
            engine->packs.CommitPreparedReplace(&prepared,
                                                 engine->registry),
            harken::kHotReloadClassPack, handle);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return NoteHotReload(*engine, VN_DEVICE_ERROR,
                             harken::kHotReloadClassPack, handle);
    }
}

VnResult SetMediaSourceResolverV1(const VnMediaSourceResolverV1* resolver) {
        using namespace harken;
        if (detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        auto* engine = detail::g_engine;
        if (!engine || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        if (!resolver || resolver->structSize != sizeof(*resolver) || resolver->flags ||
            !resolver->resolve || !resolver->release) return VN_INVALID_ARG;

        struct Registration {
            VnMediaSourceResolverV1 callbacks{};
            std::mutex resolving;
            bool owned = false;
            ~Registration() { if (owned) callbacks.release(callbacks.userData); }
        };
        auto registration = std::make_shared<Registration>();
        registration->callbacks = *resolver;
        auto root = ExternalMediaRoot::FromResolver([registration, streams = &engine->streams](VnObjectId id, const char* language,
            std::shared_ptr<const StreamByteSource>* out) -> VnResult {
            // A host resolver was previously serialized by the control gate.
            // Never wait under that gate for an in-flight background callback.
            std::unique_lock lock(registration->resolving, std::try_to_lock);
            if (!lock) return VN_BACKPRESSURE;
            const auto& callbacks = registration->callbacks;
            if (!out) return callbacks.resolve(callbacks.userData, id, language, nullptr);
            auto source = std::make_shared<detail::CallbackByteSource>(VnByteSourceDescV1{});
            source->owner = registration;
            source->desc.structSize = sizeof(source->desc);
            if (!streams->AdoptByteSource(source)) return VN_BACKPRESSURE;
            const auto result = callbacks.resolve(callbacks.userData, id, language, &source->desc);
            if (result != VN_OK) return result;
            if (!source->desc.release) return VN_INVALID_ARG;
            source->armed.store(true, std::memory_order_release);
            if (source->desc.structSize != sizeof(source->desc) || source->desc.flags ||
                !source->desc.readAt) return VN_INVALID_ARG;
            *out = std::move(source);
            return VN_OK;
        });
        registration->owned = true;
        engine->mediaRoot = std::move(root);
        return VN_OK;
}

VnResult SetMediaRoot(const char* utf8MediaDirectory) {
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        auto* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        return harken::ExternalMediaRoot::Create(utf8MediaDirectory, engine->mediaRoot);
}

VnResult LoadPack(const VnPackDesc* desc, VnPackHandle* outHandle) {
    const auto result = harken::detail::NormalizeApiResult(LoadPackObserved(desc, outHandle));
    const auto* load = desc && desc->structSize == sizeof(VnPackLoadDesc)
        ? reinterpret_cast<const VnPackLoadDesc*>(desc) : nullptr;
    harken::monitor::ObserveOperation(harken::monitor::kOperationLoadPack, result,
        harken::monitor::kEntityNone, {},
        result == VN_OK && outHandle ? *outHandle : 0);
    return result;
}

} // namespace harken_api::MediaControl
