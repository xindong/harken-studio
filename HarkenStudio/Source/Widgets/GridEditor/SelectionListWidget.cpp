#include "SelectionListWidget.h"
#include "GridEditorWidget.h"
#include "ActiveSourcePreview.h"

#include "Core/ActionManager.h"
#include "Core/Components/VSelection.h"
#include "Core/ContainerBehaviorSemantics.h"
#include "Core/FontManager.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/NumericFormat.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Widgets/Common/LayoutDebugTint.h"
#include "Widgets/Common/ListFooter.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Common/ValueSegmentedControl.h"
#include "Widgets/Selector/ObjectRefNavigation.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/Selector/SelectorWindow.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>
#include <optional>

namespace harken::studio {
namespace {

constexpr int kWeightColumn = 2;
constexpr int kRepeatColumn = 3;

}

SelectionListWidget::SelectionListWidget(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("selectionChildrenList"));
    setFocusPolicy(Qt::StrongFocus);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    box_ = new TableWidget(TableOptions{TableKind::Config, TableBodySizing::Expanding}, this);
    box_->setSelectionClearHandler([this] {
        selectRow(-1);
        if (boundItem_) emit auditionTargetRequested(boundItem_->guid());
    });
    box_->setRowSelectionHandler([this](QWidget* row) {
        selectRow(row->property("rowIndex").toInt());
        emit auditionTargetRequested(QUuid(row->property("childGuid").toString()));
    });
    root->addWidget(box_, 1);
    buildHeader();
    rows_ = box_->rowsWidget();
    rows_->setObjectName(QStringLiteral("selectionChildrenRows"));
    buildFooter();
    box_->setRowMoveHandler([this](int from, int to) { moveRow(from, to); },
                           [this](int, int) { return boundItem_ != nullptr; });
    box_->setDropHandler([this](const QMimeData* mime) {
        return addChildren(ProjectItemMime::readGuids(mime));
    }, [this](const QMimeData* mime) {
        return canAddChildren(ProjectItemMime::readGuids(mime));
    });

    qApp->installEventFilter(this);
    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, [this](const PlatformContext&) {
        const QSignalBlocker blocker(this);
        box_->clearSelection();
        rebuildRows();
    });

    auto* navigation = new ObjectRefNavigation(this);
    connect(navigation, &ObjectRefNavigation::locateRequested, this,
            [this](const RefId& ref) {
        if (ref.domain == RefDomain::ProjectObject)
            emit locateItem(ref.guid);
    });
    connect(navigation, &ObjectRefNavigation::navigateRequested, this,
            [this](const RefId& ref) {
        if (ref.domain != RefDomain::ProjectObject) return;
        const auto* item = ProjectManager::instance().findItemByGuid(ref.guid);
        if (GridEditorWidget::acceptsItem(item))
            emit drillRequested(item->guid());
        else
            emit navigateToItem(ref.guid);
    });

    auto& manager = ProjectManager::instance();
    connect(&manager, &ProjectManager::projectClosed, this,
            [this] { setBoundItem(nullptr); });
    connect(&manager, &ProjectManager::itemCreated, this,
            [this](ProjectItem* item) {
        if (selfWriting_ || !boundItem_ || !item || item->parent() != boundItem_)
            return;
        rebuildRows();
    });
    connect(&manager, &ProjectManager::itemMoved, this,
            [this](ProjectItem* item, ProjectItem* oldParent,
                   ProjectItem* newParent) {
        if (selfWriting_ || !boundItem_) return;
        if (item == boundItem_ || oldParent == boundItem_
            || newParent == boundItem_
            || (item && item->parent() == boundItem_)) {
            rebuildRows();
        }
    });
    connect(&manager, &ProjectManager::itemDeleted, this,
            [this](ProjectItem* item) {
        if (selfWriting_) return;
        for (const auto* ancestor = boundItem_; ancestor; ancestor = ancestor->parent())
            if (ancestor == item) { setBoundItem(nullptr); return; }
        if (boundItem_ && item && hasRowForChild(item->guid())) {
            rebuildRows();
        }
    });
    connect(&manager, &ProjectManager::itemRenamed, this,
            [this](ProjectItem* item, const QString&) {
        if (boundItem_ && item && hasRowForChild(item->guid())) {
            rebuildRows();
        }
    });
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this](ProjectItem* item, const QString& property,
                   const QObject*) {
        if (selfWriting_ || !boundItem_ || item != boundItem_) return;
        if (property == QStringLiteral("behavior")) {
            refreshValues();
        } else if (property == QStringLiteral("childOrder")) {
            rebuildRows();
        } else if (property == QStringLiteral("selections")) {
            rebuildRows();
        } else if (property == QStringLiteral("mode") || property == QStringLiteral("playType")) {
            refreshColumns();
            refreshValues();
        }
    });
}

void SelectionListWidget::setBoundItem(ProjectItem* item)
{
    if (selfWriting_)
        return;
    const QSignalBlocker blocker(this);
    if (boundItem_ != item) box_->clearSelection();
    boundItem_ = item;
    refreshColumns();
    rebuildRows();
}

void SelectionListWidget::refreshColumns()
{
    const auto* selection = boundItem_ ? boundItem_->comp<VSelection>() : nullptr;
    if (!selection) return;
    const auto visibility = ContainerBehaviorSemantics::visibilityFor(*selection);
    if (weightVisible_ == visibility.childWeights && repeatVisible_ == visibility.repeat) return;
    weightVisible_ = visibility.childWeights;
    repeatVisible_ = visibility.repeat;
    box_->setColumnVisible(kWeightColumn, weightVisible_);
    box_->setColumnVisible(kRepeatColumn, repeatVisible_);
    box_->setColumnWeights(QStringLiteral("SelectionChildren.%1%2").arg(
        weightVisible_ ? QStringLiteral("Random") : QStringLiteral("Sequence"),
        repeatVisible_ ? QStringLiteral(".Queue") : QString()),
        {0, repeatVisible_ ? 300 : weightVisible_ ? 200 : 400, repeatVisible_ ? 150 : 200, 200,
         !repeatVisible_ ? 600 : weightVisible_ ? 350 : 500});
}

bool SelectionListWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (!watched->isWidgetType())
        return QWidget::eventFilter(watched, event);

    auto* widget = static_cast<QWidget*>(watched);
    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() != Qt::LeftButton)
            return QWidget::eventFilter(watched, event);
        const bool belongsToRows = rows_
            && (widget == rows_ || rows_->isAncestorOf(widget));
        QWidget* row = belongsToRows ? widget : nullptr;
        while (row && row->parentWidget() != rows_)
            row = row->parentWidget();
        if (row && row->property("rowIndex").isValid()) {
            selectRow(row->property("rowIndex").toInt());
            emit auditionTargetRequested(QUuid(row->property("childGuid").toString()));
        }
    }
    return QWidget::eventFilter(watched, event);
}

QWidget* SelectionListWidget::buildHeader()
{
    box_->setAccessibleName(tr("Selections"));
    box_->setColumns(QStringLiteral("SelectionChildren.Random.Queue"), {
        {QStringLiteral("Number"), QStringLiteral("#"), 0},
        {QStringLiteral("Child"), tr("Child"), 300, 0, QStringLiteral("selectionChildHeader")},
        {QStringLiteral("Weight"), tr("Weight"), 150, 0, QStringLiteral("selectionChildWeightHeader")},
        {QStringLiteral("Repeat"), tr("Repeat"), 200, 0, QStringLiteral("selectionChildRepeatHeader")},
        {QStringLiteral("Waveform"), tr("Waveform"), 350}
    });
    box_->headerCell(kRepeatColumn)->setToolTip(tr(
        "How many times the Queue plays this row before it moves on, each time as a new instance.\n"
        "A Random Queue draws the row once, however often it repeats: Min Repeat Gap and the shuffled order do not count repeats."));
    return box_->header();
}

QWidget* SelectionListWidget::buildFooter()
{
    auto* footer = box_->footer();
    addButton_ = footer->addButton();
    addButton_->setObjectName(QStringLiteral("listAdd_selectionChildren"));
    addButton_->setToolTip(tr("Add Child"));
    removeButton_ = footer->removeButton();
    removeButton_->setObjectName(QStringLiteral("listRemoveSelected_selectionChildren"));

    connect(addButton_, &QToolButton::clicked, this,
            [this] { showAddSelector(); });
    connect(removeButton_, &QToolButton::clicked, this,
            [this] { removeSelected(); });
    return footer;
}

QWidget* SelectionListWidget::buildRow(int index, const SelectionEntry& occurrence,
                                     ProjectItem* child)
{
    const auto generation = generation_;
    auto* row = new QWidget(rows_);
    row->setObjectName(QStringLiteral("selectionChildRow"));
    row->setAttribute(Qt::WA_StyledBackground, true);
    row->setProperty("rowIndex", index);
    row->setProperty("childGuid",
                     child->guid().toString(QUuid::WithoutBraces));
    row->setProperty("listRow", true);
    row->setProperty("selected", false);
    DebugTint::tint(row, DebugTint::Role::Row);

    row->setProperty("stableOccurrenceOrdinal",
        QVariant::fromValue(static_cast<qulonglong>(
            occurrence.stableOccurrenceOrdinal)));

    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* number = box_->createRowNumber(row, index);
    number->setObjectName(QStringLiteral("selectionChildDragHandle"));
    layout->addWidget(number);

    auto* childCell = box_->createCell(row);
    childCell->setObjectName(QStringLiteral("selectionChildCell"));
    childCell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* reference = new ObjectRefWidget(childCell);
    reference->setObjectName(QStringLiteral("selectionChildObject"));
    reference->setCompact(true);
    reference->setCompactPickable(true);
    reference->setFilterTypes(ItemTypeCatalog::userFacingChildTypesOf(
        ProjectItem::Type::Container));
    reference->setSelectorTitle(tr("Select Child"));
    reference->setDirectChildParentGuid(boundItem_->guid());
    reference->setEditGuard([this, generation] { return boundItem_ && generation == generation_; });
    reference->setIsSelectable(
        [this](const RefId& ref) {
            return ref.domain == RefDomain::ProjectObject && canSelectChild(ref.guid);
        });
    reference->setCurrentGuid(child->guid());
    connect(reference, &ObjectRefWidget::refChanged, this,
            [this, ordinal = occurrence.stableOccurrenceOrdinal,
             reference, oldGuid = child->guid(), generation](const RefId& ref) {
        if (generation != generation_) return;
        if (ref.domain != RefDomain::ProjectObject || !replaceOccurrence(ordinal, ref.guid))
            reference->setCurrentGuid(oldGuid);
    });
    childCell->addWidget(reference);
    layout->addWidget(childCell);

    auto* weightCell = box_->createCell(row);
    weightCell->setObjectName(QStringLiteral("selectionChildWeightCell"));
    weightCell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* weight = new QSpinBox(weightCell);
    weight->setObjectName(QStringLiteral("selectionBehaviorWeight"));
    weight->setKeyboardTracking(false);
    weight->setButtonSymbols(QAbstractSpinBox::NoButtons);
    weight->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    QtControlSkin::setSemanticProperty(weight, "fieldRole",
                                       QStringLiteral("inspectorValue"));
    const auto* selection = boundItem_->comp<VSelection>();
    if (selection) {
        weight->setRange(
            ContainerBehaviorSemantics::minimumChildWeight(*selection),
            ContainerBehaviorSemantics::kMaxChildWeight);
        weight->setValue(
            ContainerBehaviorSemantics::effectiveChildWeight(
                *selection, occurrence.stableOccurrenceOrdinal,
                currentWorldPlatformScope(PlatformContextService::instance().context())));
    }
    connect(weight, qOverload<int>(&QSpinBox::valueChanged), this,
            [this, generation, stableOccurrenceOrdinal =
                       occurrence.stableOccurrenceOrdinal](int value) {
        if (generation != generation_) return;
        editOccurrence(stableOccurrenceOrdinal, [value](SelectionEntry& entry) { entry.weight = value; });
    });
    weight->setEnabled(canEditTable());
    reference->setEnabled(canEditTable());
    weightCell->addWidget(weight);
    weightCell->setVisible(weightVisible_);
    layout->addWidget(weightCell);

    auto* repeatCell = box_->createCell(row);
    repeatCell->setObjectName(QStringLiteral("selectionChildRepeatCell"));
    repeatCell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* repeat = new ValueSegmentedControl(repeatCell);
    repeat->setObjectName(QStringLiteral("selectionBehaviorRepeat"));
    repeat->setSegments({
        {.value = 1, .numeric = true, .numericMin = 1, .numericMax = std::numeric_limits<int>::max()},
        {.text = kPositiveInfinityText, .value = 0}});
    repeat->setContext(QStringLiteral("%1/repeat/%2").arg(
        boundItem_->guid().toString(QUuid::WithoutBraces)).arg(occurrence.stableOccurrenceOrdinal));
    const auto commitRepeat = [this, generation, ordinal = occurrence.stableOccurrenceOrdinal](const QVariant& value) {
        if (generation != generation_) return;
        editOccurrence(ordinal, [&value](SelectionEntry& entry) { entry.repeat = value.toUInt(); });
    };
    connect(repeat, &ValueSegmentedControl::segmentPicked, this, commitRepeat);
    connect(repeat, &ValueSegmentedControl::numericEditEnded, this, [this, repeat, commitRepeat](bool committed) {
        if (committed) commitRepeat(repeat->value());
    });
    repeat->setEnabled(canEditTable());
    repeatCell->addWidget(repeat);
    repeatCell->setVisible(repeatVisible_);
    layout->addWidget(repeatCell);

    auto* activeSourceCell = box_->createCell(row);
    activeSourceCell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* activeSource = new ActiveSourcePreview(child->guid(), activeSourceCell);
    connect(activeSource, &ActiveSourcePreview::sourceEditorRequested,
            this, &SelectionListWidget::sourceEditorRequested);
    activeSourceCell->addWidget(activeSource);
    layout->addWidget(activeSourceCell);

    rowWidgets_.push_back(row);
    box_->registerRow(row, {number, childCell, weightCell, repeatCell, activeSourceCell});
    return row;
}

void SelectionListWidget::selectRow(int index)
{
    selected_ = index;
    for (int rowIndex = 0;
         rowIndex < static_cast<int>(rowWidgets_.size()); ++rowIndex) {
        QWidget* row = rowWidgets_[static_cast<size_t>(rowIndex)];
        row->setProperty("selected", rowIndex == index);
        row->style()->unpolish(row);
        row->style()->polish(row);
    }
    removeButton_->setEnabled(
        canEditTable() && index >= 0
        && index < static_cast<int>(rowWidgets_.size()));
}

bool SelectionListWidget::canSelectChild(const QUuid& childGuid) const
{
    if (!boundItem_) return false;
    ProjectItem* candidate =
        ProjectManager::instance().findItemByGuid(childGuid);
    if (!candidate || candidate->parent() != boundItem_
        || !ItemTypeCatalog::isUserFacingType(candidate->type)
        || !ItemTypeCatalog::canBeChildOf(
            candidate->type, ProjectItem::Type::Container))
        return false;
    return true;
}

void SelectionListWidget::showAddSelector()
{
    if (!boundItem_) return;
    QPointer<SelectionListWidget> self(this);
    const QUuid containerGuid = boundItem_->guid();
    const auto generation = generation_;
    SelectorRequest request;
    request.title = tr("Add Child");
    request.directChildParentGuid = boundItem_->guid();
    request.filterTypes = ItemTypeCatalog::userFacingChildTypesOf(
        ProjectItem::Type::Container);
    if (!request.filterTypes.empty())
        request.filterType = request.filterTypes.front();
    request.isSelectable = [self](const RefId& ref) {
        return self && ref.domain == RefDomain::ProjectObject && self->canSelectChild(ref.guid);
    };
    request.onSelected = [self, containerGuid, generation](const RefId& ref) {
        if (!self || !self->boundItem_
            || self->generation_ != generation
            || self->boundItem_->guid() != containerGuid
            || ref.domain != RefDomain::ProjectObject)
            return;
        self->addChildren({ref.guid});
    };
    SelectorWindow::open(request, addButton_);
}

bool SelectionListWidget::canAddChildren(const QList<QUuid>& childGuids) const
{
    return !childGuids.isEmpty()
        && std::all_of(childGuids.cbegin(), childGuids.cend(),
                       [this](const QUuid& guid) { return canSelectChild(guid); });
}

bool SelectionListWidget::addChildren(const QList<QUuid>& childGuids)
{
    if (!canAddChildren(childGuids)) return false;
    SelectionTable table = modeTable();
    for (const QUuid& childGuid : childGuids) {
        if (!PlayablePropertyAuthoringV1::addContainerChildOccurrence(*boundItem_, table, childGuid))
            return false;
    }
    if (!commitOccurrences(table.occurrenceRows())) return false;
    rebuildRows();
    return true;
}

bool SelectionListWidget::replaceOccurrence(uint32_t stableOccurrenceOrdinal, const QUuid& childGuid)
{
    if (!boundItem_ || !canSelectChild(childGuid)) return false;
    ProjectItem* child =
        ProjectManager::instance().findItemByGuid(childGuid);
    if (!child) return false;
    SelectionTable table = modeTable();
    if (!PlayablePropertyAuthoringV1::replaceContainerChildOccurrence(
            *boundItem_, table, stableOccurrenceOrdinal, child->guid()))
        return false;
    const bool updateAudition = selected_ >= 0
        && selected_ < static_cast<int>(rowWidgets_.size())
        && rowWidgets_[selected_]->property("stableOccurrenceOrdinal").toUInt() == stableOccurrenceOrdinal;
    if (!commitOccurrences(table.occurrenceRows())) return false;
    rebuildRows();
    if (updateAudition) emit auditionTargetRequested(child->guid());
    return true;
}

void SelectionListWidget::removeSelected()
{
    if (!boundItem_ || selected_ < 0
        || selected_ >= static_cast<int>(modeTable().occurrenceRows().size()))
        return;
    box_->removeSelectedRow([this] {
        auto rows = modeTable().occurrenceRows();
        rows.erase(rows.begin() + selected_);
        if (!commitOccurrences(rows)) return false;
        rebuildRows();
        return true;
    });
}

SelectionTable SelectionListWidget::modeTable() const
{
    const auto* selection = boundItem_->comp<VSelection>();
    return selection->selections.table(selection->mode, displayedPlatform());
}

bool SelectionListWidget::canEditTable() const
{
    return boundItem_ && boundItem_->comp<VSelection>();
}

PlatformScope SelectionListWidget::displayedPlatform() const
{
    return currentWorldPlatformScope(PlatformContextService::instance().context());
}

bool SelectionListWidget::commitOccurrences(const std::vector<SelectionEntry>& edited)
{
    if (!boundItem_) return false;
    const auto* selection = boundItem_->comp<VSelection>();
    auto candidate = selection->selections;
    if (!canEditTable() || !candidate.setOccurrenceRows(selection->mode, edited,
            candidate.editTarget(selection->mode, displayedPlatform())))
        return false;
    selfWriting_ = true;
    const ActionResult result = ActionManager::instance().execute(
        QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), boundItem_->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("selections")},
         {QStringLiteral("value"), candidate.toJson()}},
        ActionSource::GUI, this);
    selfWriting_ = false;
    return result.success;
}

void SelectionListWidget::moveRow(int from, int to)
{
    auto order = modeTable().occurrenceRows();
    auto moved = order[static_cast<size_t>(from)];
    order.erase(order.begin() + from);
    order.insert(order.begin() + to, std::move(moved));
    commitOccurrences(order);
    rebuildRows();
    selectRow(to);
}

void SelectionListWidget::editOccurrence(uint32_t stableOccurrenceOrdinal,
                                         const std::function<void(SelectionEntry&)>& edit)
{
    if (!boundItem_) return;
    auto rows = modeTable().occurrenceRows();
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const SelectionEntry& entry) {
        return entry.stableOccurrenceOrdinal == stableOccurrenceOrdinal;
    });
    if (row == rows.end()) return;
    const SelectionEntry before = *row;
    edit(*row);
    if (*row == before) return;
    commitOccurrences(rows);
    refreshValues();
}

void SelectionListWidget::refreshValues()
{
    const auto* selection = boundItem_ ? boundItem_->comp<VSelection>() : nullptr;
    if (!selection) return;
    const auto table = modeTable();
    const bool sequence = selection->mode == SelectionMode::Sequence;
    std::optional<int> endlessRow;
    for (QWidget* row : rowWidgets_) {
        const uint32_t ordinal = row->property("stableOccurrenceOrdinal").toUInt();
        const auto* occurrence = table.find(ordinal);
        if (!occurrence) continue;
        auto* weight = row->findChild<QSpinBox*>(QStringLiteral("selectionBehaviorWeight"));
        const QSignalBlocker blocker(weight);
        weight->setRange(
            ContainerBehaviorSemantics::minimumChildWeight(*selection),
            ContainerBehaviorSemantics::kMaxChildWeight);
        weight->setValue(
            ContainerBehaviorSemantics::effectiveChildWeight(*selection, ordinal, displayedPlatform()));
        auto* repeat = row->findChild<ValueSegmentedControl*>(QStringLiteral("selectionBehaviorRepeat"));
        repeat->setValue(occurrence->repeat);
        const bool endless = repeatVisible_ && occurrence->repeat == 0;
        repeat->setToolTip(!endless ? QString()
            : sequence ? tr("Repeats endlessly: the Queue stays on this row and never reaches the rows after it.")
                       : tr("Repeats endlessly: once the Queue draws this row, it stays on it."));

        const QString unreached = endlessRow
            ? tr("Never reached: row %1 repeats endlessly.").arg(*endlessRow) : QString();
        auto* number = row->findChild<QLabel*>(QStringLiteral("selectionChildDragHandle"));
        QtControlSkin::setSemanticProperty(number, "textRole",
            unreached.isEmpty() ? QString() : QStringLiteral("warning"));
        number->setToolTip(unreached.isEmpty() ? tr("Move Row") : unreached);
        row->findChild<ObjectRefWidget*>(QStringLiteral("selectionChildObject"))->setSupplementalToolTip(unreached);
        if (endless && sequence && !endlessRow) endlessRow = row->property("rowIndex").toInt() + 1;
    }
}

bool SelectionListWidget::hasRowForChild(const QUuid& childGuid) const
{
    const QString value = childGuid.toString(QUuid::WithoutBraces);
    return std::any_of(rowWidgets_.cbegin(), rowWidgets_.cend(),
                       [&value](const QWidget* row) {
        return row && row->property("childGuid").toString() == value;
    });
}

ProjectItem* SelectionListWidget::occurrenceTarget(const QUuid& childGuid) const
{
    if (childGuid.isNull()) return nullptr;
    if (ProjectItem* item =
            ProjectManager::instance().findItemByGuid(childGuid))
        return item;
    if (!boundItem_) return nullptr;
    const auto it = std::find_if(
        boundItem_->children().cbegin(), boundItem_->children().cend(),
        [&](const auto& child) {
            return child && child->guid() == childGuid;
        });
    return it == boundItem_->children().cend() ? nullptr : it->get();
}

void SelectionListWidget::rebuildRows()
{
    ++generation_;
    SelectorWindow::dismiss(addButton_);
    QVariant selectedOrdinal;
    for (const auto* row : rowWidgets_)
        if (selected_ >= 0 && row->property("rowIndex").toInt() == selected_)
            selectedOrdinal = row->property("stableOccurrenceOrdinal");
    auto* layout = static_cast<QVBoxLayout*>(rows_->layout());
    while (QLayoutItem* item = layout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            for (auto* reference : widget->findChildren<ObjectRefWidget*>())
                reference->cancelPendingSelection();
            widget->hide();
            widget->setParent(nullptr);
            widget->deleteLater();
        }
        delete item;
    }
    rowWidgets_.clear();
    selected_ = -1;
    removeButton_->setEnabled(false);
    addButton_->setEnabled(canEditTable());
    if (!boundItem_) return;

    int index = 0;
    for (const auto& occurrence : modeTable().occurrenceRows()) {
        ProjectItem* child = occurrenceTarget(occurrence.childGuid);
        if (!child) continue;
        QWidget* row = buildRow(index, occurrence, child);
        layout->addWidget(row);
        if (selectedOrdinal.isValid() && selectedOrdinal.toUInt() == occurrence.stableOccurrenceOrdinal)
            selectRow(index);
        ++index;
    }
    if (const auto* repeat = rows_->findChild<ValueSegmentedControl*>(QStringLiteral("selectionBehaviorRepeat")))
        box_->setColumnMinimumWidth(kRepeatColumn, repeat->minimumSizeHint().width()
            + repeat->parentWidget()->minimumSizeHint().width());
    box_->refreshLayout();
    refreshValues();
}

}
