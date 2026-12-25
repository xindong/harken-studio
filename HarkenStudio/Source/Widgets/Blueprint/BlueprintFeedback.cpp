#include "BlueprintFeedback.h"

#include "SignalPathEditing.h"
#include "Core/FontManager.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"

#include <algorithm>

namespace harken::studio {

QString connectResultText(const SignalPathConnectPlan& plan, bool fromInput, bool addsSend)
{
    const auto& manager = ProjectManager::instance();
    const auto* from = manager.findItemByGuid(plan.from);
    const auto* to = manager.findItemByGuid(plan.to);
    const auto name = (fromInput ? from : to)->name();
    if (addsSend)
        return (fromInput ? QObject::tr("Receive from %1") : QObject::tr("Send to %1")).arg(name);
    if (plan.moves.empty())
        return (fromInput ? QObject::tr("Input from %1") : QObject::tr("Output to %1")).arg(name);
    if (from->type == ProjectItemType::Bus)
        return (fromInput ? QObject::tr("Add %1 and Input from %1")
                          : QObject::tr("Move to %1 and Output to %1")).arg(name);
    if (to->type == ProjectItemType::Bus) return QObject::tr("Move to Layers and Output to %1").arg(name);
    return (fromInput ? QObject::tr("Add %1") : QObject::tr("Move to %1")).arg(name);
}

QString portToolTip(bool input, std::optional<Qt::CheckState> inputs)
{
    QString text = input ? QObject::tr("Input") : QObject::tr("Output");
    if (inputs) {
        text += QLatin1Char('\n');
        text += *inputs == Qt::Checked ? QObject::tr("Click to collapse inputs; drag to connect")
                                       : QObject::tr("Click to expand inputs; drag to connect");
        text += QLatin1Char('\n');
        text += QObject::tr("Hold Ctrl to apply recursively to all upstream inputs");
    }
    return text;
}

ConnectHint::ConnectHint(QWidget* viewport)
    : QLabel(viewport)
{
    setObjectName(QStringLiteral("blueprintConnectHint"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    setTextFormat(Qt::PlainText);
    setTextInteractionFlags(Qt::NoTextInteraction);
    setIndent(0);
    const auto refreshFont = [this] { setFont(FontManager::instance().getFont(FontRole::Caption)); };
    refreshFont();
    connect(&FontManager::instance(), &FontManager::fontChanged, this, refreshFont);
    hide();
}

void ConnectHint::follow(const QPoint& pointer)
{
    const auto& metrics = ThemeManager::instance().metrics();
    const int margin = metrics.spacingSmall;
    const auto area = parentWidget()->rect().adjusted(margin, margin, -margin, -margin);
    const int padding = 2 * (margin + metrics.borderWidth);
    setText(fontMetrics().elidedText(message_, Qt::ElideRight, std::max(1, area.width() - padding)));
    adjustSize();
    QPoint position = pointer + QPoint(metrics.spacingLarge, -height() - metrics.spacingMedium);
    position.setX(std::clamp(position.x(), area.left(), std::max(area.left(), area.right() - width())));
    position.setY(std::clamp(position.y(), area.top(), std::max(area.top(), area.bottom() - height())));
    move(position);
    setVisible(!message_.isEmpty());
    raise();
}

void ConnectHint::dismiss()
{
    hide();
    clear();
    message_.clear();
}

}
