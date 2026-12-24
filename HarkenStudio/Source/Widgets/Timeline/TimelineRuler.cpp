#include "TimelineRuler.h"
#include "Core/ThemeLayout.h"

#include "TimelineEditorPanel.h"
#include "TimelineClipCanvas.h"
#include "TimelineRenderer.h"
#include "TimelineTimeBar.h"
#include "Core/FontManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"

#include <QActionGroup>
#include <QGuiApplication>
#include <QContextMenuEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QMenu>
#include <QResizeEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QScreen>
#include <QToolButton>
#include "Core/ToolTip.h"

#include <algorithm>

namespace harken::studio {

TimelineRuler::TimelineRuler(TimelineEditorPanel* panel, QWidget* parent)
    : QWidget(parent)
    , panel_(panel)
{
    setObjectName(QStringLiteral("timelineRuler"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    axisModeButton_ = new QToolButton(this);
    axisModeButton_->setObjectName(QStringLiteral("timelineAxisMode"));
    axisModeButton_->setAutoRaise(true);
    axisModeButton_->setArrowType(Qt::DownArrow);
    axisModeButton_->setCursor(Qt::PointingHandCursor);
    QtControlSkin::setSemanticProperty(axisModeButton_, "flatIconButton", true);
    QtControlSkin::setSemanticProperty(axisModeButton_, "navigationRole", QStringLiteral("chevron"));
    auto* menu = new QMenu(axisModeButton_);
    menu->setObjectName(QStringLiteral("timelineAxisModeMenu"));
    menu->setToolTipsVisible(true);
    const auto addChoice = [menu](QActionGroup* group, const QString& text, const char* name, int value) {
        auto* action = menu->addAction(text);
        action->setObjectName(QLatin1String(name));
        action->setData(value);
        action->setCheckable(true);
        group->addAction(action);
        return action;
    };
    using AxisMode = TimelineEditorPanel::AxisMode;
    menu->addSection(tr("Ruler"));
    axisModes_ = new QActionGroup(menu);
    addChoice(axisModes_, tr("Seconds"), "timelineAxisSeconds", int(AxisMode::Seconds));
    addChoice(axisModes_, tr("Measure-Beats"), "timelineAxisMeasureBeats", int(AxisMode::MeasureBeats));
    addChoice(axisModes_, tr("Seconds with Measure-Beats"), "timelineAxisSecondsWithMeasureBeats",
              int(AxisMode::SecondsWithMeasureBeats));
    addChoice(axisModes_, tr("Measure-Beats with Seconds"), "timelineAxisMeasureBeatsWithSeconds",
              int(AxisMode::MeasureBeatsWithSeconds));
    timeBaseSection_ = menu->addSection(tr("Time Base"));
    timeBases_ = new QActionGroup(menu);
    addChoice(timeBases_, tr("Absolute"), "timelineTimeBaseAbsolute", int(TimeBase::Absolute))
        ->setToolTip(timeBaseEffect(TimeBase::Absolute));
    addChoice(timeBases_, tr("Musical"), "timelineTimeBaseMusical", int(TimeBase::Musical))
        ->setToolTip(timeBaseEffect(TimeBase::Musical));
    connect(axisModeButton_, &QToolButton::clicked, this, [this, menu] {
        menu->popup(axisModeButton_->mapToGlobal(QPoint(0, axisModeButton_->height())));
    });
    connect(axisModes_, &QActionGroup::triggered, this, [this](QAction* action) {
        panel_->setAxisMode(static_cast<AxisMode>(action->data().toInt()));
    });
    connect(timeBases_, &QActionGroup::triggered, this, [this](QAction* action) {
        panel_->setTimeBase(static_cast<TimeBase>(action->data().toInt()));
        refresh();
    });
    markerLane_ = new TimelineMarkerRuler(panel_, this);
    connect(panel_, &TimelineEditorPanel::cursorDragFinished, this, [this] {
        if (dragMode_ == DragMode::Cursor)
            dragMode_ = DragMode::None;
    });
    cursorValue_ = new QLabel(this, Qt::ToolTip | Qt::WindowTransparentForInput);
    cursorValue_->setObjectName(QStringLiteral("timelineCursorValue"));
    cursorValue_->setAttribute(Qt::WA_ShowWithoutActivating);
    QtControlSkin::setSemanticProperty(cursorValue_, "surfaceRole", QStringLiteral("popup"));
    cursorValue_->setFrameStyle(QFrame::Box | QFrame::Plain);
    ThemeLayout::margins(cursorValue_, ThemeLayout::Space::Panel, ThemeLayout::Space::Control, ThemeLayout::Space::Panel, ThemeLayout::Space::Control);
    cursorValue_->hide();
    refresh();
}

void TimelineRuler::refresh()
{
    const bool active = panel_->hasTimeline();
    syncGeometry();
    axisModeButton_->setVisible(active);
    axisModeButton_->setEnabled(active);
    const SegmentTimeSpec time = panel_->timeSpec();
    axisModeButton_->setAccessibleName(time.hasClock() ? tr("Ruler and Time Base") : tr("Ruler"));
    axisModeButton_->setToolTip(axisModeButton_->accessibleName());
    for (auto* action : axisModes_->actions()) {
        const auto mode = static_cast<TimelineEditorPanel::AxisMode>(action->data().toInt());
        action->setChecked(mode == panel_->axisMode());
        action->setEnabled(active && (mode == TimelineEditorPanel::AxisMode::Seconds || time.hasClock()));
    }
    timeBaseSection_->setVisible(time.hasClock());
    for (auto* action : timeBases_->actions()) {
        action->setVisible(time.hasClock());
        action->setChecked(action->data().toInt() == int(time.base));
    }
    markerLane_->update();
    if (!active) {
        dragMode_ = DragMode::None;
        cursorValue_->hide();
    }
    if (panel_->isEditCursorVisible() && panel_->isCursorDragActive())
        showCursorValue();
    else
        cursorValue_->hide();
    updateMouseCursor();
    update();
}

void TimelineRuler::syncGeometry()
{
    const bool segment = panel_->viewKind() == TimelineEditorPanel::ViewKind::Segment;
    const bool markers = panel_->bounds() != nullptr;
    const int markerHeight = markers ? ThemeManager::instance().metrics().timeAxis.handleBandHeight : 0;
    setFixedHeight(timeRulerHeight());
    markerLane_->setGeometry(panel_->laneHeaderWidth(), height() - markerHeight,
        panel_->timelineViewportWidth(), markerHeight);
    markerLane_->setVisible(markers);
    const auto& metrics = ThemeManager::instance().metrics();
    const int extent = metrics.iconExtent;
    const int x = segment
        ? panel_->laneHeaderWidth() - panel_->laneHeaderDividerWidth() - metrics.layout.controlGap - extent
        : (panel_->laneHeaderWidth() - extent) / 2;
    axisModeButton_->setGeometry(x, (timeRulerHeight() - extent) / 2, extent, extent);
    axisModeButton_->setIconSize(QSize(extent, extent));
}

void TimelineRuler::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    syncGeometry();
}

int TimelineRuler::timeRulerHeight() const
{
    if (!panel_->hasTimeline())
        return panel_->timelineMetrics().rulerHeight;
    const auto& metrics = ThemeManager::instance().metrics();
    const QFontMetrics primaryFont(FontManager::instance().getFont(FontRole::Body), this);
    const int tickBandHeight = panel_->bounds()
        ? std::max(metrics.timeAxis.majorTickLength + metrics.borderWidth, metrics.timeAxis.handleBandHeight)
        : metrics.timeAxis.majorTickLength;
    return std::max(primaryFont.height() + tickBandHeight, metrics.iconExtent) + secondaryAxisHeight();
}

int TimelineRuler::secondaryAxisHeight() const
{
    return panel_->hasSecondaryAxis()
        ? QFontMetrics(FontManager::instance().getFont(FontRole::Caption), this).height()
            + ThemeManager::instance().metrics().timeAxis.minorTickLength
        : 0;
}

QRect TimelineRuler::timeAxisRect() const
{
    if (!panel_->hasTimeline())
        return {};
    return QRect(panel_->laneHeaderWidth(), 0, panel_->timelineViewportWidth(), timeRulerHeight());
}

TimelineStyleView TimelineRuler::styleView() const
{
    TimelineStyleView style;
    const auto snapshot = ThemeManager::instance().snapshot();
    style.canvasBackground = snapshot->domains.timeline.rulerBackground;
    style.canvasBorder = snapshot->domains.timeline.border;
    style.placeholderText = snapshot->ui.colors.textSecondary;
    style.axisText = snapshot->ui.colors.textSecondary;
    style.textPrimary = snapshot->ui.colors.textPrimary;
    style.timeline = snapshot->domains.timeline;
    style.music = snapshot->domains.music;
    style.metrics = snapshot->ui.metrics;
    style.hoverOverlay = snapshot->ui.colors.hoverOverlay;
    return style;
}

void TimelineRuler::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    if (!panel_->hasTimeline())
        return;
    const TimelineStyleView style = styleView();
    const int rulerHeight = timeRulerHeight();
    const int headerWidth = panel_->laneHeaderWidth();
    const int canvasWidth = std::max(1, panel_->timelineViewportWidth());
    const auto theme = ThemeManager::instance().snapshot();
    const int secondaryHeight = secondaryAxisHeight();
    const int border = theme->ui.metrics.borderWidth;
    const int axisHeight = markerLane_->isVisible() ? rulerHeight - border : rulerHeight;
    const int tickBottom = markerLane_->isVisible() ? axisHeight - 1 : axisHeight - 2;
    const int divider = panel_->laneHeaderDividerWidth();
    const int headerEnd = headerWidth - divider;
    painter.fillRect(0, 0, headerEnd, height(), style.canvasBackground);
    painter.fillRect(headerWidth, 0, canvasWidth, secondaryHeight, style.timeline.rulerMinorBackground);
    painter.fillRect(headerWidth, secondaryHeight, canvasWidth, rulerHeight - secondaryHeight,
        style.timeline.rulerMajorBackground);
    painter.fillRect(headerWidth + canvasWidth, 0, width() - headerWidth - canvasWidth,
        height(), style.canvasBackground);
    if (secondaryHeight > 0) {
        drawTimeAxisRuler(painter, style.timeline.grid, style.axisText, theme->ui.metrics.timeAxis,
            QRect(headerWidth, 0, canvasWidth, secondaryHeight), secondaryHeight - 1,
            panel_->secondaryTicks(), FontRole::Caption, TimeAxisLabelAlignment::AfterTick,
            TimeAxisTickEdge::Top);
    }
    drawTimeAxisRuler(painter, style.timeline.grid, style.textPrimary, theme->ui.metrics.timeAxis,
        QRect(headerWidth, secondaryHeight, canvasWidth, axisHeight - secondaryHeight), tickBottom,
        panel_->timeTicks(), FontRole::Body, TimeAxisLabelAlignment::AfterTick);
    painter.setPen(style.canvasBorder);
    painter.drawLine(0, rulerHeight - 1, headerEnd - 1, rulerHeight - 1);
    painter.drawLine(markerLane_->isVisible() ? headerWidth + canvasWidth : headerWidth,
        rulerHeight - 1, width() - 1, rulerHeight - 1);
    painter.fillRect(headerWidth - border, 0, border, rulerHeight, style.canvasBorder);
    if (divider > 0) {
        painter.fillRect(headerEnd, 0, border, rulerHeight, style.canvasBorder);
    }
    painter.drawLine(headerWidth + canvasWidth, 0, headerWidth + canvasWidth, height());
    const QRect grip = cursorHandleRect();
    if (!grip.isEmpty()) {
        const int x = headerWidth + panel_->viewportPixelAtCoordinate(0, panel_->editCursor());
        const QColor hoverOverlay = panel_->isCursorDragActive() || panel_->isCursorHovered()
            ? style.hoverOverlay : QColor();
        QRect cursorLine = timeAxisRect();
        if (markerLane_->isVisible())
            cursorLine.setBottom(markerLane_->y() - 1);
        TimelineRenderer::drawCursorLine(painter, style.music.cursor, x, cursorLine, hoverOverlay);
        TimelineRenderer::drawCursorHandle(painter, style.music.cursor, grip, hoverOverlay);
    }
}

QRect TimelineRuler::cursorHandleRect() const
{
    if (!panel_->isEditCursorVisible())
        return {};
    const QRect axis = timeAxisRect();
    const int x = panel_->laneHeaderWidth()
        + panel_->viewportPixelAtCoordinate(0, panel_->editCursor());
    if (axis.isEmpty() || x < axis.left() || x > axis.right())
        return {};
    const auto& metrics = ThemeManager::instance().metrics().timeAxis;
    const int reach = metrics.cursorWidth / 2;
    return {x - reach, axis.top(), reach * 2 + 1, metrics.cursorHeight};
}

QRect TimelineRuler::axisModeRect() const
{
    return axisModeButton_->geometry();
}

bool TimelineRuler::hitsCursor(const QPoint& position) const
{
    const QRect handle = cursorHandleRect();
    const int padding = ThemeManager::instance().metrics().spacingCompact;
    return (!handle.isEmpty() && handle.adjusted(-padding, 0, padding, padding).contains(position))
        || (timeAxisRect().contains(position)
            && panel_->hitsEditCursor(position.x() - panel_->laneHeaderWidth()));
}

void TimelineRuler::updateHover(const QPoint& position)
{
    hoverPos_ = position;
    const bool hovered = hitsCursor(position);
    const bool wasHovered = panel_->isCursorHovered();
    panel_->setCursorHovered(hovered);
    if (hovered && !wasHovered)
        ToolTip::showText(mapToGlobal(position), panel_->cursorTooltip(), this);
    else if (!hovered)
        ToolTip::hideText();
    updateMouseCursor();
}

void TimelineRuler::updateMouseCursor()
{
    if (!panel_->hasTimeline()) {
        setCursor(Qt::ArrowCursor);
    } else if (dragMode_ == DragMode::Cursor) {
        setCursor(Qt::SizeHorCursor);
    } else {
        setCursor(hitsCursor(hoverPos_) ? Qt::SizeHorCursor : Qt::ArrowCursor);
    }
}

void TimelineRuler::showCursorValue()
{
    cursorValue_->setText(panel_->cursorTooltip());
    cursorValue_->adjustSize();
    const QRect axis = timeAxisRect();
    const int x = axis.left() + panel_->viewportPixelAtCoordinate(0, panel_->editCursor());
    const QPoint anchor = mapToGlobal(QPoint(std::clamp(x, axis.left(), axis.right()), axis.top()));
    QPoint position(anchor.x() - cursorValue_->width() / 2, anchor.y() - cursorValue_->height() - 6);
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const QRect available = screen->availableGeometry();
        position.setX(std::clamp(position.x(), available.left(),
            std::max(available.left(), available.right() - cursorValue_->width() + 1)));
        position.setY(std::max(available.top(), position.y()));
    }
    cursorValue_->move(position);
    cursorValue_->show();
}

void TimelineRuler::mousePressEvent(QMouseEvent* event)
{
    const bool onCursor = hitsCursor(event->position().toPoint());
    if (event->button() != Qt::LeftButton
        || (!timeAxisRect().contains(event->position().toPoint()) && !onCursor)) {
        QWidget::mousePressEvent(event);
        return;
    }
    if (panel_->isEditCursorVisible()) {
        hoverPos_ = event->position().toPoint();
        setFocus();
        dragMode_ = DragMode::Cursor;
        panel_->beginCursorDrag(hoverPos_.x() - panel_->laneHeaderWidth(),
            event->modifiers().testFlag(Qt::AltModifier), !onCursor);
        updateMouseCursor();
        update();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TimelineRuler::mouseMoveEvent(QMouseEvent* event)
{
    if (panel_->hasTimeline()) {
        hoverPos_ = event->position().toPoint();
        if (dragMode_ == DragMode::Cursor && event->buttons().testFlag(Qt::LeftButton)) {
            panel_->updateCursorDrag(hoverPos_.x() - panel_->laneHeaderWidth(),
                event->modifiers().testFlag(Qt::AltModifier));
            event->accept();
        } else {
            updateHover(hoverPos_);
            QWidget::mouseMoveEvent(event);
        }
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void TimelineRuler::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && dragMode_ == DragMode::Cursor) {
        hoverPos_ = event->position().toPoint();
        panel_->updateCursorDrag(hoverPos_.x() - panel_->laneHeaderWidth(),
            event->modifiers().testFlag(Qt::AltModifier));
        panel_->endCursorDrag();
        cursorValue_->hide();
        dragMode_ = DragMode::None;
        updateHover(hoverPos_);
        refresh();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TimelineRuler::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton
        && panel_->hasTimeline()) {
        if (hitsCursor(event->position().toPoint())) {
            dragMode_ = DragMode::None;
            panel_->editCursorValue();
            event->accept();
            return;
        }
        dragMode_ = DragMode::None;
        cursorValue_->hide();
        if (event->position().x() >= panel_->laneHeaderWidth())
            panel_->fitClips();
        refresh();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TimelineRuler::contextMenuEvent(QContextMenuEvent* event)
{
    if (hitsCursor(event->pos())) {
        dragMode_ = DragMode::None;
        panel_->showCursorContextMenu(event->globalPos());
        event->accept();
        return;
    }
    if (markerLane_->isVisible() && timeAxisRect().contains(event->pos())) {
        QMenu* menu = markerLane_->createContextMenu(
            QPoint(event->pos().x() - panel_->laneHeaderWidth(), 0));
        if (!menu->isEmpty())
            menu->exec(event->globalPos());
        menu->deleteLater();
        event->accept();
        return;
    }
    QWidget::contextMenuEvent(event);
}

void TimelineRuler::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && dragMode_ == DragMode::Cursor) {
        panel_->endCursorDrag(true);
        updateHover(hoverPos_);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TimelineRuler::hideEvent(QHideEvent* event)
{
    if (dragMode_ == DragMode::Cursor)
        panel_->endCursorDrag();
    dragMode_ = DragMode::None;
    hoverPos_ = QPoint(-1, -1);
    panel_->setCursorHovered(false);
    ToolTip::hideText();
    updateMouseCursor();
    cursorValue_->hide();
    QWidget::hideEvent(event);
}

void TimelineRuler::leaveEvent(QEvent* event)
{
    hoverPos_ = QPoint(-1, -1);
    panel_->setCursorHovered(false);
    ToolTip::hideText();
    updateMouseCursor();
    update();
    QWidget::leaveEvent(event);
}

}
