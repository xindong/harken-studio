#include "TransitionTableWidget.h"

#include "Core/ActionStepUtils.h"
#include "Core/ContextInfo.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Core/TransitionFieldGating.h"
#include "Core/VoiceLayer.h"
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

ProjectItem* findItem(const std::optional<QUuid>& guid)
{
    return guid ? ProjectManager::instance().findItemByGuid(*guid) : nullptr;
}

QString notApplicableText()
{
    return QStringLiteral("\u2014");
}

TimelineItemResolver itemResolver()
{
    return [](const QUuid& guid) { return ProjectManager::instance().findItemByGuid(guid); };
}

QString exitAtText(TransitionExitTiming timing)
{
    switch (timing) {
        case TransitionExitTiming::Immediate:   return TransitionTableWidget::tr("Immediate");
        case TransitionExitTiming::NextBeat:    return TransitionTableWidget::tr("Next Beat");
        case TransitionExitTiming::NextMeasure: return TransitionTableWidget::tr("Next Measure");
        case TransitionExitTiming::NaturalEnd:
        case TransitionExitTiming::ExitMarker:  return TransitionTableWidget::tr("Exit Point");
    }
    return QString();
}

QString exitAtDescription(TransitionExitTiming timing)
{
    switch (timing) {
        case TransitionExitTiming::Immediate:
            return TransitionTableWidget::tr("Change right away. If the target has a pre-entry to play, it starts now and the sync point follows when it is done.");
        case TransitionExitTiming::NextBeat:
            return TransitionTableWidget::tr("Change on the next beat of what is playing.\nNeeds a beat to wait for; otherwise Immediate.");
        case TransitionExitTiming::NextMeasure:
            return TransitionTableWidget::tr("Change on the next bar line of what is playing.\nNeeds a bar line to wait for; otherwise Immediate.");
        case TransitionExitTiming::NaturalEnd:
        case TransitionExitTiming::ExitMarker:
            return TransitionTableWidget::tr("Change when what is playing reaches its Exit Point.\nNeeds an Exit Point that has not passed yet; otherwise Immediate.");
    }
    return QString();
}

QString enterAtText(TransitionEntryMode mode)
{
    return mode == TransitionEntryMode::SamePosition ? TransitionTableWidget::tr("Same Position")
                                                     : TransitionTableWidget::tr("Entry Point");
}

QString enterAtDescription(TransitionEntryMode mode)
{
    return mode == TransitionEntryMode::SamePosition
        ? TransitionTableWidget::tr("The target joins as far into its body as the source has played.\nNeeds a target that is long enough; otherwise Entry Point.")
        : TransitionTableWidget::tr("The target's Entry Point lands on the sync point.");
}

QString lateStartText(TransitionLateStart late)
{
    return late == TransitionLateStart::OnTime ? TransitionTableWidget::tr("Stay on Time")
                                               : TransitionTableWidget::tr("Postpone");
}

QString lateStartDescription(TransitionLateStart late)
{
    return late == TransitionLateStart::OnTime
        ? TransitionTableWidget::tr("Keep the sync point. The fade-in is squeezed into the time left, and a pre-entry only plays its last part.")
        : TransitionTableWidget::tr("Move the sync point later, so the pre-entry and the fade-in play in full.");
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

    TableOptions options{TableKind::Config, TableBodySizing::Expanding};
    options.columnsMovable = true;
    table_ = new TableWidget(options, this);
    table_->setAccessibleName(tr("Transitions"));
    table_->setColumns(QStringLiteral("Transition.Music"), {
        {QStringLiteral("Number"), QStringLiteral("#"), 0},
        {QStringLiteral("Source"), tr("Source"), 200},
        {QStringLiteral("Target"), tr("Target"), 200},
        {QStringLiteral("ExitAt"), tr("Exit At"), 190},
        {QStringLiteral("EnterAt"), tr("Enter At"), 160},
        {QStringLiteral("PostExit"), tr("Post-Exit"), 90},
        {QStringLiteral("PreEntry"), tr("Pre-Entry"), 90},
        {QStringLiteral("Fade"), tr("Fade"), 160},
        {QStringLiteral("WhenLate"), tr("When Late"), 150}
    });
    const QStringList headerTips{
        tr("Match order. The more precisely a rule names its source and target, the earlier it applies; the source counts first."),
        tr("The child that leaves: one child, None, or * for any."),
        tr("The child that enters: one child, None, or * for any."),
        tr("Where the source leaves. This is the sync point."),
        tr("Where in its own time the target is at the sync point."),
        tr("Whether what the source has after its Exit Point may sound."),
        tr("Whether what the target has before its Entry Point may sound."),
        tr("Gain curves around the sync point, for the source and for the target."),
        tr("What to do when the change comes too late to play everything the target has before the sync point.")};
    for (int column = 0; column < headerTips.size(); ++column)
        table_->headerCell(column)->setToolTip(headerTips[column]);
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
    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, [this](const PlatformContext&) { rebuildRows(); });
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this](ProjectItem* item, const QString& property, const QObject*) {
        if (selfWriting_ || !boundItem_)
            return;
        if ((item == boundItem_ && property == QStringLiteral("transitions"))
            || property == QStringLiteral("segmentTime")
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
    if (boundItem_ != item) {
        selected_.reset();
    }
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
            rowEndpoints_.push_back({rule.source, rule.target});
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

    const EffectiveTransition effective = TransitionSemantics::effectiveTransition(*boundItem_, rule);
    const QList<QWidget*> cells{
        number,
        buildEndpointCell(row, rule, true),
        buildEndpointCell(row, rule, false),
        buildExitCell(row, rule, effective),
        buildEnterCell(row, rule, effective),
        buildSwitchCell(row, rule, QStringLiteral("transitionPostExit"), QStringLiteral("transition.sourceTail"),
                        tr("Post-Exit"), tr("Let what the source has after its Exit Point sound."),
                        effective.postExit, tr("Set Transition Post-Exit"), &TransitionRuleDef::sourceTail),
        buildSwitchCell(row, rule, QStringLiteral("transitionPreEntry"), QStringLiteral("transition.targetLeadIn"),
                        tr("Pre-Entry"), tr("Let what the target has before its Entry Point sound."),
                        effective.preEntry, tr("Set Transition Pre-Entry"), &TransitionRuleDef::targetLeadIn),
        buildFadeCell(row, rule, effective),
        buildLateCell(row, rule, effective)};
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
        any->setToolTip(TransitionSemantics::defaultRuleEndpointReason());
        QtControlSkin::setSemanticProperty(any, "textRole", QStringLiteral("muted"));
        cell->addWidget(any);
        return cell;
    }

    const std::optional<QUuid>& endpoint = source ? rule.source : rule.target;
    const bool none = TransitionSemantics::isNoneEndpoint(endpoint);
    const bool voice = VoiceLayer::owningSegment(*boundItem_) != nullptr;
    const Endpoints endpoints{rule.source, rule.target};
    auto* reference = new ObjectRefWidget(cell);
    reference->setObjectName(source ? QStringLiteral("transitionSourceRef")
                                    : QStringLiteral("transitionTargetRef"));
    reference->setCompact(true);
    reference->setCompactPickable(true);
    reference->setRequired(false);
    reference->setClearSupport(false);
    reference->setEmptyText(none ? tr("None") : QStringLiteral("*"));
    reference->setSupplementalToolTip(none
        ? voice ? tr("None\nVoices of a Segment never change from or to None, so this rule does not apply here.")
                : source ? tr("None: no child is playing yet, or the last one has ended") : tr("None: nothing plays next")
        : endpoint ? QString()
        : voice ? tr("* (Any): any child, or no voice at all") : tr("* (Any): any child, or None"));
    reference->setSelectorTitle(source ? tr("Select Source") : tr("Select Target"));
    reference->setFilterTypes(EditorUtils::userFacingActionStepTargetTypes(VActionStep::Type::Play));
    reference->setDirectChildParentGuid(boundItem_->guid);
    reference->setEditGuard([this, generation = generation_] { return boundItem_ && generation == generation_; });
    reference->setIsSelectable([this](uint32_t id) {
        const ProjectItem* item = ProjectManager::instance().findItemByObjectID(id);
        return boundItem_ && item && ItemTypeCatalog::isUserFacingType(item->type)
            && TransitionSemantics::isEndpointCandidate(*boundItem_, *item);
    });
    if (none)
        reference->setCurrentObjectID(0);
    else if (endpoint && !findItem(endpoint))
        reference->setUnresolvedReference(endpoint->toString(QUuid::WithoutBraces));
    else
        reference->setCurrentObjectID(endpoint ? findItem(endpoint)->objectID : 0);
    connect(reference, &ObjectRefWidget::objectChanged, this,
            [this, endpoints, source, generation = generation_](uint32_t id) {
        if (generation != generation_)
            return;
        const ProjectItem* item = id ? ProjectManager::instance().findItemByObjectID(id) : nullptr;
        setEndpoint(endpoints, source, item ? std::make_optional(item->guid) : std::nullopt);
    });
    cell->addWidget(reference);

    auto* menu = new QMenu(chevron);
    menu->setObjectName(QStringLiteral("transitionEndpointMenu"));
    menu->setToolTipsVisible(true);
    const std::optional<QUuid>& opposite = source ? rule.target : rule.source;
    const auto addChoice = [&](const QIcon& icon, const QString& text, const std::optional<QUuid>& value) {
        auto* action = menu->addAction(icon, text, this, [this, endpoints, source, value, generation = generation_] {
            if (generation == generation_)
                setEndpoint(endpoints, source, value);
        });
        const bool current = endpoint == value;
        action->setCheckable(true);
        action->setChecked(current);
        const Endpoints candidate = source ? Endpoints{value, opposite} : Endpoints{opposite, value};
        if (!current && TransitionRuleEditing::find(boundItem_, candidate)) {
            action->setEnabled(false);
            action->setToolTip(tr("A rule for this combination already exists"));
        } else if (TransitionSemantics::isNoneEndpoint(value) && TransitionSemantics::isNoneEndpoint(opposite)) {
            action->setEnabled(false);
            action->setToolTip(tr("None to None is not a transition"));
        }
        return action;
    };
    addChoice({}, tr("* (Any)"), std::nullopt)->setObjectName(QStringLiteral("transitionEndpointAny"));
    if (!voice || none)
        addChoice({}, tr("None"), TransitionSemantics::noneEndpoint())
            ->setObjectName(QStringLiteral("transitionEndpointNone"));
    menu->addSeparator();
    for (const auto& child : boundItem_->children)
        if (child && TransitionSemantics::isEndpointCandidate(*boundItem_, *child))
            addChoice(iconForItem(*child), child->name, child->guid);
    connect(chevron, &QToolButton::clicked, this, [chevron, menu] {
        if (menu->isVisible())
            menu->close();
        else
            menu->popup(chevron->mapToGlobal(QPoint(0, chevron->height())));
    });
    return cell;
}

QWidget* TransitionTableWidget::buildNotApplicableCell(TableCell* cell, const TransitionFieldState& state)
{
    auto* label = new QLabel(notApplicableText(), cell);
    label->setAlignment(Qt::AlignCenter);
    label->setToolTip(tr("Not used by this rule\n%1").arg(state.reason));
    QtControlSkin::setSemanticProperty(label, "textRole", QStringLiteral("muted"));
    cell->addWidget(label);
    return cell;
}

QWidget* TransitionTableWidget::buildChoiceCell(QWidget* row, const TransitionRuleDef& rule, const ChoiceSpec& spec)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (!spec.state.applies())
        return buildNotApplicableCell(cell, spec.state);
    if (!spec.state.editable()) {
        auto* fixed = new QLabel(spec.effectiveText, cell);
        fixed->setObjectName(spec.name + QStringLiteral("Locked"));
        const int inset = ThemeManager::instance().metrics().spacingSmall;
        fixed->setContentsMargins(inset, 0, inset, 0);
        ContextInfo::tag(fixed, ContextTopic::forPanel(spec.topic));
        QtControlSkin::setSemanticProperty(fixed, "textRole", QStringLiteral("secondary"));
        QString tip = tr("Locked to %1\n%2").arg(spec.effectiveText, spec.state.reason);
        if (spec.storedText != spec.effectiveText)
            tip += tr("\n\nThe rule keeps %1 and uses it again when this no longer applies.").arg(spec.storedText);
        fixed->setToolTip(tip);
        cell->setToolTip(tip);
        cell->addWidget(fixed);
        return cell;
    }
    auto* combo = new QComboBox(cell);
    combo->setObjectName(spec.name);
    ContextInfo::tag(combo, ContextTopic::forPanel(spec.topic));
    for (const Choice& choice : spec.choices) {
        combo->addItem(choice.text, choice.value);
        combo->setItemData(combo->count() - 1, choice.description, Qt::ToolTipRole);
    }
    combo->setCurrentIndex(combo->findData(spec.current));
    combo->setToolTip(combo->currentData(Qt::ToolTipRole).toString());
    connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, combo, apply = spec.apply, undoText = spec.undoText,
             endpoints = Endpoints{rule.source, rule.target}, generation = generation_] {
        if (generation != generation_)
            return;
        const int value = combo->currentData().toInt();
        updateRule(endpoints, [&](TransitionRuleDef& edited) { apply(edited, value); }, undoText);
        rebuildRows();
    });
    cell->addWidget(combo);
    return cell;
}

QWidget* TransitionTableWidget::buildExitCell(QWidget* row, const TransitionRuleDef& rule,
                                              const EffectiveTransition& effective)
{
    constexpr int kLayerDefault = -1;
    const QString defaultText = tr("Default (%1)").arg(exitAtText(effective.defaultExitAt));
    ChoiceSpec spec;
    spec.name = QStringLiteral("transitionExitAt");
    spec.topic = QStringLiteral("transition.exit");
    spec.state = effective.exitField;
    spec.effectiveText = exitAtText(effective.exitAt);
    spec.storedText = rule.exitAuthored ? exitAtText(rule.exitTiming) : defaultText;
    spec.current = rule.exitAuthored ? static_cast<int>(rule.exitTiming) : kLayerDefault;
    spec.undoText = tr("Set Transition Exit At");
    spec.choices.append({defaultText, kLayerDefault, exitAtDescription(effective.defaultExitAt)
        + tr("\n\nNot set on this rule: Next Beat inside a Segment, Exit Point elsewhere.")});
    for (TransitionExitTiming timing : {TransitionExitTiming::Immediate, TransitionExitTiming::NextBeat,
                                        TransitionExitTiming::NextMeasure, TransitionExitTiming::ExitMarker})
        spec.choices.append({exitAtText(timing), static_cast<int>(timing), exitAtDescription(timing)});
    spec.apply = [](TransitionRuleDef& edited, int value) {
        edited.exitAuthored = value != kLayerDefault;
        edited.exitTiming = edited.exitAuthored ? static_cast<TransitionExitTiming>(value)
                                                : TransitionExitTiming::ExitMarker;
    };
    return buildChoiceCell(row, rule, spec);
}

QWidget* TransitionTableWidget::buildEnterCell(QWidget* row, const TransitionRuleDef& rule,
                                               const EffectiveTransition& effective)
{
    ChoiceSpec spec;
    spec.name = QStringLiteral("transitionEnterAt");
    spec.topic = QStringLiteral("transition.entry");
    spec.state = effective.enterField;
    spec.effectiveText = enterAtText(effective.enterAt);
    spec.storedText = enterAtText(rule.entryMode);
    spec.current = static_cast<int>(rule.entryMode);
    spec.undoText = tr("Set Transition Enter At");
    for (TransitionEntryMode mode : {TransitionEntryMode::EntryMarker, TransitionEntryMode::SamePosition})
        spec.choices.append({enterAtText(mode), static_cast<int>(mode), enterAtDescription(mode)});
    spec.apply = [](TransitionRuleDef& edited, int value) {
        edited.entryMode = static_cast<TransitionEntryMode>(value);
    };
    return buildChoiceCell(row, rule, spec);
}

QWidget* TransitionTableWidget::buildLateCell(QWidget* row, const TransitionRuleDef& rule,
                                              const EffectiveTransition& effective)
{
    ChoiceSpec spec;
    spec.name = QStringLiteral("transitionWhenLate");
    spec.topic = QStringLiteral("transition.entry");
    spec.state = effective.lateStart;
    spec.effectiveText = lateStartText(rule.lateStart);
    spec.storedText = spec.effectiveText;
    spec.current = static_cast<int>(rule.lateStart);
    spec.undoText = tr("Set Transition When Late");
    for (TransitionLateStart late : {TransitionLateStart::Postpone, TransitionLateStart::OnTime})
        spec.choices.append({lateStartText(late), static_cast<int>(late), lateStartDescription(late)});
    spec.apply = [](TransitionRuleDef& edited, int value) {
        edited.lateStart = static_cast<TransitionLateStart>(value);
    };
    return buildChoiceCell(row, rule, spec);
}

QWidget* TransitionTableWidget::buildSwitchCell(QWidget* row, const TransitionRuleDef& rule, const QString& name,
                                                const QString& topic, const QString& label,
                                                const QString& description, const TransitionFieldState& state,
                                                const QString& undoText, bool TransitionRuleDef::* field)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    if (!state.applies())
        return buildNotApplicableCell(cell, state);
    auto* box = new QCheckBox(cell);
    box->setObjectName(name);
    box->setAccessibleName(label);
    box->setChecked(rule.*field);
    box->setToolTip(description);
    ContextInfo::tag(box, ContextTopic::forPanel(topic));
    connect(box, &QCheckBox::toggled, this,
            [this, endpoints = Endpoints{rule.source, rule.target}, field, undoText, generation = generation_](bool on) {
        if (generation != generation_)
            return;
        updateRule(endpoints, [&](TransitionRuleDef& rule) { rule.*field = on; }, undoText);
        rebuildRows();
    });
    cell->addWidget(box, 0, Qt::AlignCenter);
    return cell;
}

QWidget* TransitionTableWidget::buildFadeCell(QWidget* row, const TransitionRuleDef& rule,
                                              const EffectiveTransition& effective)
{
    auto* cell = table_->createCell(row);
    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* fade = new TransitionFadePreviewField(cell);
    fade->setObjectName(QStringLiteral("transitionFade"));
    fade->setAccessibleName(tr("Fade"));
    const bool active = (effective.fadeOut.applies() && rule.sourceFadeOut.durationSeconds > 0.0f)
        || (effective.fadeIn.applies() && rule.targetFadeIn.durationSeconds > 0.0f);
    fade->setPreview(buildTransitionPreview(*boundItem_, rule), active);
    ContextInfo::tag(fade, ContextTopic::forPanel(QStringLiteral("transition.fade")));
    connect(fade, &PreviewField::clicked, this, [this, endpoints = Endpoints{rule.source, rule.target}] {
        if (boundItem_)
            emit externalEditorRequested(
                ExternalEditorSelection::transition(boundItem_->guid, endpoints.first, endpoints.second));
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
    const TransitionLedgerGating ledger = TransitionSemantics::ledgerGatingFor(
        *boundItem_, *rules, selectedRule, itemResolver());
    const bool canAdd = ledger.addRule == FieldAvail::Available;
    addButton_->setEnabled(canAdd);
    addButton_->setToolTip(canAdd ? tr("Add Rule") : ledger.reasonAddRule);
    const bool canRemove = ledger.removeRule == FieldAvail::Available;
    removeButton_->setEnabled(canRemove);
    removeButton_->setToolTip(canRemove ? tr("Remove Rule") : ledger.reasonRemoveRule);
}

void TransitionTableWidget::addRule()
{
    const TransitionTableDef* rules = table();
    if (!boundItem_ || !rules)
        return;
    const auto combo = TransitionSemantics::firstUnusedCombination(*boundItem_, *rules, itemResolver());
    if (!combo)
        return;
    TransitionRuleDef rule = canonicalTransitionRule();
    rule.source = combo->first;
    rule.target = combo->second;
    TransitionTableDef candidate = *rules;
    if (!candidate.addRule(rule))
        return;
    if (commit(candidate, tr("Add Transition Rule")))
        selected_ = Endpoints{rule.source, rule.target};
    rebuildRows();
}

void TransitionTableWidget::removeSelected()
{
    const TransitionTableDef* rules = table();
    if (!rules || !selected_)
        return;
    for (size_t index = 0; index < rules->rules.size(); ++index) {
        const TransitionRuleDef& rule = rules->rules[index];
        if (rule.isDefault() || rule.source != selected_->first || rule.target != selected_->second)
            continue;
        TransitionTableDef candidate = *rules;
        if (!candidate.removeRule(static_cast<int>(index)))
            return;
        table_->removeSelectedRow([this, candidate] {
            const bool removed = commit(candidate, tr("Remove Transition Rule"));
            rebuildRows();
            return removed;
        });
        return;
    }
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
                                        const std::optional<QUuid>& guid)
{
    const Endpoints replaced = source ? Endpoints{guid, endpoints.second} : Endpoints{endpoints.first, guid};
    if (updateRule(endpoints, [&](TransitionRuleDef& rule) {
            (source ? rule.source : rule.target) = guid;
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
