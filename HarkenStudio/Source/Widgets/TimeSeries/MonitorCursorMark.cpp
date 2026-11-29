#include "MonitorCursorMark.h"

#include "Core/ThemeManager.h"

#include <QPainter>

namespace harken::studio {

MonitorCursorMark::MonitorCursorMark(QWidget* parent)
    : QWidget(parent)
{
    ThemeManager::instance().bindMetrics(this, [this](const ThemeMetrics& metrics) {
        setMinimumSize(metrics.control.fieldMinimumWidth, metrics.controlHeight);
    });
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void MonitorCursorMark::updateData(const MonitorCursorSnapshot& snapshot)
{
    snapshot_ = snapshot;
    update();
}

QString MonitorCursorMark::statusText() const
{
    if (!snapshot_.executeFrame.has_value())
        return QString::fromUtf8(MonitorCursorModel::unreadinessText());
    if (snapshot_.historyUnavailable)
        return QString::fromUtf8(MonitorCursorModel::historyUnavailableText());
    return QString::fromUtf8(MonitorCursorModel::modeText(snapshot_.mode));
}

QString MonitorCursorMark::uncertaintyLabel() const
{
    return QString::fromUtf8(MonitorCursorModel::uncertaintyText(displayedUncertainty()));
}

MonitorCursorUncertaintyKind MonitorCursorMark::displayedUncertainty() const
{
    if (!snapshot_.executeFrame.has_value() || snapshot_.historyUnavailable)
        return MonitorCursorUncertaintyKind::Unknown;
    return snapshot_.uncertaintyKind;
}

QColor MonitorCursorMark::uncertaintyColor() const
{
    const auto snapshot = ThemeManager::instance().snapshot();
    const auto& colors = snapshot->ui.colors;
    switch (displayedUncertainty())
    {
    case MonitorCursorUncertaintyKind::Exact:
        return colors.success;
    case MonitorCursorUncertaintyKind::Estimate:
        return colors.warning;
    case MonitorCursorUncertaintyKind::Unknown:
        return colors.textSecondary;
    }
    return colors.textSecondary;
}

bool MonitorCursorMark::showsLine() const
{
    return snapshot_.executeFrame.has_value() && !snapshot_.historyUnavailable;
}

void MonitorCursorMark::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const auto snapshot = ThemeManager::instance().snapshot();
    const auto& ui = snapshot->ui.colors;
    painter.fillRect(rect(), ui.panelBackground);
    if (showsLine())
    {
        painter.setPen(QPen(uncertaintyColor(), snapshot->ui.metrics.accentBorderWidth));
        const int x = width() / 2;
        painter.drawLine(x, 0, x, height());
    }
    painter.setPen(ui.textPrimary);
    const auto text = statusText() + QStringLiteral("  ") + uncertaintyLabel();
    const int padding = snapshot->ui.metrics.spacingSmall;
    painter.drawText(rect().adjusted(padding, 0, -padding, 0), Qt::AlignVCenter | Qt::AlignLeft, text);
}

} // namespace harken::studio
