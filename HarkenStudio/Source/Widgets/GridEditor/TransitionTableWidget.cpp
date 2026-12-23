#include "TransitionTableWidget.h"
#include "TransitionRuleRow.h"

#include "Core/FontManager.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/ListFooter.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/TransitionFade/TransitionRuleEditing.h"
#include "Widgets/TransitionFade/TransitionText.h"

#include <QKeyEvent>
#include <QLabel>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

namespace harken::studio {

TransitionTableWidget::TransitionTableWidget(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionTable"));
    setFocusPolicy(Qt::StrongFocus);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    TableOptions options{TableKind::Config, TableBodySizing::Expanding};
    options.columnSizing = TableColumnSizing::Scrollable;
    table_ = new TableWidget(options, this);
    table_->setAccessibleName(tr("Transitions"));
    const struct { TransitionColumn column; TableColumn header; QString toolTip; } columns[] = {
        {TransitionColumn::Number, {QStringLiteral("Number"), QStringLiteral("#"), 0},
         tr("Match order\nA rule that names its Source and Target applies before one that uses *.\n"
            "The Source counts first, and the default rule comes last.")},
        {TransitionColumn::Source, {QStringLiteral("Source"), tr("Source"), 200},
         tr("The side that leaves: a child, None, or * for any.")},
        {TransitionColumn::Target, {QStringLiteral("Target"), tr("Target"), 200},
         tr("The side that enters: a child, None, or * for any.")},
        {TransitionColumn::ExitAt, {QStringLiteral("ExitAt"), tr("Exit At"), 120},
         TransitionText::description(TransitionFieldId::ExitAt)},
        {TransitionColumn::EnterAt, {QStringLiteral("EnterAt"), tr("Enter At"), 120},
         TransitionText::description(TransitionFieldId::EnterAt)},
        {TransitionColumn::PostExit, {QStringLiteral("PostExit"), tr("Post-Exit"), 0},
         TransitionText::description(TransitionFieldId::PostExit)},
        {TransitionColumn::PreEntry, {QStringLiteral("PreEntry"), tr("Pre-Entry"), 0},
         TransitionText::description(TransitionFieldId::PreEntry)},
        {TransitionColumn::Fade, {QStringLiteral("Fade"), tr("Fade"), 160},
         tr("The fade-out of the source and the fade-in of the target around the sync point.")},
        {TransitionColumn::WhenLate, {QStringLiteral("WhenLate"), tr("When Late"), 120},
         TransitionText::description(TransitionFieldId::WhenLate)}};
    QList<TableColumn> headers;
    for (const auto& column : columns) headers.append(column.header);
    table_->setColumns(QStringLiteral("TransitionRules"), headers);
    for (const auto& column : columns)
        table_->headerCell(static_cast<int>(column.column))->setToolTip(column.toolTip);
    table_->setSelectionClearHandler([this] { selectRow(-1); });
    table_->setRowSelectionHandler([this](QWidget* row) { selectRow(row->property("rowIndex").toInt()); });
    root->addWidget(table_, 1);

    auto* footer = table_->footer();
    addButton_ = footer->addButton();
    addButton_->setObjectName(QStringLiteral("transitionAddRule"));
    removeButton_ = footer->removeButton();
    removeButton_->setObjectName(QStringLiteral("transitionRemoveRule"));
    connect(addButton_, &QToolButton::clicked, this, &TransitionTableWidget::addRule);
    connect(removeButton_, &QToolButton::clicked, this, &TransitionTableWidget::removeSelected);

    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(0);
    connect(&refreshTimer_, &QTimer::timeout, this, &TransitionTableWidget::refresh);
    auto& manager = ProjectManager::instance();
    const auto scheduleRefresh = [this] { refreshTimer_.start(); };
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this](ProjectItem* item, const QString& property, const QObject*) {
        if (item && item->guid() == containerGuid_ && TransitionRuleEditing::affectsRules(property))
            refreshTimer_.start();
    });
    connect(&manager, &ProjectManager::itemCreated, this, scheduleRefresh);
    connect(&manager, &ProjectManager::itemMoved, this, scheduleRefresh);
    connect(&manager, &ProjectManager::itemDeleted, this, scheduleRefresh);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            &TransitionTableWidget::refreshColumnWidths, Qt::QueuedConnection);
    connect(&FontManager::instance(), &FontManager::fontChanged, this,
            &TransitionTableWidget::refreshColumnWidths, Qt::QueuedConnection);
    refreshFooter();
}

void TransitionTableWidget::setBoundItem(const ProjectItem* item)
{
    const QUuid guid = item ? item->guid() : QUuid();
    if (containerGuid_ != guid) selected_.reset();
    containerGuid_ = guid;
    refresh();
}

ProjectItem* TransitionTableWidget::container() const
{
    return containerGuid_.isNull() ? nullptr : ProjectManager::instance().findItemByGuid(containerGuid_);
}

const TransitionTableDef* TransitionTableWidget::rules() const
{
    return TransitionRuleEditing::table(container());
}

void TransitionTableWidget::refresh()
{
    refreshTimer_.stop();
    const ProjectItem* owner = container();
    const TransitionTableDef* table = rules();
    const std::vector<int> order = table ? TransitionSemantics::rulesForDisplay(*table) : std::vector<int>{};
    const bool resized = rows_.size() != order.size();
    while (rows_.size() > order.size()) {
        TransitionRuleRow* row = rows_.back();
        rows_.pop_back();
        row->dismissPopups();
        table_->rowsLayout()->removeWidget(row);
        row->hide();
        row->deleteLater();
    }
    while (rows_.size() < order.size()) rows_.push_back(createRow(static_cast<int>(rows_.size())));
    for (size_t index = 0; index < order.size(); ++index)
        rows_[index]->setRule(*owner, table->rules[static_cast<size_t>(order[index])]);
    if (resized) refreshColumnWidths();
    selectRow(selected_ ? rowOf(*selected_) : -1);
}

TransitionRuleRow* TransitionTableWidget::createRow(int index)
{
    auto* row = new TransitionRuleRow(table_, index);
    table_->rowsLayout()->addWidget(row);
    connect(row, &TransitionRuleRow::activated, this, [this, index] { selectRow(index); });
    connect(row, &TransitionRuleRow::edited, this,
            [this, row](const QString& undoText, const TransitionRuleRow::Edit& edit) {
        TransitionRuleEditing::update(container(), row->endpoints(), edit, undoText, this);
        refresh();
    });
    connect(row, &TransitionRuleRow::retargeted, this, [this, row](const TransitionEndpoints& endpoints) {
        if (TransitionRuleEditing::update(container(), row->endpoints(), [&](TransitionRuleDef& rule) {
                rule.source = endpoints.source;
                rule.target = endpoints.target;
            }, tr("Set Transition Endpoints"), this))
            selected_ = endpoints;
        refresh();
        revealSelection();
    });
    connect(row, &TransitionRuleRow::fadeEditorRequested, this, [this, row] {
        emit externalEditorRequested(ExternalEditorSelection::transition(containerGuid_, row->endpoints()));
    });
    return row;
}

void TransitionTableWidget::refreshColumnWidths()
{
    if (rows_.empty()) return;
    for (int column = 0; column < table_->columnCount(); ++column)
        table_->setColumnMinimumWidth(column,
            rows_.front()->minimumColumnWidth(static_cast<TransitionColumn>(column)));
    table_->refreshLayout();
}

int TransitionTableWidget::rowOf(const TransitionEndpoints& endpoints) const
{
    for (size_t index = 0; index < rows_.size(); ++index)
        if (rows_[index]->endpoints() == endpoints) return static_cast<int>(index);
    return -1;
}

void TransitionTableWidget::selectRow(int index)
{
    selected_ = index >= 0 && index < static_cast<int>(rows_.size())
        ? std::optional(rows_[static_cast<size_t>(index)]->endpoints()) : std::nullopt;
    for (size_t row = 0; row < rows_.size(); ++row)
        QtControlSkin::setSemanticProperty(rows_[row], "selected", static_cast<int>(row) == index);
    refreshFooter();
}

void TransitionTableWidget::revealSelection()
{
    QTimer::singleShot(0, this, [this] {
        const int index = selected_ ? rowOf(*selected_) : -1;
        if (index < 0) return;
        table_->refreshLayout();
        table_->scrollArea()->ensureWidgetVisible(rows_[static_cast<size_t>(index)], 0, 0);
    });
}

void TransitionTableWidget::refreshFooter()
{
    const ProjectItem* owner = container();
    const TransitionTableDef* table = rules();
    const TransitionRuleDef* selected = selected_ ? TransitionRuleEditing::find(owner, *selected_) : nullptr;
    const bool canAdd = table && TransitionSemantics::unusedEndpoints(*owner, *table);
    addButton_->setEnabled(canAdd);
    addButton_->setToolTip(canAdd || !table ? tr("Add Rule")
        : tr("Every Source and Target already has a rule."));
    const bool canRemove = selected && !selected->isDefault();
    removeButton_->setEnabled(canRemove);
    removeButton_->setToolTip(selected && !canRemove ? tr("The default rule is always present.") : tr("Remove Rule"));
}

void TransitionTableWidget::addRule()
{
    ProjectItem* owner = container();
    const TransitionTableDef* table = rules();
    const auto endpoints = table ? TransitionSemantics::unusedEndpoints(*owner, *table) : std::nullopt;
    if (!endpoints) return;
    TransitionRuleDef rule = canonicalTransitionRule();
    rule.source = endpoints->source;
    rule.target = endpoints->target;
    TransitionTableDef candidate = *table;
    if (!candidate.addRule(rule)) return;
    if (TransitionRuleEditing::commit(owner, candidate, tr("Add Transition Rule"), this)) selected_ = endpoints;
    refresh();
    revealSelection();
}

void TransitionTableWidget::removeSelected()
{
    const TransitionTableDef* table = rules();
    if (!table || !selected_) return;
    TransitionTableDef candidate = *table;
    if (!candidate.removeRule(table->indexOf(*selected_))) return;
    table_->removeSelectedRow([this, &candidate] {
        const bool removed = TransitionRuleEditing::commit(container(), candidate,
                                                           tr("Remove Transition Rule"), this);
        refresh();
        return removed;
    });
}

void TransitionTableWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->modifiers() == Qt::NoModifier && selected_
        && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Escape)) {
        if (event->key() == Qt::Key_Delete) removeSelected();
        else table_->clearSelection();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

}
