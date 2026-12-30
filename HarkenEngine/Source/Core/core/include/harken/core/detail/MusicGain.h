#ifndef HARKEN_CORE_DETAIL_MUSIC_GAIN_H
#define HARKEN_CORE_DETAIL_MUSIC_GAIN_H

#include "harken/core/MusicProgram.h"
#include "harken/core/VariableControlGrid.h"

namespace harken::music {

// The installed music program owns the ordered points and segment handles.
// The index selects its table slot, independently of the authored stable ordinal.
bool EvaluateMusicCurve(const MusicProgramView& view, U32 curveIndex, float x, float& y) noexcept;
GridEvaluationStatus EvaluateMusicGrid(
    const MusicProgramView& view, const ContainerProgramViewV3& program,
    const float* values, U32 axisCount, ContinuousGridWeight* output,
    U32 outputCapacity, U32* outCount) noexcept;

} // namespace harken::music

#endif
