#pragma once

#include "Core/TransitionSemantics.h"

#include <QPainterPath>
#include <QPointF>

#include <functional>

namespace harken::studio {

enum class TransitionFadeSide : uint8_t { Out = 0, In };

using TransitionFadeMapping = std::function<QPointF(double seconds, double gain)>;

QPainterPath transitionFadePath(const TransitionFadeDef& fade, TransitionFadeSide side,
                                double from, double to, const TransitionFadeMapping& map);

}
