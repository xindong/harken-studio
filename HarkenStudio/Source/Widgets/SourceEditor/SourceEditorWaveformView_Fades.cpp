#include "SourceEditorWaveformView.h"

#include "Core/ThemeManager.h"
#include "Widgets/Common/TimeAxis.h"
#include "Widgets/CurveEditor/CurveCanvas.h"
#include "Widgets/CurveEditor/CurvePresetMenu.h"
#include "Widgets/CurveEditor/CurveRenderer.h"

#include <QLabel>
#include <QLineF>
#include <QMenu>
#include <QPainter>
#include <QPainterPathStroker>
#include "Core/ToolTip.h"

#include <algorithm>
#include <cmath>

namespace harken::studio {

Qt::CursorShape SourceEditorWaveformView::fadeCursor(FadeHit target)
{
    if (target.part == FadePart::Curve)
        return Qt::SizeVerCursor;
    return target.part == fadeGripPart(target.index) ? Qt::SizeHorCursor : Qt::PointingHandCursor;
}

const SoundSourceFadeDef& SourceEditorWaveformView::fade(int index) const
{
    return index == 0 ? previewSource_.fadeIn : previewSource_.fadeOut;
}

QRectF SourceEditorWaveformView::fadeGraphRect() const
{
    const QRect plot = waveformRect();
    const qreal inset = ThemeManager::instance().snapshot()->domains.curve.metrics.curveLineWidth / 2;
    return QRectF(QPointF(plot.left(), plot.top() + inset),
                  QPointF(plot.right(), plot.bottom() + 1 - inset));
}

QRectF SourceEditorWaveformView::fadeGripRect(int index) const
{
    const QRect plot = waveformRect();
    const double x = std::round(fadeTargetPosition({index, fadeGripPart(index)}).x());
    if (x < plot.left() || x > plot.right())
        return {};
    QRectF grip = fadeHandleRect(x, plot.top(), fadeGripCorner(index), ThemeManager::instance().metrics().timeAxis);
    const double first = std::round(fadeTargetPosition({0, FadePart::Start}).x());
    const double last = std::round(fadeTargetPosition({1, FadePart::End}).x()) + 1 - grip.width();
    grip.moveLeft(index == 0 ? std::max(first, std::min(grip.left(), last))
                             : std::min(last, std::max(first, grip.left())));
    return grip;
}

QPointF SourceEditorWaveformView::fadePointPosition(int index, float x, float value) const
{
    const auto& definition = fade(index);
    const double start = index == 0 ? double(previewSource_.trimStartFrame)
        : double(previewSource_.trimEndFrame.value_or(totalFrames())) - double(definition.durationFrames);
    const double frame = start + double(x) * double(definition.durationFrames);
    const QRectF graph = fadeGraphRect();
    return {graph.left() + (frame - viewStart_) / std::max(1.0, viewFrameCount()) * graph.width(),
            graph.bottom() - double(value) * graph.height()};
}

QPointF SourceEditorWaveformView::fadeTargetPosition(FadeHit target) const
{
    const auto& definition = fade(target.index);
    if (target.part == FadePart::Handle1 || target.part == FadePart::Handle2) {
        const auto& handles = definition.handles.front();
        return target.part == FadePart::Handle1
            ? fadePointPosition(target.index, handles.h1x, handles.h1y)
            : fadePointPosition(target.index, handles.h2x, handles.h2y);
    }
    const auto& point = target.part == FadePart::Start
        ? definition.curve.front() : definition.curve.back();
    return fadePointPosition(target.index, point.x, point.value);
}

std::optional<QPointF> SourceEditorWaveformView::fadeKnobPosition(FadeHit target) const
{
    const QRectF plot(waveformRect());
    const QPointF point = fadeTargetPosition(target);
    if (point.x() < plot.left() || point.x() > plot.right())
        return std::nullopt;
    return CurveRenderer::handleWithin(ThemeManager::instance().snapshot()->domains.curve, plot, point);
}

QPainterPath SourceEditorWaveformView::fadePath(int index) const
{
    QPainterPath path(fadeTargetPosition({index, FadePart::Start}));
    path.cubicTo(fadeTargetPosition({index, FadePart::Handle1}),
        fadeTargetPosition({index, FadePart::Handle2}),
        fadeTargetPosition({index, FadePart::End}));
    return path;
}

SourceEditorWaveformView::FadeHit SourceEditorWaveformView::hitTestFade(const QPoint& position) const
{
    if (!editable_ || presentation_ != Presentation::TrimEditor || totalFrames() == 0)
        return {};

    const auto theme = ThemeManager::instance().snapshot();
    const int padding = theme->ui.metrics.spacingXSmall;
    if (!waveformRect().adjusted(-padding, 0, padding, 0).contains(position))
        return {};
    const int first = selectedFade_ >= 0 ? selectedFade_ : 0;
    FadeHit nearest;
    qreal nearestDistance = 0.0;
    for (const int index : {first, 1 - first}) {
        const QRectF grip = fadeGripRect(index);
        if (grip.isEmpty() || !grip.adjusted(-padding, 0, padding, padding).contains(position))
            continue;
        const qreal centroid = index == 0 ? grip.left() + grip.width() / 3 : grip.right() - grip.width() / 3;
        const qreal distance = std::abs(position.x() - centroid);
        if (nearest.index < 0 || distance < nearestDistance) {
            nearest = {index, fadeGripPart(index)};
            nearestDistance = distance;
        }
    }
    if (nearest.index >= 0)
        return nearest;
    for (const int index : {first, 1 - first}) {
        if (fade(index).durationFrames == 0
            || (selectedFade_ != index && hoveredFade_.index != index))
            continue;
        for (const FadePart part : {FadePart::Handle1, FadePart::Handle2}) {
            const FadeHit target{index, part};
            const auto knob = fadeKnobPosition(target);
            if (knob && QLineF(position, *knob).length() <= theme->domains.curve.metrics.handleRadius + padding)
                return target;
        }
    }
    QPainterPathStroker stroke;
    stroke.setWidth(10.0);
    for (const int index : {first, 1 - first}) {
        if (fade(index).durationFrames > 0 && stroke.createStroke(fadePath(index)).contains(position))
            return {index, FadePart::Curve};
    }
    return {};
}

QString SourceEditorWaveformView::fadeTooltip(FadeHit target) const
{
    if (target.index < 0)
        return {};
    const QString name = target.index == 0 ? tr("Fade In") : tr("Fade Out");
    const QString duration = tr("%1: %2").arg(name, formatFrame(fade(target.index).durationFrames));
    if (target.part == FadePart::Handle1 || target.part == FadePart::Handle2)
        return duration + tr("\nDrag to shape the Bezier curve. Shift snaps to 45-degree angles.");
    if (target.part == FadePart::Curve)
        return duration + tr("\nDrag the curve to adjust its shape.");
    return duration + tr("\nDrag horizontally to adjust duration. Double-click to enter a value.")
        + tr("\nAlt-drag to pull its Bezier handle.");
}

uint64_t SourceEditorWaveformView::fadeDurationLimit(int index) const
{
    const uint64_t start = std::min(previewSource_.trimStartFrame, totalFrames());
    const uint64_t end = std::min(previewSource_.trimEndFrame.value_or(totalFrames()), totalFrames());
    const uint64_t span = end > start ? end - start : 0;
    return span - std::min(span, fade(1 - index).durationFrames);
}

void SourceEditorWaveformView::paintFadeGrips(QPainter& painter) const
{
    if (!editable_)
        return;
    const auto theme = ThemeManager::instance().snapshot();
    for (int index = 0; index < 2; ++index) {
        const QRectF grip = fadeGripRect(index);
        if (!grip.isEmpty())
            drawFadeHandle(painter, theme->domains.waveform.fadeHandle, grip, fadeGripCorner(index),
                hoveredFade_ == FadeHit{index, fadeGripPart(index)} ? theme->ui.colors.hoverOverlay : QColor());
    }
}

void SourceEditorWaveformView::paintFades(QPainter& painter)
{
    if (totalFrames() == 0)
        return;
    const auto theme = ThemeManager::instance().snapshot();
    painter.save();
    for (int index = 0; index < 2; ++index) {
        if (fade(index).durationFrames == 0)
            continue;
        CurveRenderData data;
        data.clipToPlot = true;
        data.graphRect = waveformRect();
        data.curveColor = theme->domains.waveform.fadeHandle;
        data.continuousPath = fadePath(index);
        if (editable_ && (selectedFade_ == index || hoveredFade_.index == index)) {
            for (const FadePart part : {FadePart::Handle1, FadePart::Handle2}) {
                const FadeHit target{index, part};
                if (const auto knob = fadeKnobPosition(target))
                    data.handles.append({fadeTargetPosition({index,
                        part == FadePart::Handle1 ? FadePart::Start : FadePart::End}),
                        *knob, activeFade_ == target, hoveredFade_ == target});
            }
        }
        CurveRenderer::renderForeground(painter, theme->domains.curve, data);
    }
    painter.restore();
}

void SourceEditorWaveformView::beginFadeDrag(FadeHit target, const QPoint& position, bool pullHandle)
{
    setFocus();
    originalSource_ = previewSource_;
    activeFade_ = target;
    hoveredFade_ = target;
    selectedFade_ = target.index;
    hoveredHandle_ = Handle::None;
    dragPosition_ = position;
    dragMoved_ = false;
    fadeDragOrigin_ = position;
    fadeGrabOffset_ = target.part == FadePart::Curve
        ? QPointF{} : fadeTargetPosition(target) - QPointF(position);
    fadePullingHandle_ = pullHandle;
    if (pullHandle)
        activeFade_.part = target.part == FadePart::Start ? FadePart::Handle1 : FadePart::Handle2;
    setCursor(fadeCursor(activeFade_));
    if (target.part == FadePart::Curve) {
        const QPainterPath path = fadePath(target.index);
        double lo = 0.0;
        double hi = 1.0;
        for (int step = 0; step < 32; ++step) {
            const double mid = (lo + hi) * 0.5;
            if (path.pointAtPercent(mid).x() < position.x())
                lo = mid;
            else
                hi = mid;
        }
        fadeDragT_ = std::clamp((lo + hi) * 0.5, 0.05, 0.95);
    }
    ToolTip::hideText();
    showHandleValue();
    update();
}

void SourceEditorWaveformView::setFadeDuration(int index, uint64_t duration)
{
    auto& definition = index == 0 ? previewSource_.fadeIn : previewSource_.fadeOut;
    const uint64_t next = std::min(duration, fadeDurationLimit(index));
    if (definition.durationFrames == next)
        return;
    definition.durationFrames = next;
    update();
    emit previewChanged();
}

void SourceEditorWaveformView::dragFade(const QPoint& position, Qt::KeyboardModifiers modifiers)
{
    if (activeFade_.index < 0 || (position == dragPosition_ && !dragMoved_))
        return;
    if (fadePullingHandle_) {
        const QPointF delta = QPointF(position) - fadeDragOrigin_;
        if (std::hypot(delta.x(), delta.y()) < 2.0)
            return;
        fadePullingHandle_ = false;
    }
    const int index = activeFade_.index;
    const FadePart part = activeFade_.part;
    dragMoved_ = true;
    dragPosition_ = position;
    if (part == fadeGripPart(index)) {
        const uint64_t frame = frameAt(position.x() + fadeGrabOffset_.x());
        const uint64_t edge = index == 0 ? previewSource_.trimStartFrame
            : previewSource_.trimEndFrame.value_or(totalFrames());
        const uint64_t duration = index == 0 ? (frame > edge ? frame - edge : 0)
            : (frame < edge ? edge - frame : 0);
        setFadeDuration(index, duration);
        showHandleValue();
        if (position.x() < waveformRect().left() || position.x() > waveformRect().right())
            edgeScroll_.start();
        else
            edgeScroll_.stop();
        return;
    }
    const QPointF left = fadePointPosition(index, 0.0f, 0.0f);
    const QPointF right = fadePointPosition(index, 1.0f, 1.0f);
    if (right.x() <= left.x())
        return;
    auto& definition = index == 0 ? previewSource_.fadeIn : previewSource_.fadeOut;
    auto& handles = definition.handles.front();
    if (part == FadePart::Curve) {
        const auto& original = index == 0 ? originalSource_.fadeIn : originalSource_.fadeOut;
        const auto& initial = original.handles.front();
        const QPointF delta((position.x() - fadeDragOrigin_.x()) / (right.x() - left.x()),
            (position.y() - fadeDragOrigin_.y()) / (right.y() - left.y()));
        QPointF first, second;
        curveDistributeBodyDelta(fadeDragT_, delta, &first, &second);
        handles = {float(std::clamp(initial.h1x + first.x(), 0.0, 1.0)),
                   float(std::clamp(initial.h1y + first.y(), 0.0, 1.0)),
                   float(std::clamp(initial.h2x + second.x(), 0.0, 1.0)),
                   float(std::clamp(initial.h2y + second.y(), 0.0, 1.0))};
    } else {
        QPointF target = QPointF(position) + fadeGrabOffset_;
        if (modifiers.testFlag(Qt::ShiftModifier)) {
            const QPointF anchor = fadeTargetPosition({index,
                part == FadePart::Handle1 ? FadePart::Start : FadePart::End});
            target = curveSnapHandleToAngle(anchor, target, QRectF(left, right).normalized());
        }
        const float x = float(std::clamp((target.x() - left.x()) / (right.x() - left.x()), 0.0, 1.0));
        const float y = float(std::clamp((target.y() - left.y()) / (right.y() - left.y()), 0.0, 1.0));
        if (part == FadePart::Handle1) {
            handles.h1x = x;
            handles.h1y = y;
        } else {
            handles.h2x = x;
            handles.h2y = y;
        }
    }
    update();
    emit previewChanged();
}

void SourceEditorWaveformView::showFadeMenu(FadeHit target, const QPoint& position)
{
    cancelGesture();
    const int index = target.index;
    selectedFade_ = index;
    ToolTip::hideText();
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("sourceFadeContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* enter = menu->addAction(tr("Enter Duration..."), this,
        [this, index] { editHandleValue(Handle::None, index); });
    enter->setObjectName(QStringLiteral("sourceFadeEnterDuration"));
    const auto& definition = fade(index);
    addCurvePresetMenu(menu, definition.curve.front(), definition.curve.back(),
        definition.handles.front(), CurveAxisScale::LinearValue, [this, index](CurvePreset preset) {
        originalSource_ = previewSource_;
        auto& definition = index == 0 ? previewSource_.fadeIn : previewSource_.fadeOut;
        definition.handles = {curvePresetHandles(preset, definition.curve.front(), definition.curve.back())};
        if (previewSource_ != originalSource_) {
            originalSource_ = previewSource_;
            emit previewChanged();
            if (commit_)
                commit_(previewSource_);
        }
        update();
    });
    auto* remove = menu->addAction(tr("Remove Fade"), this, [this, index] {
        originalSource_ = previewSource_;
        setFadeDuration(index, 0);
        if (previewSource_ != originalSource_) {
            originalSource_ = previewSource_;
            if (commit_)
                commit_(previewSource_);
        }
    });
    remove->setObjectName(QStringLiteral("sourceFadeRemove"));
    remove->setEnabled(fade(index).durationFrames > 0);
    menu->popup(position);
    update();
}

}
