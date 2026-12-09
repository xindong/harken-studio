#pragma once

#include <QBrush>
#include <QString>

class QPainter;
class QRectF;

namespace harken::studio {

QGradientStops highlightLineStops(const QColor& first, const QColor& second);
QString highlightLineStyleStops(const QColor& first, const QColor& second);
void paintHighlightLine(QPainter& painter, const QRectF& area, Qt::Orientation orientation,
                        const QColor& first, const QColor& second);

}
