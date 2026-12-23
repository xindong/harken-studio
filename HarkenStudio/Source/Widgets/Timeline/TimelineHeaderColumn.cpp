#include "TimelineHeaderColumn.h"

#include "TimelineEditorPanel.h"
#include "TimelineLaneCell.h"
#include "TimelineLaneReorder.h"
#include "TimelineParts.h"
#include "TimelineRenderer.h"
#include "Widgets/Common/AmplitudeCurvePopup.h"

#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/FontManager.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"
#include "Widgets/Shared/InlineRenameEdit.h"
#include "Widgets/Shared/ProjectItemMime.h"
#include "Widgets/Shared/RenameClickHandler.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QShortcut>
#include <QTimer>
#include <QUuid>
#include <QWheelEvent>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace harken::studio {

TimelineHeaderColumn::TimelineHeaderColumn(TimelineEditorPanel* panel, QWidget* parent)
    : QWidget(parent)
    , panel_(panel)
    , reorder_(new TimelineLaneReorder(this))
    , edgeScroll_(new QTimer(this))
{
    setObjectName(QStringLiteral("timelineHeaderColumn"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    setContextMenuPolicy(Qt::DefaultContextMenu);
    setAttribute(Qt::WA_StyledBackground, true);
    setAcceptDrops(true);
    connect(reorder_, &TimelineLaneReorder::moved, this, [this] {
        arrangeCells();
        panel_->refreshTimelinePaint();
    });
    connect(reorder_, &TimelineLaneReorder::dropped, this,
        [this](int from, int to) { panel_->moveLane(siblings_[from], to); });
    edgeScroll_->setInterval(16);
    connect(edgeScroll_, &QTimer::timeout, this, [this] {
        panel_->setVerticalScroll(panel_->verticalScroll() + panel_->verticalEdgeScrollStep(grab_->pointer));
        followPointer();
    });
    for (const auto& [key, direction] : {std::pair{Qt::Key_Up, -1}, std::pair{Qt::Key_Down, 1}}) {
        auto* shortcut = new QShortcut(QKeySequence(Qt::ALT | key), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, step = direction] { panel_->stepLane(step); });
    }

    new RenameClickHandler(this, this, [this](const QPoint& point) -> RenameClickHandler::Target {
        const int lane = laneAt(point);
        if (lane < 0 || panel_->selectedLanes() != QSet<QUuid>{panel_->laneGuid(lane)}
            || !cells_[lane]->isOnName(cells_[lane]->mapFromParent(point)))
            return {};
        const QUuid guid = panel_->laneGuid(lane);
        return {guid, [this, guid] { renameLane(guid); }};
    });
}

TimelineHeaderGrid TimelineHeaderColumn::grid(int levels) const
{
    const int count = std::max(levels, panel_->laneLevels());
    const int total = std::max(width(), count * ThemeManager::instance().metrics().timeline.laneHeaderMinimumWidth);
    return {total, total / count};
}

TimelineLaneCell* TimelineHeaderColumn::createCell(const QUuid& guid)
{
    auto* cell = new TimelineLaneCell(guid, this);
    connect(cell, &TimelineLaneCell::tabbedInto, this, [this, guid] { panel_->selectLane(guid, true); });
    cell->show();
    return cell;
}

void TimelineHeaderColumn::rebuildCells()
{
    auto previous = std::exchange(cells_, {});
    if (panel_->viewKind() == TimelineEditorPanel::ViewKind::Segment)
        for (int lane = 0; lane < panel_->laneCount(); ++lane) {
            const QUuid guid = panel_->laneGuid(lane);
            const auto kept = std::find_if(previous.begin(), previous.end(),
                [&guid](const TimelineLaneCell* cell) { return cell->guid() == guid; });
            if (kept == previous.end()) {
                cells_.push_back(createCell(guid));
            } else {
                cells_.push_back(*kept);
                previous.erase(kept);
            }
        }
    qDeleteAll(previous);
    for (size_t cell = 1; cell < cells_.size(); ++cell) setTabOrder(cells_[cell - 1], cells_[cell]);
    refreshTexts();
}

void TimelineHeaderColumn::refreshTexts()
{
    for (int lane = 0; lane < std::ssize(cells_); ++lane)
        cells_[lane]->display(*panel_->lane(lane), !panel_->isRow(lane));
}

void TimelineHeaderColumn::refreshSelection()
{
    for (TimelineLaneCell* cell : cells_)
        cell->setState(TimelineLaneCell::State::Selected, panel_->selectedLanes().contains(cell->guid()));
}

void TimelineHeaderColumn::arrangeCells()
{
    const TimelineHeaderGrid columns = grid();
    bool compact = false;
    for (int lane = static_cast<int>(cells_.size()) - 1; lane >= 0; --lane) {
        const QRect area = panel_->laneRect(lane);
        const bool divided = !panel_->isRow(lane);
        if (!divided) compact = area.height() == panel_->minimumLaneHeight();
        cells_[lane]->place(columns.cell(panel_->lane(lane)->depth, divided, {area.top(), area.height()}), compact);
        cells_[lane]->setState(TimelineLaneCell::State::Lifted, isLifted(lane)
            && area.top() == panel_->laneRect(siblings_[reorder_->lifted()]).top());
    }
    placeEditor();
}

int TimelineHeaderColumn::laneAt(const QPoint& point) const
{
    const auto cell = std::find_if(cells_.begin(), cells_.end(),
        [&point](const TimelineLaneCell* candidate) { return candidate->geometry().contains(point); });
    return cell == cells_.end() ? -1 : static_cast<int>(cell - cells_.begin());
}

int TimelineHeaderColumn::laneOffset(int lane) const
{
    if (reorder_->isActive())
        for (int position = 0; position < std::ssize(siblings_); ++position)
            if (lane >= siblings_[position] && lane <= panel_->lane(siblings_[position])->last)
                return reorder_->offset(position);
    return 0;
}

bool TimelineHeaderColumn::isLifted(int lane) const
{
    if (!reorder_->isActive()) return false;
    const int lifted = siblings_[reorder_->lifted()];
    return lane >= lifted && lane <= panel_->lane(lifted)->last;
}

void TimelineHeaderColumn::lift(int lane)
{
    siblings_ = panel_->siblingLanes(lane);
    if (siblings_.size() < 2) return;
    std::vector<TimelineLaneSpan> spans;
    for (int sibling : siblings_) {
        const QRect row = panel_->laneRect(sibling);
        spans.push_back({row.top(), row.height()});
    }
    reorder_->begin(std::move(spans),
        static_cast<int>(std::find(siblings_.begin(), siblings_.end(), lane) - siblings_.begin()));
    for (int nested = lane; nested <= panel_->lane(lane)->last; ++nested) cells_[nested]->raise();
}

void TimelineHeaderColumn::followPointer()
{
    if (!reorder_->isActive() || panel_->verticalEdgeScrollStep(grab_->pointer) == 0) edgeScroll_->stop();
    else if (!edgeScroll_->isActive()) edgeScroll_->start();
    reorder_->moveTo(mapFromGlobal(grab_->pointer).y() - grab_->offset);
}

void TimelineHeaderColumn::cancelReorder()
{
    edgeScroll_->stop();
    grab_.reset();
    reorder_->cancel();
}

void TimelineHeaderColumn::mousePressEvent(QMouseEvent* event)
{
    const QPoint point = event->position().toPoint();
    const int lane = event->button() == Qt::LeftButton && !reorder_->isActive() ? laneAt(point) : -1;
    if (lane < 0) {
        QWidget::mousePressEvent(event);
        return;
    }
    const QPoint pointer = event->globalPosition().toPoint();
    if (cells_[lane]->isOnHandle(cells_[lane]->mapFromParent(point)))
        grab_ = Grab{lane, point.y() - panel_->laneRect(lane).top(), pointer, pointer};
    else
        selectFrom(lane, event->modifiers());
}

void TimelineHeaderColumn::mouseMoveEvent(QMouseEvent* event)
{
    if (!grab_) return;
    grab_->pointer = event->globalPosition().toPoint();
    if (!grab_->moved) {
        if (std::abs(grab_->pointer.y() - grab_->pressed.y()) < QApplication::startDragDistance()) return;
        grab_->moved = true;
        lift(grab_->lane);
    }
    followPointer();
}

void TimelineHeaderColumn::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    edgeScroll_->stop();
    grab_.reset();
    reorder_->drop();
}

void TimelineHeaderColumn::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier && !panel_->selectedLanes().isEmpty())
        panel_->selectLane({});
    else if (event->key() == Qt::Key_F2)
        renameLane(panel_->laneGuid(panel_->headerSelectedLane()));
    else
        QWidget::keyPressEvent(event);
}

void TimelineHeaderColumn::resizeEvent(QResizeEvent*)
{
    arrangeCells();
}

void TimelineHeaderColumn::hideEvent(QHideEvent* event)
{
    cancelReorder();
    QWidget::hideEvent(event);
}

void TimelineHeaderColumn::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    if (panel_->viewKind() == TimelineEditorPanel::ViewKind::Track) paintAmplitudeRuler(painter);
    else painter.fillRect(rect(), ThemeManager::instance().snapshot()->ui.colors.canvasBackground);
}

void TimelineHeaderColumn::paintAmplitudeRuler(QPainter& painter) const
{
    const auto theme = ThemeManager::instance().snapshot();
    painter.fillRect(rect(), theme->domains.timeline.rulerBackground);
    painter.setFont(FontManager::instance().getFont(FontRole::Caption));
    const QFontMetrics metrics(painter.font());
    const auto ticks = TimelineRenderer::amplitudeTicks(panel_->trackWaveformRect(),
        1.0, 0, *theme, panel_->amplitudeExponent());
    for (const auto& tick : ticks) {
        if (tick.label.isEmpty())
            continue;
        painter.setPen(theme->domains.timeline.grid);
        const auto& geometry = theme->ui.metrics;
        const int tickLength = geometry.spacingXSmall;
        painter.drawLine(width() - tickLength - geometry.borderWidth, tick.y,
                         width() - geometry.borderWidth, tick.y);
        int labelTop = tick.y - metrics.height() / 2;
        if (tick.major) {
            const QRect viewport = panel_->trackWaveformRect();
            labelTop = std::clamp(labelTop, viewport.top(),
                std::max(viewport.top(), viewport.bottom() - metrics.height() + 1));
        }
        painter.setPen(theme->ui.colors.textSecondary);
        painter.drawText(QRect(geometry.borderWidth, labelTop,
                              width() - tickLength - geometry.timeAxis.labelPadding - geometry.borderWidth, metrics.height()),
            Qt::AlignRight | Qt::AlignVCenter, tick.label);
    }
    const int border = theme->ui.metrics.borderWidth;
    painter.fillRect(width() - border, 0, border, height(), theme->domains.timeline.border);
}

void TimelineHeaderColumn::selectFrom(int laneIndex, Qt::KeyboardModifiers modifiers)
{
    const QUuid guid = panel_->laneGuid(laneIndex);
    if (modifiers.testFlag(Qt::ControlModifier)) panel_->toggleLaneSelection(guid);
    else if (modifiers.testFlag(Qt::ShiftModifier)) panel_->extendLaneSelection(guid);
    else panel_->selectLane(guid, true);
}

void TimelineHeaderColumn::setDropTarget(int lane)
{
    for (int index = 0; index < std::ssize(cells_); ++index)
        cells_[index]->setState(TimelineLaneCell::State::DropTarget, index == lane);
}

void TimelineHeaderColumn::acceptDrag(QDropEvent* event, bool commit)
{
    const QPoint point = event->position().toPoint();
    const int lane = laneAt(point);
    QString message;
    const QMimeData* mime = event->mimeData();
    const bool audio = AudioImportGate::mimeHasAudio(mime);
    const bool accepted = audio ? panel_->acceptAudioArrival(mime, lane, commit, &message)
        : ProjectItemMime::hasGuids(mime) && panel_->arrivalParent(lane)
            && panel_->acceptArrival(mime, lane, commit, &message);
    setDropTarget(accepted && !commit ? lane : -1);
    if (accepted) {
        event->acceptProposedAction();
    } else {
        panel_->clearArrival();
        event->ignore();
    }
    if (commit || message.isEmpty()) ToolTip::hideText();
    else ToolTip::showText(mapToGlobal(point), message, this);
}

void TimelineHeaderColumn::dragEnterEvent(QDragEnterEvent* event)
{
    acceptDrag(event, false);
    if (ProjectItemMime::hasGuids(event->mimeData()) || AudioImportGate::mimeHasAudio(event->mimeData()))
        event->accept();
}

void TimelineHeaderColumn::dragMoveEvent(QDragMoveEvent* event)
{
    acceptDrag(event, false);
}

void TimelineHeaderColumn::dragLeaveEvent(QDragLeaveEvent*)
{
    setDropTarget(-1);
    panel_->clearArrival();
    ToolTip::hideText();
}

void TimelineHeaderColumn::dropEvent(QDropEvent* event)
{
    acceptDrag(event, true);
}

void TimelineHeaderColumn::wheelEvent(QWheelEvent* event)
{
    panel_->scrollTracks(event);
    if (grab_ && grab_->moved) followPointer();
}

void TimelineHeaderColumn::renameLane(const QUuid& guid)
{
    const auto found = std::find_if(cells_.begin(), cells_.end(),
        [&guid](const TimelineLaneCell* candidate) { return candidate->guid() == guid; });
    if (found == cells_.end()) return;
    TimelineLaneCell* cell = *found;
    const QString name = panel_->laneName(panel_->laneIndex(guid));
    if (editor_ && edited_ == cell) {
        editor_->begin(name);
        return;
    }
    auto* editor = new InlineRenameEdit(name, InlineRenameEdit::projectItemHandler(guid), parentWidget());
    editor_ = editor;
    edited_ = cell;
    connect(editor, &QLineEdit::textChanged, this, &TimelineHeaderColumn::placeEditor);
    connect(editor, &InlineRenameEdit::finished, editor, &QObject::deleteLater);
    connect(editor, &InlineRenameEdit::finished, cell, [this, editor, cell] {
        cell->setState(TimelineLaneCell::State::Renaming, false);
        if (editor_ == editor && QGuiApplication::mouseButtons() == Qt::NoButton)
            cell->setFocus(Qt::OtherFocusReason);
    });
    connect(cell, &QObject::destroyed, editor, &QObject::deleteLater);
    cell->setState(TimelineLaneCell::State::Renaming, true);
    placeEditor();
    editor->begin(name);
}

void TimelineHeaderColumn::placeEditor()
{
    if (!editor_ || !edited_) return;
    const QRect name = edited_->nameRect().translated(mapToParent(edited_->pos()));
    const int text = editor_->fontMetrics().horizontalAdvance(editor_->text())
        + ThemeManager::instance().metrics().iconExtent * 2;
    editor_->setGeometry(name.x(), name.y(), std::max(name.width(), text), name.height());
    editor_->raise();
}

QMenu* TimelineHeaderColumn::createLaneMenu(int laneIndex)
{
    if (panel_->viewKind() != TimelineEditorPanel::ViewKind::Segment || !panel_->lane(laneIndex))
        return nullptr;
    const QList<ProjectItem*> parts = panel_->lanesForMenu(laneIndex);
    ProjectItem* item = panel_->lane(laneIndex)->item;
    auto* menu = new QMenu(this);
    if (item->type == ProjectItem::Type::Container) panel_->addPartActions(*menu, item);
    TimelineParts::addModeMenu(*menu, tr("New Parent Container"), QStringLiteral("timelineNewParentContainer"),
        ProjectManager::instance().canCreateParentContainer(parts, ProjectItem::Type::Container),
        [this, parts](SelectionMode mode) { panel_->groupLanes(parts, mode); });
    menu->addSeparator();
    QAction* rename = menu->addAction(item->type == ProjectItem::Type::Container
        ? tr("Rename Container") : tr("Rename Track"));
    rename->setEnabled(parts.size() == 1);
    connect(rename, &QAction::triggered, this, [this, guid = item->guid()] { renameLane(guid); });
    menu->addSeparator();
    QAction* blueprint = menu->addAction(tr("Open in Blueprint"));
    blueprint->setObjectName(QStringLiteral("timelineLaneMenuBlueprint"));
    connect(blueprint, &QAction::triggered, this, [this, laneIndex] {
        panel_->requestBlueprintForLane(laneIndex);
    });
    return menu;
}

void TimelineHeaderColumn::contextMenuEvent(QContextMenuEvent* event)
{
    cancelReorder();
    if (panel_->viewKind() == TimelineEditorPanel::ViewKind::Track) {
        showAmplitudeCurveMenu(this, event->globalPos(), QRect(mapToGlobal(rect().topLeft()), size()),
            panel_->amplitudeExponent(), [this](double exponent) { panel_->setAmplitudeExponent(exponent); });
        event->accept();
        return;
    }
    if (panel_->viewKind() != TimelineEditorPanel::ViewKind::Segment) {
        QWidget::contextMenuEvent(event);
        return;
    }
    const int lane = laneAt(event->pos());
    QMenu* menu = lane < 0 ? new QMenu(this) : createLaneMenu(lane);
    if (lane < 0) panel_->addPartActions(*menu, panel_->boundItem());
    menu->exec(event->globalPos());
    menu->deleteLater();
    event->accept();
}

}
