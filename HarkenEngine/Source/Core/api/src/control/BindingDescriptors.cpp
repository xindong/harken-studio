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

#include "BindingDescriptors.h"

namespace harken_api {

std::uint32_t FloatBits(float value) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value), "float bit width drift");
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// Unpacks one public binding descriptor into the seam's curve vocabulary.
// Fixed-capacity tail canonicalization belongs here; geometry, finite authored
// values, scoped target, and transition legality remain in the seam.
bool UnpackBindingDesc(const VnBindingDesc* desc,
                       harken::UnpackedBindingCurve* out) {
    if (desc == nullptr || desc->structSize != sizeof(VnBindingDesc)) {
        return false;
    }
    if (desc->curve.structSize != sizeof(VnCurveDesc)) {
        return false;
    }
    const std::uint32_t count = desc->curve.pointCount;
    if (count == 0 || count > VN_CURVE_MAX_POINTS) {
        return false;
    }
    for (std::uint32_t i = count - 1; i < VN_CURVE_MAX_POINTS - 1; ++i) {
        const VnCurveHandlePair& handle = desc->curve.handles[i];
        if (FloatBits(handle.h1x) != 0u || FloatBits(handle.h1y) != 0u ||
            FloatBits(handle.h2x) != 0u || FloatBits(handle.h2y) != 0u) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        out->points[i].x = desc->curve.points[i].x;
        out->points[i].y = desc->curve.points[i].y;
    }
    for (std::uint32_t i = 0; i + 1 < count; ++i) {
        out->handles[i].h1x = desc->curve.handles[i].h1x;
        out->handles[i].h1y = desc->curve.handles[i].h1y;
        out->handles[i].h2x = desc->curve.handles[i].h2x;
        out->handles[i].h2y = desc->curve.handles[i].h2y;
    }
    out->pointCount = count;
    return true;
}

} // namespace harken_api
