#include "TimelineHeaderColumn.h"

#include "TimelineEditorPanel.h"
#include "TimelineParts.h"
#include "TimelineRenderer.h"
#include "Widgets/Common/AmplitudeCurvePopup.h"
#include "Widgets/Common/ElidedLabel.h"
#include "Widgets/Common/TableWidget.h"
#include "Core/QtControlSkin.h"

#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/FontManager.h"
#include "Core/ItemTypeIcons.h"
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
#include <QEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLabel>
#include <QHBoxLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <utility>

namespace harken::studio {

namespace {

constexpr char kLaneGuid[] = "laneGuid";

}

TimelineHeaderColumn::TimelineHeaderColumn(TimelineEditorPanel* panel, QWidget* parent)
    : QWidget(parent)
    , panel_(panel)
{
    setObjectName(QStringLiteral("timelineHeaderColumn"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    setContextMenuPolicy(Qt::DefaultContextMenu);
    setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    table_ = new TableWidget(this);
    table_->setColumns(QStringLiteral("timelineTracks"), {
        {QStringLiteral("index"), QString(), 0},
        {QStringLiteral("track"), tr("Track"), 1}});
    table_->setHeaderVisible(false);
    table_->scrollArea()->viewport()->installEventFilter(this);
    laneLayout_ = table_->rowsLayout();
    layout->addWidget(table_);
    layout->addStretch(1);
    table_->setNestedRowMoveHandler(
        [this](int from, int to) {
            const QUuid moving = panel_->laneGuid(from);
            panel_->reorderLane(from, to);
            return panel_->laneIndex(moving);
        },
        [this](int from, int to) { return panel_->canReorderLane(from, to); },
        [this](int from, int direction) { return panel_->laneStepTarget(from, direction); });
    table_->setRowSelectionHandler([this](QWidget* row) {
        panel_->selectLane(panel_->laneGuid(laneIndexOf(row)), true);
    });
    table_->setSelectionClearHandler([this] { panel_->selectLane({}); });
    table_->setRowHeightProvider([this](QWidget* row) { return layoutRow(row); });
    for (const auto& [key, direction] : {std::pair{Qt::Key_Up, -1}, std::pair{Qt::Key_Down, 1}}) {
        auto* shortcut = new QShortcut(QKeySequence(Qt::ALT | key), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, step = direction] { panel_->stepLane(step); });
    }
    setAcceptDrops(true);

    new RenameClickHandler(this, this, [this](const QPoint& point) -> RenameClickHandler::Target {
        auto* name = qobject_cast<QLabel*>(childAt(point));
        if (!name || name->objectName() != QLatin1String("timelineLaneName")) return {};
        const int lane = laneIndexOf(name);
        if (lane < 0 || panel_->headerSelectedLane() != lane || panel_->selectedLanes().size() != 1) return {};
        const QRect label = QStyle::alignedRect(name->layoutDirection(), name->alignment(),
            name->fontMetrics().size(Qt::TextSingleLine, static_cast<ElidedLabel*>(name)->displayText()),
            name->contentsRect());
        if (!label.contains(name->mapFrom(this, point))) return {};
        const QUuid guid = panel_->laneGuid(lane);
        return {guid, [this, guid] { renameLane(guid); }};
    });
}

int TimelineHeaderColumn::laneIndexOf(const QWidget* widget) const
{
    for (; widget && widget != this; widget = widget->parentWidget())
        if (const QVariant guid = widget->property(kLaneGuid); guid.isValid())
            return panel_->laneIndex(guid.toUuid());
    return -1;
}

int TimelineHeaderColumn::numberWidth() const
{
    const auto* number = findChild<QLabel*>(QStringLiteral("tableRowNumber"));
    return number ? number->width() : 0;
}

void TimelineHeaderColumn::rebuildRows()
{
    while (auto* item = laneLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    table_->setVisible(panel_->viewKind() == TimelineEditorPanel::ViewKind::Segment);
    if (panel_->viewKind() != TimelineEditorPanel::ViewKind::Segment)
        return;
    for (int lane = 0; lane < panel_->laneCount(); ++lane) createRow(lane);
    refreshTexts();
    refreshRows();
}

void TimelineHeaderColumn::createRow(int laneIndex)
{
    const TimelineLane& lane = *panel_->lane(laneIndex);
    auto* row = new QWidget(table_->rowsWidget());
    row->setObjectName(QStringLiteral("timelineLane"));
    row->setProperty(kLaneGuid, lane.guid);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* number = table_->createRowNumber(row, laneIndex);
    number->setText(lane.number);
    auto* cell = table_->createCell(row);
    if (lane.depth > 0) {
        auto* indent = new QWidget(cell);
        indent->setObjectName(QStringLiteral("timelineLaneIndent"));
        cell->addWidget(indent, 0);
    }
    if (lane.group) {
        auto* toggle = new QToolButton(cell);
        toggle->setObjectName(QStringLiteral("timelineLaneToggle"));
        toggle->setAutoRaise(true);
        toggle->setArrowType(lane.collapsed ? Qt::RightArrow : Qt::DownArrow);
        toggle->setCursor(Qt::PointingHandCursor);
        toggle->setToolTip(lane.collapsed ? tr("Expand") : tr("Collapse"));
        toggle->setAccessibleName(tr("Expand or Collapse %1").arg(lane.name));
        QtControlSkin::setSemanticProperty(toggle, "flatIconButton", true);
        QtControlSkin::setSemanticProperty(toggle, "navigationRole", QStringLiteral("chevron"));
        connect(toggle, &QToolButton::clicked, this, [this, guid = lane.guid, collapse = !lane.collapsed] {
            QTimer::singleShot(0, panel_, [panel = panel_, guid, collapse] { panel->setGroupCollapsed(guid, collapse); });
        });
        cell->addWidget(toggle, 0, Qt::AlignTop);
    }
    auto* icon = new QLabel(cell);
    icon->setObjectName(QStringLiteral("timelineLaneIcon"));
    icon->setAlignment(Qt::AlignCenter);
    cell->addWidget(icon, 0, Qt::AlignTop);
    auto* text = new QWidget(cell);
    text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* lines = new QVBoxLayout(text);
    lines->setContentsMargins(0, 0, 0, 0);
    lines->setSpacing(0);
    auto* name = new ElidedLabel(text);
    name->setObjectName(QStringLiteral("timelineLaneName"));
    auto* condition = new ElidedLabel(text);
    condition->setObjectName(QStringLiteral("timelineLaneCondition"));
    lines->addWidget(name);
    lines->addWidget(condition);
    lines->addStretch(1);
    cell->addWidget(text, 1);
    layout->addWidget(number);
    layout->addWidget(cell, 1);
    laneLayout_->addWidget(row);
    table_->registerRow(row, {number, cell});
    row->setFocusPolicy(Qt::StrongFocus);
    for (QWidget* widget : row->findChildren<QWidget*>()) {
        if (qobject_cast<QToolButton*>(widget)) continue;
        if (widget != number) widget->setFocusProxy(row);
        widget->installEventFilter(this);
    }
    row->installEventFilter(this);
    row->show();
}

void TimelineHeaderColumn::refreshTexts()
{
    const int extent = ThemeManager::instance().metrics().iconExtent;
    for (auto* row : findChildren<QWidget*>(QStringLiteral("timelineLane"))) {
        const TimelineLane* lane = panel_->lane(laneIndexOf(row));
        if (!lane) continue;
        QStringList details{lane->name};
        if (!lane->condition.isEmpty())
            details.append(lane->used ? tr("Plays: %1").arg(lane->condition)
                                      : tr("Not used: no row of the Container plays this part."));
        if (!lane->summary.isEmpty()) details.append(lane->summary);
        auto* cell = row->findChild<TableCell*>();
        cell->setToolTip(details.join(QLatin1Char('\n')));
        row->findChild<QLabel*>(QStringLiteral("timelineLaneName"))->setText(lane->name);
        auto* condition = row->findChild<QLabel*>(QStringLiteral("timelineLaneCondition"));
        condition->setText(lane->condition);
        QtControlSkin::setSemanticProperty(condition, "textRole",
            lane->used ? QStringLiteral("secondary") : QStringLiteral("warning"));
        row->findChild<QLabel*>(QStringLiteral("timelineLaneIcon"))->setPixmap(
            iconForItem(*lane->item).pixmap(QSize(extent, extent), devicePixelRatioF()));
    }
}

int TimelineHeaderColumn::layoutRow(QWidget* row) const
{
    row->ensurePolished();
    const auto& metrics = ThemeManager::instance().metrics();
    const int index = laneIndexOf(row);
    const int height = panel_->laneHeight(index);
    const TimelineLane* lane = panel_->lane(index);
    const bool compact = !lane->group && height == TimelineRenderer::clipTitleHeight(metrics)
        + metrics.timeline.clipBottomInset;
    row->setFont(FontManager::instance().getFont(compact ? FontRole::Caption : FontRole::Body));
    const auto margins = row->contentsMargins();
    const int innerHeight = height - margins.top() - margins.bottom();
    const int line = std::min(innerHeight, lane->group ? metrics.table.rowHeight
                                                       : TimelineRenderer::clipTitleHeight(metrics));
    row->findChild<QLabel*>(QStringLiteral("timelineLaneName"))->setFixedHeight(line);
    row->findChild<QLabel*>(QStringLiteral("timelineLaneIcon"))->setFixedSize(metrics.iconExtent, line);
    auto* condition = row->findChild<QLabel*>(QStringLiteral("timelineLaneCondition"));
    condition->setFont(FontManager::instance().getFont(FontRole::Caption));
    condition->setVisible(!lane->condition.isEmpty()
        && innerHeight >= line + condition->fontMetrics().height());
    if (auto* indent = row->findChild<QWidget*>(QStringLiteral("timelineLaneIndent")))
        indent->setFixedWidth(lane->depth * metrics.layout.indent - metrics.layout.controlGap);
    if (auto* toggle = row->findChild<QToolButton*>(QStringLiteral("timelineLaneToggle"))) {
        toggle->setFixedSize(metrics.iconExtent, line);
        toggle->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
    }
    auto* cell = row->findChild<TableCell*>();
    cell->setMinimumHeight(innerHeight);
    cell->layout()->setContentsMargins(metrics.table.cellPaddingX, 0, metrics.table.cellPaddingX, 0);
    cell->layout()->setSpacing(metrics.layout.controlGap);
    auto* number = row->findChild<QLabel*>(QStringLiteral("tableRowNumber"));
    number->setContentsMargins(metrics.table.cellPaddingX, 0, metrics.table.cellPaddingX, 0);
    return height;
}

void TimelineHeaderColumn::refreshRows()
{
    layout()->setContentsMargins(0, 0, 0, 0);
    laneLayout_->setSpacing(0);
    table_->refreshLayout();
}

QRect TimelineHeaderColumn::laneRect(int index) const
{
    const auto* item = laneLayout_->itemAt(index);
    const auto* row = item ? item->widget() : nullptr;
    return row ? QRect(row->mapTo(this, QPoint()), row->size()) : QRect();
}

void TimelineHeaderColumn::paintEvent(QPaintEvent*)
{
    const auto theme = ThemeManager::instance().snapshot();
    QPainter painter(this);
    if (panel_->viewKind() != TimelineEditorPanel::ViewKind::Track) {
        const int rows = laneLayout_->count();
        const int tracksHeight = rows ? laneRect(rows - 1).bottom() + 1 : 0;
        painter.fillRect(0, 0, width(), tracksHeight, theme->domains.timeline.trackHeaderBackground);
        const int border = theme->ui.metrics.borderWidth;
        for (int row = 0; row < rows; ++row) {
            const TimelineLane* lane = panel_->lane(row);
            if (!lane || !lane->group) continue;
            const QRect area = laneRect(row);
            painter.fillRect(area, theme->ui.colors.secondaryHeaderBackground);
            painter.fillRect(area.left(), area.bottom() + 1 - border, area.width(), border,
                             theme->domains.timeline.border);
        }
        painter.fillRect(0, tracksHeight, width(), height() - tracksHeight, theme->ui.colors.canvasBackground);
        return;
    }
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

bool TimelineHeaderColumn::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Wheel) {
        panel_->scrollTracks(static_cast<QWheelEvent*>(event));
        return true;
    }
    auto* widget = qobject_cast<QWidget*>(watched);
    const int lane = laneIndexOf(widget);
    if (lane < 0) return QWidget::eventFilter(watched, event);
    if (widget->property("dragHandleRow").isValid()) {
        const auto* mouse = event->type() == QEvent::MouseButtonRelease ? static_cast<QMouseEvent*>(event) : nullptr;
        if (mouse && mouse->button() == Qt::LeftButton && widget->rect().contains(mouse->position().toPoint()))
            selectFrom(lane, mouse->modifiers());
        else if (event->type() == QEvent::FocusIn
                 && static_cast<QFocusEvent*>(event)->reason() != Qt::MouseFocusReason)
            panel_->selectLane(panel_->laneGuid(lane), true);
        return false;
    }
    if (event->type() == QEvent::MouseButtonPress
        && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        widget->setFocus(Qt::MouseFocusReason);
        selectFrom(lane, static_cast<QMouseEvent*>(event)->modifiers());
        return true;
    }
    if ((event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick)
        && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
        return true;
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_F2) {
        renameLane(panel_->laneGuid(lane));
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void TimelineHeaderColumn::acceptDrag(QDropEvent* event, bool commit)
{
    const QPoint point = event->position().toPoint();
    const int lane = laneIndexOf(childAt(point));
    QString message;
    const QMimeData* mime = event->mimeData();
    const bool audio = AudioImportGate::mimeHasAudio(mime);
    if (audio ? panel_->acceptAudioArrival(mime, lane, commit, &message)
              : ProjectItemMime::hasGuids(mime) && panel_->arrivalParent(lane)
                  && panel_->acceptArrival(mime, lane, commit, &message)) {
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
}

void TimelineHeaderColumn::renameLane(const QUuid& guid)
{
    const auto* item = ProjectManager::instance().findItemByGuid(guid);
    const int lane = panel_->laneIndex(guid);
    if (!item || lane < 0) return;
    auto* row = laneLayout_->itemAt(lane)->widget();
    auto* name = row->findChild<QLabel*>(QStringLiteral("timelineLaneName"));
    auto* text = name->parentWidget();
    auto* editor = text->findChild<InlineRenameEdit*>();
    if (!editor) {
        editor = new InlineRenameEdit(item->name(), InlineRenameEdit::projectItemHandler(guid), text);
        auto* lines = static_cast<QVBoxLayout*>(text->layout());
        lines->insertWidget(lines->indexOf(name), editor);
        connect(editor, &InlineRenameEdit::finished, name, [name, editor] {
            name->show();
            editor->deleteLater();
        });
    }
    name->hide();
    editor->begin(item->name());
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
    const int lane = laneIndexOf(childAt(event->pos()));
    QMenu* menu = lane < 0 ? new QMenu(this) : createLaneMenu(lane);
    if (lane < 0) panel_->addPartActions(*menu, panel_->boundItem());
    menu->exec(event->globalPos());
    menu->deleteLater();
    event->accept();
}

}
