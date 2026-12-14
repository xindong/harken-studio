#pragma once

#include "AmbientLightLayer.h"

#include <QPainter>
#include <QRegion>

namespace harken::studio {

inline void drawChartCanvas(QPainter& painter, const QRect& canvas, const QRect& plot,
                            const QColor& canvasColor, const QColor& shellColor,
                            const QRegion& separatelyPainted = {})
{
    const QRect plotArea = plot.isValid() ? plot.intersected(canvas) : canvas;
    for (const QRect& area : QRegion(canvas) - plotArea)
        painter.fillRect(area, shellColor);
    for (const QRect& area : QRegion(plotArea) - separatelyPainted)
        painter.fillRect(area, canvasColor);
    AmbientLightLayer::excludeArea(painter, plotArea, canvas);
}

}
