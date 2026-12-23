#include "HighlightLine.h"

#include <QLinearGradient>
#include <QPainter>
#include <QStringList>

namespace harken::studio {

QGradientStops highlightLineStops(const QColor& first, const QColor& second)
{
    const auto clear = [](QColor color) {
        color.setAlpha(0);
        return color;
    };
    return {{0.0, clear(first)}, {0.14, first}, {0.86, second}, {1.0, clear(second)}};
}

QString highlightLineStyleStops(const QColor& first, const QColor& second)
{
    QStringList stops;
    for (const auto& [position, color] : highlightLineStops(first, second))
        stops.append(QStringLiteral("stop:%1 %2").arg(position).arg(color.name(QColor::HexArgb)));
    return stops.join(QStringLiteral(", "));
}

void paintHighlightLine(QPainter& painter, const QRectF& area, Qt::Orientation orientation,
                        const QColor& first, const QColor& second)
{
    QLinearGradient gradient(area.topLeft(), orientation == Qt::Vertical ? area.bottomLeft() : area.topRight());
    gradient.setStops(highlightLineStops(first, second));
    painter.fillRect(area, gradient);
}

}
