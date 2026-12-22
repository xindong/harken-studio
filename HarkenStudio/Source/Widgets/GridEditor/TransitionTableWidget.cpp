#include "TransitionTableWidget.h"

#include "Core/ActionStepUtils.h"
#include "Core/Components/VSelection.h"
#include "Core/ContextInfo.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Widgets/Common/LayoutDebugTint.h"
#include "Widgets/Common/ListFooter.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/TransitionFade/TransitionFadePreviewField.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QStandardItemModel>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace harken::studio {

namespace {

QString exitAtText(TransitionExitAt exitAt)
{
    switch (exitAt) {
        case TransitionExitAt::Immediate:   return TransitionTableWidget::tr("Immediate");
        case TransitionExitAt::NextBeat:    return TransitionTableWidget::tr("Next Beat");
        case TransitionExitAt::NextMeasure: return TransitionTableWidget::tr("Next Measure");
        case TransitionExitAt::ExitPoint:   return TransitionTableWidget::tr("Exit Point");
    }
    return QString();
}

QString enterAtText(TransitionEnterAt enterAt)
{
    return enterAt == TransitionEnterAt::EntryPoint ? TransitionTableWidget::tr("Entry Point")
                                                    : TransitionTableWidget::tr("Same Position");
}

QToolButton* createChevron(QWidget* parent, const QString& name, const QString& toolTip)
{
    auto* chevron = new QToolButton(parent);
    chevron->setObjectName(name);
    chevron->setAutoRaise(true);
    chevron->setArrowType(Qt::DownArrow);
    chevron->setAccessibleName(toolTip);
    chevron->setToolTip(toolTip);
    QtControlSkin::setSemanticProperty(chevron, "flatIconButton", true);
    QtControlSkin::setSemanticProperty(chevron, "navigationRole", QStringLiteral("chevron"));
    return chevron;
}

}

TransitionTableWidget::TransitionTableWidget(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionTable"));
    setFocusPolicy(Qt::StrongFocus);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    table_ = new TableWidget(TableOptions{TableKind::Config, TableBodySizing::Expanding}, this);
    table_->setAccessibleName(tr("Transitions"));
    table_->setColumns(QStringLiteral("Transition"), {
        {QStringLiteral("Number"), QStringLiteral("#"), 0},
        {QStringLiteral("Source"), tr("Source"), 220},
        {QStringLiteral("Exit"), tr("Exit"), 200},
        {QStringLiteral("SourceTail"), tr("Tail"), 100},
        {QStringLiteral("Target"), tr("Target"), 220},
        {QStringLiteral("Entry"), tr("Entry"), 200},
        {QStringLiteral("TargetLeadIn"), tr("Lead-In"), 100},
        {QStringLiteral("Fade"), tr("Fade"), 160}
    });
    table_->headerCell(0)->setToolTip(tr("Match order. More specific rules win; the default rule is always last."));
    table_->headerCell(3)->setToolTip(tr("Source Tail"));
    table_->headerCell(6)->setToolTip(tr("Target Lead-In"));
    table_->setSelectionClearHandler([this] { selectRow(-1); });
    table_->setRowSelectionHandler([this](QWidget* row) {
        selectRow(row->property("rowIndex").toInt());
    });
    root->addWidget(table_, 1);

    auto* footer = table_->footer();
    addButton_ = footer->addButton();
    addButton_->setObjectName(QStringLiteral("transitionAddRule"));
    removeButton_ = footer->removeButton();
    removeButton_->setObjectName(QStringLiteral("transitionRemoveRule"));
    connect(addButton_, &QToolButton::clicked, this, [this] { addRule(); });
    connect(removeButton_, &QToolButton::clicked, this, [this] { removeSelected(); });

    auto& manager = ProjectManager::instance();
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this](ProjectItem* item, const QString& property, const QObject*) {
        if (selfWriting_ || !boundItem_)
            return;
        if ((item == boundItem_ && property == QStringLiteral("transitions"))
            || property == QStringLiteral("time")
            || property == QStringLiteral("markers")
            || property == QStringLiteral("clips"))
            rebuildRows();
    }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemRenamed, this, [this](ProjectItem* item, const QString&) {
        if (boundItem_ && item && item->parent == boundItem_)
            rebuildRows();
    }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemCreated, this, [this](ProjectItem* item) {
        if (boundItem_ && item && item->parent == boundItem_)
            refreshFooter();
    }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemMoved, this,
            [this](ProjectItem*, ProjectItem* oldParent, ProjectItem* newParent) {
        if (boundItem_ && (oldParent == boundItem_ || newParent == boundItem_))
            rebuildRows();
    }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemDeleted, this, [this](ProjectItem* item) {
        if (item == boundItem_)
            setBoundItem(nullptr);
        else if (boundItem_ && item && item->parent == boundItem_)
            rebuildRows();
    });
}

void TransitionTableWidget::setBoundItem(ProjectItem* item)
{
    if (boundItem_ != item)
        selected_.reset();
    boundItem_ = item;
    rebuildRows();
}

const TransitionTableDef* TransitionTableWidget::table() const
{
    return TransitionRuleEditing::table(boundItem_);
}

void TransitionTableWidget::rebuildRows()
{
    ++generation_;
    auto* layout = table_->rowsLayout();
    while (QLayoutItem* entry = layout->takeAt(0)) {
        if (QWidget* widget = entry->widget()) {
            for (auto* reference : widget->findChildren<ObjectRefWidget*>())
                reference->cancelPendingSelection();
            widget->hide();
            widget->setParent(nullptr);
            widget->deleteLater();
        }
        delete entry;
    }
    rows_.clear();
    rowEndpoints_.clear();

    if (const TransitionTableDef* rules = table()) {
        const std::vector<int> order = TransitionSemantics::rulesForDisplay(*rules);
        for (size_t display = 0; display < order.size(); ++display) {
            const TransitionRuleDef& rule = rules->rules[static_cast<size_t>(order[display])];
            layout->addWidget(buildRow(static_cast<int>(display), rule));
            rowEndpoints_.push_back(rule.endpoints());
        }
    }
    table_->refreshLayout();

    int selectedIndex = -1;
    for (size_t index = 0; selected_ && index < rowEndpoints_.size(); ++index)
        if (rowEndpoints_[index] == *selected_)
            selectedIndex = static_cast<int>(index);
    selectRow(selectedIndex);
}

QWidget* TransitionTableWidget::buildRow(int displayIndex, const TransitionRuleDef& rule)
{
    auto* row = new QWidget(table_->rowsWidget());
    row->setObjectName(QStringLiteral("transitionRow"));
    row->setAttribute(Qt::WA_StyledBackground, true);
    row->setProperty("listRow", true);
    row->setProperty("selected", false);
    row->setProperty("rowIndex", displayIndex);
    DebugTint::tint(row, DebugTint::Role::Row);

    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* number = table_->createRowNumber(row, displayIndex);
    number->setObjectName(QStringLiteral("transitionRuleNumber"));

    const EffectiveTransitionRule effective =
        TransitionSemantics::effectiveRule(*boundItem_->comp<VSelection>(), rule);

    const QList<QWidget*> cells{
        number,
        buildEndpointCell(row, rule, true),
        buildExitCell(row, rule, effective.exitAt),
        buildSwitchCell(row, rule, QStringLiteral("transitionSourceTail"), QStringLiteral("transition.sourceTail"),
                        tr("Source Tail"), tr("Keep playing the source content after its exit marker."),
                        effective.postExit, tr("Set Transition Post-Exit"), &TransitionRuleDef::postExit),
        buildEndpointCell(row, rule, false),
        buildEntryCell(row, rule, effective.enterAt),
        buildSwitchCell(row, rule, QStringLiteral("transitionTargetLeadIn"), QStringLiteral("transition.targetLeadIn"),
                        tr("Target Lead-In"),
                        tr("Play the target content before its entry marker ahead of the transition point."),
                        effective.preEntry, tr("Set Transition Pre-Entry"), &TransitionRuleDef::preEntry),
        buildFadeCell(row, rule)};
    for (QWidget* cell : cells)
        layout->addWidget(cell);
    table_->registerRow(row, cells);

    row->installEventFilter(this);
    for (QWidget* child : row->findChildren<QWidget*>())
        child->installEventFilter(this);
    rows_.push_back(row);
    return row;
}

QWidget* TransitionTableWidget::buildEndpointCell(QWidget* row, const TransitionRuleDef& rule, bool source)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* chevron = createChevron(cell, source ? QStringLiteral("transitionSourceChevron")
                                               : QStringLiteral("transitionTargetChevron"),
                                  source ? tr("Source options") : tr("Target options"));
    cell->addWidget(chevron, 0);
    if (rule.isDefault()) {
        chevron->setEnabled(false);
        auto* any = new QLabel(QStringLiteral("*"), cell);
        any->setAlignment(Qt::AlignCenter);
        any->setToolTip(tr("The default rule matches every transition that no other rule covers"));
        QtControlSkin::setSemanticProperty(any, "textRole", QStringLiteral("muted"));
        cell->addWidget(any);
        return cell;
    }

    const TransitionEndpoint& endpoint = source ? rule.source : rule.target;
    const TransitionEndpoint& other = source ? rule.target : rule.source;
    const Endpoints endpoints = rule.endpoints();
    const ProjectItem* child = endpoint.isChild()
        ? ProjectManager::instance().findItemByGuid(endpoint.child) : nullptr;
    auto* reference = new ObjectRefWidget(cell);
    reference->setObjectName(source ? QStringLiteral("transitionSourceRef")
                                    : QStringLiteral("transitionTargetRef"));
    reference->setCompact(true);
    reference->setCompactPickable(true);
    reference->setRequired(false);
    reference->setClearSupport(true);
    reference->setEmptyText(endpoint.isNone() ? tr("None") : QStringLiteral("*"));
    reference->setSupplementalToolTip(endpoint.isAny() ? tr("* (Any)") : QString());
    reference->setSelectorTitle(source ? tr("Select Source") : tr("Select Target"));
    reference->setFilterTypes(EditorUtils::userFacingActionStepTargetTypes(VActionStep::Type::Play));
    reference->setDirectChildParentGuid(boundItem_->guid);
    reference->setEditGuard([this, generation = generation_] { return boundItem_ && generation == generation_; });
    reference->setIsSelectable([this](uint32_t id) {
        const ProjectItem* item = ProjectManager::instance().findItemByObjectID(id);
        return boundItem_ && item && ItemTypeCatalog::isUserFacingType(item->type)
            && TransitionSemantics::isEndpointCandidate(*boundItem_, *item);
    });
    if (endpoint.isChild() && !child)
        reference->setUnresolvedReference(endpoint.toString());
    else
        reference->setCurrentObjectID(child ? child->objectID : 0);
    connect(reference, &ObjectRefWidget::objectChanged, this,
            [this, endpoints, source, generation = generation_](uint32_t id) {
        if (generation != generation_)
            return;
        const ProjectItem* item = id ? ProjectManager::instance().findItemByObjectID(id) : nullptr;
        setEndpoint(endpoints, source, item ? TransitionEndpoint::of(item->guid) : TransitionEndpoint::any());
    });
    cell->addWidget(reference);

    auto* menu = new QMenu(chevron);
    menu->setObjectName(QStringLiteral("transitionEndpointMenu"));
    menu->setToolTipsVisible(true);
    const auto addKind = [&](const QString& text, const TransitionEndpoint& kind, const QString& name) {
        auto* action = menu->addAction(text, this, [this, endpoints, source, kind, generation = generation_] {
            if (generation == generation_)
                setEndpoint(endpoints, source, kind);
        });
        const bool current = endpoint == kind;
        const bool taken = !current && TransitionRuleEditing::find(boundItem_,
            source ? Endpoints{kind, other} : Endpoints{other, kind});
        action->setObjectName(name);
        action->setCheckable(true);
        action->setChecked(current);
        action->setEnabled(!current && !taken && !(kind.isNone() && other.isNone()));
        if (taken)
            action->setToolTip(tr("A rule for this combination already exists"));
    };
    addKind(tr("* (Any)"), TransitionEndpoint::any(), QStringLiteral("transitionEndpointAny"));
    addKind(tr("None"), TransitionEndpoint::none(), QStringLiteral("transitionEndpointNone"));
    auto* select = menu->addAction(tr("Select Child..."), this, [reference, chevron] {
        reference->openSelector(chevron);
    });
    select->setObjectName(QStringLiteral("transitionEndpointSelectChild"));
    connect(chevron, &QToolButton::clicked, this, [chevron, menu] {
        if (menu->isVisible())
            menu->close();
        else
            menu->popup(chevron->mapToGlobal(QPoint(0, chevron->height())));
    });
    return cell;
}

QWidget* TransitionTableWidget::buildExitCell(QWidget* row, const TransitionRuleDef& rule,
                                              const TransitionField<TransitionExitAt>& exitAt)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* combo = new QComboBox(cell);
    combo->setObjectName(QStringLiteral("transitionExitAt"));
    ContextInfo::tag(combo, ContextTopic::forPanel(QStringLiteral("transition.exitAt")));
    for (TransitionExitAt value : {TransitionExitAt::Immediate, TransitionExitAt::NextBeat, TransitionExitAt::NextMeasure, TransitionExitAt::ExitPoint})
        combo->addItem(exitAtText(value), static_cast<int>(value));
    combo->setCurrentIndex(combo->findData(static_cast<int>(exitAt.value)));
    combo->setEnabled(exitAt.editable());
    connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, combo, endpoints = rule.endpoints(), generation = generation_] {
        if (generation != generation_)
            return;
        const auto value = static_cast<TransitionExitAt>(combo->currentData().toInt());
        updateRule(endpoints, [value](TransitionRuleDef& rule) { rule.exitAt = value; }, tr("Set Transition Exit At"));
        rebuildRows();
    });
    cell->addWidget(combo);
    return cell;
}

QWidget* TransitionTableWidget::buildEntryCell(QWidget* row, const TransitionRuleDef& rule,
                                              const TransitionField<TransitionEnterAt>& enterAt)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* combo = new QComboBox(cell);
    combo->setObjectName(QStringLiteral("transitionEnterAt"));
    ContextInfo::tag(combo, ContextTopic::forPanel(QStringLiteral("transition.enterAt")));
    for (TransitionEnterAt value : {TransitionEnterAt::EntryPoint, TransitionEnterAt::SamePosition})
        combo->addItem(enterAtText(value), static_cast<int>(value));
    combo->setCurrentIndex(combo->findData(static_cast<int>(enterAt.value)));
    combo->setEnabled(enterAt.editable());
    connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, combo, endpoints = rule.endpoints(), generation = generation_] {
        if (generation != generation_)
            return;
        const auto value = static_cast<TransitionEnterAt>(combo->currentData().toInt());
        updateRule(endpoints, [value](TransitionRuleDef& rule) { rule.enterAt = value; }, tr("Set Transition Enter At"));
        rebuildRows();
    });
    cell->addWidget(combo);
    return cell;
}

QWidget* TransitionTableWidget::buildSwitchCell(QWidget* row, const TransitionRuleDef& rule, const QString& name,
                                                const QString& topic, const QString& label,
                                                const QString& description, const TransitionField<bool>& value,
                                                const QString& undoText, bool TransitionRuleDef::* field)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* box = new QCheckBox(cell);
    box->setObjectName(name);
    box->setAccessibleName(label);
    box->setChecked(value.value);
    box->setEnabled(value.editable());
    box->setToolTip(description);
    ContextInfo::tag(box, ContextTopic::forPanel(topic));
    connect(box, &QCheckBox::toggled, this,
            [this, endpoints = rule.endpoints(), field, undoText, generation = generation_](bool on) {
        if (generation != generation_)
            return;
        updateRule(endpoints, [&](TransitionRuleDef& rule) { rule.*field = on; }, undoText);
        rebuildRows();
    });
    cell->addWidget(box, 0, Qt::AlignCenter);
    return cell;
}

QWidget* TransitionTableWidget::buildFadeCell(QWidget* row, const TransitionRuleDef& rule)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* fade = new TransitionFadePreviewField(cell);
    fade->setObjectName(QStringLiteral("transitionFade"));
    fade->setAccessibleName(tr("Fade"));
    const TransitionPreview preview = buildTransitionPreview(*boundItem_, rule);
    fade->setPreview(preview, preview.fadeOut.durationSeconds > 0.0f || preview.fadeIn.durationSeconds > 0.0f);
    ContextInfo::tag(fade, ContextTopic::forPanel(QStringLiteral("transition.fade")));
    connect(fade, &PreviewField::clicked, this, [this, endpoints = rule.endpoints()] {
        if (boundItem_)
            emit externalEditorRequested(
                ExternalEditorSelection::transition(boundItem_->guid, endpoints));
    });
    cell->addWidget(fade);
    return cell;
}

void TransitionTableWidget::selectRow(int displayIndex)
{
    selected_ = displayIndex >= 0 && displayIndex < static_cast<int>(rowEndpoints_.size())
        ? std::make_optional(rowEndpoints_[static_cast<size_t>(displayIndex)]) : std::nullopt;
    for (size_t index = 0; index < rows_.size(); ++index) {
        QWidget* row = rows_[index];
        row->setProperty("selected", static_cast<int>(index) == displayIndex);
        row->style()->unpolish(row);
        row->style()->polish(row);
    }
    refreshFooter();
}

void TransitionTableWidget::refreshFooter()
{
    const TransitionTableDef* rules = table();
    if (!boundItem_ || !rules) {
        addButton_->setEnabled(false);
        removeButton_->setEnabled(false);
        return;
    }
    const TransitionRuleDef* selectedRule = selected_ ? TransitionRuleEditing::find(boundItem_, *selected_)
                                                      : nullptr;
    const bool canAdd = TransitionSemantics::unusedEndpoints(*boundItem_, *rules).has_value();
    addButton_->setEnabled(canAdd);
    addButton_->setToolTip(canAdd ? tr("Add Rule") : tr("Every source and target combination already has a rule"));
    const bool canRemove = selectedRule && !selectedRule->isDefault();
    removeButton_->setEnabled(canRemove);
    removeButton_->setToolTip(canRemove ? tr("Remove Rule")
        : selectedRule ? tr("The default rule cannot be removed") : tr("Select a rule to remove it"));
}

void TransitionTableWidget::addRule()
{
    const TransitionTableDef* rules = table();
    if (!boundItem_ || !rules)
        return;
    const auto endpoints = TransitionSemantics::unusedEndpoints(*boundItem_, *rules);
    if (!endpoints)
        return;
    TransitionRuleDef rule = canonicalTransitionRule();
    rule.source = endpoints->source;
    rule.target = endpoints->target;
    TransitionTableDef candidate = *rules;
    if (!candidate.addRule(rule))
        return;
    if (commit(candidate, tr("Add Transition Rule")))
        selected_ = endpoints;
    rebuildRows();
}

void TransitionTableWidget::removeSelected()
{
    const TransitionTableDef* rules = table();
    if (!rules || !selected_)
        return;
    TransitionTableDef candidate = *rules;
    if (!candidate.removeRule(rules->indexOf(*selected_)))
        return;
    table_->removeSelectedRow([this, candidate] {
        const bool removed = commit(candidate, tr("Remove Transition Rule"));
        rebuildRows();
        return removed;
    });
}

bool TransitionTableWidget::updateRule(const Endpoints& endpoints,
                                       const std::function<void(TransitionRuleDef&)>& edit,
                                       const QString& undoText)
{
    selfWriting_ = true;
    const bool updated = TransitionRuleEditing::update(boundItem_, endpoints, edit, undoText, this);
    selfWriting_ = false;
    return updated;
}

bool TransitionTableWidget::commit(const TransitionTableDef& candidate, const QString& undoText)
{
    selfWriting_ = true;
    const bool committed = TransitionRuleEditing::commit(boundItem_, candidate, undoText, this);
    selfWriting_ = false;
    return committed;
}

void TransitionTableWidget::setEndpoint(const Endpoints& endpoints, bool source,
                                        const TransitionEndpoint& endpoint)
{
    const Endpoints replaced = source ? Endpoints{endpoint, endpoints.target} : Endpoints{endpoints.source, endpoint};
    if (updateRule(endpoints, [&](TransitionRuleDef& rule) {
            rule.source = replaced.source;
            rule.target = replaced.target;
        }, tr("Set Transition Endpoints")))
        selected_ = replaced;
    rebuildRows();
}

bool TransitionTableWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (auto* menu = qobject_cast<QMenu*>(watched);
        menu && menu->objectName() == QStringLiteral("transitionEndpointMenu")
        && event->type() == QEvent::MouseButtonPress) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        auto* chevron = menu->parentWidget();
        if (!menu->rect().contains(mouse->position().toPoint()))
            menu->setAttribute(Qt::WA_NoMouseReplay, chevron->rect().contains(
                chevron->mapFromGlobal(mouse->globalPosition().toPoint())));
        return QWidget::eventFilter(watched, event);
    }
    if (event->type() == QEvent::MouseButtonPress
        && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        for (QWidget* widget = qobject_cast<QWidget*>(watched); widget; widget = widget->parentWidget()) {
            const auto row = std::find(rows_.begin(), rows_.end(), widget);
            if (row != rows_.end()) {
                selectRow(static_cast<int>(std::distance(rows_.begin(), row)));
                break;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TransitionTableWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Delete && selected_) {
        removeSelected();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && selected_) {
        table_->clearSelection();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

}
