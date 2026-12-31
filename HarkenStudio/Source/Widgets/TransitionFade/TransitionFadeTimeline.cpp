#include "TransitionFadeTimeline.h"
#include "TransitionText.h"

#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/AssetPipeline/WaveformDetail.h"
#include "Core/CurveSemantics.h"
#include "Core/FontManager.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"
#include "Widgets/Common/WaveformRenderer.h"
#include "Widgets/CurveEditor/CurveCanvas.h"
#include "Widgets/CurveEditor/CurvePresetMenu.h"
#include "Widgets/CurveEditor/CurveRenderer.h"
#include "Widgets/Timeline/TimelineRenderer.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>

namespace harken::studio {
namespace {

constexpr double kMinimumSpan = 0.05;
constexpr double kMaximumSpan = 600.0;
constexpr double kMinimumReach = 1.0;
constexpr double kFitMargin = 1.25;
constexpr qreal kPlayingOpacity = 0.30;
constexpr qreal kBeyondOpacity = 0.12;
constexpr qreal kClipOpacity = 0.36;
constexpr qreal kSilentClipOpacity = 0.14;
constexpr qreal kEdgeOpacity = 0.14;
constexpr std::array kSides{TransitionFadeSide::Out, TransitionFadeSide::In};

QColor faded(QColor color, qreal opacity)
{
    color.setAlphaF(float(color.alphaF() * opacity));
    return color;
}

double milliseconds(double seconds)
{
    return std::round(seconds * 1000.0) / 1000.0;
}

CurveHandlePairDef mirrored(const CurveHandlePairDef& handles)
{
    return {handles.h1x, 1.0f - handles.h1y, handles.h2x, 1.0f - handles.h2y};
}

double bezierParameterAt(const CurveHandlePairDef& handles, double x)
{
    double low = 0.0;
    double high = 1.0;
    for (int step = 0; step < 32; ++step) {
        const double t = (low + high) / 2.0;
        const double u = 1.0 - t;
        const double reached = 3.0 * u * u * t * handles.h1x + 3.0 * u * t * t * handles.h2x + t * t * t;
        (reached < x ? low : high) = t;
    }
    return std::clamp((low + high) / 2.0, 0.05, 0.95);
}

}

TransitionFadeTimeline::TransitionFadeTimeline(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionFadeTimeline"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, [this] {
        updateGeometry();
        update();
    });
    const auto shows = [this](const QString& path) {
        return preview_.source.waveformPath == path || preview_.target.waveformPath == path;
    };
    connect(&WaveformCache::instance(), &WaveformCache::cacheReady, this, [this, shows](const QString& path) {
        if (!shows(path)) return;
        loadWaveforms();
        update();
    });
    connect(&WaveformDetail::instance(), &WaveformDetail::ready, this, [this, shows](const QString& path) {
        if (shows(path)) update();
    });
}

void TransitionFadeTimeline::loadWaveforms()
{
    const auto load = [](const TransitionPreviewLane& lane) {
        return lane.waveformView ? WaveformCache::loadShared(lane.waveformPath) : nullptr;
    };
    sourceWaveform_ = load(preview_.source);
    targetWaveform_ = load(preview_.target);
}

void TransitionFadeTimeline::setPreview(const TransitionPreview& preview)
{
    if (active_) return;
    preview_ = preview;
    loadWaveforms();
    if (selected_ && !field(*selected_).used()) selected_.reset();
    hovered_ = {};
    update();
    emit viewChanged();
}

TransitionField<TransitionFadeDef>& TransitionFadeTimeline::field(Side side)
{
    return side == Side::Out ? preview_.rule.fadeOut : preview_.rule.fadeIn;
}

const TransitionField<TransitionFadeDef>& TransitionFadeTimeline::field(Side side) const
{
    return side == Side::Out ? preview_.rule.fadeOut : preview_.rule.fadeIn;
}

const TransitionPreviewLane& TransitionFadeTimeline::lane(Side side) const
{
    return side == Side::Out ? preview_.source : preview_.target;
}

bool TransitionFadeTimeline::edgePlays(Side side) const
{
    return side == Side::Out ? preview_.rule.postExit.value : preview_.rule.preEntry.value;
}

QColor TransitionFadeTimeline::edgeColor(const ThemeSnapshot& theme, Side side) const
{
    if (!edgePlays(side)) return theme.ui.colors.textSecondary;
    return side == Side::Out ? theme.domains.timeline.exit : theme.domains.timeline.entry;
}

std::pair<double, double> TransitionFadeTimeline::edgeSpan(Side side) const
{
    const auto& content = lane(side);
    if (content.content != TransitionPreviewLane::Content::Placed) return {0.0, 0.0};
    return side == Side::Out ? std::pair(0.0, content.edge) : std::pair(-content.edge, 0.0);
}

double TransitionFadeTimeline::contentStart() const
{
    double start = viewStart_;
    for (const Side side : kSides) {
        if (lane(side).content == TransitionPreviewLane::Content::Placed) start = std::min(start, lane(side).start);
        start = std::min(start, double(fade(side).offsetSeconds));
    }
    return start;
}

double TransitionFadeTimeline::contentEnd() const
{
    double end = viewStart_ + viewSpan_;
    for (const Side side : kSides) {
        if (lane(side).content == TransitionPreviewLane::Content::Placed) end = std::max(end, lane(side).end);
        end = std::max(end, double(fade(side).offsetSeconds) + fade(side).durationSeconds);
    }
    return end;
}

void TransitionFadeTimeline::setView(double start, double span)
{
    viewStart_ = start;
    viewSpan_ = span;
    update();
    emit viewChanged();
}

void TransitionFadeTimeline::fitView()
{
    double reach = kMinimumReach;
    for (const Side side : kSides) {
        const auto [from, to] = edgeSpan(side);
        reach = std::max({reach, -from, to});
        if (fade(side).durationSeconds > 0.0f)
            reach = std::max({reach, std::abs(double(fade(side).offsetSeconds)),
                              std::abs(double(fade(side).offsetSeconds) + fade(side).durationSeconds)});
    }
    reach *= kFitMargin;
    setView(-reach, reach * 2.0);
}

void TransitionFadeTimeline::setViewStart(double seconds)
{
    setView(seconds, viewSpan_);
}

void TransitionFadeTimeline::zoomBy(double factor)
{
    const double span = std::clamp(viewSpan_ / factor, kMinimumSpan, std::max(kMaximumSpan, viewSpan_));
    setView(viewStart_ + (viewSpan_ - span) / 2.0, span);
}

QSize TransitionFadeTimeline::sizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return {metrics.panel.preferredWidth, metrics.timeline.rulerHeight + metrics.timeline.laneHeight * 2};
}

QSize TransitionFadeTimeline::minimumSizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return {metrics.panel.minimumWidth, metrics.timeline.rulerHeight + metrics.layout.rowHeight * 6};
}

QRect TransitionFadeTimeline::rulerRect() const
{
    return {0, 0, width(), ThemeManager::instance().metrics().timeline.rulerHeight};
}

QRect TransitionFadeTimeline::plotRect() const
{
    return rect().adjusted(0, rulerRect().height(), 0, 0);
}

QRect TransitionFadeTimeline::laneRect(Side side) const
{
    const QRect plot = plotRect();
    const int half = plot.height() / 2;
    return side == Side::Out ? QRect(plot.left(), plot.top(), plot.width(), half)
                             : QRect(plot.left(), plot.top() + half, plot.width(), plot.height() - half);
}

QRect TransitionFadeTimeline::titleRect(Side side) const
{
    const QRect bounds = laneRect(side);
    return {bounds.left(), bounds.top(), bounds.width(), ThemeManager::instance().metrics().layout.rowHeight};
}

QRect TransitionFadeTimeline::contentRect(Side side) const
{
    const QRect bounds = laneRect(side);
    const int border = side == Side::Out ? ThemeManager::instance().metrics().borderWidth : 0;
    return bounds.adjusted(0, titleRect(side).height(), 0, -border);
}

QRectF TransitionFadeTimeline::curveRect(Side side) const
{
    const qreal inset = ThemeManager::instance().snapshot()->domains.curve.metrics.curveLineWidth / 2.0;
    return QRectF(contentRect(side)).adjusted(0, inset, 0, -inset);
}

double TransitionFadeTimeline::xAt(double seconds) const
{
    return (seconds - viewStart_) / viewSpan_ * width();
}

double TransitionFadeTimeline::secondsAt(double x) const
{
    return viewStart_ + x / std::max(1, width()) * viewSpan_;
}

QRectF TransitionFadeTimeline::spanRect(Side side, double from, double to) const
{
    const QRectF bounds = contentRect(side);
    const double left = std::max(xAt(from), bounds.left());
    const double right = std::min(xAt(to), bounds.right());
    return right > left ? QRectF(left, bounds.top(), right - left, bounds.height()) : QRectF();
}

QPointF TransitionFadeTimeline::gainPoint(Side side, double seconds, double gain) const
{
    const QRectF area = curveRect(side);
    return {xAt(seconds), area.bottom() - gain * area.height()};
}

QPointF TransitionFadeTimeline::curvePoint(Side side, float x, float progress) const
{
    const TransitionFadeDef& definition = fade(side);
    return gainPoint(side, definition.offsetSeconds + double(x) * definition.durationSeconds,
                     side == Side::Out ? 1.0 - progress : progress);
}

QPointF TransitionFadeTimeline::partPoint(Hit target) const
{
    const TransitionFadeDef& definition = fade(target.side);
    if (target.part == Part::Handle1 || target.part == Part::Handle2) {
        const CurveHandlePairDef& handles = definition.handles.front();
        return target.part == Part::Handle1 ? curvePoint(target.side, handles.h1x, handles.h1y)
                                            : curvePoint(target.side, handles.h2x, handles.h2y);
    }
    const CurvePointDef& point = target.part == Part::Start ? definition.curve.front() : definition.curve.back();
    return curvePoint(target.side, point.x, point.value);
}

Qt::Corner TransitionFadeTimeline::handleCorner(Hit target)
{
    const bool top = (target.side == Side::Out) == (target.part == Part::Start);
    if (target.part == Part::Start) return top ? Qt::TopRightCorner : Qt::BottomRightCorner;
    return top ? Qt::TopLeftCorner : Qt::BottomLeftCorner;
}

QRectF TransitionFadeTimeline::handleRect(Hit target) const
{
    const QRectF bounds = contentRect(target.side);
    const Qt::Corner corner = handleCorner(target);
    const bool top = corner == Qt::TopLeftCorner || corner == Qt::TopRightCorner;
    return fadeHandleRect(partPoint(target).x(), top ? bounds.top() : bounds.bottom(), corner,
                          ThemeManager::instance().metrics().timeAxis);
}

QPointF TransitionFadeTimeline::knobPoint(Hit target) const
{
    const QPointF point = partPoint(target);
    return {point.x(), CurveRenderer::handleWithin(ThemeManager::instance().snapshot()->domains.curve,
                                                   contentRect(target.side), point).y()};
}

QPainterPath TransitionFadeTimeline::curvePath(Side side) const
{
    const TransitionFadeDef& definition = fade(side);
    const double start = definition.offsetSeconds;
    return transitionFadePath(definition, side, start, start + definition.durationSeconds,
        [this, side](double seconds, double gain) { return gainPoint(side, seconds, gain); });
}

bool TransitionFadeTimeline::singleSegment(Side side) const
{
    return fade(side).curve.size() == 2 && fade(side).handles.size() == 1;
}

bool TransitionFadeTimeline::showsHandles(Side side) const
{
    return fade(side).durationSeconds > 0.0f && singleSegment(side)
        && (selected_ == side || (hovered_ && hovered_.side == side));
}

std::optional<TransitionFadeSide> TransitionFadeTimeline::laneAt(const QPoint& position) const
{
    for (const Side side : kSides)
        if (laneRect(side).contains(position)) return side;
    return std::nullopt;
}

TransitionFadeTimeline::Hit TransitionFadeTimeline::hitTest(const QPoint& position) const
{
    const auto side = laneAt(position);
    if (!side || !field(*side).used() || !contentRect(*side).contains(position)) return {};
    const auto theme = ThemeManager::instance().snapshot();
    const qreal margin = theme->ui.metrics.spacingXSmall;
    for (const Part part : {Part::End, Part::Start})
        if (handleRect({*side, part}).adjusted(-margin, -margin, margin, margin).contains(position)) return {*side, part};
    if (showsHandles(*side))
        for (const Part part : {Part::Handle1, Part::Handle2})
            if (QLineF(position, knobPoint({*side, part})).length()
                <= theme->domains.curve.metrics.handleRadius + margin) return {*side, part};
    if (fade(*side).durationSeconds <= 0.0f) return {};
    QPainterPathStroker stroke;
    stroke.setWidth(margin * 2.0);
    return stroke.createStroke(curvePath(*side)).contains(position) ? Hit{*side, Part::Curve} : Hit{};
}

std::optional<double> TransitionFadeTimeline::snapTarget(Side side, double seconds) const
{
    const Side other = side == Side::Out ? Side::In : Side::Out;
    QVector<double> candidates{0.0};
    for (const Side lane : kSides) {
        const auto [from, to] = edgeSpan(lane);
        candidates << from << to;
    }
    if (field(other).used() && fade(other).durationSeconds > 0.0f)
        candidates << fade(other).offsetSeconds << double(fade(other).offsetSeconds) + fade(other).durationSeconds;
    const int distance = ThemeManager::instance().metrics().spacingSmall;
    for (const double candidate : candidates)
        if (std::abs(xAt(seconds) - xAt(candidate)) <= distance) return candidate;
    return std::nullopt;
}

void TransitionFadeTimeline::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const auto theme = ThemeManager::instance().snapshot();
    const TimeAxisTicks ticks = buildTimeAxisTicks(viewStart_, viewSpan_, width(), 0.001, 3,
        QFontMetrics(FontManager::instance().getFont(FontRole::Caption), this));
    for (const Side side : kSides) paintLane(painter, *theme, ticks, side);
    paintRuler(painter, *theme, ticks);
    for (const Side side : kSides) paintHandles(painter, *theme, side);
    const int sync = int(std::lround(xAt(0.0)));
    const int tick = theme->ui.metrics.timeAxis.majorTickLength;
    painter.fillRect(QRect(sync, rulerRect().bottom() + 1 - tick, theme->ui.metrics.borderWidth,
                           plotRect().height() + tick), theme->domains.timeline.entry);
    for (const Side side : kSides) paintFade(painter, *theme, side);
}

void TransitionFadeTimeline::paintRuler(QPainter& painter, const ThemeSnapshot& theme, TimeAxisTicks ticks) const
{
    const QRect ruler = rulerRect();
    const auto& metrics = theme.ui.metrics;
    painter.fillRect(ruler, theme.domains.timeline.rulerMajorBackground);
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const QFontMetrics caption = painter.fontMetrics();
    const QString text = tr("Sync Point");
    const int textWidth = caption.horizontalAdvance(text);
    const int sync = int(std::lround(xAt(0.0)));
    const bool visible = ruler.contains(sync, ruler.center().y());
    const int padding = metrics.timeAxis.labelPadding;
    const QRect label(std::clamp(sync - textWidth / 2, padding, std::max(padding, width() - padding - textWidth)),
                      ruler.top(), textWidth, ruler.height() - metrics.timeAxis.majorTickLength);
    for (TimeAxisTick& tick : ticks.ticks) {
        const int half = caption.horizontalAdvance(tick.label) / 2 + padding;
        if (visible && tick.pixel + half >= label.left() && tick.pixel - half <= label.right()) tick.label.clear();
    }
    drawTimeAxisRuler(painter, theme.domains.timeline.grid, theme.ui.colors.textPrimary, metrics.timeAxis,
                      ruler, ruler.bottom(), ticks);
    if (!visible) return;
    painter.setPen(theme.domains.timeline.entry);
    painter.drawText(label, Qt::AlignCenter, text);
}

void TransitionFadeTimeline::paintLane(QPainter& painter, const ThemeSnapshot& theme, const TimeAxisTicks& ticks,
                                       Side side) const
{
    const QRect content = contentRect(side);
    painter.save();
    painter.setClipRect(laneRect(side));
    painter.fillRect(content, theme.domains.timeline.trackBackground);
    const QColor grid = timelineGridColor(theme);
    drawTimeAxisGrid(painter, grid, content, ticks, faded(grid, 0.5));
    paintContent(painter, theme, side);
    paintEdge(painter, theme, side);
    paintTitle(painter, theme, side);
    if (side == Side::Out)
        painter.fillRect(QRect(content.left(), content.bottom() + 1, content.width(), theme.ui.metrics.borderWidth),
                         theme.domains.timeline.border);
    painter.restore();
}

void TransitionFadeTimeline::paintTitle(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    const auto& metrics = theme.ui.metrics;
    const auto& content = lane(side);
    const QRect bounds = titleRect(side);
    painter.fillRect(bounds, theme.domains.timeline.trackHeaderBackground);
    painter.fillRect(QRect(bounds.left(), bounds.bottom() + 1 - metrics.borderWidth, bounds.width(), metrics.borderWidth),
                     theme.domains.timeline.border);
    const int gap = metrics.layout.controlGap;
    QRect area = bounds.adjusted(metrics.layout.panelPadding, 0, -metrics.layout.panelPadding, 0);
    painter.setFont(FontManager::instance().getFont(FontRole::Body));
    const QFontMetrics body = painter.fontMetrics();
    const auto draw = [&](const QString& text, const QColor& color) {
        const QString shown = body.elidedText(text, Qt::ElideRight, std::max(0, area.width()));
        painter.setPen(color);
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, shown);
        area.setLeft(area.left() + body.horizontalAdvance(shown) + gap * 2);
    };
    draw(side == Side::Out ? tr("Source \u00b7 Post-Sync") : tr("Target \u00b7 Pre-Sync"), theme.ui.colors.textSecondary);
    const int icon = metrics.iconExtent;
    if (!content.icon.isNull() && area.width() > icon + gap) {
        content.icon.paint(&painter, QRect(area.left(), area.center().y() + 1 - icon / 2, icon, icon));
        area.setLeft(area.left() + icon + gap);
    }
    draw(content.name, theme.ui.colors.textPrimary);
}

void TransitionFadeTimeline::paintContent(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    using Content = TransitionPreviewLane::Content;
    const auto& content = lane(side);
    const QColor base = content.color.isValid() ? content.color : theme.domains.timeline.clip;
    const double viewEnd = viewStart_ + viewSpan_;
    switch (content.content) {
    case Content::None:
        painter.setFont(FontManager::instance().getFont(FontRole::Body));
        painter.setPen(theme.ui.colors.textSecondary);
        painter.drawText(side == Side::Out ? spanRect(side, viewStart_, 0.0) : spanRect(side, 0.0, viewEnd),
                         Qt::AlignCenter | Qt::TextWordWrap,
                         side == Side::Out ? tr("No child is playing") : tr("No child follows"));
        return;
    case Content::Open:
        painter.fillRect(spanRect(side, viewStart_, 0.0), faded(base, side == Side::Out ? kPlayingOpacity : kBeyondOpacity));
        painter.fillRect(spanRect(side, 0.0, viewEnd), faded(base, side == Side::Out ? kBeyondOpacity : kPlayingOpacity));
        return;
    case Content::Placed:
        break;
    }
    painter.fillRect(side == Side::Out ? spanRect(side, content.start, 0.0) : spanRect(side, 0.0, content.end),
                     faded(base, kPlayingOpacity));
    paintWaveform(painter, theme, side);
    if (content.clipRows == 0) return;
    const int gap = theme.ui.metrics.layout.tightGap;
    const QRectF area = QRectF(contentRect(side)).adjusted(0, gap, 0, -gap);
    const double rowHeight = area.height() / content.clipRows;
    const auto [edgeStart, edgeEnd] = edgeSpan(side);
    const auto draw = [&](double from, double to, const QColor& color) {
        const QRectF span = spanRect(side, from, to);
        if (span.isEmpty()) return;
        painter.save();
        painter.setClipRect(span, Qt::IntersectClip);
        for (const TransitionPreviewClip& clip : content.clips) {
            const QRectF bounds = spanRect(side, clip.start, clip.end);
            if (bounds.isEmpty()) continue;
            painter.fillRect(QRectF(bounds.left(), area.top() + clip.row * rowHeight,
                                    bounds.width() - theme.ui.metrics.borderWidth,
                                    std::max(1.0, rowHeight - theme.ui.metrics.borderWidth)), color);
        }
        painter.restore();
    };
    draw(side == Side::Out ? viewStart_ : 0.0, side == Side::Out ? 0.0 : viewEnd, faded(base, kClipOpacity));
    draw(edgeStart, edgeEnd, faded(edgeColor(theme, side), edgePlays(side) ? kClipOpacity : kSilentClipOpacity));
}

void TransitionFadeTimeline::paintWaveform(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    const auto& content = lane(side);
    const auto& peaks = side == Side::Out ? sourceWaveform_ : targetWaveform_;
    const int inset = theme.ui.metrics.timeAxis.handleBandHeight;
    const QRect area = spanRect(side, content.start, content.end).toAlignedRect()
        .intersected(contentRect(side).adjusted(0, inset, 0, -inset));
    if (!peaks || area.isEmpty()) return;
    const double frames = double(content.waveformView->endFrame() - content.waveformView->startFrame())
        / (content.end - content.start);
    WaveformRenderOptions options;
    options.sourceView = content.waveformView;
    const double startFrame = double(content.waveformView->startFrame())
        + (secondsAt(area.left()) - content.start) * frames;
    const double frameCount = area.width() * viewSpan_ / width() * frames;
    if (content.color.isValid()) options.accentColor = content.color;
    painter.save();
    painter.setClipRect(area, Qt::IntersectClip);
    WaveformRenderer::render(painter, area, *peaks, startFrame, frameCount, theme.domains.waveform, options);
    painter.restore();
}

void TransitionFadeTimeline::paintEdge(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    const auto& content = lane(side);
    if (content.edge <= 0.0) return;
    const auto& metrics = theme.ui.metrics;
    const bool out = side == Side::Out;
    const bool plays = edgePlays(side);
    const QColor color = edgeColor(theme, side);
    const int padding = metrics.spacingXSmall;
    QString text = out ? tr("Post-Exit") : tr("Pre-Entry");
    if (!plays) text = tr("%1 off").arg(text);
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const auto label = [&](const QRectF& bounds, Qt::Alignment alignment, const QColor& pen) {
        painter.setPen(pen);
        painter.drawText(bounds, int(alignment), painter.fontMetrics().elidedText(
            text, Qt::ElideRight, std::max(0, int(bounds.width()))));
    };
    if (content.content == TransitionPreviewLane::Content::Open) {
        if (plays) text = (out ? tr("Post-Exit of %1 after the Exit Point") : tr("Pre-Entry of %1 before the Entry Point"))
            .arg(TransitionText::seconds(content.edge));
        const QRectF beyond = out ? spanRect(side, 0.0, viewStart_ + viewSpan_) : spanRect(side, viewStart_, 0.0);
        label(beyond.adjusted(padding, padding, -padding, 0), Qt::AlignTop | (out ? Qt::AlignRight : Qt::AlignLeft),
              theme.ui.colors.textSecondary);
        return;
    }
    const auto [from, to] = edgeSpan(side);
    const QRectF area = spanRect(side, from, to);
    if (area.isEmpty()) return;
    if (plays) {
        painter.fillRect(area, faded(color, kEdgeOpacity));
    } else {
        const qreal margin = metrics.spacingSmall;
        const qreal left = std::max(xAt(from), -margin);
        painter.setPen(QPen(color, metrics.borderWidth, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRectF(left, area.top(), std::min(xAt(to), width() + margin) - left, area.height())
            .adjusted(0.5, 0.5, -0.5, -0.5));
    }
    const qreal inset = metrics.timeAxis.handleWidth + metrics.spacingXSmall;
    label(out ? area.adjusted(inset, 0, -padding, -padding) : area.adjusted(padding, 0, -inset, -padding),
          Qt::AlignBottom | (out ? Qt::AlignLeft : Qt::AlignRight), plays ? theme.ui.colors.textPrimary : color);
}

void TransitionFadeTimeline::paintHandles(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    if (!field(side).used()) return;
    painter.save();
    painter.setClipRect(contentRect(side));
    for (const Part part : {Part::Start, Part::End}) {
        const Hit handle{side, part};
        drawFadeHandle(painter, theme.domains.curve.colors.gridFade, handleRect(handle), handleCorner(handle),
                       hovered_ == handle || active_ == handle ? theme.ui.colors.hoverOverlay : QColor());
    }
    painter.restore();
}

void TransitionFadeTimeline::paintFade(QPainter& painter, const ThemeSnapshot& theme, Side side) const
{
    if (!field(side).used()) return;
    const auto& style = theme.domains.curve;
    const TransitionFadeDef& definition = fade(side);
    const bool on = definition.durationSeconds > 0.0f;
    CurveRenderData data;
    data.clipToPlot = true;
    data.graphRect = contentRect(side);
    data.curveColor = style.colors.gridFade;
    if (on) {
        const double before = side == Side::Out ? 1.0 : 0.0;
        QPainterPath held(gainPoint(side, std::min(viewStart_, double(definition.offsetSeconds)), before));
        held.lineTo(partPoint({side, Part::Start}));
        held.moveTo(partPoint({side, Part::End}));
        held.lineTo(gainPoint(side, std::max(viewStart_ + viewSpan_,
            double(definition.offsetSeconds) + definition.durationSeconds), 1.0 - before));
        data.overlays.append({held, std::nullopt, style.colors.gridFade});
        data.continuousPath = curvePath(side);
    }
    if (showsHandles(side)) {
        for (const auto& [end, part] : {std::pair(Part::Start, Part::Handle1), std::pair(Part::End, Part::Handle2)}) {
            const Hit knob{side, part};
            data.handles.append({partPoint({side, end}), knobPoint(knob), active_ == knob,
                                 hovered_ == knob || active_ == knob});
        }
    }
    painter.save();
    painter.setClipRect(contentRect(side));
    CurveRenderer::renderForeground(painter, style, data);
    if (!on) {
        const int gap = theme.ui.metrics.spacingSmall;
        const double x = xAt(definition.offsetSeconds);
        const QRectF area = curveRect(side);
        const QRectF label = side == Side::Out ? QRectF(x + gap, area.top(), width() - x - gap, area.height())
                                               : QRectF(0, area.top(), x - gap, area.height());
        painter.setFont(FontManager::instance().getFont(FontRole::Caption));
        painter.setPen(theme.ui.colors.textSecondary);
        painter.drawText(label, Qt::AlignVCenter | (side == Side::Out ? Qt::AlignLeft : Qt::AlignRight),
                         side == Side::Out ? tr("Fade-Out off") : tr("Fade-In off"));
    }
    painter.restore();
}

void TransitionFadeTimeline::applyFade(Side side, const TransitionFadeDef& fade)
{
    if (active_ || fade == field(side).value) return;
    field(side).value = fade;
    update();
    emit fadeCommitted(side, fade);
}

void TransitionFadeTimeline::beginDrag(Hit hit, const QMouseEvent& event)
{
    active_ = hit;
    initial_ = fade(hit.side);
    dragOrigin_ = event.position();
    moving_ = hit.part == Part::Curve && event.modifiers().testFlag(Qt::ShiftModifier);
    grabOffset_ = hit.part == Part::Start || hit.part == Part::End
        ? partPoint(hit).x() - event.position().x() : 0.0;
    if (hit.part == Part::Curve && singleSegment(hit.side))
        bodyParameter_ = bezierParameterAt(initial_.handles.front(),
            (secondsAt(event.position().x()) - initial_.offsetSeconds) / initial_.durationSeconds);
}

void TransitionFadeTimeline::dragTo(const QPointF& position, Qt::KeyboardModifiers modifiers)
{
    const Side side = active_.side;
    TransitionFadeDef& definition = field(side).value;
    const double start = initial_.offsetSeconds;
    const double end = start + initial_.durationSeconds;
    const QRectF box(curvePoint(side, 0.0f, 0.0f), curvePoint(side, 1.0f, 1.0f));
    const auto unit = [&](const QPointF& point) {
        return QPointF((point.x() - box.left()) / box.width(), (point.y() - box.top()) / box.height());
    };
    const auto clamped = [](double value) { return float(std::clamp(value, 0.0, 1.0)); };
    switch (active_.part) {
    case Part::Start:
    case Part::End: {
        const bool off = initial_.durationSeconds <= 0.0f;
        const double pointed = secondsAt(position.x() + grabOffset_);
        const double next = snapTarget(side, pointed).value_or(milliseconds(pointed));
        const double from = off || active_.part == Part::Start ? std::min(next, end) : start;
        const double to = off || active_.part == Part::End ? std::max(next, start) : end;
        definition.offsetSeconds = float(from);
        definition.durationSeconds = float(to - from);
        break;
    }
    case Part::Curve: {
        if (moving_) {
            const double shift = secondsAt(position.x()) - secondsAt(dragOrigin_.x());
            if (const auto target = snapTarget(side, start + shift)) definition.offsetSeconds = float(*target);
            else if (const auto target = snapTarget(side, end + shift))
                definition.offsetSeconds = float(*target - initial_.durationSeconds);
            else definition.offsetSeconds = float(milliseconds(start + shift));
            break;
        }
        if (!singleSegment(side) || qFuzzyIsNull(box.width()) || qFuzzyIsNull(box.height())) return;
        const CurveHandlePairDef& handles = initial_.handles.front();
        const QPointF delta((position.x() - dragOrigin_.x()) / box.width(),
                            (position.y() - dragOrigin_.y()) / box.height());
        QPointF first;
        QPointF second;
        curveDistributeBodyDelta(bodyParameter_, delta, &first, &second);
        definition.handles.front() = {clamped(handles.h1x + first.x()), clamped(handles.h1y + first.y()),
                                      clamped(handles.h2x + second.x()), clamped(handles.h2y + second.y())};
        break;
    }
    case Part::Handle1:
    case Part::Handle2: {
        if (qFuzzyIsNull(box.width()) || qFuzzyIsNull(box.height())) return;
        const bool first = active_.part == Part::Handle1;
        const QPointF target = modifiers.testFlag(Qt::ShiftModifier)
            ? curveSnapHandleToAngle(partPoint({side, first ? Part::Start : Part::End}), position, box.normalized())
            : position;
        const QPointF handle = unit(target);
        CurveHandlePairDef& handles = definition.handles.front();
        (first ? handles.h1x : handles.h2x) = clamped(handle.x());
        (first ? handles.h1y : handles.h2y) = clamped(handle.y());
        break;
    }
    case Part::None:
        return;
    }
    update();
    emit fadePreviewed(side, definition);
}

void TransitionFadeTimeline::finishGesture(bool commit)
{
    if (!active_) return;
    const Side side = active_.side;
    const TransitionFadeDef edited = fade(side);
    active_ = {};
    moving_ = false;
    field(side).value = initial_;
    if (commit) applyFade(side, edited);
    update();
    emit gestureFinished();
}

void TransitionFadeTimeline::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton) {
        panOrigin_ = secondsAt(event->position().x());
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const auto side = laneAt(event->pos());
    selected_ = side && field(*side).used() ? side : std::nullopt;
    if (const Hit hit = hitTest(event->pos())) beginDrag(hit, *event);
    update();
}

void TransitionFadeTimeline::mouseMoveEvent(QMouseEvent* event)
{
    if (panOrigin_) {
        setViewStart(viewStart_ + *panOrigin_ - secondsAt(event->position().x()));
        return;
    }
    if (!active_) {
        updateHover(event->pos());
        return;
    }
    dragTo(event->position(), event->modifiers());
    ToolTip::showText(event->globalPosition().toPoint(), TransitionText::fadeSummary(fade(active_.side)), this);
}

void TransitionFadeTimeline::updateHover(const QPoint& position)
{
    const Hit hit = hitTest(position);
    setToolTip(toolTipAt(position));
    setCursor(hit.part == Part::Start || hit.part == Part::End ? Qt::SizeHorCursor
              : hit ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (hit == hovered_) return;
    hovered_ = hit;
    update();
}

void TransitionFadeTimeline::mouseReleaseEvent(QMouseEvent* event)
{
    if (panOrigin_ && event->button() == Qt::MiddleButton) {
        panOrigin_.reset();
        unsetCursor();
        hovered_ = {};
        return;
    }
    if (event->button() == Qt::LeftButton && active_) {
        finishGesture(true);
        ToolTip::hideText();
    } else {
        QWidget::mouseReleaseEvent(event);
    }
}

void TransitionFadeTimeline::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && !hitTest(event->pos())) fitView();
    else QWidget::mouseDoubleClickEvent(event);
}

void TransitionFadeTimeline::wheelEvent(QWheelEvent* event)
{
    const double steps = (event->angleDelta().y() != 0 ? event->angleDelta().y() : event->angleDelta().x()) / 120.0;
    if (steps == 0.0) {
        event->ignore();
        return;
    }
    if (event->modifiers().testFlag(Qt::ShiftModifier)) {
        setViewStart(viewStart_ - steps * viewSpan_ * 0.1);
    } else {
        const double pivot = secondsAt(event->position().x());
        const double span = std::clamp(viewSpan_ * std::pow(0.8, steps), kMinimumSpan,
                                       std::max(kMaximumSpan, viewSpan_));
        setView(pivot - (pivot - viewStart_) * span / viewSpan_, span);
    }
    event->accept();
}

void TransitionFadeTimeline::hideEvent(QHideEvent* event)
{
    finishGesture(false);
    panOrigin_.reset();
    QWidget::hideEvent(event);
}

void TransitionFadeTimeline::contextMenuEvent(QContextMenuEvent* event)
{
    const auto side = laneAt(event->pos());
    if (active_ || !side) return;
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("transitionFadeContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (field(*side).used()) {
        selected_ = side;
        const bool on = fade(*side).durationSeconds > 0.0f;
        const bool falling = *side == Side::Out;
        const CurvePointDef first{0.0f, falling ? 1.0f : 0.0f};
        const CurvePointDef last{1.0f, falling ? 0.0f : 1.0f};
        const CurveHandlePairDef handles = singleSegment(*side)
            ? falling ? mirrored(fade(*side).handles.front()) : fade(*side).handles.front() : CurveHandlePairDef{};
        auto* presets = addCurvePresetMenu(menu, first, last, handles, CurveAxisScale::LinearValue,
            [this, side = *side, falling, first, last](CurvePreset preset) {
                TransitionFadeDef next = fade(side);
                const CurveHandlePairDef shape = curvePresetHandles(preset, first, last);
                next.curve = canonicalTransitionFade().curve;
                next.handles = {falling ? mirrored(shape) : shape};
                applyFade(side, next);
            });
        presets->menuAction()->setEnabled(on);
        auto* remove = menu->addAction(falling ? tr("Remove Fade-Out") : tr("Remove Fade-In"), this,
            [this, side = *side] { applyFade(side, canonicalTransitionFade()); });
        remove->setObjectName(QStringLiteral("transitionFadeRemove"));
        remove->setEnabled(fade(*side) != canonicalTransitionFade());
        menu->addSeparator();
    }
    menu->addAction(tr("Fit View"), this, &TransitionFadeTimeline::fitView);
    menu->popup(event->globalPos());
    update();
}

void TransitionFadeTimeline::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && active_) {
        finishGesture(false);
        ToolTip::hideText();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TransitionFadeTimeline::leaveEvent(QEvent* event)
{
    if (hovered_ && !active_) {
        hovered_ = {};
        update();
    }
    QWidget::leaveEvent(event);
}

QString TransitionFadeTimeline::toolTipAt(const QPoint& position) const
{
    const auto side = laneAt(position);
    if (!side) return tr("Wheel to zoom, Shift+wheel or middle-drag to pan.\nDouble-click to fit.");
    const bool out = *side == Side::Out;
    const TransitionFieldId id = out ? TransitionFieldId::FadeOut : TransitionFieldId::FadeIn;
    if (!field(*side).used()) return TransitionText::reason(id, field(*side).reason);
    if (const Hit hit = hitTest(position)) {
        const QString summary = tr("%1: %2").arg(out ? tr("Fade-Out") : tr("Fade-In"),
                                                 TransitionText::fadeSummary(fade(*side)));
        switch (hit.part) {
        case Part::Start: return tr("%1\nDrag to set the start.").arg(summary);
        case Part::End: return tr("%1\nDrag to set the end.").arg(summary);
        case Part::Curve: return tr("%1\nDrag to shape the curve. Shift-drag to move the fade.").arg(summary);
        default: return tr("%1\nDrag to shape the curve. Shift snaps to 45 degrees.").arg(summary);
        }
    }
    const auto& content = lane(*side);
    const QString region = out ? tr("Post-Sync is what the source has after the sync point.")
                               : tr("Pre-Sync is what the target has before the sync point.");
    const QString edge = out ? tr("Post-Exit") : tr("Pre-Entry");
    if (content.content == TransitionPreviewLane::Content::Placed)
        return content.edge > 0.0
            ? tr("%1\n%2: %3, switched %4.").arg(region, edge, TransitionText::seconds(content.edge),
                                                 edgePlays(*side) ? tr("on") : tr("off"))
            : region;
    if (content.edge > 0.0)
        return tr("%1\nHow far the body reaches depends on playback, so the %2 of %3 is not drawn.")
            .arg(region, edge, TransitionText::seconds(content.edge));
    return tr("%1\nHow far the content reaches depends on playback.").arg(region);
}

}
