#include "PropertyEditorEngine.h"
#include "VoiceLimitFieldSchema.h"

#include "Core/ActionManager.h"
#include "Core/Components/VMixNode.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/UndoCommands.h"
#include "Core/VoiceLimitAuthoring.h"
#include "Core/VoiceLimitResolution.h"
#include "Widgets/Common/ParameterPresenter.h"
#include "Widgets/Common/ParameterSlider.h"
#include "Widgets/Shared/PlatformLocalMarker.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QScopedValueRollback>
#include <QSignalBlocker>

#include <algorithm>

namespace harken::studio {
namespace {

bool isShareParentField(const QString& field)
{
    return field == QLatin1String(VoiceLimitAuthoring::kShareParentField);
}

QString poolText(const VoiceLimitPool& pool)
{
    const auto* owner = ProjectManager::instance().findItemByGuid(pool.owner);
    const auto link = QStringLiteral("<a href=\"%1\">%2</a>")
        .arg(pool.owner.toString(QUuid::WithoutBraces), owner ? owner->name().toHtmlEscaped() : QString());
    return (pool.limit.scope == VoiceLimitScope::PerEmitter
        ? PropertyEditorEngine::tr("%1: %2 per emitter") : PropertyEditorEngine::tr("%1: %2"))
        .arg(link, QString::number(pool.limit.maxInstances));
}

}

bool PropertyEditorEngine::voiceLimitField(const QString& field)
{
    return isShareParentField(field) || field == QLatin1String(kParentVoiceLimitsField)
        || VoiceLimitAuthoring::isLimitField(field);
}

QVector<ProjectItem*> PropertyEditorEngine::voiceLimitTargets() const
{
    if (fieldGroupSelection_.size() < 2) return {currentItem_};
    QVector<ProjectItem*> targets;
    for (const auto& guid : fieldGroupSelection_)
        targets.append(ProjectManager::instance().findItemByGuid(guid));
    return targets;
}

bool PropertyEditorEngine::voiceLimitEditable(const QString& field) const
{
    const auto targets = voiceLimitTargets();
    return std::all_of(targets.begin(), targets.end(), [&](const ProjectItem* item) {
        return item && (isShareParentField(field) ? VoiceLimitAuthoring::canShareParent(*item)
                                                  : VoiceLimitAuthoring::isSupported(*item));
    });
}

QVariant PropertyEditorEngine::voiceLimitValue(const QString& field) const
{
    const auto platform = currentWorldPlatformScope(PlatformContextService::instance().context());
    QVariant value;
    for (const auto* item : voiceLimitTargets()) {
        if (!item) return {};
        if (isShareParentField(field) && !VoiceLimitAuthoring::canShareParent(*item)) continue;
        const auto state = VoiceLimitAuthoring::readProperty(*item, field, platform);
        if (!state) return {};
        const auto next = state->value.toVariant();
        if (value.isValid() && value != next) return {};
        value = next;
    }
    return value;
}

void PropertyEditorEngine::refreshParentVoiceLimits(QLabel& label) const
{
    const auto platform = currentWorldPlatformScope(PlatformContextService::instance().context());
    std::optional<std::vector<VoiceLimitPool>> shared;
    for (const auto* item : voiceLimitTargets()) {
        const auto pools = item ? VoiceLimitResolution::parentPools(*item, platform) : std::vector<VoiceLimitPool>{};
        if (shared && *shared != pools) {
            label.setText(tr("Mixed"));
            return;
        }
        shared = pools;
    }
    QStringList rows;
    for (const auto& pool : *shared) rows.append(poolText(pool));
    label.setText(rows.isEmpty() ? tr("Not limited by parents") : rows.join(QStringLiteral("<br>")));
}

void PropertyEditorEngine::refreshVoiceLimit(const QString& error)
{
    if (!currentItem_) return;
    const auto targets = voiceLimitTargets();
    const bool hasParent = std::any_of(targets.begin(), targets.end(), [](const ProjectItem* item) {
        return item && VoiceLimitAuthoring::canShareParent(*item);
    });
    const QScopedValueRollback guard(updating_, true);
    for (const auto& binding : bindings_) {
        if (!binding.widget || !voiceLimitField(binding.field)) continue;
        if (binding.topicHost && !VoiceLimitAuthoring::isLimitField(binding.field))
            binding.topicHost->setVisible(hasParent);
        if (auto* label = qobject_cast<QLabel*>(binding.widget.data())) {
            refreshParentVoiceLimits(*label);
            continue;
        }
        const auto value = voiceLimitValue(binding.field);
        const bool mixed = !value.isValid();
        const QSignalBlocker blocker(innerWidget(binding.widget, binding.widgetType));
        if (auto* slider = qobject_cast<ParameterSlider*>(binding.widget.data())) {
            // Zero stands for the mixed state, so entering any legal number is a change.
            slider->cancelPendingInput();
            slider->setRange(mixed ? 0 : VoiceLimitSemantics::kMinInstances, VoiceLimitSemantics::kMaxInstances, 0);
            slider->setValue(mixed ? 0 : value.toInt());
            if (auto* editor = slider->presenter()->valueEditor())
                editor->setSpecialValueText(mixed ? tr("Mixed") : QString());
        } else if (mixed) {
            if (auto* check = qobject_cast<QCheckBox*>(binding.widget.data())) {
                check->setTristate(true);
                check->setCheckState(Qt::PartiallyChecked);
            } else if (auto* combo = binding.widget->findChild<QComboBox*>()) {
                combo->setPlaceholderText(tr("Mixed"));
                combo->setCurrentIndex(-1);
            }
        } else {
            setWidgetValue(binding.widget, binding.widgetType, value);
        }
        binding.widget->setToolTip(!error.isEmpty() ? error
            : mixed ? tr("Mixed values across selected objects.") : QString());
        if (binding.marker) binding.marker->bind(currentItem_, platformLocalAddress(binding.field));
    }
    evalEditConditions();
}

void PropertyEditorEngine::commitVoiceLimit(const QString& field, const QVariant& value)
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project) return;
    const auto context = PlatformContextService::instance().context();
    const auto targets = voiceLimitTargets();
    auto batch = std::make_unique<UndoCommand>(tr("Set Voice Limit"));
    QString error;
    bool success = true;
    for (auto* item : targets) {
        QJsonObject args{{QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
                         {QStringLiteral("property"), field},
                         {QStringLiteral("value"), QJsonValue::fromVariant(value)}};
        if (VoiceLimitAuthoring::isLimitField(field))
            if (const auto platform = PlatformLocalState::editScope(*project, *item,
                    {PlatformLocalAddress::Kind::VoiceLimit, field}, context))
                args.insert(QStringLiteral("platform_ids"), QJsonArray{ProjectPlatformSemantics::idString(*platform)});
        const auto result = ActionManager::instance().execute(QStringLiteral("set_item_property"), args,
            ActionSource::GUI, this, targets.size() > 1 ? batch.get() : nullptr);
        if (result.success) continue;
        success = false;
        error = result.errorMessage;
        batch->undo();
        break;
    }
    if (success && batch->childCount() > 0) UndoRedoManager::instance().push(batch.release());
    refreshVoiceLimit(error);
    if (success) emit fieldGroupChanged();
}

}
