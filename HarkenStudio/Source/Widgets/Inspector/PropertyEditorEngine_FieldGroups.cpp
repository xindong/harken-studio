#include "PropertyEditorEngine.h"
#include "Core/ThemeLayout.h"

#include "Core/ActionManager.h"
#include "Core/Components/VMixNode.h"
#include "Core/UndoCommands.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/PropertyEditSession.h"
#include "Core/QtControlSkin.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Drawers/ListFieldDrawer.h"
#include "Widgets/Shared/PlatformLocalMarker.h"
#include "Core/FilterAuthoring.h"
#include "Core/VoiceLimitAuthoring.h"
#include "Widgets/Common/CollapsibleSection.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/ParameterSlider.h"
#include "Widgets/Selector/ObjectRefWidget.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <algorithm>

namespace harken::studio {
namespace {

class InheritCheckBox final : public QCheckBox {
public:
    using QCheckBox::QCheckBox;

protected:
    void nextCheckState() override
    {
        const bool inherit = checkState() != Qt::Checked;
        setTristate(false);
        setChecked(inherit);
    }
};

bool supportsSelection(FieldGroupId group)
{
    return group == FieldGroupId::Conversion || group == FieldGroupId::MediaLoading;
}

QString groupName(FieldGroupId group)
{
    return QString::fromLatin1(FieldGroupName(group).data());
}

QVariant referenceEditorValue(const QVariant& value)
{
    const auto guid = value.toUuid();
    return guid.isNull() ? QVariant(QString()) : QVariant(guid.toString(QUuid::WithoutBraces));
}

std::optional<QJsonValue> referenceActionValue(const QVariant& value)
{
    if (value.metaType().id() == QMetaType::QUuid)
        return QJsonValue(value.toUuid().toString(QUuid::WithoutBraces));
    if (value.metaType().id() == QMetaType::QString) {
        const QString text = value.toString();
        if (text.isEmpty())
            return QJsonValue(QUuid().toString(QUuid::WithoutBraces));
        const QUuid guid = QUuid::fromString(text);
        if (guid.isNull()) return {};
        return QJsonValue(guid.toString(QUuid::WithoutBraces));
    }
    return {};
}

const QString kRouteTarget = QStringLiteral("targetBusID");

QStringList routeCells(const QString& field)
{
    if (field == QLatin1String("sidechains"))
        return {kRouteTarget, QStringLiteral("sendLevel"), QStringLiteral("duckTarget")};
    return {kRouteTarget, QStringLiteral("sendLevel")};
}

template <typename Convert>
std::optional<QVariantList> convertRouteTargets(const QVariantList& rows, Convert&& convert)
{
    QVariantList result;
    for (const auto& entry : rows) {
        auto row = entry.toMap();
        const auto shared = convert(row.value(kRouteTarget));
        if (!shared) return {};
        row[kRouteTarget] = *shared;
        result.append(row);
    }
    return result;
}

std::optional<QVariant> editorTarget(const QVariant& value)
{
    return referenceEditorValue(value);
}

std::optional<QVariant> actionTarget(const QVariant& value)
{
    const auto ref = referenceActionValue(value);
    return ref ? std::optional<QVariant>(ref->toVariant()) : std::nullopt;
}

QVariantList mergeRouteRows(const QVariantList& raw, const QVariantList& displayed, const QVariantList& edited,
                            const QStringList& cells, const std::optional<QString>& platform)
{
    const QString idKey = QStringLiteral("id");
    const QString platformsKey = QStringLiteral("platforms");
    QHash<QString, QVariantMap> rawById;
    for (const auto& entry : raw) rawById.insert(entry.toMap().value(idKey).toString(), entry.toMap());
    QHash<QString, QVariantMap> shownById;
    for (const auto& entry : displayed) shownById.insert(entry.toMap().value(idKey).toString(), entry.toMap());
    QSet<QString> used;
    QVariantList result;
    for (const auto& entry : edited) {
        const auto row = entry.toMap();
        auto id = row.value(idKey).toString();
        const auto found = rawById.constFind(id);
        if (found == rawById.cend() || used.contains(id)) {
            if (id.isEmpty() || used.contains(id)) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            QVariantMap created{{idKey, id}};
            for (const auto& cell : cells) created.insert(cell, row.value(cell));
            used.insert(id);
            result.append(created);
            continue;
        }
        used.insert(id);
        auto merged = *found;
        const auto shown = shownById.value(id);
        auto platforms = merged.value(platformsKey).toMap();
        for (const auto& cell : cells) {
            if (row.value(cell) == shown.value(cell)) continue;
            auto values = platform ? platforms.value(*platform).toMap() : QVariantMap{};
            if (values.contains(cell)) {
                values.insert(cell, row.value(cell));
                platforms.insert(*platform, values);
            } else {
                merged.insert(cell, row.value(cell));
            }
        }
        if (platforms.isEmpty()) merged.remove(platformsKey);
        else merged.insert(platformsKey, platforms);
        result.append(merged);
    }
    return result;
}

}

std::optional<FieldGroupId> PropertyEditorEngine::fieldGroup(const QString& field) const
{
    switch (itemType_) {
    case ProjectItem::Type::Sound:
    case ProjectItem::Type::Container:
    case ProjectItem::Type::Layer:
    case ProjectItem::Type::Track:
    case ProjectItem::Type::Segment:
        break;
    default:
        return {};
    }
    return FieldGroupForField(field.toStdString());
}

bool PropertyEditorEngine::supportsPlatformLocal(const QString& field) const
{
    if (const auto group = fieldGroup(field)) {
        const auto* property = PlayablePropertyAuthoringV1::fieldByName(field);
        return !property || (FieldGroupFieldMask(static_cast<harkenplayableproperties::PlayablePropertyIdV1>(property->id))
            & FieldGroupPlatformMask(*group)) != 0;
    }
    if (field == QLatin1String("filter") || VoiceLimitAuthoring::isLimitMember(field)) return true;
    const auto* property = PlayablePropertyAuthoringV1::fieldByName(field);
    return property && !PlayablePropertyAuthoringV1::isComponentStored(property->id)
        && PlayablePropertyAuthoringV1::isEditorExposed(property->id)
        && PlayablePropertyAuthoringV1::isSlotApplicable(itemType_, property->id);
}

std::optional<PlatformLocalAddress> PropertyEditorEngine::platformLocalAddress(const QString& field) const
{
    using Kind = PlatformLocalAddress::Kind;
    if (!currentItem_ || !supportsPlatformLocal(field)) return {};
    if (const auto group = fieldGroup(field)) {
        const auto found = groupBindings_.find(*group);
        if (found == groupBindings_.end() || !found->second.view.valid || !found->second.selection.empty()) return {};
        return PlatformLocalAddress{Kind::GroupField, field, *group, found->second.view.canInherit};
    }
    if (FilterAuthoring::isField(field)) return PlatformLocalAddress{Kind::Filter, field};
    if (VoiceLimitAuthoring::isLimitMember(field)) {
        if (fieldGroupSelection_.size() > 1) return {};
        return PlatformLocalAddress{Kind::VoiceLimit, field};
    }
    return PlatformLocalAddress{Kind::Property,
        QString::fromLatin1(PlayablePropertyAuthoringV1::fieldByName(field)->fieldName)};
}

PlatformScope PropertyEditorEngine::fieldEditScope(const QString& field) const
{
    const auto address = platformLocalAddress(field);
    const auto* project = ProjectManager::instance().currentProject();
    if (!address || !project) return {};
    return PlatformLocalState::editScope(*project, *currentItem_, *address,
                                         PlatformContextService::instance().context());
}

std::optional<PlatformLocalAddress> PropertyEditorEngine::routeCellAddress(
    const QString& field, const QUuid& row, const QString& cell) const
{
    using Kind = PlatformLocalAddress::Kind;
    if (!currentItem_ || cell == kRouteTarget) return {};
    if (currentItem_->type == ProjectItem::Type::Bus)
        return PlatformLocalAddress{Kind::RowCell, field, FieldGroupId::Send, false, row, cell};
    const auto group = fieldGroup(field);
    const auto found = group ? groupBindings_.find(*group) : groupBindings_.end();
    if (found == groupBindings_.end() || !found->second.view.valid) return {};
    return PlatformLocalAddress{Kind::RowCell, field, *group, found->second.view.canInherit, row, cell};
}

void PropertyEditorEngine::decorateRouteCells(QWidget* control, const PropertyDescriptor& descriptor)
{
    ListFieldDrawer::setWidgetCellDecorator(control,
        [self = QPointer<PropertyEditorEngine>(this), control, descriptor]
        (QWidget* cellControl, const QVariantMap& row, const QString& cell) -> QWidget* {
            const auto element = std::find_if(descriptor.elementSchema.begin(), descriptor.elementSchema.end(),
                [&cell](const PropertyDescriptor& field) { return field.field == cell; });
            const auto address = self && element != descriptor.elementSchema.end()
                ? self->routeCellAddress(descriptor.field, QUuid(row.value(QStringLiteral("id")).toString()), cell)
                : std::nullopt;
            if (!address || address->row.isNull()) return cellControl;
            auto* marker = new PlatformLocalMarker(cellControl->parentWidget());
            marker->setValueFormatter(PlatformLocalMarker::formatterFor(*element));
            marker->bind(self->currentItem_, address);
            for (const auto& binding : self->bindings_)
                if (binding.widget == control) marker->setEditable(self->canEditField(binding));
            return attachPlatformMarker(cellControl, marker, cellControl->parentWidget());
        });
}

void PropertyEditorEngine::refreshPlatformMarkers()
{
    for (const auto& binding : bindings_) {
        if (binding.marker) {
            binding.marker->bind(currentItem_, platformLocalAddress(binding.field));
            binding.marker->setEditable(canEditField(binding));
        } else if (binding.drawer && binding.widget) {
            for (auto* marker : binding.widget->findChildren<PlatformLocalMarker*>())
                marker->setEditable(canEditField(binding));
        }
    }
}

void PropertyEditorEngine::buildGroupHeader(FieldGroupId group, CollapsibleSection* section, bool showRangeName)
{
    auto* header = section->headerWidget();
    if (!header) {
        header = new QWidget(section);
        header->setObjectName(QStringLiteral("fieldGroupHeader_") + groupName(group));
        auto* layout = new QHBoxLayout(header);
        layout->setContentsMargins(0, 0, 0, 0);
        ThemeLayout::spacing(layout, ThemeLayout::Space::Section);
        section->setHeaderWidget(header);
    }
    QString label = tr("Inherit");
    if (showRangeName) {
        switch (group) {
        case FieldGroupId::Output: label = tr("Inherit Output"); break;
        case FieldGroupId::Send: label = tr("Inherit Sends"); break;
        case FieldGroupId::Sidechain: label = tr("Inherit Sidechains"); break;
        case FieldGroupId::Effect: label = tr("Inherit Effects"); break;
        case FieldGroupId::SpatialRating: label = tr("Inherit Spatial Rating"); break;
        case FieldGroupId::Conversion: label = tr("Inherit Conversion"); break;
        case FieldGroupId::MediaLoading: label = tr("Inherit Media Loading"); break;
        }
    }
    auto* inherit = new InheritCheckBox(label, header);
    inherit->setObjectName(QStringLiteral("inherit_") + groupName(group));
    inherit->setChecked(true);
    inherit->setEnabled(false);
    header->layout()->addWidget(inherit);
    auto& binding = groupBindings_[group];
    binding.inheritControls.push_back(inherit);
    QWidget* menuHost = showRangeName ? static_cast<QWidget*>(inherit) : section;
    menuHost->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(menuHost, &QWidget::customContextMenuRequested, this,
        [this, group, menuHost](const QPoint& position) {
            showGroupMenu(group, menuHost, menuHost->mapToGlobal(position));
        });
    connect(inherit, &QCheckBox::clicked, this, [this, group, inherit] {
        if (updating_) return;
        auto& binding = groupBindings_.at(group);
        if (!binding.view.canInherit || !groupContextMatches(binding.view, groupEditRevision_)) {
            refreshFieldGroups();
            return;
        }
        auto args = binding.view.actionArgs(std::nullopt);
        args.insert(QStringLiteral("mode"), inherit->isChecked()
            ? QStringLiteral("Inherit") : QStringLiteral("Local"));
        executeGroupAction(group, QStringLiteral("set_field_group_mode"), std::move(args));
    });
}

bool PropertyEditorEngine::groupContextMatches(
    const FieldGroupInspectorView& view, quint64 revision) const
{
    if (!view.valid || revision != groupEditRevision_ || !currentItem_
        || view.definition != currentItem_->guid()
        || view.context != PlatformContextService::instance().context())
        return false;
    const auto& manager = ProjectManager::instance();
    const auto* item = manager.findItemByGuid(view.definition);
    if (item != currentItem_ || item->fieldGroups != view.expectedBefore) return false;
    for (const auto& selected : groupBindings_.at(view.group).selection) {
        const auto* target = manager.findItemByGuid(selected.definition);
        if (!target || target->fieldGroups != selected.expectedBefore) return false;
    }
    return true;
}

void PropertyEditorEngine::setFieldGroupSelection(const QList<ProjectItem*>& items)
{
    QVector<QUuid> selected;
    for (const auto* item : items)
        if (item && !selected.contains(item->guid())) selected.append(item->guid());
    if (!currentItem_ || !selected.contains(currentItem_->guid())) selected.clear();
    if (selected == fieldGroupSelection_) return;
    fieldGroupSelection_ = std::move(selected);
    refreshFieldGroups();
    voiceLimitError_.clear();
    refreshVoiceLimit();
}

void PropertyEditorEngine::cancelGroupEdits(bool preserveListRows)
{
    ++groupEditRevision_;
    const bool wasUpdating = updating_;
    updating_ = true;
    for (auto& binding : bindings_) {
        if (!fieldGroup(binding.field)) continue;
        finishGroupPreview(binding);
        binding.groupEditArgs.reset();
        if (auto* slider = qobject_cast<ParameterSlider*>(binding.widget.data()))
            slider->cancelPendingInput();
        if (auto* ref = qobject_cast<ObjectRefWidget*>(binding.widget.data()))
            ref->cancelPendingSelection();
        if (binding.drawer)
            ListFieldDrawer::cancelWidgetEdits(binding.widget, preserveListRows);
    }
    updating_ = wasUpdating;
}

void PropertyEditorEngine::previewGroupField(FieldBinding& binding, double value)
{
    if (updating_ || !binding.groupEditArgs || !canEditField(binding)) return;
    const auto group = fieldGroup(binding.field);
    const auto* property = PlayablePropertyAuthoringV1::fieldByName(binding.field);
    auto& project = ProjectManager::instance();
    if (!group || !property || !project.currentProject()) return;
    const auto& view = groupBindings_.at(*group).view;
    const auto id = static_cast<harkenplayableproperties::PlayablePropertyIdV1>(property->id);
    const auto scopes = fieldGroupEditScopes(fieldEditScope(binding.field));
    const auto preview = binding.groupPreviewActive
        ? previewFieldGroupNumber(*project.currentProject(), *currentItem_, scopes,
              id, static_cast<float>(value), previewAncestry(view, false))
        : prepareFieldGroupEdit(*project.currentProject(), {currentItem_->guid(), *group, scopes,
              SetFieldGroupField{id, static_cast<float>(value)}, view.expectedBefore}).after;
    if (!preview) return;
    binding.groupPreviewActive = true;
    emit project.fieldGroupsPreviewed(currentItem_, *preview);
}

void PropertyEditorEngine::finishGroupPreview(FieldBinding& binding)
{
    if (!binding.groupPreviewActive) return;
    binding.groupPreviewActive = false;
    if (currentItem_)
        emit ProjectManager::instance().fieldGroupsPreviewed(currentItem_, currentItem_->fieldGroups);
}

QVariantList PropertyEditorEngine::mergedRouteRows(const QString& field, const QVariant& edited) const
{
    QVariantList raw;
    QVariantList displayed;
    if (currentItem_->type == ProjectItem::Type::Bus) {
        raw = currentItem_->comp<VMixNode>()->getField(field).toList();
        displayed = readField(field).toList();
    } else {
        raw = convertRouteTargets(groupBindings_.at(*fieldGroup(field)).view.field(field).shared.toList(),
                                  editorTarget).value_or(QVariantList{});
        displayed = groupFieldValue(field).toList();
    }
    const auto current = currentWorldPlatformScope(PlatformContextService::instance().context());
    const auto platform = current ? std::optional<QString>(current->toString(QUuid::WithoutBraces))
                                  : std::optional<QString>{};
    return mergeRouteRows(raw, displayed, edited.toList(), routeCells(field), platform);
}

void PropertyEditorEngine::previewGroupRoutes(FieldBinding& binding, const QVariant& value)
{
    if (updating_ || !canEditField(binding)) return;
    auto& manager = ProjectManager::instance();
    const auto group = fieldGroup(binding.field);
    const auto rows = convertRouteTargets(mergedRouteRows(binding.field, value), actionTarget);
    if (!manager.currentProject() || !group || !rows) return;
    const auto json = QJsonArray::fromVariantList(*rows);
    FieldGroupEditOperation operation;
    if (*group == FieldGroupId::Send) {
        SendFieldGroup sends;
        if (!fieldGroupRouteRowsFromJson(json, sends.sends)) return;
        operation = ReplaceFieldGroupSends{std::move(sends)};
    } else {
        SidechainFieldGroup sidechains;
        if (!fieldGroupRouteRowsFromJson(json, sidechains.sidechains)) return;
        operation = ReplaceFieldGroupSidechains{std::move(sidechains)};
    }
    FieldGroupEditScopes shared;
    shared.shared = true;
    const auto prepared = prepareFieldGroupEdit(*manager.currentProject(), {
        currentItem_->guid(), *group, shared, std::move(operation), groupBindings_.at(*group).view.expectedBefore});
    if (!prepared.ok()) return;
    binding.groupPreviewActive = true;
    emit manager.fieldGroupsPreviewed(currentItem_, *prepared.after);
}

void PropertyEditorEngine::previewBusRoutes(FieldBinding& binding, const QVariant& value)
{
    if (updating_ || !canEditField(binding) || currentItem_->type != ProjectItem::Type::Bus) return;
    if (!binding.editSession)
        binding.editSession = std::make_unique<PropertyEditSession>(
            currentItem_, binding.field, currentItem_->comp<VMixNode>()->getField(binding.field), this);
    binding.editSession->preview(mergedRouteRows(binding.field, value));
}

InspectorGroupLookup PropertyEditorEngine::groupLookup() const
{
    return [this](FieldGroupId group) -> const FieldGroupInspectorView* {
        const auto it = groupBindings_.find(group);
        return it == groupBindings_.end() ? nullptr : &it->second.view;
    };
}

void PropertyEditorEngine::refreshFieldGroups()
{
    groupPreviews_.clear();
    const auto context = PlatformContextService::instance().context();
    const bool sameContext = currentItem_ && std::all_of(
        groupBindings_.begin(), groupBindings_.end(), [&](const auto& entry) {
            return entry.second.view.definition == currentItem_->guid()
                && entry.second.view.context == context;
        });
    cancelGroupEdits(sameContext);
    const bool wasUpdating = updating_;
    updating_ = true;
    const auto* project = ProjectManager::instance().currentProject();
    std::optional<FieldGroupInspectorRead> reader;
    if (project && currentItem_ && !groupBindings_.empty()) reader.emplace(*project);
    for (auto& [group, binding] : groupBindings_) {
        binding.view = reader
            ? reader->read(currentItem_->guid(), group, context)
            : FieldGroupInspectorView{};
        binding.selection.clear();
        if (supportsSelection(group) && project && currentItem_
            && fieldGroupSelection_.size() > 1) {
            auto& aggregate = binding.view;
            for (const auto& guid : fieldGroupSelection_) {
                auto selected = reader->read(guid, group, context);
                aggregate.valid &= selected.valid;
                aggregate.canInherit &= selected.canInherit;
                aggregate.fieldsEditable &= selected.fieldsEditable;
                aggregate.inheritanceMixed |= selected.inheritanceMixed
                    || selected.effectiveInherit != aggregate.effectiveInherit;
                aggregate.diagnostics.append(selected.diagnostics);
                binding.selection.push_back(std::move(selected));
            }
        }
        const auto& view = binding.view;
        QString tooltip = view.diagnostics.join(QLatin1Char('\n'));
        if (!binding.error.isEmpty()) tooltip.prepend(binding.error + QLatin1Char('\n'));
        for (const auto& inherit : binding.inheritControls) {
            if (!inherit) continue;
            QSignalBlocker blocker(inherit);
            inherit->setVisible(!supportsSelection(group) || view.canInherit);
            inherit->setEnabled(view.valid && view.canInherit);
            inherit->setTristate(view.inheritanceMixed);
            inherit->setCheckState(view.inheritanceMixed ? Qt::PartiallyChecked
                : view.effectiveInherit ? Qt::Checked : Qt::Unchecked);
            inherit->setToolTip(tooltip);
        }
    }
    const auto groups = groupLookup();
    for (auto& binding : bindings_) {
        if (fieldGroup(binding.field)) applyGroupFieldView(binding);
        else if (binding.decorator) binding.decorator->refreshGroups(currentItem_, groups);
        else for (auto* decorator : binding.decorators) decorator->refreshGroups(currentItem_, groups);
    }
    refreshPlatformMarkers();
    for (const auto& section : sectionBindings_)
        if (section.provider && section.widget)
            section.provider->refreshGroups(section.widget, currentItem_, groups);
    updating_ = wasUpdating;
    evalEditConditions();
}

std::vector<FieldGroupDefinitionView> PropertyEditorEngine::previewAncestry(
    const FieldGroupInspectorView& view, bool includePreviews) const
{
    std::vector<FieldGroupDefinitionView> definitions;
    auto* item = currentItem_;
    for (qsizetype i = 0; i < view.ancestry.size(); ++i) {
        if (!item || item->guid() != view.ancestry[i])
            item = ProjectManager::instance().findItemByGuid(view.ancestry[i]);
        if (!item) return {};
        auto definition = fieldGroupDefinitionView(*item);
        definition.parentGuid = i + 1 < view.ancestry.size() ? toFieldGroupGuid(view.ancestry[i + 1])
            : project_schema::AuthoringGuid{};
        if (includePreviews) {
            const auto found = groupPreviews_.find(item->guid());
            if (found != groupPreviews_.end()) definition.groups = &found->second;
        }
        definitions.push_back(definition);
        item = item->parent();
    }
    return definitions;
}

void PropertyEditorEngine::refreshFieldGroupPreview(
    ProjectItem* provider, const DefinitionFieldGroups& groups)
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!currentItem_ || !provider || !project || groupBindings_.empty()) return;
    const auto route = std::find_if(groupBindings_.begin(), groupBindings_.end(),
        [](const auto& entry) { return entry.second.view.valid; });
    if (route == groupBindings_.end() || !route->second.view.ancestry.contains(provider->guid())) return;
    if (groups == provider->fieldGroups) groupPreviews_.erase(provider->guid());
    else groupPreviews_[provider->guid()] = groups;
    if (updating_) return;
    const auto* master = ProjectManager::instance().getMasterBusItem();
    if (!master) return;
    const auto ancestors = previewAncestry(route->second.view, true);
    if (ancestors.empty()) return;
    const FieldGroupResolver resolver(ancestors, toFieldGroupGuid(master->guid()));
    if (!resolver.ok()) return;
    for (auto& binding : bindings_) {
        if ((binding.field != QLatin1String("outputBusVolume") && binding.field != QLatin1String("sends")
             && binding.field != QLatin1String("sidechains"))
            || !binding.widget || binding.groupPreviewActive
            || (binding.parameterBinding && binding.parameterBinding->isEditing())) continue;
        const auto parameters = binding.widget->findChildren<ParameterBinding*>();
        if (std::any_of(parameters.begin(), parameters.end(), [](const auto* parameter) {
                return parameter->isEditing();
            })) continue;
        const auto group = fieldGroup(binding.field);
        if (!group) continue;
        const auto found = groupBindings_.find(*group);
        if (found == groupBindings_.end() || !found->second.view.valid) continue;
        auto view = found->second.view;
        const auto preview = groupPreviews_.find(currentItem_->guid());
        if (preview != groupPreviews_.end()) view.expectedBefore = preview->second;
        for (auto& entry : view.perScope) {
            const auto effective = resolver.Resolve(ancestors.front().guid, entry.scope, *group);
            if (!effective.ok()) return;
            entry.resolved = *effective.value;
        }
        const auto value = groupFieldValue(binding.field, &view);
        if (binding.drawer) binding.drawer->bind(binding.widget, value, currentItem_);
        else if (value.isValid()) setGroupFieldWidgetValue(binding, value);
    }
}

QVariant PropertyEditorEngine::groupFieldValue(
    const QString& field, const FieldGroupInspectorView* preview) const
{
    const auto group = fieldGroup(field);
    if (!group) return {};
    const auto found = groupBindings_.find(*group);
    if (found == groupBindings_.end()) return {};
    const auto& view = preview ? *preview : found->second.view;
    auto value = view.field(field);
    for (const auto& selected : found->second.selection) {
        const auto other = selected.field(field);
        if (!selected.valid || !other.valid || other.value != value.value) return {};
    }
    if (!view.valid || !value.valid) return {};
    if (value.value.metaType().id() == QMetaType::QUuid)
        return referenceEditorValue(value.value);
    if (*group != FieldGroupId::Send && *group != FieldGroupId::Sidechain) return value.value;
    return *convertRouteTargets(value.value.toList(), editorTarget);
}

bool PropertyEditorEngine::groupReferenceSelectable(const QString& field, const QUuid& candidate, SendType type, bool duckTarget) const
{
    const auto group = fieldGroup(field);
    const auto* target = ProjectManager::instance().findItemByGuid(candidate);
    if (!group || !target) return false;
    if (*group == FieldGroupId::SpatialRating)
        return target->type == ProjectItem::Type::Attenuation;
    if (*group == FieldGroupId::Conversion)
        return target->type == ProjectItem::Type::Conversion;
    if (target->type != ProjectItem::Type::Bus) return false;
    const auto peerField = [this](FieldGroupId peer, const QString& name) -> std::optional<FieldGroupInspectorFieldView> {
        const auto found = groupBindings_.find(peer);
        if (found == groupBindings_.end()) return FieldGroupInspectorFieldView{true, {}, {}, {}};
        if (!found->second.view.valid) return {};
        return found->second.view.field(name);
    };
    if (*group != FieldGroupId::Output) {
        if (type == SendType::Sidechain && !duckTarget) return true;
        const auto output = peerField(FieldGroupId::Output, QStringLiteral("outputBusRef"));
        if (!output) return false;
        return std::none_of(output->perScope.begin(), output->perScope.end(),
            [&](const auto& scope) { return scope.second.toUuid() == target->guid(); });
    }
    for (const auto& [peer, name] : {std::pair{FieldGroupId::Send, QStringLiteral("sends")},
                                     std::pair{FieldGroupId::Sidechain, QStringLiteral("sidechains")}}) {
        const auto rows = peerField(peer, name);
        if (!rows) return false;
        for (const auto& scope : rows->perScope)
            for (const auto& entry : scope.second.toList()) {
                const auto row = entry.toMap();
                if ((peer == FieldGroupId::Send || row.value(QStringLiteral("duckTarget")).toBool())
                    && row.value(QStringLiteral("targetBusID")).toUuid() == target->guid())
                    return false;
            }
    }
    return true;
}

void PropertyEditorEngine::setGroupFieldWidgetValue(const FieldBinding& binding, const QVariant& value)
{
    if (binding.field == QLatin1String("outputBusVolume"))
        if (auto* slider = qobject_cast<ParameterSlider*>(binding.widget.data()))
            slider->binding()->setRange(std::min(-96.0, value.toDouble()), std::max(24.0, value.toDouble()));
    setWidgetValue(binding.widget, binding.widgetType, value);
}

bool PropertyEditorEngine::applyGroupFieldView(FieldBinding& binding)
{
    const auto group = fieldGroup(binding.field);
    if (!group || !binding.widget) return false;
    const auto found = groupBindings_.find(*group);
    if (found == groupBindings_.end()) return false;
    const auto& view = found->second.view;
    const QVariant value = groupFieldValue(binding.field);
    const auto guard = [self = QPointer<PropertyEditorEngine>(this), field = binding.field,
                        view, revision = groupEditRevision_] {
        if (!self || !self->groupContextMatches(view, revision)) return false;
        for (const auto& candidate : self->bindings_)
            if (candidate.field == field) return self->canEditField(candidate);
        return false;
    };
    if (auto* ref = qobject_cast<ObjectRefWidget*>(binding.widget.data())) {
        ref->setEditGuard(guard);
        binding.drawer->bind(ref, value, currentItem_);
    } else if (binding.drawer) {
        ListFieldDrawer::setWidgetEditGuard(binding.widget, guard);
        if (*group == FieldGroupId::Send || *group == FieldGroupId::Sidechain) {
            const auto self = QPointer<PropertyEditorEngine>(this);
            ListFieldDrawer::setWidgetPreviewCallbacks(binding.widget,
                [self, widget = binding.widget](const QVariant& preview) {
                    if (!self) return;
                    for (auto& entry : self->bindings_)
                        if (entry.widget == widget) { self->previewGroupRoutes(entry, preview); return; }
                },
                [self, widget = binding.widget] {
                    if (!self) return;
                    for (auto& entry : self->bindings_)
                        if (entry.widget == widget) { self->finishGroupPreview(entry); return; }
                });
        }
        binding.drawer->bind(binding.widget, value, currentItem_);
    } else if (value.isValid()) {
        setGroupFieldWidgetValue(binding, value);
    } else if (*group == FieldGroupId::MediaLoading && !found->second.selection.empty()) {
        if (auto* check = qobject_cast<QCheckBox*>(binding.widget.data())) {
            QSignalBlocker blocker(check);
            check->setTristate(true);
            check->setCheckState(Qt::PartiallyChecked);
        }
    }
    QStringList tooltip;
    if (!value.isValid() && !found->second.selection.empty())
        tooltip.append(tr("Mixed values across selected objects."));
    if (!view.valid) tooltip.append(view.diagnostics);
    binding.groupTooltip = tooltip.join(QLatin1Char('\n'));
    binding.widget->setToolTip(binding.groupTooltip);
    if (binding.decorator) binding.decorator->bindGroups(currentItem_, groupLookup());
    return true;
}

PropertyEditorEngine::FieldAccess PropertyEditorEngine::fieldAccess(const FieldBinding& binding) const
{
    if (!currentItem_ || binding.readOnly || !binding.widget) return FieldAccess::Disabled;
    if ((binding.field == QLatin1String("outputBusId")
         || binding.field == QLatin1String("outputBusVolume"))
        && currentItem_ == ProjectManager::instance().getMasterBusItem())
        return FieldAccess::Disabled;
    if (!binding.editCondition.isEmpty()
        && !evalCondition(binding.editCondition, [this](const QString& field) { return readField(field); }))
        return FieldAccess::Disabled;
    if (voiceLimitField(binding.field))
        return voiceLimitEditable(binding.field) ? FieldAccess::Editable : FieldAccess::Disabled;
    const auto group = fieldGroup(binding.field);
    if (!group) return FieldAccess::Editable;
    const auto found = groupBindings_.find(*group);
    if (found == groupBindings_.end()) return FieldAccess::Disabled;
    const auto& view = found->second.view;
    if (!groupContextMatches(view, groupEditRevision_)) return FieldAccess::Disabled;
    if (view.fieldsEditable) return FieldAccess::Editable;
    return view.effectiveInherit && !view.inheritanceMixed ? FieldAccess::Inherited : FieldAccess::Disabled;
}

void PropertyEditorEngine::commitFieldChange(
    const QString& field, const QVariant& value, const std::optional<QJsonObject>& groupArgs, QWidget* source)
{
    if (updating_ || !currentItem_) return;
    const auto found = std::find_if(bindings_.begin(), bindings_.end(),
        [&](const FieldBinding& binding) { return binding.field == field && (!source || binding.widget == source); });
    if (found == bindings_.end() || !canEditField(*found)) return;
    if (voiceLimitField(field)) {
        commitVoiceLimit(field, value);
        return;
    }
    const auto group = fieldGroup(field);
    if (!group) {
        if (currentItem_->type == ProjectItem::Type::Bus
            && (field == QLatin1String("sends") || field == QLatin1String("sidechains"))) {
            const auto rows = mergedRouteRows(field, value);
            auto session = found->editSession ? std::move(found->editSession)
                : std::make_unique<PropertyEditSession>(
                      currentItem_, field, currentItem_->comp<VMixNode>()->getField(field), this);
            session->preview(rows);
            session->commit();
            return;
        }
        emit fieldChanged(field, readField(field), value);
        return;
    }
    if (*group == FieldGroupId::Send || *group == FieldGroupId::Sidechain) {
        const auto rows = convertRouteTargets(mergedRouteRows(field, value), actionTarget);
        if (!rows) return;
        auto args = groupBindings_.at(*group).view.actionArgs(std::nullopt);
        args.insert(field, QJsonArray::fromVariantList(*rows));
        executeGroupAction(*group, *group == FieldGroupId::Send
            ? QStringLiteral("replace_field_group_sends") : QStringLiteral("replace_field_group_sidechains"), std::move(args));
        return;
    }
    auto args = groupArgs.value_or(groupBindings_.at(*group).view.actionArgs(fieldEditScope(field)));
    if (*group == FieldGroupId::MediaLoading) {
        args.insert(QStringLiteral("field"), field);
        args.insert(QStringLiteral("value"), value.toBool());
        executeGroupAction(*group, QStringLiteral("set_field_group_field"), std::move(args));
        return;
    }
    if (*group == FieldGroupId::Conversion) {
        const auto ref = referenceActionValue(value);
        if (!ref) return;
        args.insert(QStringLiteral("field"), QStringLiteral("settingsRef"));
        args.insert(QStringLiteral("value"), *ref);
        executeGroupAction(*group, QStringLiteral("set_field_group_field"), std::move(args));
        return;
    }
    const auto* property = PlayablePropertyAuthoringV1::fieldByName(field);
    if (!property) return;
    args.insert(QStringLiteral("field"), QString::fromLatin1(property->jsonKey));
    if (property->referenceRole == harkenplayableproperties::PlayablePropertyReferenceRoleV1::OutputBus
        || property->referenceRole == harkenplayableproperties::PlayablePropertyReferenceRoleV1::Attenuation) {
        const auto ref = referenceActionValue(value);
        if (!ref) return;
        args.insert(QStringLiteral("value"), *ref);
    } else {
        args.insert(QStringLiteral("value"), QJsonValue::fromVariant(value));
    }
    executeGroupAction(*group, QStringLiteral("set_field_group_field"), std::move(args));
}

void PropertyEditorEngine::executeGroupAction(FieldGroupId group, const QString& action, QJsonObject args)
{
    auto& binding = groupBindings_.at(group);
    if (!binding.selection.empty()) {
        if (!groupContextMatches(binding.view, groupEditRevision_)) return;
        FieldGroupEditRequest request;
        request.group = group;
        const auto fieldName = args.value(QStringLiteral("field")).toString();
        if (action == QLatin1String("set_field_group_mode")) {
            request.scopes = {true, {}};
            request.operation = SetFieldGroupMode{args.value(QStringLiteral("mode")) == QLatin1String("Inherit")
                ? FieldGroupMode::Inherit : FieldGroupMode::Local};
        } else if (group == FieldGroupId::MediaLoading) {
            const auto field = fieldName == QLatin1String("stream")
                ? MediaLoadingField::Stream : MediaLoadingField::SeparateMediaFile;
            request.operation = SetMediaLoadingField{field, args.value(QStringLiteral("value")).toBool()};
        } else {
            const auto settings = QUuid(args.value(QStringLiteral("value")).toString());
            request.operation = SetConversionFieldGroup{ConversionFieldGroup{toFieldGroupGuid(settings)}};
        }
        const auto selection = binding.selection;
        cancelGroupEdits();
        PropertyEditSession::finishAllActive(true);
        auto& manager = ProjectManager::instance();
        QVector<FieldGroupDefinitionSnapshot> before, after;
        for (const auto& selected : selection) {
            request.definition = selected.definition;
            request.expectedBefore = selected.expectedBefore;
            if (!fieldName.isEmpty()) {
                const auto* item = manager.findItemByGuid(selected.definition);
                if (!item) return;
                request.scopes = fieldGroupEditScopes(PlatformLocalState::editScope(*manager.currentProject(), *item,
                    {PlatformLocalAddress::Kind::GroupField, fieldName, group, selected.canInherit}, selected.context));
            }
            const auto prepared = prepareFieldGroupEdit(*manager.currentProject(), request);
            if (!prepared.ok()) {
                groupBindings_.at(group).error = prepared.diagnostics.front().message;
                refreshFieldGroups();
                return;
            }
            if (prepared.changed) {
                before.append({selected.definition, *prepared.before});
                after.append({selected.definition, *prepared.after});
            }
        }
        const auto text = group == FieldGroupId::Conversion ? tr("Set Object Conversion") : tr("Set Media Loading");
        const bool success = commitFieldGroupSnapshots(manager, text, std::move(before), std::move(after), this);
        groupBindings_.at(group).error = success ? QString() : tr("Selected objects changed before commit");
        refreshFieldGroups();
        if (success) emit fieldGroupChanged();
        return;
    }
    cancelGroupEdits(action == QStringLiteral("set_field_group_field")
        || action == QStringLiteral("replace_field_group_sends")
        || action == QStringLiteral("replace_field_group_sidechains"));
    const auto result = ActionManager::instance().execute(action, args, ActionSource::GUI, this);
    QString error;
    if (!result.success) {
        for (const auto& diagnostic : result.data.value(QStringLiteral("diagnostics")).toArray()) {
            const auto detail = diagnostic.toObject();
            if (!error.isEmpty()) error += QLatin1Char('\n');
            error += QStringLiteral("%1 / %2: %3").arg(detail.value(QStringLiteral("scope")).toString(),
                detail.value(QStringLiteral("field")).toString(), detail.value(QStringLiteral("message")).toString());
        }
        if (error.isEmpty()) error = result.errorMessage;
    }
    groupBindings_.at(group).error = error;
    refreshFieldGroups();
    if (result.success) emit fieldGroupChanged();
}

void PropertyEditorEngine::showGroupMenu(FieldGroupId group, QWidget* parent, const QPoint& globalPosition)
{
    if (!groupBindings_.at(group).selection.empty()) return;
    refreshFieldGroups();
    auto& binding = groupBindings_.at(group);
    if (!binding.view.valid) return;
    auto* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("fieldGroupMenu_") + groupName(group));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* rebuild = menu->addAction(tr("Rebuild Local from Current Effective Values"));
    rebuild->setObjectName(QStringLiteral("rebuildLocal"));
    rebuild->setEnabled(binding.view.canInherit);
    connect(rebuild, &QAction::triggered, this,
        [this, group, view = binding.view, revision = groupEditRevision_] {
            if (!groupContextMatches(view, revision) || !view.canInherit) return;
            executeGroupAction(group, QStringLiteral("rebuild_field_group_local"), view.actionArgs(std::nullopt));
        });
    menu->popup(globalPosition);
}

}
