#include "TransitionFadeTimeline.h"

#include "Core/CurveSemantics.h"
#include "Core/FontManager.h"
#include "Core/NumericFormat.h"
#include "Core/ThemeManager.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Widgets/Common/TimeAxis.h"
#include "Widgets/CurveEditor/CurveCanvas.h"
#include "Widgets/CurveEditor/CurveRenderer.h"
#include "Widgets/Timeline/TimelineRenderer.h"

#include <QContextMenuEvent>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace harken::studio {

namespace {

constexpr double kMinimumSpan = 0.05;
constexpr double kMaximumSpan = 600.0;
constexpr double kSnapPixels = 6.0;
constexpr int kOut = 0;
constexpr int kIn = 1;

QString secondsText(double seconds)
{
    return QStringLiteral("%1 s").arg(formatDecimal(seconds, 3));
}

}

TransitionFadeTimeline::TransitionFadeTimeline(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionFadeTimeline"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged,
            this, [this] { updateGeometry(); update(); });
    connect(&WaveformCache::instance(), &WaveformCache::cacheReady, this, [this](const QString& path) {
        if (waveforms_.remove(path) > 0)
            update();
    });
}

void TransitionFadeTimeline::setPreview(const TransitionPreview& preview, const TransitionRuleDef& rule)
{
    if (active_.side >= 0)
        return;
    rule_ = rule;
    preview_ = preview;
    original_ = preview;
    update();
    emit viewChanged();
}

void TransitionFadeTimeline::fitView()
{
    double extent = 1.0;
    if (!preview_.source.midBody)
        extent = std::max(extent, std::min(preview_.source.edgeEnd, 8.0));
    if (!preview_.target.midBody)
        extent = std::max(extent, std::min(-preview_.target.edgeStart, 8.0));
    for (int side : {kOut, kIn}) {
        const TransitionFadeDef& definition = fade(side);
        extent = std::max({extent, std::abs(double(definition.offsetSeconds)),
                           std::abs(double(definition.offsetSeconds + definition.durationSeconds))});
    }
    extent *= 1.25;
    viewStart_ = -extent;
    viewSpan_ = extent * 2.0;
    update();
    emit viewChanged();
}

double TransitionFadeTimeline::contentStart() const
{
    double start = std::min({preview_.source.start, std::max(preview_.target.start, -60.0), viewStart_});
    for (int side : {kOut, kIn})
        start = std::min(start, double(fade(side).offsetSeconds));
    return start;
}

double TransitionFadeTimeline::contentEnd() const
{
    double end = std::max({std::min(preview_.source.end, 60.0), preview_.target.end, viewStart_ + viewSpan_});
    for (int side : {kOut, kIn})
        end = std::max(end, double(fade(side).offsetSeconds + fade(side).durationSeconds));
    return end;
}

void TransitionFadeTimeline::setViewStart(double seconds)
{
    viewStart_ = seconds;
    update();
    emit viewChanged();
}

void TransitionFadeTimeline::zoomBy(double factor)
{
    const double pivot = viewStart_ + viewSpan_ / 2.0;
    const double span = std::clamp(viewSpan_ / factor, kMinimumSpan, kMaximumSpan);
    viewStart_ = pivot - span / 2.0;
    viewSpan_ = span;
    update();
    emit viewChanged();
}

const WaveformPeakData* TransitionFadeTimeline::waveform(const QString& path) const
{
    if (path.isEmpty())
        return nullptr;
    auto it = waveforms_.constFind(path);
    if (it == waveforms_.constEnd()) {
        WaveformPeakData peaks;
        if (!WaveformCache::load(path, peaks))
            peaks = {};
        it = waveforms_.insert(path, std::move(peaks));
    }
    return it->isValid() ? &*it : nullptr;
}

QSize TransitionFadeTimeline::sizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return {metrics.timeline.laneHeight * 8, metrics.timeline.rulerHeight + metrics.timeline.laneHeight * 4};
}

QSize TransitionFadeTimeline::minimumSizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return {metrics.timeline.laneHeight * 4, metrics.timeline.rulerHeight + metrics.timeline.laneHeight * 2};
}

TransitionFadeDef& TransitionFadeTimeline::fade(int side)
{
    return side == kOut ? preview_.fadeOut : preview_.fadeIn;
}

const TransitionFadeDef& TransitionFadeTimeline::fade(int side) const
{
    return side == kOut ? preview_.fadeOut : preview_.fadeIn;
}

QRect TransitionFadeTimeline::rulerRect() const
{
    return {0, 0, width(), ThemeManager::instance().metrics().timeline.rulerHeight};
}

QRect TransitionFadeTimeline::plotRect() const
{
    const QRect ruler = rulerRect();
    return {0, ruler.bottom() + 1, width(), std::max(0, height() - ruler.height())};
}

QRect TransitionFadeTimeline::laneRect(int side) const
{
    const QRect plot = plotRect();
    const int half = plot.height() / 2;
    return side == kOut ? QRect(plot.left(), plot.top(), plot.width(), half)
                        : QRect(plot.left(), plot.top() + half, plot.width(), plot.height() - half);
}

QRectF TransitionFadeTimeline::fadeRect(int side) const
{
    const auto& metrics = ThemeManager::instance().metrics();
    const QRect lane = laneRect(side);
    const int title = TimelineRenderer::clipTitleHeight(metrics);
    return QRectF(lane.left(), lane.top() + metrics.timeline.clipBottomInset + title,
                  lane.width(), std::max(1, lane.height() - metrics.timeline.clipBottomInset * 2 - title));
}

double TransitionFadeTimeline::xAt(double seconds) const
{
    const QRect plot = plotRect();
    return plot.left() + (seconds - viewStart_) / viewSpan_ * plot.width();
}

double TransitionFadeTimeline::secondsAt(double x) const
{
    const QRect plot = plotRect();
    return viewStart_ + (x - plot.left()) / std::max(1, plot.width()) * viewSpan_;
}

QPointF TransitionFadeTimeline::fadePoint(int side, float x, float progress) const
{
    const TransitionFadeDef& definition = fade(side);
    const QRectF area = fadeRect(side);
    const float gain = side == kOut ? 1.0f - progress : progress;
    return {xAt(definition.offsetSeconds + double(x) * definition.durationSeconds),
            area.bottom() - double(gain) * area.height()};
}

QPointF TransitionFadeTimeline::targetPoint(Hit target) const
{
    const TransitionFadeDef& definition = fade(target.side);
    if (target.part == Part::Handle1 || target.part == Part::Handle2) {
        const CurveHandlePairDef& handles = definition.handles.front();
        return target.part == Part::Handle1 ? fadePoint(target.side, handles.h1x, handles.h1y)
                                            : fadePoint(target.side, handles.h2x, handles.h2y);
    }
    const CurvePointDef& point = target.part == Part::Start ? definition.curve.front()
                                                            : definition.curve.back();
    return fadePoint(target.side, point.x, point.value);
}

const TransitionPreviewClip& TransitionFadeTimeline::clipFor(int side) const
{
    return side == kOut ? preview_.source : preview_.target;
}

bool TransitionFadeTimeline::fadeApplies(int side) const
{
    return (side == kOut ? preview_.effective.fadeOut : preview_.effective.fadeIn).applies();
}

bool TransitionFadeTimeline::singleSegment(int side) const
{
    return fade(side).curve.size() == 2 && fade(side).handles.size() == 1;
}

QPainterPath TransitionFadeTimeline::fadePath(int side) const
{
    QPainterPath path(targetPoint({side, Part::Start}));
    if (singleSegment(side)) {
        path.cubicTo(targetPoint({side, Part::Handle1}), targetPoint({side, Part::Handle2}),
                     targetPoint({side, Part::End}));
        return path;
    }
    const TransitionFadeDef& definition = fade(side);
    constexpr int kSamples = 64;
    for (int step = 1; step <= kSamples; ++step) {
        const float x = float(step) / kSamples;
        path.lineTo(fadePoint(side, x, curveBezierValueAt(definition.curve, definition.handles, x)));
    }
    return path;
}

TransitionFadeTimeline::Hit TransitionFadeTimeline::hitTest(const QPoint& position) const
{
    const int first = selected_ >= 0 ? selected_ : kOut;
    const auto near = [&](Hit target, qreal radius) {
        return QLineF(position, targetPoint(target)).length() <= radius;
    };
    for (int side : {first, 1 - first}) {
        if (!laneRect(side).contains(position) || !fadeApplies(side))
            continue;
        for (Part part : {Part::End, Part::Start})
            if (near({side, part}, 9.0))
                return {side, part};
        if (fade(side).durationSeconds > 0.0f && singleSegment(side)
            && (selected_ == side || hovered_.side == side))
            for (Part part : {Part::Handle1, Part::Handle2})
                if (near({side, part}, 8.0))
                    return {side, part};
        QPainterPathStroker stroke;
        stroke.setWidth(10.0);
        if (fade(side).durationSeconds > 0.0f && stroke.createStroke(fadePath(side)).contains(position))
            return {side, Part::Curve};
    }
    return {};
}

double TransitionFadeTimeline::snapped(double seconds) const
{
    for (double candidate : {0.0, preview_.source.edgeStart, preview_.source.edgeEnd,
                             preview_.target.edgeStart, preview_.target.edgeEnd})
        if (std::abs(xAt(seconds) - xAt(candidate)) <= kSnapPixels)
            return candidate;
    return seconds;
}

void TransitionFadeTimeline::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const auto theme = ThemeManager::instance().snapshot();
    const auto& colors = theme->ui.colors;
    const auto& metrics = theme->ui.metrics;
    const QRect plot = plotRect();
    const QFontMetrics captionMetrics(FontManager::instance().getFont(FontRole::Caption), this);
    const TimeAxisTicks ticks = buildTimeAxisTicks(viewStart_, viewSpan_, plot.width(), 0.001, 3, captionMetrics);

    const QRect ruler = rulerRect();
    painter.fillRect(ruler, theme->domains.timeline.rulerBackground);
    drawTimeAxisRuler(painter, theme->domains.timeline.grid, colors.textSecondary, metrics.timeAxis,
                      ruler, ruler.bottom(), ticks);

    for (int side : {kOut, kIn})
        paintLane(painter, *theme, ticks, side);
    paintLead(painter, *theme);

    const int sync = int(std::lround(xAt(0.0)));
    painter.fillRect(QRect(sync - 1, ruler.bottom() - metrics.spacingSmall, 2,
                           plot.bottom() - ruler.bottom() + metrics.spacingSmall + 1), colors.textPrimary);

    painter.save();
    painter.setClipRect(plot);
    for (int side : {kOut, kIn}) {
        if (!fadeApplies(side))
            continue;
        CurveRenderData curve;
        curve.frameVisible = false;
        curve.clipToPlot = true;
        curve.graphRect = fadeRect(side);
        curve.curveColor = theme->domains.curve.colors.gridFade;
        const bool hasDuration = fade(side).durationSeconds > 0.0f;
        if (hasDuration)
            curve.continuousPath = fadePath(side);
        for (Part part : {Part::Start, Part::End})
            curve.points.append({targetPoint({side, part}), selected_ == side, hovered_ == Hit{side, part}, {}});
        if (hasDuration && singleSegment(side) && (selected_ == side || hovered_.side == side)) {
            curve.handles.append({targetPoint({side, Part::Start}), targetPoint({side, Part::Handle1}),
                                  active_ == Hit{side, Part::Handle1}});
            curve.handles.append({targetPoint({side, Part::End}), targetPoint({side, Part::Handle2}),
                                  active_ == Hit{side, Part::Handle2}});
        }
        CurveRenderer::renderForeground(painter, theme->domains.curve, curve);
    }
    painter.restore();
}

void TransitionFadeTimeline::paintLane(QPainter& painter, const ThemeSnapshot& theme, const TimeAxisTicks& ticks, int side)
{
    const auto& colors = theme.ui.colors;
    const auto& metrics = theme.ui.metrics;
    const auto& timeline = theme.domains.timeline;
    const TransitionPreviewClip& clip = clipFor(side);
    const QRect plot = plotRect();
    const QRect lane = laneRect(side);
    const int title = TimelineRenderer::clipTitleHeight(metrics);
    const QColor edge = side == kOut ? timeline.exit : timeline.entry;

    painter.save();
    painter.setClipRect(lane);
    painter.fillRect(lane, timeline.trackBackground);
    painter.fillRect(QRect(lane.left(), lane.bottom(), lane.width(), 1), timeline.border);
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const QFontMetrics caption(painter.font());
    const int sync = int(std::lround(xAt(0.0)));
    const int padding = metrics.spacingSmall;

    if (clip.kind == TransitionPreviewClip::Kind::None) {
        painter.setPen(colors.textSecondary);
        painter.drawText(side == kOut ? QRect(lane.left(), lane.top(), sync - lane.left(), lane.height())
                                      : QRect(sync, lane.top(), lane.right() - sync, lane.height()),
                         Qt::AlignCenter | Qt::TextWordWrap, side == kOut
            ? tr("None: nothing is playing before the sync point")
            : tr("None: nothing enters at the sync point"));
        painter.restore();
        return;
    }

    const bool openStart = clip.kind == TransitionPreviewClip::Kind::Varies || (side == kOut && clip.midBody);
    const bool openEnd = clip.kind == TransitionPreviewClip::Kind::Varies && side == kIn;
    const double left = openStart && side == kOut ? std::min(clip.start, viewStart_) : clip.start;
    const double right = openEnd ? std::max(clip.end, viewStart_ + viewSpan_) : clip.end;
    const QRect body(int(std::floor(xAt(left))), lane.top() + metrics.timeline.clipBottomInset,
                     std::max(2, int(std::ceil(xAt(right) - xAt(left)))),
                     lane.height() - metrics.timeline.clipBottomInset * 2);
    const QRect visible = body.intersected(plot);
    QColor fill = clip.color.isValid() ? clip.color : timeline.clip;
    QColor surface = fill;
    surface.setAlphaF(0.22f);
    painter.fillRect(visible, surface);
    QColor header = fill;
    header.setAlphaF(0.55f);
    painter.fillRect(QRect(visible.left(), body.top(), visible.width(), title), header);

    const QRect content = body.adjusted(0, title, 0, 0);
    if (clip.waveformView) {
        if (const auto* peaks = waveform(clip.waveformPath)) {
            TimelineRenderData data;
            data.viewport = lane;
            data.frameless = true;
            TimelineStyleView style;
            style.canvasBackground = Qt::transparent;
            style.canvasBorder = Qt::transparent;
            style.timeline = timeline;
            style.timeline.trackBackground = Qt::transparent;
            style.music = theme.domains.music;
            style.waveform = theme.domains.waveform;
            style.metrics = metrics;
            style.accent = colors.activated;
            style.textPrimary = colors.textPrimary;
            TimelineClipItem item;
            item.rect = body;
            item.objectColor = clip.color;
            item.waveform = peaks;
            item.waveformPath = clip.waveformPath;
            item.waveformView = clip.waveformView;
            item.waveformViewport = content;
            item.waveformRect = content.intersected(plot);
            const double frames = double(clip.waveformView->endFrame() - clip.waveformView->startFrame());
            const double scale = frames / std::max(1.0, xAt(clip.end) - xAt(clip.start));
            item.waveformStartFrame = double(clip.waveformView->startFrame())
                + (item.waveformRect.left() - xAt(clip.start)) * scale;
            item.waveformFrameCount = item.waveformRect.width() * scale;
            data.clipItems.append(item);
            TimelineRenderer::render(painter, style, data);
        }
    } else if (clip.partRows > 0) {
        const double rowHeight = double(content.height()) / clip.partRows;
        QColor part = fill;
        part.setAlphaF(0.5f);
        for (const auto& entry : clip.parts) {
            const double partLeft = std::max(xAt(entry.start), double(plot.left()) - 2);
            const double partRight = std::min(xAt(entry.end), double(plot.right()) + 2);
            if (partRight <= partLeft) continue;
            painter.fillRect(QRectF(partLeft, content.top() + entry.row * rowHeight + 1,
                                    partRight - partLeft - 1, std::max(2.0, rowHeight - 2)), part);
        }
    }

    const auto range = [&](double from, double to) {
        return QRect(int(std::floor(xAt(from))), body.top(),
                     std::max(0, int(std::ceil(xAt(to) - xAt(from)))), body.height()).intersected(plot);
    };
    const auto silence = [&](double from, double to) {
        if (to > from) painter.fillRect(range(from, to), timeline.outOfSpanVeil);
    };
    silence(left, clip.playedStart);
    silence(clip.playedEnd, right);
    drawTimeAxisGrid(painter, timeline.grid, lane, ticks);

    if (clip.hasEdge()) {
        const QRect area = range(clip.edgeStart, clip.edgeEnd);
        if (!area.isEmpty()) {
            QColor tint = edge;
            tint.setAlphaF(0.20f);
            painter.fillRect(area, clip.kind == TransitionPreviewClip::Kind::Varies
                ? QBrush(tint, Qt::BDiagPattern) : QBrush(tint));
            const double boundary = side == kOut ? clip.edgeStart : clip.edgeEnd;
            if (std::abs(boundary) > 1e-6)
                painter.fillRect(QRect(int(std::lround(xAt(boundary))), body.top(), 1, body.height()), edge);
            const QString text = side == kOut
                ? clip.kind == TransitionPreviewClip::Kind::Varies ? tr("Post-Exit, if any") : tr("Post-Exit")
                : clip.kind == TransitionPreviewClip::Kind::Varies ? tr("Pre-Entry, if any") : tr("Pre-Entry");
            painter.setPen(edge);
            painter.drawText(area.adjusted(padding, 0, -padding, -padding),
                (side == kOut ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignBottom,
                caption.elidedText(text, Qt::ElideRight, std::max(0, area.width() - 2 * padding)));
        }
    }

    const QString region = side == kOut ? tr("Post-Sync") : tr("Pre-Sync");
    const QString role = side == kOut ? tr("Source") : tr("Target");
    const QRect titleRow(plot.left() + padding, body.top(), plot.width() - 2 * padding, title);
    painter.setPen(colors.textPrimary);
    const int icon = std::min(title - 2, metrics.iconExtent);
    const QRect name = side == kOut
        ? QRect(titleRow.left(), titleRow.top(), std::max(0, sync - padding - titleRow.left()), title)
        : QRect(sync + padding, titleRow.top(), std::max(0, titleRow.right() - sync - padding), title);
    const QString label = QStringLiteral("%1 \u00b7 %2").arg(role, clip.name);
    const QString elided = caption.elidedText(label, Qt::ElideRight, std::max(0, name.width() - icon - padding));
    const int textWidth = caption.horizontalAdvance(elided);
    const int iconLeft = side == kOut ? name.right() - textWidth - icon - padding : name.left();
    if (!clip.icon.isNull() && name.width() > icon)
        clip.icon.paint(&painter, QRect(iconLeft, name.top() + (title - icon) / 2, icon, icon));
    painter.drawText(QRect(iconLeft + icon + padding, name.top(), textWidth + 1, title), Qt::AlignVCenter, elided);
    painter.setPen(colors.textSecondary);
    const QRect regionRect = side == kOut
        ? QRect(sync + padding, titleRow.top(), std::max(0, titleRow.right() - sync - padding), title)
        : QRect(titleRow.left(), titleRow.top(), std::max(0, sync - padding - titleRow.left()), title);
    painter.drawText(regionRect, (side == kOut ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter,
                     caption.elidedText(region, Qt::ElideRight, regionRect.width()));
    painter.restore();
}

void TransitionFadeTimeline::paintLead(QPainter& painter, const ThemeSnapshot& theme)
{
    const double lead = preview_.leadSeconds();
    if (lead <= 0.0 || !preview_.effective.preEntry.applies())
        return;
    const QRect lane = laneRect(kIn);
    const auto& metrics = theme.ui.metrics;
    const double left = std::max(xAt(-lead), double(plotRect().left()));
    const double right = xAt(0.0);
    if (right - left < 4.0)
        return;
    const double y = lane.bottom() - metrics.timeline.clipBottomInset - metrics.spacingXSmall;
    painter.save();
    painter.setPen(QPen(theme.ui.colors.activated, 2.0));
    painter.drawLine(QPointF(left, y), QPointF(right, y));
    painter.drawLine(QPointF(left, y - 4), QPointF(left, y + 2));
    painter.restore();
}

QString TransitionFadeTimeline::laneTooltip(int side) const
{
    const TransitionPreviewClip& clip = clipFor(side);
    if (clip.kind == TransitionPreviewClip::Kind::None)
        return side == kOut ? preview_.effective.fadeOut.reason : preview_.effective.fadeIn.reason;
    QStringList lines;
    if (side == kOut) {
        lines << tr("Post-Sync: everything the source has after the sync point. The shaded part stays silent.");
        if (clip.midBody)
            lines << tr("The source leaves in the middle of its body. While it fades out it keeps playing as usual, including its next loop or item. Where it is at that moment depends on playback; the picture assumes the middle.");
    } else {
        lines << tr("Pre-Sync: everything the target has before the sync point. The shaded part stays silent.");
        if (clip.midBody)
            lines << tr("The target joins somewhere inside its body. Where exactly depends on playback; the picture assumes the middle.");
        if (preview_.leadSeconds() > 0.0)
            lines << tr("The marked length of %1 has to play before the sync point. It is what can come too late.")
                         .arg(secondsText(preview_.leadSeconds()));
    }
    if (clip.kind == TransitionPreviewClip::Kind::Varies)
        lines << tr("This endpoint stands for more than one content, so its Pre-Entry and Post-Exit are only sketched.");
    return lines.join(QStringLiteral("\n\n"));
}

void TransitionFadeTimeline::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton) {
        panning_ = true;
        panOrigin_ = secondsAt(event->position().x());
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const Hit hit = hitTest(event->pos());
    selected_ = hit.side >= 0 ? hit.side
        : laneRect(kOut).contains(event->pos()) ? kOut
        : laneRect(kIn).contains(event->pos()) ? kIn : -1;
    active_ = hit;
    original_ = preview_;
    dragOrigin_ = event->pos();
    moving_ = hit.part == Part::Curve && event->modifiers().testFlag(Qt::ShiftModifier);
    grabOffset_ = hit.part == Part::Start || hit.part == Part::End
        ? targetPoint(hit).x() - event->position().x() : 0.0;
    if (hit.part == Part::Curve && !moving_) {
        const QPainterPath path = fadePath(hit.side);
        double low = 0.0;
        double high = 1.0;
        for (int step = 0; step < 32; ++step) {
            const double middle = (low + high) * 0.5;
            (path.pointAtPercent(middle).x() < event->position().x() ? low : high) = middle;
        }
        dragT_ = std::clamp((low + high) * 0.5, 0.05, 0.95);
    }
    update();
}

void TransitionFadeTimeline::dragTo(const QPoint& position, Qt::KeyboardModifiers modifiers)
{
    const int side = active_.side;
    TransitionFadeDef& definition = fade(side);
    const TransitionFadeDef& initial = side == kOut ? original_.fadeOut : original_.fadeIn;
    const double start = initial.offsetSeconds;
    const double end = start + initial.durationSeconds;
    switch (active_.part) {
    case Part::Start: {
        const double next = std::min(snapped(secondsAt(position.x() + grabOffset_)), end);
        definition.offsetSeconds = float(next);
        definition.durationSeconds = float(end - next);
        break;
    }
    case Part::End: {
        const double next = std::max(snapped(secondsAt(position.x() + grabOffset_)), start);
        definition.durationSeconds = float(next - start);
        break;
    }
    case Part::Curve: {
        if (moving_) {
            const double shift = secondsAt(position.x()) - secondsAt(dragOrigin_.x());
            const double next = snapped(start + shift);
            definition.offsetSeconds = float(next != start + shift
                ? next : snapped(end + shift) - initial.durationSeconds);
            break;
        }
        const QPointF left = fadePoint(side, 0.0f, 0.0f);
        const QPointF right = fadePoint(side, 1.0f, 1.0f);
        if (!singleSegment(side) || std::abs(right.x() - left.x()) < 1.0
            || std::abs(right.y() - left.y()) < 1.0)
            return;
        const CurveHandlePairDef& handles = initial.handles.front();
        const QPointF delta((position.x() - dragOrigin_.x()) / (right.x() - left.x()),
                            (position.y() - dragOrigin_.y()) / (right.y() - left.y()));
        QPointF first;
        QPointF second;
        curveDistributeBodyDelta(dragT_, delta, &first, &second);
        definition.handles.front() = {
            float(std::clamp(handles.h1x + first.x(), 0.0, 1.0)),
            float(std::clamp(handles.h1y + first.y(), 0.0, 1.0)),
            float(std::clamp(handles.h2x + second.x(), 0.0, 1.0)),
            float(std::clamp(handles.h2y + second.y(), 0.0, 1.0))};
        break;
    }
    case Part::Handle1:
    case Part::Handle2: {
        const QPointF left = fadePoint(side, 0.0f, 0.0f);
        const QPointF right = fadePoint(side, 1.0f, 1.0f);
        if (std::abs(right.x() - left.x()) < 1.0 || std::abs(right.y() - left.y()) < 1.0)
            return;
        QPointF target = position;
        if (modifiers.testFlag(Qt::ShiftModifier))
            target = curveSnapHandleToAngle(
                targetPoint({side, active_.part == Part::Handle1 ? Part::Start : Part::End}),
                target, QRectF(left, right).normalized());
        const float x = float(std::clamp((target.x() - left.x()) / (right.x() - left.x()), 0.0, 1.0));
        const float y = float(std::clamp((target.y() - left.y()) / (right.y() - left.y()), 0.0, 1.0));
        CurveHandlePairDef& handles = definition.handles.front();
        if (active_.part == Part::Handle1) {
            handles.h1x = x;
            handles.h1y = y;
        } else {
            handles.h2x = x;
            handles.h2y = y;
        }
        break;
    }
    case Part::None:
        return;
    }
    refreshPlayedRange(&preview_, rule_);
    setToolTip(tooltipFor(active_));
    update();
    emit fadesPreviewed(preview_.fadeOut, preview_.fadeIn);
}

void TransitionFadeTimeline::mouseMoveEvent(QMouseEvent* event)
{
    if (panning_) {
        viewStart_ += panOrigin_ - secondsAt(event->position().x());
        update();
        emit viewChanged();
        return;
    }
    if (active_.side >= 0) {
        dragTo(event->pos(), event->modifiers());
        return;
    }
    const Hit hit = hitTest(event->pos());
    if (hit.side < 0) {
        const int lane = laneRect(kOut).contains(event->pos()) ? kOut : laneRect(kIn).contains(event->pos()) ? kIn : -1;
        setToolTip(lane >= 0 ? laneTooltip(lane) : tooltipFor(hit));
    }
    if (!(hit == hovered_)) {
        hovered_ = hit;
        if (hit.side >= 0) setToolTip(tooltipFor(hit));
        setCursor(hit.part == Part::Start || hit.part == Part::End ? Qt::SizeHorCursor
                  : hit.part == Part::None ? Qt::ArrowCursor : Qt::PointingHandCursor);
        update();
    }
}

void TransitionFadeTimeline::finishDrag(bool commit)
{
    const bool changed = !(preview_.fadeOut == original_.fadeOut) || !(preview_.fadeIn == original_.fadeIn);
    active_ = {};
    moving_ = false;
    if (changed && commit)
        emit fadesCommitted(preview_.fadeOut, preview_.fadeIn);
    original_ = preview_;
    update();
}

void TransitionFadeTimeline::mouseReleaseEvent(QMouseEvent* event)
{
    if (panning_ && event->button() == Qt::MiddleButton) {
        panning_ = false;
        unsetCursor();
        return;
    }
    if (event->button() == Qt::LeftButton && active_.side >= 0)
        finishDrag(true);
    else
        QWidget::mouseReleaseEvent(event);
}

void TransitionFadeTimeline::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && hitTest(event->pos()).side < 0)
        fitView();
    else
        QWidget::mouseDoubleClickEvent(event);
}

void TransitionFadeTimeline::wheelEvent(QWheelEvent* event)
{
    const double steps = event->angleDelta().y() / 120.0;
    if (steps == 0.0) {
        event->ignore();
        return;
    }
    if (event->modifiers().testFlag(Qt::ShiftModifier)) {
        viewStart_ -= steps * viewSpan_ * 0.1;
    } else {
        const double pivot = secondsAt(event->position().x());
        const double span = std::clamp(viewSpan_ * std::pow(0.8, steps), kMinimumSpan, kMaximumSpan);
        viewStart_ = pivot - (pivot - viewStart_) * span / viewSpan_;
        viewSpan_ = span;
    }
    update();
    emit viewChanged();
    event->accept();
}

void TransitionFadeTimeline::contextMenuEvent(QContextMenuEvent* event)
{
    const Hit hit = hitTest(event->pos());
    const int side = hit.side >= 0 ? hit.side
        : laneRect(kOut).contains(event->pos()) ? kOut
        : laneRect(kIn).contains(event->pos()) ? kIn : -1;
    if (side < 0 || !fadeApplies(side))
        return;
    selected_ = side;
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("transitionFadeContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(side == kOut ? tr("Fade Out") : tr("Fade In"));
    auto* linear = menu->addAction(tr("Reset to Linear"), this, [this, side] { resetCurve(side); });
    linear->setObjectName(QStringLiteral("transitionFadeResetCurve"));
    linear->setEnabled(fade(side).durationSeconds > 0.0f);
    auto* remove = menu->addAction(tr("Remove Fade"), this, [this, side] { resetFade(side); });
    remove->setObjectName(QStringLiteral("transitionFadeRemove"));
    remove->setEnabled(!(fade(side) == canonicalTransitionFade()));
    menu->addSeparator();
    menu->addAction(tr("Fit View"), this, [this] { fitView(); });
    menu->popup(event->globalPos());
    update();
}

void TransitionFadeTimeline::leaveEvent(QEvent* event)
{
    if (hovered_.side >= 0 && active_.side < 0) {
        hovered_ = {};
        update();
    }
    QWidget::leaveEvent(event);
}

void TransitionFadeTimeline::resetFade(int side)
{
    original_ = preview_;
    fade(side) = canonicalTransitionFade();
    refreshPlayedRange(&preview_, rule_);
    finishDrag(true);
}

void TransitionFadeTimeline::resetCurve(int side)
{
    original_ = preview_;
    const TransitionFadeDef canonical = canonicalTransitionFade();
    fade(side).curve = canonical.curve;
    fade(side).handles = {{1.0f / 3.0f, 1.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f}};
    refreshPlayedRange(&preview_, rule_);
    finishDrag(true);
}

QString TransitionFadeTimeline::tooltipFor(Hit target) const
{
    if (target.side < 0)
        return tr("Wheel to zoom, Shift+wheel or middle-drag to pan. Double-click to fit.");
    const TransitionFadeDef& definition = fade(target.side);
    const QString summary = tr("%1\nStart: %2\nDuration: %3")
        .arg(target.side == kOut ? tr("Fade Out") : tr("Fade In"),
             secondsText(definition.offsetSeconds), secondsText(definition.durationSeconds));
    switch (target.part) {
    case Part::Start:
        return summary + tr("\nDrag to move the fade start.");
    case Part::End:
        return summary + tr("\nDrag to adjust the duration.");
    case Part::Curve:
        return summary + tr("\nDrag to shape the curve. Shift-drag to move the fade.");
    case Part::Handle1:
    case Part::Handle2:
        return summary + tr("\nDrag to shape the Bezier curve. Shift snaps to 45-degree angles.");
    case Part::None:
        break;
    }
    return summary;
}

}
