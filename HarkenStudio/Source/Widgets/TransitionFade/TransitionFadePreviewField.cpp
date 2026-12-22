#include "TransitionFadePreviewField.h"
#include "TransitionFadePath.h"
#include "TransitionText.h"

#include "Core/ThemeManager.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace harken::studio {

TransitionFadePreviewField::TransitionFadePreviewField(QWidget* parent)
    : PreviewField(parent)
{
    setCursor(Qt::PointingHandCursor);
    setRule({});
}

void TransitionFadePreviewField::setRule(const EffectiveTransitionRule& rule)
{
    rule_ = rule;
    setDimmed(rule_.fadeOut.value.durationSeconds <= 0.0f && rule_.fadeIn.value.durationSeconds <= 0.0f);
    const auto summary = [](const TransitionField<TransitionFadeDef>& fade, TransitionFieldId id) {
        return fade.used() ? TransitionText::fadeSummary(fade.value) : TransitionText::reason(id, fade.reason);
    };
    setToolTip(tr("Fade-Out: %1\nFade-In: %2\nClick to open the Fade Editor.")
        .arg(summary(rule_.fadeOut, TransitionFieldId::FadeOut), summary(rule_.fadeIn, TransitionFieldId::FadeIn)));
    update();
}

void TransitionFadePreviewField::paintPreview(QPainter& painter, const QRectF& bounds)
{
    const auto theme = ThemeManager::instance().snapshot();
    double reach = 0.0;
    for (const auto* fade : {&rule_.fadeOut.value, &rule_.fadeIn.value})
        if (fade->durationSeconds > 0.0f)
            reach = std::max({reach, std::abs(double(fade->offsetSeconds)),
                              std::abs(double(fade->offsetSeconds) + fade->durationSeconds)});
    if (reach == 0.0) {
        painter.setPen(theme->ui.colors.textSecondary);
        painter.drawText(bounds, Qt::AlignCenter, tr("Off"));
        return;
    }
    const qreal lineWidth = theme->domains.curve.metrics.curveLineWidth;
    const QRectF plot = bounds.adjusted(0, lineWidth, 0, -lineWidth);
    const auto map = [&](double seconds, double gain) {
        return QPointF(plot.center().x() + seconds / reach * plot.width() / 2.0,
                       plot.bottom() - gain * plot.height());
    };
    painter.setClipRect(bounds);
    painter.fillRect(QRectF(map(0.0, 0.0).x(), bounds.top(), theme->ui.metrics.borderWidth, bounds.height()),
                     theme->domains.timeline.transition);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(theme->domains.curve.colors.gridFade, lineWidth));
    if (rule_.fadeOut.value.durationSeconds > 0.0f)
        painter.drawPath(transitionFadePath(rule_.fadeOut.value, TransitionFadeSide::Out, -reach, reach, map));
    if (rule_.fadeIn.value.durationSeconds > 0.0f)
        painter.drawPath(transitionFadePath(rule_.fadeIn.value, TransitionFadeSide::In, -reach, reach, map));
}

}
