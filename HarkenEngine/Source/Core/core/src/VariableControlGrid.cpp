#include "harken/core/VariableControlGrid.h"
#include "harken/core/detail/MusicGain.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace harken {
namespace {

bool ReadDiscreteValue(float value, std::int32_t* out) noexcept {
    if (out == nullptr || !std::isfinite(value)) return false;
    const double rounded = std::floor(static_cast<double>(value) + 0.5);
    if (rounded < static_cast<double>((std::numeric_limits<std::int32_t>::min)()) ||
        rounded > static_cast<double>((std::numeric_limits<std::int32_t>::max)())) {
        return false;
    }
    *out = static_cast<std::int32_t>(rounded);
    return true;
}

const CurveV1* FindCurve(const ContainerProgramViewV3& program,
                         std::uint32_t curveLocalId) noexcept {
    if (curveLocalId == UINT32_MAX || program.curveCount == 0 ||
        program.curves == nullptr) {
        return nullptr;
    }
    const auto* found = std::lower_bound(
        program.curves, program.curves + program.curveCount, curveLocalId,
        [](const CurveV1& curve, std::uint32_t id) {
            return curve.curveLocalId < id;
        });
    return found != program.curves + program.curveCount &&
                   found->curveLocalId == curveLocalId
               ? found
               : nullptr;
}

template<class ReadCurve>
GridEvaluationStatus EvaluateContinuousRow(
    const ReadCurve& readCurve,
    const ContinuousGridRowViewV1& row,
    const float* values,
    float* outWeight) noexcept {
    float weight = 1.0f;
    for (std::uint32_t axis = 0; axis < row.cellCount; ++axis) {
        const float value = values[axis];
        if (!std::isfinite(value)) return GridEvaluationStatus::Invalid;
        const auto& cell = row.cells[axis];
        if (cell.kind == ContinuousCellKindV1::Unconstrained) continue;
        if (cell.kind != ContinuousCellKindV1::Interval) {
            return GridEvaluationStatus::Invalid;
        }
        const bool below = value < cell.lower ||
            (value == cell.lower && cell.lowerInclusive == 0);
        const bool above = value > cell.upper ||
            (value == cell.upper && cell.upperInclusive == 0);
        if (below || above) {
            weight = 0.0f;
            break;
        }
        for (const auto id : {cell.leftCurveLocalId, cell.rightCurveLocalId}) {
            if (id == UINT32_MAX) continue;
            float level;
            if (!readCurve(id, value, level)) return GridEvaluationStatus::Invalid;
            weight *= level;
        }
        if (!std::isfinite(weight) || weight < 0.0f) {
            return GridEvaluationStatus::Invalid;
        }
    }
    *outWeight = weight;
    return GridEvaluationStatus::Ok;
}

} // namespace

GridEvaluationStatus EvaluateDiscreteGrid(
    const ContainerProgramViewV3& program,
    const float* axisValues,
    std::uint32_t axisValueCount,
    DiscreteGridSelection* out) noexcept {
    if (out == nullptr || axisValueCount != program.discreteAxisCount ||
        (axisValueCount != 0 && axisValues == nullptr) ||
        (program.discreteAxisCount != 0 && program.discreteAxes == nullptr) ||
        (program.discreteRowCount != 0 && program.discreteRows == nullptr)) {
        return GridEvaluationStatus::Invalid;
    }
    bool ordered = true;
    for (std::uint32_t axis = 0; axis < program.discreteAxisCount; ++axis) {
        const std::uint32_t authoredOrder =
            program.discreteAxes[axis].authoredColumnOrder;
        if (authoredOrder >= program.discreteAxisCount) {
            return GridEvaluationStatus::Invalid;
        }
        ordered = ordered && authoredOrder == axis;
        if (ordered) continue;
        for (std::uint32_t prior = 0; prior < axis; ++prior) {
            if (program.discreteAxes[prior].authoredColumnOrder ==
                authoredOrder) {
                return GridEvaluationStatus::Invalid;
            }
        }
    }
    const DiscreteGridRowViewV1* winner = nullptr;
    for (std::uint32_t rowIndex = 0; rowIndex < program.discreteRowCount;
         ++rowIndex) {
        const auto& row = program.discreteRows[rowIndex];
        if (row.cellCount != axisValueCount ||
            (row.cellCount != 0 && row.cells == nullptr)) {
            return GridEvaluationStatus::Invalid;
        }
        bool matches = true;
        for (std::uint32_t axis = 0; axis < axisValueCount; ++axis) {
            std::int32_t value = 0;
            if (!ReadDiscreteValue(axisValues[axis], &value)) {
                return GridEvaluationStatus::Invalid;
            }
            const auto& cell = row.cells[axis];
            if (cell.kind != DiscreteCellKindV1::Wildcard &&
                (cell.kind != DiscreteCellKindV1::Exact ||
                 cell.exactValue != value)) {
                matches = false;
                break;
            }
        }
        if (!matches) continue;
        if (winner == nullptr) {
            winner = &row;
            continue;
        }
        for (std::uint32_t authoredOrder = 0;
             authoredOrder < axisValueCount; ++authoredOrder) {
            std::uint32_t axis = ordered ? authoredOrder : 0;
            while (program.discreteAxes[axis].authoredColumnOrder !=
                   authoredOrder) {
                ++axis;
            }
            const bool candidateExact =
                row.cells[axis].kind == DiscreteCellKindV1::Exact;
            const bool winnerExact =
                winner->cells[axis].kind == DiscreteCellKindV1::Exact;
            if (candidateExact == winnerExact) continue;
            if (candidateExact) winner = &row;
            break;
        }
    }
    DiscreteGridSelection result{};
    if (winner != nullptr) {
        result.matched = true;
        result.stableRowOrdinal = winner->stableRowOrdinal;
        result.childStableOrdinal = winner->childStableOrdinal;
    }
    *out = result;
    return GridEvaluationStatus::Ok;
}

namespace {
// The music caller owns one output slot per row. Use those slots for the
// original row indices until the merged members are back in first-use order.
std::uint32_t MergeMusicRows(const ContainerProgramViewV3& program,
                             ContinuousGridWeight* output) noexcept {
    std::sort(output, output + program.continuousRowCount, [](const auto& a, const auto& b) {
        return a.childStableOrdinal != b.childStableOrdinal ? a.childStableOrdinal < b.childStableOrdinal
                                                            : a.stableRowOrdinal < b.stableRowOrdinal;
    });
    std::uint32_t write = 0;
    for (std::uint32_t i = 0; i < program.continuousRowCount; ++i) {
        if (!write || output[write - 1].childStableOrdinal != output[i].childStableOrdinal)
            output[write++] = output[i];
        else
            output[write - 1].weight += output[i].weight;
    }
    std::sort(output, output + write, [](const auto& a, const auto& b) {
        return a.stableRowOrdinal < b.stableRowOrdinal;
    });
    for (std::uint32_t i = 0; i < write; ++i)
        output[i].stableRowOrdinal = program.continuousRows[output[i].stableRowOrdinal].stableRowOrdinal;
    return write;
}

template<bool Music, class ReadCurve>
GridEvaluationStatus EvaluateGrid(
    const ReadCurve& readCurve,
    const ContainerProgramViewV3& program,
    const float* axisValues,
    std::uint32_t axisValueCount,
    ContinuousGridWeight* output,
    std::uint32_t outputCapacity,
    std::uint32_t* outCount) noexcept {
    if (outCount == nullptr || axisValueCount != program.continuousAxisCount ||
        (axisValueCount != 0 && axisValues == nullptr) ||
        (program.continuousRowCount != 0 &&
         program.continuousRows == nullptr) ||
        program.continuousNormalization > 1) {
        return GridEvaluationStatus::Invalid;
    }
    double sum = 0.0;
    const bool merge = Music && output && outputCapacity >= program.continuousRowCount;
    std::uint32_t memberCount = 0;
    for (std::uint32_t rowIndex = 0; rowIndex < program.continuousRowCount;
         ++rowIndex) {
        const auto& row = program.continuousRows[rowIndex];
        if (!merge) {
            bool firstOccurrence = true;
            for (std::uint32_t prior = 0; firstOccurrence && prior < rowIndex; ++prior)
                firstOccurrence = program.continuousRows[prior].childStableOrdinal != row.childStableOrdinal;
            memberCount += firstOccurrence;
        }
        if (row.cellCount != axisValueCount ||
            (row.cellCount != 0 && row.cells == nullptr)) {
            return GridEvaluationStatus::Invalid;
        }
        float weight = 0.0f;
        const auto status =
            EvaluateContinuousRow(readCurve, row, axisValues, &weight);
        if (status != GridEvaluationStatus::Ok) return status;
        if (merge) output[rowIndex] = {rowIndex, row.childStableOrdinal, weight};
        if (weight > 0.0f) {
            sum += weight;
            if (!std::isfinite(sum)) return GridEvaluationStatus::Invalid;
        }
    }
    if (memberCount > outputCapacity ||
        (memberCount != 0 && output == nullptr)) {
        return GridEvaluationStatus::Capacity;
    }
    std::uint32_t write = merge ? MergeMusicRows(program, output) : 0;
    if (merge) {
        for (std::uint32_t i = 0; i < write; ++i)
            if (!std::isfinite(output[i].weight)) return GridEvaluationStatus::Invalid;
    }
    for (std::uint32_t rowIndex = 0; !merge && rowIndex < program.continuousRowCount;
         ++rowIndex) {
        const auto& row = program.continuousRows[rowIndex];
        float weight = 0.0f;
        const auto status =
            EvaluateContinuousRow(readCurve, row, axisValues, &weight);
        if (status != GridEvaluationStatus::Ok) return status;
        std::uint32_t member = 0;
        while (member < write && output[member].childStableOrdinal != row.childStableOrdinal) ++member;
        if (member == write) {
            output[write++] = {row.stableRowOrdinal, row.childStableOrdinal, weight};
        } else {
            output[member].weight += weight;
            if (!std::isfinite(output[member].weight)) return GridEvaluationStatus::Invalid;
        }
    }
    if (program.continuousNormalization == 1 && sum > 0.0) {
        for (std::uint32_t member = 0; member < write; ++member)
            output[member].weight = static_cast<float>(static_cast<double>(output[member].weight) / sum);
    }
    *outCount = write;
    return GridEvaluationStatus::Ok;
}
} // namespace

GridEvaluationStatus EvaluateContinuousGrid(
    const ContainerProgramViewV3& program, const float* axisValues,
    std::uint32_t axisValueCount, ContinuousGridWeight* output,
    std::uint32_t outputCapacity, std::uint32_t* outCount) noexcept {
    const auto read = [&](std::uint32_t id, float x, float& y) {
        const auto* curve = FindCurve(program, id);
        if (!curve) return false;
        y = curve->curve.Eval(x);
        return true;
    };
    return EvaluateGrid<false>(read, program, axisValues, axisValueCount, output, outputCapacity, outCount);
}

GridEvaluationStatus music::EvaluateMusicGrid(
    const MusicProgramView& view, const ContainerProgramViewV3& program,
    const float* values, U32 axisCount, ContinuousGridWeight* output,
    U32 outputCapacity, U32* outCount) noexcept {
    const auto read = [&](U32 id, float x, float& y) { return EvaluateMusicCurve(view, id, x, y); };
    return EvaluateGrid<true>(read, program, values, axisCount, output, outputCapacity, outCount);
}

} // namespace harken
