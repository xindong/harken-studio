#include "TransitionRuleRow.h"

#include "Core/ActionStepUtils.h"
#include "Core/Components/VSelection.h"
#include "Core/ContextInfo.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/LayoutDebugTint.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/TransitionFade/TransitionFadePreviewField.h"
#include "Widgets/TransitionFade/TransitionRuleEditing.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QToolButton>

namespace harken::studio {
namespace {

constexpr int kEndpointNameCharacters = 9;
constexpr int kFadeCharacters = 14;

size_t slot(TransitionColumn column)
{
    return static_cast<size_t>(column);
}

}

TransitionRuleRow::TransitionRuleRow(TableWidget* table, int index)
    : QWidget(table->rowsWidget())
    , table_(table)
{
    setObjectName(QStringLiteral("transitionRow"));
    setProperty("rowIndex", index);
    setProperty("selected", false);
    DebugTint::tint(this, DebugTint::Role::Row);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* number = table_->createRowNumber(this, index);
    number->setObjectName(QStringLiteral("transitionRuleNumber"));
    number->setCursor(Qt::ArrowCursor);
    number->setToolTip(tr("Match order"));
    cells_[slot(TransitionColumn::Number)] = number;

    buildEndpoint(true);
    buildEndpoint(false);
    exitAt_ = buildChoice(TransitionColumn::ExitAt, QStringLiteral("transitionExitAt"),
        QStringLiteral("transition.exitAt"),
        std::array{TransitionExitAt::Immediate, TransitionExitAt::NextBeat,
                   TransitionExitAt::NextMeasure, TransitionExitAt::ExitPoint},
        std::function([](TransitionRuleDef& rule, TransitionExitAt value) { rule.exitAt = value; }),
        tr("Set Transition Exit At"));
    enterAt_ = buildChoice(TransitionColumn::EnterAt, QStringLiteral("transitionEnterAt"),
        QStringLiteral("transition.enterAt"),
        std::array{TransitionEnterAt::EntryPoint, TransitionEnterAt::SamePosition},
        std::function([](TransitionRuleDef& rule, TransitionEnterAt value) { rule.enterAt = value; }),
        tr("Set Transition Enter At"));
    postExit_ = buildSwitch(TransitionColumn::PostExit, QStringLiteral("transitionPostExit"),
        QStringLiteral("transition.postExit"), &TransitionRuleDef::postExit, tr("Post-Exit"),
        tr("Set Transition Post-Exit"));
    preEntry_ = buildSwitch(TransitionColumn::PreEntry, QStringLiteral("transitionPreEntry"),
        QStringLiteral("transition.preEntry"), &TransitionRuleDef::preEntry, tr("Pre-Entry"),
        tr("Set Transition Pre-Entry"));

    auto* fadeCell = createCell(TransitionColumn::Fade, QStringLiteral("transition.fade"));
    fade_ = new TransitionFadePreviewField(fadeCell);
    fade_->setObjectName(QStringLiteral("transitionFade"));
    fade_->setAccessibleName(tr("Fade"));
    fadeCell->addWidget(fade_);
    connect(fade_, &PreviewField::clicked, this, &TransitionRuleRow::fadeEditorRequested);

    whenLate_ = buildChoice(TransitionColumn::WhenLate, QStringLiteral("transitionWhenLate"),
        QStringLiteral("transition.whenLate"),
        std::array{TransitionWhenLate::Postpone, TransitionWhenLate::StayOnTime},
        std::function([](TransitionRuleDef& rule, TransitionWhenLate value) { rule.whenLate = value; }),
        tr("Set Transition When Late"));

    QList<QWidget*> cells;
    for (QWidget* cell : cells_) {
        layout->addWidget(cell);
        cells.append(cell);
    }
    installEventFilter(this);
    for (QWidget* child : findChildren<QWidget*>()) child->installEventFilter(this);
    table_->registerRow(this, cells);
}

TableCell* TransitionRuleRow::createCell(TransitionColumn column, const QString& topic)
{
    auto* cell = table_->createCell(this);
    ContextInfo::tag(cell, ContextTopic::forPanel(topic));
    cells_[slot(column)] = cell;
    return cell;
}

QLabel* TransitionRuleRow::createAbsent(TableCell* cell)
{
    auto* label = new QLabel(QStringLiteral("\u2014"), cell);
    label->setObjectName(QStringLiteral("transitionAbsent"));
    label->setAlignment(Qt::AlignCenter);
    label->setAccessibleName(tr("Not used"));
    QtControlSkin::setSemanticProperty(label, "textRole", QStringLiteral("muted"));
    label->hide();
    cell->addWidget(label);
    return label;
}

void TransitionRuleRow::buildEndpoint(bool source)
{
    auto& controls = source ? source_ : target_;
    auto* cell = createCell(source ? TransitionColumn::Source : TransitionColumn::Target,
                            source ? QStringLiteral("transition.source") : QStringLiteral("transition.target"));
    controls.chevron = new QToolButton(cell);
    controls.chevron->setObjectName(source ? QStringLiteral("transitionSourceChevron")
                                           : QStringLiteral("transitionTargetChevron"));
    controls.chevron->setAutoRaise(true);
    controls.chevron->setArrowType(Qt::DownArrow);
    controls.chevron->setAccessibleName(source ? tr("Choose Source") : tr("Choose Target"));
    QtControlSkin::setSemanticProperty(controls.chevron, "flatIconButton", true);
    QtControlSkin::setSemanticProperty(controls.chevron, "navigationRole", QStringLiteral("chevron"));
    cell->addWidget(controls.chevron, 0);

    auto* reference = new ObjectRefWidget(cell);
    controls.reference = reference;
    reference->setObjectName(source ? QStringLiteral("transitionSourceRef") : QStringLiteral("transitionTargetRef"));
    reference->setCompact(true);
    reference->setCompactPickable(true);
    reference->setRequired(false);
    reference->setSelectorTitle(source ? tr("Select Source") : tr("Select Target"));
    reference->setFilterTypes(EditorUtils::userFacingActionStepTargetTypes(VActionStep::Type::Play));
    reference->setIsSelectable([this](uint32_t id) {
        const ProjectItem* owner = container();
        const ProjectItem* item = ProjectManager::instance().findItemByObjectID(id);
        return owner && item && TransitionSemantics::isEndpointCandidate(*owner, *item);
    });
    reference->setSelectionError([this, source](uint32_t id) {
        const ProjectItem* item = ProjectManager::instance().findItemByObjectID(id);
        return item ? endpointError(source, TransitionEndpoint::of(item->guid)) : QString();
    });
    reference->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(reference, &ObjectRefWidget::objectChanged, this, [this, source](uint32_t id) {
        if (const ProjectItem* item = ProjectManager::instance().findItemByObjectID(id))
            retarget(source, TransitionEndpoint::of(item->guid));
    });
    connect(reference, &QWidget::customContextMenuRequested, this, [this, source, reference](const QPoint& position) {
        openEndpointMenu(source, reference->mapToGlobal(position));
    });
    cell->addWidget(reference);

    controls.menu = new QMenu(controls.chevron);
    controls.menu->setObjectName(QStringLiteral("transitionEndpointMenu"));
    controls.menu->setToolTipsVisible(true);
    connect(controls.chevron, &QToolButton::clicked, this, [this, source] {
        const auto& controls = source ? source_ : target_;
        if (controls.menu->isVisible()) controls.menu->close();
        else openEndpointMenu(source, controls.chevron->mapToGlobal(QPoint(0, controls.chevron->height())));
    });
}

template <typename Value, size_t Size>
QComboBox* TransitionRuleRow::buildChoice(TransitionColumn column, const QString& name, const QString& topic,
                                          const std::array<Value, Size>& values,
                                          std::function<void(TransitionRuleDef&, Value)> apply,
                                          const QString& undoText)
{
    auto* cell = createCell(column, topic);
    auto* combo = new QComboBox(cell);
    combo->setObjectName(name);
    for (const Value value : values) {
        combo->addItem(TransitionText::name(value), static_cast<int>(value));
        combo->setItemData(combo->count() - 1, TransitionText::description(value), Qt::ToolTipRole);
    }
    connect(combo, &QComboBox::activated, this, [this, combo, apply, undoText] {
        const auto value = static_cast<Value>(combo->currentData().toInt());
        emit edited(undoText, [apply, value](TransitionRuleDef& rule) { apply(rule, value); });
    });
    cell->addWidget(combo);
    absent_[slot(column)] = createAbsent(cell);
    return combo;
}

QCheckBox* TransitionRuleRow::buildSwitch(TransitionColumn column, const QString& name, const QString& topic,
                                          bool TransitionRuleDef::* field, const QString& label,
                                          const QString& undoText)
{
    auto* cell = createCell(column, topic);
    auto* box = new QCheckBox(cell);
    box->setObjectName(name);
    box->setAccessibleName(label);
    connect(box, &QCheckBox::toggled, this, [this, field, undoText](bool on) {
        emit edited(undoText, [field, on](TransitionRuleDef& rule) { rule.*field = on; });
    });
    cell->addWidget(box, 0, Qt::AlignCenter);
    absent_[slot(column)] = createAbsent(cell);
    return box;
}

void TransitionRuleRow::setRule(const ProjectItem& container, const TransitionRuleDef& rule)
{
    if (containerGuid_ != container.guid || endpoints_ != rule.endpoints()) dismissPopups();
    containerGuid_ = container.guid;
    endpoints_ = rule.endpoints();
    const EffectiveTransitionRule effective =
        TransitionSemantics::effectiveRule(*container.comp<VSelection>(), rule);
    refreshEndpoint(true, rule.isDefault());
    refreshEndpoint(false, rule.isDefault());
    refreshChoice(TransitionColumn::ExitAt, exitAt_, TransitionFieldId::ExitAt, effective.exitAt, rule.exitAt);
    refreshChoice(TransitionColumn::EnterAt, enterAt_, TransitionFieldId::EnterAt, effective.enterAt,
                  std::optional(rule.enterAt));
    refreshSwitch(TransitionColumn::PostExit, postExit_, TransitionFieldId::PostExit, effective.postExit);
    refreshSwitch(TransitionColumn::PreEntry, preEntry_, TransitionFieldId::PreEntry, effective.preEntry);
    fade_->setRule(effective);
    refreshChoice(TransitionColumn::WhenLate, whenLate_, TransitionFieldId::WhenLate, effective.whenLate,
                  std::optional(rule.whenLate));
}

void TransitionRuleRow::refreshEndpoint(bool source, bool fixed)
{
    auto& controls = source ? source_ : target_;
    const TransitionEndpoint& endpoint = source ? endpoints_.source : endpoints_.target;
    const ProjectItem* child = endpoint.isChild()
        ? ProjectManager::instance().findItemByGuid(endpoint.child) : nullptr;
    auto* reference = controls.reference;
    reference->setDirectChildParentGuid(containerGuid_);
    reference->setEmptyText(endpoint.isNone() ? tr("None") : QStringLiteral("*"));
    if (endpoint.isChild() && !child) reference->setUnresolvedReference(endpoint.toString());
    else reference->setCurrentObjectID(child ? child->objectID : 0);
    if (reference->isReadOnly() != fixed) reference->setReadOnly(fixed);
    const QString fixedText = tr("The default rule applies when no other rule matches.\n"
                                 "It is always present, and its Source and Target are fixed.");
    reference->setSupplementalToolTip(fixed ? fixedText : TransitionText::endpointDescription(endpoint, source));
    controls.chevron->setEnabled(!fixed);
    controls.chevron->setToolTip(fixed ? fixedText : controls.chevron->accessibleName());
}

template <typename Value>
void TransitionRuleRow::refreshState(TransitionColumn column, QWidget* control, TransitionFieldId id,
                                     const TransitionField<Value>& field, const QString& toolTip)
{
    QLabel* absent = absent_[slot(column)];
    control->setVisible(field.used());
    absent->setVisible(!field.used());
    control->setEnabled(field.editable());
    const QString reason = TransitionText::reason(id, field.reason);
    control->setToolTip(field.editable() ? toolTip : reason);
    absent->setToolTip(tr("Not used\n%1").arg(reason));
}

template <typename Value>
void TransitionRuleRow::refreshChoice(TransitionColumn column, QComboBox* combo, TransitionFieldId id,
                                      const TransitionField<Value>& field, std::optional<Value> stored)
{
    const QSignalBlocker blocker(combo);
    combo->setCurrentIndex(combo->findData(static_cast<int>(field.value)));
    refreshState(column, combo, id, field, TransitionText::description(field.value));
    QtControlSkin::setSemanticProperty(combo, "readableValue", field.state == TransitionFieldState::Locked);
    if (field.state == TransitionFieldState::Locked && stored && *stored != field.value)
        combo->setToolTip(tr("%1\n%2 is kept and applies again when this field can be edited.")
            .arg(combo->toolTip(), TransitionText::name(*stored)));
    if (field.editable() && !stored)
        combo->setToolTip(tr("%1\nThis is the default here. Choose a value to keep it when the Container moves.")
            .arg(combo->toolTip()));
}

void TransitionRuleRow::refreshSwitch(TransitionColumn column, QCheckBox* box, TransitionFieldId id,
                                      const TransitionField<bool>& field)
{
    const QSignalBlocker blocker(box);
    box->setChecked(field.value);
    refreshState(column, box, id, field, TransitionText::description(id));
}

void TransitionRuleRow::openEndpointMenu(bool source, const QPoint& position)
{
    const ProjectItem* owner = container();
    auto& controls = source ? source_ : target_;
    if (!owner || !controls.chevron->isEnabled()) return;
    QMenu* menu = controls.menu;
    menu->clear();
    const TransitionEndpoint& current = source ? endpoints_.source : endpoints_.target;
    const auto add = [&](const QIcon& icon, QString text, const TransitionEndpoint& endpoint) {
        auto* action = menu->addAction(icon, text.replace(QLatin1Char('&'), QStringLiteral("&&")), this,
            [this, source, endpoint] { retarget(source, endpoint); });
        action->setData(endpoint.toString());
        action->setCheckable(true);
        action->setChecked(endpoint == current);
        const QString error = endpointError(source, endpoint);
        action->setEnabled(error.isEmpty());
        action->setToolTip(error.isEmpty() ? TransitionText::endpointDescription(endpoint, source) : error);
    };
    add({}, tr("* (Any)"), TransitionEndpoint::any());
    add({}, tr("None"), TransitionEndpoint::none());
    menu->addSeparator();
    for (const auto& child : owner->children)
        if (child && TransitionSemantics::isEndpointCandidate(*owner, *child))
            add(iconForItem(*child), child->name, TransitionEndpoint::of(child->guid));
    menu->popup(position);
}

void TransitionRuleRow::retarget(bool source, const TransitionEndpoint& endpoint)
{
    const TransitionEndpoints next = replaced(source, endpoint);
    if (next != endpoints_ && endpointError(source, endpoint).isEmpty()) emit retargeted(next);
}

TransitionEndpoints TransitionRuleRow::replaced(bool source, const TransitionEndpoint& endpoint) const
{
    return source ? TransitionEndpoints{endpoint, endpoints_.target} : TransitionEndpoints{endpoints_.source, endpoint};
}

QString TransitionRuleRow::endpointError(bool source, const TransitionEndpoint& endpoint) const
{
    const auto validity = TransitionRuleEditing::validateEndpoints(container(), endpoints_, replaced(source, endpoint));
    return validity ? QString() : TransitionText::endpointError(validity.error);
}

ProjectItem* TransitionRuleRow::container() const
{
    return ProjectManager::instance().findItemByGuid(containerGuid_);
}

void TransitionRuleRow::dismissPopups()
{
    for (const auto* controls : {&source_, &target_}) {
        controls->menu->close();
        controls->reference->cancelPendingSelection();
    }
    for (QComboBox* choice : {exitAt_, enterAt_, whenLate_}) choice->hidePopup();
}

int TransitionRuleRow::minimumColumnWidth(TransitionColumn column) const
{
    const auto& metrics = ThemeManager::instance().metrics();
    const int padding = metrics.table.cellPaddingX * 2;
    const int character = fontMetrics().averageCharWidth();
    switch (column) {
    case TransitionColumn::Source:
    case TransitionColumn::Target:
        return padding * 2 + source_.chevron->sizeHint().width() + metrics.iconExtent
            + metrics.control.compactHeight + padding + kEndpointNameCharacters * character;
    case TransitionColumn::ExitAt: return padding + exitAt_->sizeHint().width();
    case TransitionColumn::EnterAt: return padding + enterAt_->sizeHint().width();
    case TransitionColumn::WhenLate: return padding + whenLate_->sizeHint().width();
    case TransitionColumn::Fade: return padding + kFadeCharacters * character;
    default: return 0;
    }
}

bool TransitionRuleRow::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::FocusIn) {
        const auto reason = static_cast<QFocusEvent*>(event)->reason();
        if (reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason) emit activated();
    } else if (event->type() == QEvent::MouseButtonPress) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (auto* menu = qobject_cast<QMenu*>(watched)) {
            const QWidget* chevron = menu->parentWidget();
            if (!menu->rect().contains(mouse->position().toPoint()))
                menu->setAttribute(Qt::WA_NoMouseReplay, chevron->rect().contains(
                    chevron->mapFromGlobal(mouse->globalPosition().toPoint())));
        } else if (mouse->button() == Qt::LeftButton) {
            emit activated();
        }
    }
    return QWidget::eventFilter(watched, event);
}

}
