#include "TimelineHeaderColumn.h"

#include "TimelineEditorPanel.h"
#include "TimelineRenderer.h"
#include "Widgets/Common/AmplitudeCurvePopup.h"
#include "Widgets/Common/ElidedLabel.h"
#include "Widgets/Common/TableWidget.h"
#include "Core/QtControlSkin.h"

#include "Core/AuthoringPolicy.h"
#include "Core/FontManager.h"
#include "Core/ItemTypeIcons.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"
#include "Core/VoiceLayer.h"
#include "Widgets/Shared/InlineRenameEdit.h"
#include "Widgets/Shared/RenameClickHandler.h"

#include <QApplication>
#include <QContextMenuEvent>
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
#include <QStyle>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>

namespace harken::studio {

namespace {

int laneIndexAt(const TimelineEditorPanel* panel, const QWidget* widget)
{
    for (const QWidget* current = widget; current; current = current->parentWidget()) {
        const QVariant guidValue = current->property("trackGuid");
        if (!guidValue.isValid())
            continue;
        const QUuid guid = QUuid::fromString(guidValue.toString());
        for (int index = 0; index < panel->laneCount(); ++index) {
            if (panel->laneGuid(index) == guid)
                return index;
        }
    }
    return -1;
}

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
    table_->setRowMoveHandler([this](int from, int to) { panel_->reorderLane(from, to); },
                              [this](int from, int to) { return panel_->canReorderLane(from, to); });
    table_->setRowSelectionHandler([this](QWidget* row) {
        panel_->selectLane(QUuid::fromString(row->property("trackGuid").toString()), true);
    });
    table_->setSelectionClearHandler([this] { panel_->selectLane({}); });
    table_->setRowHeightProvider([this](QWidget* row) {
        row->ensurePolished();
        const auto& metrics = ThemeManager::instance().metrics();
        const int height = panel_->laneHeight(laneIndexAt(panel_, row));
        const bool compact = height == TimelineRenderer::clipTitleHeight(metrics)
            + metrics.timeline.clipBottomInset;
        row->setFont(FontManager::instance().getFont(compact ? FontRole::Caption : FontRole::Body));
        const auto margins = row->contentsMargins();
        const int innerHeight = height - margins.top() - margins.bottom();
        if (auto* when = row->findChild<QLabel*>(QStringLiteral("timelineLaneCondition"))) {
            const int needed = row->fontMetrics().height() + when->sizeHint().height() + 2 * metrics.table.cellPaddingY;
            when->setVisible(innerHeight >= needed);
        }
        const int padding = compact ? std::max(0, (innerHeight - row->fontMetrics().height()) / 2)
            : metrics.table.cellPaddingY;
        auto* cell = row->findChild<TableCell*>();
        cell->setMinimumHeight(innerHeight);
        cell->layout()->setContentsMargins(metrics.table.cellPaddingX, padding,
            metrics.table.cellPaddingX, padding);
        row->findChild<QLabel*>(QStringLiteral("tableRowNumber"))->setContentsMargins(
            metrics.table.cellPaddingX, padding, metrics.table.cellPaddingX, padding);
        return height;
    });

    new RenameClickHandler(this, this, [this](const QPoint& point) -> RenameClickHandler::Target {
        auto* name = qobject_cast<QLabel*>(childAt(point));
        if (!name || name->objectName() != QLatin1String("timelineLaneName")) return {};
        const int lane = laneIndexAt(panel_, name);
        if (lane < 0 || panel_->headerSelectedLane() != lane) return {};
        const QRect label = QStyle::alignedRect(name->layoutDirection(), name->alignment(),
            name->fontMetrics().size(Qt::TextSingleLine, name->text()), name->contentsRect());
        if (!label.contains(name->mapFrom(this, point))) return {};
        const QUuid guid = panel_->laneGuid(lane);
        return {guid, [this, guid] { renameLane(guid); }};
    });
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
    for (int lane = 0; lane < panel_->laneCount(); ++lane) {
        auto* row = new QWidget(table_->rowsWidget());
        row->setObjectName(QStringLiteral("timelineLane"));
        const QUuid guid = panel_->laneGuid(lane);
        row->setProperty("trackGuid", guid.toString(QUuid::WithoutBraces));
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        const ProjectItem* item = ProjectManager::instance().findItemByGuid(guid);
        const bool group = panel_->laneIsGroup(lane);
        const auto& metrics = ThemeManager::instance().metrics();
        auto* number = table_->createRowNumber(row, lane);
        number->setText(panel_->laneNumber(lane));
        number->installEventFilter(this);
        auto* cell = table_->createCell(row);
        cell->setFocusProxy(row);
        cell->installEventFilter(this);
        if (const int depth = panel_->laneDepth(lane); depth > 0) {
            auto* indent = new QWidget(cell);
            indent->setFixedWidth(depth * metrics.iconExtent);
            cell->addWidget(indent, 0);
        }
        if (group) {
            auto* toggle = new QToolButton(cell);
            toggle->setObjectName(QStringLiteral("timelineLaneGroupToggle"));
            toggle->setAutoRaise(true);
            toggle->setProperty("flatIconButton", true);
            toggle->setArrowType(panel_->laneCollapsed(lane) ? Qt::RightArrow : Qt::DownArrow);
            toggle->setFixedSize(metrics.iconExtent, metrics.iconExtent);
            toggle->setToolTip(panel_->laneCollapsed(lane) ? tr("Show voices") : tr("Hide voices"));
            toggle->setCursor(Qt::PointingHandCursor);
            connect(toggle, &QToolButton::clicked, this, [this, guid] {
                for (int index = 0; index < panel_->laneCount(); ++index)
                    if (panel_->laneGuid(index) == guid) {
                        QMetaObject::invokeMethod(panel_, [panel = panel_, index] { panel->toggleLaneGroup(index); },
                                                  Qt::QueuedConnection);
                        return;
                    }
            });
            cell->addWidget(toggle, 0);
        }
        if (item) {
            auto* icon = new QLabel(cell);
            icon->setPixmap(iconForItem(*item).pixmap(metrics.iconExtent, metrics.iconExtent));
            icon->setFixedWidth(metrics.iconExtent);
            icon->setFocusProxy(row);
            icon->installEventFilter(this);
            cell->addWidget(icon, 0);
        }
        auto* text = new QWidget(cell);
        auto* textLayout = new QVBoxLayout(text);
        textLayout->setContentsMargins(0, 0, 0, 0);
        textLayout->setSpacing(0);
        textLayout->addStretch(1);
        text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* name = new QLabel(text);
        name->setObjectName(QStringLiteral("timelineLaneName"));
        name->setTextFormat(Qt::PlainText);
        name->setText(panel_->laneName(lane));
        name->setToolTip(name->text());
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        name->setFocusProxy(row);
        name->installEventFilter(this);
        textLayout->addWidget(name);
        const auto condition = item ? VoiceLayer::conditionOf(*item) : VoiceLayer::Condition{};
        if (!condition.text.isEmpty()) {
            auto* when = new ElidedLabel(condition.text, text);
            when->setObjectName(QStringLiteral("timelineLaneCondition"));
            when->setFont(FontManager::instance().getFont(FontRole::Caption));
            when->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            when->setToolTip(condition.unused ? tr("%1\nThis voice is never chosen.").arg(condition.text)
                                              : tr("Plays when %1").arg(condition.text));
            QtControlSkin::setSemanticProperty(when, "textRole",
                condition.unused ? QStringLiteral("warning") : QStringLiteral("muted"));
            when->setFocusProxy(row);
            when->installEventFilter(this);
            textLayout->addWidget(when);
        }
        textLayout->addStretch(1);
        cell->addWidget(text, 1);
        layout->addWidget(number);
        layout->addWidget(cell, 1);
        laneLayout_->addWidget(row);
        table_->registerRow(row, {number, cell});
        row->setFocusPolicy(Qt::StrongFocus);
        row->installEventFilter(this);
        row->show();
    }
    refreshRows();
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

bool TimelineHeaderColumn::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Wheel) {
        panel_->scrollTracks(static_cast<QWheelEvent*>(event));
        return true;
    }
    if (auto* number = qobject_cast<QLabel*>(watched);
        number && number->property("dragHandleRow").isValid()) {
        if (event->type() == QEvent::FocusIn
            || (event->type() == QEvent::MouseButtonRelease
                && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton
                && number->rect().contains(static_cast<QMouseEvent*>(event)->position().toPoint())))
            panel_->selectLane(panel_->laneGuid(laneIndexAt(panel_, number)), true);
        return false;
    }
    if (auto* widget = qobject_cast<QWidget*>(watched);
        widget && laneIndexAt(panel_, widget) >= 0) {
        if (event->type() == QEvent::MouseButtonPress
            && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            widget->setFocus(Qt::MouseFocusReason);
            if (static_cast<QMouseEvent*>(event)->modifiers().testFlag(Qt::ControlModifier))
                panel_->toggleLaneChoice(laneIndexAt(panel_, widget));
            else
                panel_->selectLane(panel_->laneGuid(laneIndexAt(panel_, widget)), true);
            return true;
        }
        if ((event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick)
            && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            return true;
        }
        if (event->type() == QEvent::KeyPress
            && static_cast<QKeyEvent*>(event)->key() == Qt::Key_F2) {
            renameLane(panel_->laneGuid(laneIndexAt(panel_, widget)));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TimelineHeaderColumn::wheelEvent(QWheelEvent* event)
{
    panel_->scrollTracks(event);
}

void TimelineHeaderColumn::renameLane(const QUuid& guid)
{
    const auto* track = ProjectManager::instance().findItemByGuid(guid);
    if (!track) return;
    for (auto* name : findChildren<QLabel*>(QStringLiteral("timelineLaneName"))) {
        const int lane = laneIndexAt(panel_, name);
        if (lane < 0 || panel_->laneGuid(lane) != guid) continue;
        auto* cell = name->parentWidget();
        auto* editor = cell->findChild<InlineRenameEdit*>();
        if (!editor) {
            editor = new InlineRenameEdit(track->name, InlineRenameEdit::projectItemHandler(guid), cell);
            static_cast<QVBoxLayout*>(cell->layout())->insertWidget(1, editor);
            connect(editor, &InlineRenameEdit::finished, name, [name, editor, cell] {
                name->show();
                cell->layout()->activate();
                name->setText(name->fontMetrics().elidedText(
                    name->toolTip(), Qt::ElideRight, name->contentsRect().width()));
                editor->deleteLater();
            });
        }
        name->hide();
        editor->begin(track->name);
        return;
    }
}

QMenu* TimelineHeaderColumn::createLaneMenu(int laneIndex)
{
    if (panel_->viewKind() != TimelineEditorPanel::ViewKind::Segment)
        return nullptr;
    ProjectItem* track = ProjectManager::instance().findItemByGuid(
        panel_->laneGuid(laneIndex));
    if (!track)
        return nullptr;

    auto* menu = new QMenu(this);
    const auto items = panel_->lanesToGroup(laneIndex);
    auto* group = menu->addMenu(items.size() > 1 ? tr("Group %n Voices", nullptr, int(items.size())) : tr("Group Voice"));
    group->setObjectName(QStringLiteral("timelineGroupVoices"));
    group->setToolTipsVisible(true);
    const auto addGroup = [&](const QString& text, const QString& tip, SelectionMode mode) {
        auto* action = group->addAction(text, this, [this, items, mode] { panel_->groupLanes(items, mode); });
        action->setToolTip(tip);
    };
    addGroup(tr("Switch by Variable (Match Live)"), tr("One voice at a time, chosen by a Variable and changed while playing"), SelectionMode::Match);
    addGroup(tr("Random"), tr("One voice for each pass of the Segment, drawn at random"), SelectionMode::Random);
    addGroup(tr("Sequence"), tr("One voice for each pass of the Segment, in order"), SelectionMode::Sequence);
    addGroup(tr("Blend"), tr("All voices together, with gains following Variables"), SelectionMode::Blend);
    menu->addSeparator();
    QAction* rename = menu->addAction(track->type == ProjectItem::Type::Container ? tr("Rename Container")
                                                                                  : tr("Rename Track"));
    connect(rename, &QAction::triggered, this, [this, guid = track->guid] {
        renameLane(guid);
    });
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
    const int laneIndex = laneIndexAt(panel_, childAt(event->pos()));
    if (laneIndex < 0) {
        QWidget::contextMenuEvent(event);
        return;
    }
    QMenu* menu = createLaneMenu(laneIndex);
    if (!menu) {
        QWidget::contextMenuEvent(event);
        return;
    }
    menu->exec(event->globalPos());
    menu->deleteLater();
    event->accept();
}

}
