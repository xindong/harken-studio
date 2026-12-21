#include "BindingDescriptors.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"

#include <cstring>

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
