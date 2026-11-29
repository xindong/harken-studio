#pragma once

#include <QPainter>
#include <QRegion>

namespace harken::studio {

inline void drawChartCanvas(QPainter& painter, const QRect& canvas, const QRect& plot,
                            Qt::Orientations axes, const QColor& canvasColor,
                            const QColor& axisColor, const QRegion& separatelyPainted = {})
{
    QRegion bands;
    if (plot.isValid()) {
        if (axes.testFlag(Qt::Vertical))
            bands += QRect(canvas.left(), canvas.top(), plot.left() - canvas.left(), canvas.height());
        if (axes.testFlag(Qt::Horizontal))
            bands += QRect(plot.left(), plot.bottom() + 1, plot.width(), canvas.bottom() - plot.bottom());
    }
    bands &= canvas;
    const QRegion background = QRegion(canvas) - bands - separatelyPainted;
    for (const QRect& area : background)
        painter.fillRect(area, canvasColor);
    for (const QRect& area : bands)
        painter.fillRect(area, axisColor);
}

}
