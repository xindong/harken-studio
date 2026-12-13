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

#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"
#include "TopologyPublication.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
bool ProspectiveTopologyIsAcyclic(
    Engine& engine, const ProspectiveTopologyView* prospective) {
    if (prospective == nullptr || prospective->feederCount == nullptr ||
        prospective->emittedFeeders == nullptr ||
        prospective->emitted == nullptr) {
        return false;
    }
    std::uint32_t orderCount = 0;
    return TopoSortBuses(engine, kInvalidBusIndex, kInvalidBusIndex, nullptr,
                         kInvalidBusIndex, kInvalidBusIndex, &orderCount,
                         nullptr, false, kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
                         nullptr, 0, nullptr, 0, nullptr, 0, prospective);
}

void FillLiveOrPreparedPlan(Engine& engine, TopologyPlanPool& plans,
                            std::uint32_t planIndex,
                            const ProspectiveTopologyView* prospective) {
    FillPlan(engine, planIndex, nullptr, false, kInvalidBusIndex, 0xFFFFFFFFu,
             nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr, 0, nullptr, 0,
             prospective, &plans);
    // U2 vintage-1 publication is TopologyAndSendsNeutralProperties only.
    // Live FillPlan copies Studio-authored fold state; the prepared extra
    // pool must replace that with the profile mix/device tables so Commit
    // cannot carry a prior Vn_SetBusOutputLayout into paired Preview.
    const std::uint32_t slotCount = plans.View(planIndex).slotCount;
    std::uint32_t* layouts = plans.OutputLayoutData(planIndex);
    plans.SetMixLayout(planIndex, engine.config.mixChannelLayout);
    float* volumeDb = plans.PreparedBusVolumeDbData(planIndex);
    float* outputVolumeDb = plans.PreparedBusOutputVolumeDbData(planIndex);
    std::uint32_t* volumeRampMs = plans.PreparedBusVolumeRampMsData(planIndex);
    std::uint8_t* volumeApply = plans.BusVolumeApplyData(planIndex);
    const VnBusId* busIds = plans.BusIdsData(planIndex);
    const std::uint8_t* alive = plans.AliveData(planIndex);
    for (std::uint32_t i = 0; i < slotCount; ++i) {
        const bool master =
            alive[i] != 0 && busIds[i] == VN_BUS_MASTER;
        const std::uint32_t dstLayout =
            master ? engine.config.deviceChannelLayout
                   : engine.config.mixChannelLayout;
        layouts[i] = dstLayout;
        plans.SetCustomDownmix(planIndex, i, {});
        volumeDb[i] = 0.0f;
        outputVolumeDb[i] = 0.0f;
        volumeRampMs[i] = 0;
        volumeApply[i] = 0;
    }
}

void FillLiveSignalTopology(Engine& engine, std::uint32_t planIndex) {
    FillPlan(engine, planIndex);
}

bool AdmitSingleLiveCommand(Engine& engine) {
    return AdmitSingleCommand(engine);
}

bool AdmitLiveCommandBatch(const Engine& engine, std::uint32_t count) {
    return AdmitCommandBatch(engine, count);
}

bool LiveCommandBatchFitsCapacities(const Engine& engine, std::uint32_t count) {
    return AtomicBatchFitsCapacities(engine, count);
}

void ClearPairedInstallAckIdentity(Engine& engine, std::uint32_t planIndex) {
    if (planIndex < engine.projectGenerationInstallAckSideTable.size()) {
        engine.projectGenerationInstallAckSideTable[planIndex] = {};
    }
}

} // namespace harken
