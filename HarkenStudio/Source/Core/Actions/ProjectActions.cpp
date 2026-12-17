
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../IPC/LegacySessionHandles.h"
#include "../ActionManager.h"
#include "../AttenuationStore.h"
#include "../AuthoringPolicy.h"
#include "../BusRouteGraph.h"
#include "../ItemTypeCatalog.h"
#include "../ItemPropertySchema.h"
#include "../ProjectManager.h"
#include "../ProjectTemplateLoader.h"
#include "../AssetPipeline/PathUtils.h"
#include "../ProjectLanguageSemantics.h"
#include "../NameValidator.h"
#include "../DetachedItemBuilder.h"
#include "../ObjectRegistry.h"
#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"
#include "../PlayablePropertyAuthoringV1.h"
#include "../FieldGroups.h"
#include "../FilterAuthoring.h"
#include "../LanguageContextService.h"
#include "../PlatformContext.h"
#include "../PlatformContextService.h"
#include "../PropertyEditSession.h"
#include "../ActionStepEditing.h"
#include "../ActionStepUtils.h"
#include "Core/Build/PackagingBridge.h"
#include "../UndoCommands.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../Components/VSpatial.h"
#include "../Components/VBus.h"
#include "../Components/VAction.h"
#include "../Components/VEffect.h"
#include "../Components/VSelection.h"
#include "../Components/VSound.h"
#include "../ContainerBehaviorSemantics.h"
#include "../GridSemantics.h"
#include "../SoundSourceEditing.h"
#include "../SoundSourceSemantics.h"
#include "../AssetPipeline/AssetRegistry.h"
#include "../Components/VVariable.h"
#include "../VariableConsumerSemantics.h"
#include "../VariableRangeEditing.h"
#include "../Components/VTrack.h"
#include "../Components/VSegment.h"
#include "../Timeline/TimelineEditing.h"
#include "../AudioEngine.h"
#include "ActionSelectors.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QThread>
#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace harken::studio {

ProjectItem* findItemByPath(ProjectItem* root, const QString& path);
ProjectItem* findItemByPathInProject(ProjectData* project, const QString& path);
ProjectItem* findItemByLegacyHandle(ProjectData* project, uint32_t handle);
uint32_t itemShortID(const ProjectItem* item);
ProjectItem* resolveItemByPathOrHandle(ProjectData* project,
                                       const QString& path,
                                       uint32_t handle);
QString buildItemFullPath(ProjectData* project, ProjectItem* item);
QString itemTypeToString(ProjectItem::Type type);
std::optional<ProjectItem::Type> stringToItemType(const QString& typeStr);
ActionResult applyBusPropertiesArgs(const QJsonObject& args, const QObject* originator);

namespace {

ActionResult resolveItemList(ProjectData* project, const QJsonArray& selectors, QList<ProjectItem*>& items)
{
    for (const auto& selector : selectors) {
        const auto selected = resolveProjectSelector(project, selector.toString());
        if (!selected.ok)
            return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
        if (!items.contains(selected.item))
            items.append(selected.item);
    }
    return {true, {}};
}

bool jsonValueAsBool(const QJsonValue& valueArg)
{
    if (valueArg.isBool()) return valueArg.toBool();
    if (valueArg.isDouble()) return valueArg.toDouble(0.0) != 0.0;
    const QString s = valueArg.toString().trimmed().toLower();
    return s == QStringLiteral("true") || s == QStringLiteral("1")
        || s == QStringLiteral("yes") || s == QStringLiteral("on");
}

bool parseFolderPath(const QString& value, QString* bucket, QString* relative)
{
    const QStringList parts = QDir::fromNativeSeparators(value).split(QLatin1Char('/'), Qt::KeepEmptyParts);
    if (!ItemTypeCatalog::bucketAllowsFolder(parts.front())) return false;
    for (const QString& part : parts) {
        if (part.trimmed() != part || part.endsWith(QLatin1Char('.'))
            || !NameValidator::validateFileName(part)) return false;
    }
    *bucket = parts.front();
    *relative = parts.mid(1).join(QLatin1Char('/'));
    return true;
}

bool claimsBusItemProperty(ProjectItem* item, const QString& propertyName)
{
    static const QSet<QString> kBusProps = {
        QStringLiteral("pan"),
        QStringLiteral("outputBusId"), QStringLiteral("outputBus"), QStringLiteral("output_bus"),
        QStringLiteral("outputBusVolume")};
    return item->comp<VBus>() != nullptr && kBusProps.contains(propertyName);
}

bool claimsAudioItemProperty(ProjectItem* item, const QString& propertyName)
{
    Q_UNUSED(item); Q_UNUSED(propertyName);
    return true;
}

bool claimsPlayableItemProperty(ProjectItem* item, const QString& propertyName)
{
    if (!item || !PlayablePropertyAuthoringV1::isDefinitionType(item->type)
        || PlayablePropertyAuthoringV1::fieldByName(propertyName) == nullptr)
        return false;
    if (item->type == ProjectItem::Type::Bus
        && propertyName == QStringLiteral("outputBusVolume"))
        return false;
    return true;
}

bool claimsFieldGroupItemProperty(const ProjectItem& item, const QString& propertyName)
{
    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type))
        return false;
    if (const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName))
        return FieldGroupForProperty(
            static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field->id)).has_value();
    return propertyName == QStringLiteral("outputBusId")
        || propertyName == QStringLiteral("outputBus")
        || propertyName == QStringLiteral("output_bus");
}

enum class PlayableLandingKind { Shared, Overlay };

struct PlayableLandingPlan
{
    PlayableLandingKind kind = PlayableLandingKind::Shared;
    QVector<ProjectPlatformId> selected;
    QString error;
};

PlayableLandingPlan parsePlayableLandingPlan(const QJsonObject& args,
                                             const QStringList& targetPlatforms)
{
    PlayableLandingPlan plan;
    if (args.contains(QStringLiteral("platforms"))) {
        plan.error = QStringLiteral("Use platform_ids for project platform references");
        return plan;
    }
    if (!args.contains(QStringLiteral("platform_ids")))
        return plan;
    const QJsonValue raw = args.value(QStringLiteral("platform_ids"));
    if (!raw.isArray()) {
        plan.error = QStringLiteral("platform_ids must be an array of platform IDs");
        return plan;
    }
    const QJsonArray names = raw.toArray();
    if (names.isEmpty()) {
        plan.error = QStringLiteral("platform_ids must not be empty");
        return plan;
    }
    QSet<ProjectPlatformId> seen;
    for (const QJsonValue& entry : names) {
        if (!entry.isString()) {
            plan.error = QStringLiteral("platform_ids entries must be strings");
            return plan;
        }
        const QString name = entry.toString();
        const ProjectPlatformId platform = QUuid::fromString(name);
        if (platform == ProjectPlatformId{}
            || ProjectPlatformSemantics::idString(platform) != name) {
            plan.error = QStringLiteral("platform_ids contains an invalid platform ID");
            return plan;
        }
        if (seen.contains(platform)) {
            plan.error = QStringLiteral("platform_ids contains a duplicate platform ID");
            return plan;
        }
        seen.insert(platform);
        plan.selected.append(platform);
    }
    if (plan.selected.isEmpty()) {
        plan.error = QStringLiteral("platform_ids must not be empty");
        return plan;
    }
    if (!selectedIsSubsetOfTargetPlatforms(plan.selected, targetPlatforms)) {
        plan.error = QStringLiteral(
            "platform_ids contains a platform outside the project platform definitions");
        return plan;
    }
    plan.kind = PlayableLandingKind::Overlay;
    return plan;
}

std::optional<PlayablePropertyStateV1> readLandingState(
    ProjectItem& owner,
    const PlayablePropertyLocatorV1& locator,
    uint8_t propertyId,
    PlatformScope scope)
{
    if (!scope)
        return PlayablePropertyAuthoringV1::readProperty(
            owner, locator, propertyId, std::nullopt);
    return PlayablePropertyAuthoringV1::readPlatformOverlay(
        owner, locator, propertyId, *scope);
}

QVector<PlatformScope> playableLandingScopes(const PlayableLandingPlan& plan)
{
    if (plan.kind == PlayableLandingKind::Shared)
        return {std::nullopt};
    QVector<PlatformScope> scopes;
    for (ProjectPlatformId platform : plan.selected)
        scopes.append(platform);
    return scopes;
}

bool applyPlayableLanding(ProjectItem& item,
                          const PlayablePropertyLocatorV1& locator,
                          uint8_t propertyId,
                          const QString& operation,
                          const QJsonValue& value,
                          PlatformScope scope)
{
    if (operation == QLatin1String("set_override"))
        return PlayablePropertyAuthoringV1::setOverride(
            item, locator, propertyId, value, scope);
    if (operation == QLatin1String("clear_override"))
        return PlayablePropertyAuthoringV1::clearOverride(
            item, locator, propertyId, scope);
    if (operation == QLatin1String("clear_platform_override")) {
        if (!scope)
            return false;
        return PlayablePropertyAuthoringV1::clearOverride(
            item, locator, propertyId, scope);
    }
    return false;
}

std::optional<PlayablePropertyLocatorV1> playableLocatorFromArgs(
    ProjectItem& item, const QJsonObject& args)
{
    const QString kind = args.value(QStringLiteral("occurrence_kind")).toString();
    if (kind.isEmpty()) return PlayablePropertyAuthoringV1::definitionLocator(item);
    const QUuid occurrenceGuid = QUuid::fromString(
        args.value(QStringLiteral("occurrence_guid")).toString());
    const QJsonValue ordinalValue = args.value(QStringLiteral("occurrence_ordinal"));
    const qint64 ordinal = ordinalValue.toInteger(-1);
    if (occurrenceGuid.isNull() || !ordinalValue.isDouble()
        || ordinal < 0 || ordinal > std::numeric_limits<uint32_t>::max())
        return std::nullopt;
    std::optional<PlayablePropertyLocatorV1> locator;
    if (kind == QLatin1String("track_clip"))
        locator = PlayablePropertyAuthoringV1::trackClipLocator(item, occurrenceGuid);
    else if (kind == QLatin1String("container_child"))
        locator = PlayablePropertyAuthoringV1::containerChildLocator(item, occurrenceGuid);
    if (!locator || locator->stableOccurrenceOrdinal != static_cast<uint32_t>(ordinal))
        return std::nullopt;
    const QString targetText = args.value(QStringLiteral("occurrence_target_guid")).toString();
    if (targetText.isEmpty()) return std::nullopt;
    const QUuid targetGuid = QUuid::fromString(targetText);
    if (targetGuid.isNull() || locator->targetGuid != targetGuid)
        return std::nullopt;
    return locator;
}

bool itemMatchesReferenceRole(
    const ProjectItem& item,
    harkenplayableproperties::PlayablePropertyReferenceRoleV1 role)
{
    using Role = harkenplayableproperties::PlayablePropertyReferenceRoleV1;
    return (role == Role::OutputBus && item.type == ProjectItem::Type::Bus)
        || (role == Role::Attenuation
            && item.type == ProjectItem::Type::Attenuation);
}

bool validatePlayableReference(
    ProjectManager& manager,
    const PlayablePropertyAuthoringV1::Field& field,
    const QJsonValue& value)
{
    using Role = harkenplayableproperties::PlayablePropertyReferenceRoleV1;
    if (field.referenceRole == Role::None) return true;
    if (!value.isString()) return false;
    harken::studio::types::ObjectId stableId{};
    if (!parseObjectIdJson(value, &stableId)) return false;
    if (harken::studio::types::IsNull(stableId)) return true;
    ProjectItem* target = manager.findItemByRuntimeStableId(stableId);
    return target && itemMatchesReferenceRole(*target, field.referenceRole);
}

bool claimsBusRoutesItemProperty(ProjectItem* item, const QString& propertyName)
{
    return item && item->type == ProjectItem::Type::Bus
        && (propertyName == QLatin1String("sends") || propertyName == QLatin1String("sidechains"));
}

bool claimsStepsItemProperty(ProjectItem* item, const QString& propertyName)
{
    return propertyName == QStringLiteral("steps")
        && item->type == ProjectItem::Type::Action;
}

TimelineValidation validateAuthoredReference(ProjectManager* manager,
                                             const ProjectItem* item)
{
    if (!item) return TimelineValidation::success();
    return AuthoringPolicy::validateNewSubtree(*item, nullptr,
        [manager](const QUuid& guid) { return manager->findItemByGuid(guid); });
}


}

ActionResult handleBusRoutesItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                         const QString& propertyName, const QJsonObject& args,
                                         const QObject* originator)
{
    if (args.contains(QStringLiteral("platform_ids")) || (args.contains(QStringLiteral("override_operation"))
            && args.value(QStringLiteral("override_operation")) != QJsonValue(QStringLiteral("set_override"))))
        return {false, {}, "INVALID_ARGS", "Rows are shared by every platform; platform values live inside each row"};
    const bool sidechain = propertyName == QLatin1String("sidechains");
    const auto before = captureBusSendState(*item);
    auto after = *before;
    const auto rawValue = args.value(QStringLiteral("value"));
    if (!rawValue.isArray())
        return {false, {}, "INVALID_ARGS", QStringLiteral("'value' must be a complete array of %1 rows").arg(propertyName)};
    QJsonArray normalizedRows;
    for (const QJsonValue& entry : rawValue.toArray()) {
        if (!entry.isObject()) {
            normalizedRows.append(entry);
            continue;
        }
        QJsonObject row = entry.toObject();
        const QJsonValue targetVal = row.value(QStringLiteral("targetBusID"));
        if (targetVal.isDouble()) {
            const double num = targetVal.toDouble(-1.0);
            if (std::isfinite(num) && std::trunc(num) == num && num > 0.0
                && num <= static_cast<double>(std::numeric_limits<uint32_t>::max())) {
                const auto handle = static_cast<uint32_t>(num);
                const ProjectItem* targetBus = LegacySessionHandles::findBus(
                    projectManager->currentProject(), handle);
                if (targetBus)
                    row[QStringLiteral("targetBusID")] = targetBus->guid().toString(QUuid::WithoutBraces);
            }
        }
        normalizedRows.append(row);
    }
    if (!VMixNode::routesFromVariant(normalizedRows.toVariantList(), sidechain,
                                     sidechain ? after.sidechains : after.sends))
        return {false, {}, "INVALID_ARGS", QStringLiteral("'value' must be a complete array of %1 rows").arg(propertyName)};
    if (const auto error = validateBusRouting(*projectManager->currentProject(), {after}); !error.isEmpty())
        return {false, {}, "INVALID_ARGS", error};
    PropertyEditSession::cancelActiveFor(item, propertyName);
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{{QStringLiteral("property"), propertyName},
                              {QStringLiteral("value"), VMixNode::routesToVariant(
                                   sidechain ? after.sidechains : after.sends, sidechain).toJsonArray()}};
    if (after == *before) return result;
    auto apply = [propertyName](const BusSendState& state, const QObject* origin) {
        auto& manager = ProjectManager::instance();
        auto* target = manager.findItemByGuid(state.bus);
        if (!target || !restoreBusSendState(*target, state)) return;
        target->markDirty();
        manager.applyBusRuntimeState(target);
        emit manager.busChanged(target->guid(), propertyName, origin);
    };
    apply(after, originator);
    result.undoFn = [apply, state = *before]() { apply(state, nullptr); };
    result.redoFn = [apply, after]() { apply(after, nullptr); };
    result.undoText = sidechain ? QObject::tr("Edit Sidechains") : QObject::tr("Edit Sends");
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

void applyStepsList(const QUuid& actionGuid, const std::vector<VActionStep>& target)
{
    auto& pm = ProjectManager::instance();
    ProjectData* project = pm.currentProject();
    if (!project) return;
    ProjectItem* item = project->registry().item(actionGuid);
    if (!item || item->type != ProjectItem::Type::Action) return;

    item->compOrCreate<VAction>()->steps = target;
    item->markDirty();
    ProjectManager::resyncItemToRuntime(item);
    emit pm.itemPropertyChanged(item, QStringLiteral("steps"));
}

ActionResult handleStepsItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                     const QString& propertyName, const QJsonObject& args,
                                     const QObject* originator)
{
    Q_UNUSED(originator);

    const QJsonValue value = args.value(QStringLiteral("value"));
    if (!value.isArray())
        return {false, {}, "INVALID_ARGS",
                QStringLiteral("Property 'steps' value must be a JSON array")};

    auto* action = item->compOrCreate<VAction>();
    const std::vector<VActionStep> oldSteps = action->steps;
    ProjectData* project = projectManager ? projectManager->currentProject() : nullptr;
    const harken::studio::EditorUtils::ActionTargetLookup lookup = project
        ? harken::studio::EditorUtils::makeProjectTargetLookup(*project)
        : harken::studio::EditorUtils::ActionTargetLookup{};

    QJsonArray normalizedArray;
    const QJsonArray rawArray = value.toArray();
    for (qsizetype i = 0; i < rawArray.size(); ++i) {
        if (!rawArray.at(i).isObject()) {
            normalizedArray.append(rawArray.at(i));
            continue;
        }
        QJsonObject obj = rawArray.at(i).toObject();
        const auto parsedType = VActionStep::typeFromString(
            obj.value(QStringLiteral("type")).toString());
        if (!obj.contains(QStringLiteral("targetGuid"))) {
            if (obj.contains(QStringLiteral("targetObjectID"))) {
                const QJsonValue rawId = obj.value(QStringLiteral("targetObjectID"));
                if (!rawId.isDouble()) {
                    return {false, {}, "INVALID_ARGS",
                            QStringLiteral("Action step %1 has an invalid targetObjectID").arg(i)};
                }
                const double num = rawId.toDouble();
                if (!std::isfinite(num) || std::trunc(num) != num || num < 0.0
                    || num > static_cast<double>(UINT32_MAX)) {
                    return {false, {}, "INVALID_ARGS",
                            QStringLiteral("Action step %1 has an invalid targetObjectID").arg(i)};
                }
                const uint32_t objId = static_cast<uint32_t>(num);
                if (objId != 0 && project) {
                    const QUuid resolved = LegacySessionHandles::guidForHandle(project, objId);
                    if (!resolved.isNull())
                        obj[QStringLiteral("targetGuid")] = resolved.toString(QUuid::WithoutBraces);
                }
            }
            if (!obj.contains(QStringLiteral("targetGuid"))
                && obj.contains(QStringLiteral("targetName"))) {
                const QJsonValue rawName = obj.value(QStringLiteral("targetName"));
                if (!rawName.isString()) {
                    return {false, {}, "INVALID_ARGS",
                            QStringLiteral("Action step %1 has an invalid targetName").arg(i)};
                }
                const QString name = rawName.toString();
                if (!name.isEmpty() && parsedType && project) {
                    const auto res = harken::studio::EditorUtils::resolveActionStepTargetByName(
                        *parsedType, name, lookup, item->guid());
                    if (res.state == harken::studio::EditorUtils::ActionTargetState::Resolved)
                        obj[QStringLiteral("targetGuid")] = res.guid.toString(QUuid::WithoutBraces);
                }
            }
        }
        obj.remove(QStringLiteral("targetObjectID"));
        obj.remove(QStringLiteral("targetName"));

        if (obj.value(QStringLiteral("quantize")).isObject()) {
            QJsonObject quantize = obj.value(QStringLiteral("quantize")).toObject();
            if (!quantize.contains(QStringLiteral("referenceGuid"))) {
                if (quantize.contains(QStringLiteral("referenceObjectID"))) {
                    const QJsonValue rawId = quantize.value(QStringLiteral("referenceObjectID"));
                    if (!rawId.isDouble()) {
                        return {false, {}, "INVALID_ARGS",
                                QStringLiteral("Action step %1 has an invalid quantize referenceObjectID").arg(i)};
                    }
                    const double num = rawId.toDouble();
                    if (!std::isfinite(num) || std::trunc(num) != num || num < 0.0
                        || num > static_cast<double>(UINT32_MAX)) {
                        return {false, {}, "INVALID_ARGS",
                                QStringLiteral("Action step %1 has an invalid quantize referenceObjectID").arg(i)};
                    }
                    const uint32_t objId = static_cast<uint32_t>(num);
                    if (objId != 0 && project) {
                        const QUuid resolved = LegacySessionHandles::guidForHandle(project, objId);
                        if (!resolved.isNull())
                            quantize[QStringLiteral("referenceGuid")] =
                                resolved.toString(QUuid::WithoutBraces);
                    }
                }
                if (!quantize.contains(QStringLiteral("referenceGuid"))
                    && quantize.contains(QStringLiteral("referenceName"))) {
                    const QJsonValue rawName = quantize.value(QStringLiteral("referenceName"));
                    if (!rawName.isString()) {
                        return {false, {}, "INVALID_ARGS",
                                QStringLiteral("Action step %1 has an invalid quantize referenceName").arg(i)};
                    }
                    const QString name = rawName.toString();
                    if (!name.isEmpty() && project) {
                        const auto res = harken::studio::EditorUtils::resolveActionStepTargetByName(
                            VActionStep::Type::Play, name, lookup);
                        if (res.state == harken::studio::EditorUtils::ActionTargetState::Resolved)
                            quantize[QStringLiteral("referenceGuid")] =
                                res.guid.toString(QUuid::WithoutBraces);
                    }
                }
            }
            quantize.remove(QStringLiteral("referenceObjectID"));
            quantize.remove(QStringLiteral("referenceName"));
            obj[QStringLiteral("quantize")] = quantize;
        }
        normalizedArray.append(obj);
    }

    QString parseError;
    auto parsedSteps = ActionStepEditing::checkedStepsFromJson(normalizedArray, &parseError);
    if (!parsedSteps)
        return {false, {}, "INVALID_ARGS", parseError};
    std::vector<VActionStep> newSteps = std::move(*parsedSteps);
    const QJsonArray oldJson = ActionStepEditing::stepsToJson(oldSteps);
    const QJsonArray requestedJson = ActionStepEditing::stepsToJson(newSteps);
    std::vector<bool> retainedSteps(oldSteps.size(), false);
    auto authoredAction = DetachedItemBuilder::create(
        ProjectItem::Type::Action, item->name(), item->guid());
    auto* authoredSteps = authoredAction->compOrCreate<VAction>();

    if (project)
    {
        for (size_t index = 0; index < newSteps.size(); ++index)
        {
            VActionStep& step = newSteps[index];
            size_t retainedIndex = 0;
            for (; retainedIndex < oldSteps.size(); ++retainedIndex)
                if (!retainedSteps[retainedIndex]
                    && oldJson.at(static_cast<qsizetype>(retainedIndex))
                        == requestedJson.at(static_cast<qsizetype>(index)))
                    break;
            if (retainedIndex < oldSteps.size()) {
                retainedSteps[retainedIndex] = true;
                step = oldSteps[retainedIndex];
                continue;
            }

            const auto resolution = harken::studio::EditorUtils::resolveActionStepTarget(
                step.type, step.targetGuid, lookup, item->guid());
            const harken::studio::EditorUtils::ActionTargetRecord* resolvedTarget =
                resolution.state == harken::studio::EditorUtils::ActionTargetState::Resolved
                    ? lookup.findByGuid(resolution.guid) : nullptr;
            if (!resolvedTarget && !step.targetGuid.isNull()) {
                const harken::studio::EditorUtils::ActionTargetRecord* target =
                    lookup.findByGuid(step.targetGuid);
                if (target && !harken::studio::EditorUtils::canActionStepReferenceObject(
                                  step.type, target->type, target->guid, item->guid())) {
                    return {false, {}, "INVALID_TARGET",
                            QStringLiteral("Action step %1 target '%2' is not valid for its step type")
                                .arg(index).arg(target->name)};
                }
            }
            if (resolvedTarget) {
                step.targetGuid = resolvedTarget->guid;
                if (step.type == VActionStep::Type::SetVariable) {
                    ProjectItem* variable = project->registry().item(resolvedTarget->guid);
                    const VVariable* declaration = variable
                        ? variable->comp<VVariable>() : nullptr;
                    if (!declaration)
                        return {false, {}, "INVALID_TARGET",
                                QStringLiteral("Action step %1 Set Variable target has no Variable declaration")
                                    .arg(index)};
                    if (!std::isfinite(step.value) ||
                        step.value < declaration->rangeMin ||
                        step.value > declaration->rangeMax ||
                        (declaration->kind == VariableKind::Step &&
                         (step.value < -16777216.0f ||
                          step.value > 16777216.0f ||
                          step.value != std::floor(step.value)))) {
                        return {false, {}, "INVALID_VALUE",
                                QStringLiteral("Action step %1 Set Variable is not a legal value for its Variable declaration")
                                    .arg(index)};
                    }
                }
            }

            const auto* catalogEntry =
                harken::studio::EditorUtils::actionStepCatalogEntry(step.type);
            const bool supportsQuantize =
                catalogEntry && catalogEntry->supportsQuantize;
            if (supportsQuantize && !step.quantize.referenceGuid.isNull()) {
                const harken::studio::EditorUtils::ActionTargetRecord* reference =
                    lookup.findByGuid(step.quantize.referenceGuid);
                if (reference && !ItemTypeCatalog::isContentObject(reference->type)) {
                    return {false, {}, "INVALID_TARGET",
                            QStringLiteral("Action step %1 quantize reference '%2' is not a content object")
                                .arg(index).arg(reference->name)};
                }
            }
            authoredSteps->steps.push_back(step);
        }
        const QString cycle = harken::studio::EditorUtils::postActionCycleError(
            item->guid(), newSteps, lookup);
        if (!cycle.isEmpty())
            return {false, {}, "POST_ACTION_CYCLE", cycle};
    }

    const auto authoring = validateAuthoredReference(projectManager, authoredAction.get());
    if (!authoring)
        return {false, {}, "AUTHORING_RESTRICTED", authoring.message};
    const QJsonArray newJson = ActionStepEditing::stepsToJson(newSteps);

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, item))},
        {"property", propertyName},
        {"value", newJson}
    };

    if (oldJson == newJson)
        return r;

    const QUuid actionGuid = item->guid();
    applyStepsList(actionGuid, newSteps);

    r.undoFn = [actionGuid, oldSteps]() { applyStepsList(actionGuid, oldSteps); };
    r.redoFn = [actionGuid, newSteps]() { applyStepsList(actionGuid, newSteps); };
    r.undoText = QObject::tr("Edit Steps");
    r.authoringWriteSet = QSet<QUuid>{actionGuid};
    return r;
}

ActionResult handleBusItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                   const QString& propertyName, const QJsonObject& args,
                                   const QObject* originator)
{
    if (propertyName == QStringLiteral("outputBusId")
        || propertyName == QStringLiteral("outputBus")
        || propertyName == QStringLiteral("output_bus")) {
        return {false, {}, "BUS_OUTPUT_READONLY",
                QString("Output of bus '%1' derives from its parent bus; use move_item instead")
                    .arg(item->name())};
    }
    if (propertyName == QStringLiteral("outputBusVolume")
        && (args.contains(QStringLiteral("platform_ids"))
            || args.contains(QStringLiteral("override_operation"))))
        return handlePlayableItemProperty(projectManager, item, propertyName, args, originator);
    QJsonObject busArgs;
    busArgs.insert(QStringLiteral("bus_id"),
                   static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item)));
    QJsonValue value = args.value(QStringLiteral("value"));
    if (propertyName == QStringLiteral("outputBusVolume")
        && (value.isUndefined() || value.isNull()))
        value = 0.0;
    busArgs.insert(propertyName, value);
    return applyBusPropertiesArgs(busArgs, originator);
}

ActionResult handlePlayableItemProperty(ProjectManager* projectManager,
                                        ProjectItem* item,
                                        const QString& propertyName,
                                        const QJsonObject& args,
                                        const QObject* originator)
{
    const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
    if (!projectManager || !item || !field)
        return {false, {}, "UNKNOWN_PROPERTY", "Playable property is unavailable"};
    if (!PlayablePropertyAuthoringV1::isEditorExposed(field->id))
        return {false, {}, "UNKNOWN_PROPERTY", "Playable property is unavailable"};
    const auto locator = playableLocatorFromArgs(*item, args);
    if (!locator)
        return {false, {}, "INVALID_ARGS", "Playable property occurrence identity is invalid"};
    if (locator->kind != PlayablePropertyTargetKindV1::Definition)
        return {false, {}, "UNKNOWN_PROPERTY", "Playback properties belong to the child object"};
    const QString operation = args.value(QStringLiteral("override_operation"))
        .toString(QStringLiteral("set_override"));
    if (operation != QLatin1String("set_override")
        && operation != QLatin1String("clear_override")
        && operation != QLatin1String("clear_platform_override"))
        return {false, {}, "INVALID_ARGS", "Unknown playable property operation"};
    const PlayableLandingPlan plan = parsePlayableLandingPlan(
        args, projectManager->getTargetPlatforms());
    if (!plan.error.isEmpty())
        return {false, {}, "INVALID_ARGS", plan.error};
    const bool sharedComponent = PlayablePropertyAuthoringV1::isComponentStored(field->id);
    if (sharedComponent && args.contains(QStringLiteral("platform_ids")))
        return {false, {}, "INVALID_ARGS", "Spatialization Mix is shared across platforms"};
    if (operation == QLatin1String("clear_platform_override")
        && !args.contains(QStringLiteral("platform_ids")))
        return {false, {}, "INVALID_ARGS",
                "clear_platform_override requires platform_ids"};
    if (operation == QLatin1String("clear_override")
        || operation == QLatin1String("clear_platform_override"))
        PropertyEditSession::cancelActiveFor(
            item, *locator, field->id);
    QJsonValue value;
    if (operation == QLatin1String("set_override")) {
        if (!args.contains(QStringLiteral("value")))
            return {false, {}, "INVALID_ARGS", "Set Override requires a value"};
        value = args.value(QStringLiteral("value"));
        if (!validatePlayableReference(*projectManager, *field, value))
            return {false, {}, "INVALID_ARGS", "Playable property reference is invalid"};
    }

    const QVector<PlatformScope> scopes = sharedComponent
        ? QVector<PlatformScope>{std::nullopt} : playableLandingScopes(plan);
    if (scopes.isEmpty())
        return {false, {}, "INVALID_ARGS", "Playable property landing is empty"};

    struct ScopeSnapshot {
        PlatformScope scope;
        PlayablePropertyStateV1 oldState;
        PlayablePropertyStateV1 newState;
    };
    std::vector<ScopeSnapshot> snapshots;
    snapshots.reserve(static_cast<size_t>(scopes.size()));
    for (const PlatformScope& scope : scopes) {
        const auto oldState = readLandingState(
            *item, *locator, field->id, scope);
        if (!oldState)
            return {false, {}, "INVALID_ARGS", "Playable property target is unavailable"};
        snapshots.push_back({scope, *oldState, {}});
    }

    auto restoreSnapshots = [item, locator, propertyId = field->id](
                                const std::vector<ScopeSnapshot>& snaps) {
        for (auto it = snaps.rbegin(); it != snaps.rend(); ++it)
            PlayablePropertyAuthoringV1::restoreProperty(
                *item, *locator, propertyId, it->oldState, it->scope);
    };

    for (ScopeSnapshot& snap : snapshots) {
        if (!applyPlayableLanding(*item, *locator, field->id, operation, value,
                                  snap.scope)) {
            restoreSnapshots(snapshots);
            return {false, {}, "INVALID_ARGS",
                    "Playable property value has invalid wire type"};
        }
        const auto newState = readLandingState(
            *item, *locator, field->id, snap.scope);
        if (!newState) {
            restoreSnapshots(snapshots);
            return {false, {}, "SET_PROPERTY_FAILED",
                    "Playable property state is unavailable"};
        }
        snap.newState = *newState;
    }

    bool changed = false;
    for (const ScopeSnapshot& snap : snapshots) {
        if (snap.oldState != snap.newState) {
            changed = true;
            break;
        }
    }
    const auto& reportState = snapshots.front().newState;
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{
        {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {QStringLiteral("property"), QString::fromLatin1(field->fieldName)},
        {QStringLiteral("override_operation"), operation},
        {QStringLiteral("value"), reportState.value},
        {QStringLiteral("present"), reportState.present}};
    if (!changed)
        return result;

    auto publish = [fieldName = QString::fromLatin1(field->fieldName),
                    propertyId = field->id, originator](
                       ProjectItem* target) {
        target->markDirty();
        if (target->type == ProjectItem::Type::Bus) {
            auto& pm = ProjectManager::instance();
            pm.pushBusPropertyLive(target, fieldName);
            emit pm.busChanged(target->guid(), fieldName, originator);
        } else {
            ProjectManager::syncPlayablePropertyToRuntime(target, propertyId);
            emit ProjectManager::instance().itemPropertyChanged(
                target, fieldName, originator);
        }
    };
    publish(item);

    const QUuid ownerGuid = item->guid();
    const uint8_t propertyId = field->id;
    auto restoreAll = [ownerGuid, locator = *locator, propertyId](
                          const std::vector<ScopeSnapshot>& snaps, bool toOld) {
        ProjectItem* owner = ProjectManager::instance().findItemByGuid(ownerGuid);
        if (!owner)
            return;
        for (auto it = snaps.rbegin(); it != snaps.rend(); ++it) {
            const PlayablePropertyStateV1& state =
                toOld ? it->oldState : it->newState;
            if (!PlayablePropertyAuthoringV1::restoreProperty(
                    *owner, locator, propertyId, state, it->scope))
                return;
        }
        owner->markDirty();
        const auto* restoredField = PlayablePropertyAuthoringV1::fieldById(propertyId);
        const QString fieldName = restoredField
            ? QString::fromLatin1(restoredField->fieldName) : QString();
        if (owner->type == ProjectItem::Type::Bus) {
            auto& pm = ProjectManager::instance();
            pm.pushBusPropertyLive(owner, fieldName);
            emit pm.busChanged(owner->guid(), fieldName);
        } else {
            ProjectManager::syncPlayablePropertyToRuntime(owner, propertyId);
            if (restoredField)
                emit ProjectManager::instance().itemPropertyChanged(owner, fieldName);
        }
    };
    result.undoFn = [restoreAll, snapshots]() { restoreAll(snapshots, true); };
    result.redoFn = [restoreAll, snapshots]() { restoreAll(snapshots, false); };
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    result.undoText = operation == QLatin1String("set_override")
        ? QObject::tr("Set Property Override")
        : QObject::tr("Clear Property Override");
    return result;
}

ActionResult handleAudioItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                     const QString& propertyName, const QJsonObject& args,
                                     const QObject* originator)
{
    const QJsonValue valueArg = args["value"];
    const double value = valueArg.toDouble(0.0);

    auto* audio = item->comp<VAudio>();
    auto* mix = item->comp<VMixNode>();
    auto* spatial = item->comp<VSpatial>();
    static const QSet<QString> kMixBackedProps = {
        QStringLiteral("volume"), QStringLiteral("pitch"),
        QStringLiteral("outputBusId"), QStringLiteral("outputBus"),
        QStringLiteral("output_bus"), QStringLiteral("outputBusVolume")};
    static const QSet<QString> kSpatialBackedProps = {
        QStringLiteral("spatializationMix"),
        QStringLiteral("attenuationDistanceScaling"),
        QStringLiteral("is3DEnabled")};
    const bool needsMix = kMixBackedProps.contains(propertyName);
    const bool needsSpatial = kSpatialBackedProps.contains(propertyName);
    if ((needsMix && !mix) || (needsSpatial && !spatial)
        || (!needsMix && !needsSpatial && !audio))
        return {false, {}, "UNKNOWN_PROPERTY",
                QString("Property '%1' not applicable to '%2'")
                    .arg(propertyName, item->name())};

    QVariant undoOldValue;
    QVariant undoNewValue;
    bool undoTracked = false;
    bool applied = false;

    if (propertyName == QStringLiteral("loopCount")) {
        const QJsonValue loopValue = args["value"];
        const double raw = loopValue.toDouble(-1.0);
        if (!loopValue.isDouble() || !std::isfinite(raw) || raw != std::trunc(raw)
            || raw < 0.0 || raw > std::numeric_limits<uint32_t>::max())
            return {false, {}, "INVALID_ARGS", "loopCount must be an unsigned 32-bit integer"};
        undoOldValue = QVariant::fromValue(static_cast<qulonglong>(audio->loopCount));
        undoNewValue = QVariant::fromValue(static_cast<qulonglong>(raw));
        applied = projectManager->writeAudioPropertySilent(item, propertyName, undoNewValue);
        undoTracked = true;
    } else if (propertyName == "volume") {
        undoOldValue = mix->volume; undoNewValue = static_cast<float>(value);
        applied = projectManager->writeAudioPropertySilent(item, propertyName, static_cast<float>(value));
        undoTracked = true;
    } else if (propertyName == "pitch") {
        undoOldValue = mix->pitch; undoNewValue = static_cast<float>(value);
        applied = projectManager->writeAudioPropertySilent(item, propertyName, static_cast<float>(value));
        undoTracked = true;
    } else if (propertyName == "spatializationMix") {
        undoOldValue = spatial->spatializationMix; undoNewValue = static_cast<float>(value);
        applied = projectManager->writeAudioPropertySilent(item, propertyName, static_cast<float>(value));
        undoTracked = true;
    } else if (propertyName == "attenuationDistanceScaling") {
        float ads = qBound(0.01f, static_cast<float>(value), 100.0f);
        undoOldValue = spatial->attenuationDistanceScaling; undoNewValue = ads;
        applied = projectManager->writeAudioPropertySilent(item, propertyName, ads);
        undoTracked = true;
    } else if (propertyName == "is3DEnabled") {
        bool on = jsonValueAsBool(valueArg);
        undoOldValue = spatial->is3DEnabled; undoNewValue = on;
        applied = projectManager->writeAudioPropertySilent(item, propertyName, on);
        undoTracked = true;
    } else if (propertyName == "outputBusId" || propertyName == "outputBus" || propertyName == "output_bus") {
        QUuid newBusGuid;
        if (valueArg.isString()) {
            newBusGuid = QUuid::fromString(valueArg.toString());
        } else if (valueArg.isDouble()) {
            const uint32_t handle = static_cast<uint32_t>(value);
            if (handle != 0) {
                const ProjectItem* target = LegacySessionHandles::findBus(
                    projectManager->currentProject(), handle);
                if (!target)
                    return {false, {}, "OUTPUT_BUS_REJECTED",
                            QString("Output bus %1 -> %2 rejected: unknown bus or send conflict")
                                .arg(item->name()).arg(handle)};
                newBusGuid = target->guid();
            }
        }
        if (!newBusGuid.isNull() && !projectManager->outputBusSelectable(item->guid(), newBusGuid))
            return {false, {}, "OUTPUT_BUS_REJECTED",
                    QString("Output bus %1 -> %2 rejected: unknown bus or send conflict")
                        .arg(item->name(), newBusGuid.toString(QUuid::WithoutBraces))};
        undoOldValue = mix->outputBusGuid.isNull() ? QString() : mix->outputBusGuid.toString(QUuid::WithoutBraces);
        undoNewValue = newBusGuid.isNull() ? QString() : newBusGuid.toString(QUuid::WithoutBraces);
        applied = projectManager->writeAudioPropertySilent(item, propertyName, undoNewValue);
        undoTracked = true;
    } else if (propertyName == "outputBusVolume") {
        undoOldValue = mix->outputBusVolume; undoNewValue = static_cast<float>(value);
        applied = projectManager->writeAudioPropertySilent(item, propertyName, static_cast<float>(value));
        undoTracked = true;
    } else {
        return {false, {}, "UNKNOWN_PROPERTY",
                QString("Unknown property '%1'").arg(propertyName)};
    }

    if (!applied)
        return {false, {}, "SET_PROPERTY_FAILED",
                QString("Failed to set '%1' on '%2'").arg(propertyName, item->name())};

    ProjectManager::resyncItemToRuntime(item);

    projectManager->pushAudioPropertyLive(item, propertyName);

    item->markDirty();
    emit projectManager->itemPropertyChanged(item, propertyName, originator);

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {"property", propertyName},
        {"value", args["value"]}
    };

    if (undoTracked) {
        auto applyFn = [propertyName, projectManager](ProjectItem* pi, const QVariant& val) {
            projectManager->writeAudioPropertySilent(pi, propertyName, val);
            ProjectManager::resyncItemToRuntime(pi);
            pi->markDirty();
            emit ProjectManager::instance().itemPropertyChanged(pi, propertyName);
        };
        const QUuid itemGuid = item->guid();
        r.undoFn = [applyFn, itemGuid, undoOldValue]() {
            auto* pi = ProjectManager::instance().findItemByGuid(itemGuid);
            if (!pi) return;
            applyFn(pi, undoOldValue);
        };
        r.redoFn = [applyFn, itemGuid, undoNewValue]() {
            auto* pi = ProjectManager::instance().findItemByGuid(itemGuid);
            if (!pi) return;
            applyFn(pi, undoNewValue);
        };
        r.undoText = QString("Set %1").arg(propertyName);
    }

    r.authoringWriteSet = QSet<QUuid>{item->guid()};
    return r;
}

bool claimsFilterItemProperty(ProjectItem* item, const QString& propertyName)
{
    return item->comp<VMixNode>() && FilterAuthoring::isField(propertyName);
}

ActionResult handleFilterItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                      const QString& propertyName, const QJsonObject& args,
                                      const QObject* originator)
{
    if (!args.value(QStringLiteral("occurrence_kind")).toString().isEmpty())
        return {false, {}, "UNKNOWN_PROPERTY", "Playback properties belong to the child object"};
    const QString operation = args.value(QStringLiteral("override_operation"))
        .toString(QStringLiteral("set_override"));
    if (operation != QLatin1String("set_override")
        && operation != QLatin1String("clear_override")
        && operation != QLatin1String("clear_platform_override"))
        return {false, {}, "INVALID_ARGS", "Unknown filter property operation"};
    const auto plan = parsePlayableLandingPlan(args, projectManager->getTargetPlatforms());
    if (!plan.error.isEmpty()) return {false, {}, "INVALID_ARGS", plan.error};
    if (operation == QLatin1String("clear_platform_override")
        && !args.contains(QStringLiteral("platform_ids")))
        return {false, {}, "INVALID_ARGS", "clear_platform_override requires platform_ids"};
    if (operation != QLatin1String("set_override"))
        PropertyEditSession::cancelActiveFor(item, propertyName);
    if (FilterSemantics::fieldInfo(propertyName) && plan.kind == PlayableLandingKind::Overlay
        && operation != QLatin1String("set_override"))
        return {false, {}, "INVALID_ARGS",
                "Filter platform overrides cover the whole filter; clear the platform override of 'filter' instead"};
    const auto scopes = playableLandingScopes(plan);
    struct Snapshot {
        PlatformScope scope;
        QString field;
        PlayablePropertyStateV1 before;
        PlayablePropertyStateV1 after;
    };
    std::vector<Snapshot> snapshots;
    for (const auto& scope : scopes) {
        const QString field = scope ? QStringLiteral("filter") : propertyName;
        const auto before = FilterAuthoring::readProperty(*item, field, scope, true);
        if (!before) return {false, {}, "INVALID_ARGS", "Filter property target is unavailable"};
        snapshots.push_back({scope, field, *before, {}});
    }
    for (auto& snapshot : snapshots) {
        const bool applied = operation == QLatin1String("set_override")
            ? FilterAuthoring::setOverride(*item, propertyName, args.value(QStringLiteral("value")), snapshot.scope)
            : FilterAuthoring::clearOverride(*item, snapshot.field, snapshot.scope);
        if (!applied) {
            for (auto it = snapshots.rbegin(); it != snapshots.rend(); ++it)
                FilterAuthoring::restoreProperty(*item, it->field, it->before, it->scope);
            return {false, {}, "INVALID_ARGS", "Filter value has an invalid type or range"};
        }
        snapshot.after = *FilterAuthoring::readProperty(*item, snapshot.field, snapshot.scope, true);
    }
    const auto reported = *FilterAuthoring::readProperty(*item, propertyName, scopes.front(), true);
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{
        {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {QStringLiteral("property"), propertyName},
        {QStringLiteral("override_operation"), operation},
        {QStringLiteral("value"), reported.value},
        {QStringLiteral("present"), reported.present}};
    if (std::all_of(snapshots.begin(), snapshots.end(), [](const Snapshot& snapshot) {
            return snapshot.before == snapshot.after;
        })) return result;
    item->markDirty();
    emit projectManager->itemPropertyChanged(item, propertyName, originator);
    const auto restore = [guid = item->guid(), propertyName, snapshots](bool before) {
        auto& manager = ProjectManager::instance();
        auto* target = manager.findItemByGuid(guid);
        if (!target) return;
        for (auto it = snapshots.rbegin(); it != snapshots.rend(); ++it)
            FilterAuthoring::restoreProperty(*target, it->field, before ? it->before : it->after, it->scope);
        target->markDirty();
        emit manager.itemPropertyChanged(target, propertyName);
    };
    result.undoFn = [restore]() { restore(true); };
    result.redoFn = [restore]() { restore(false); };
    result.undoText = operation == QLatin1String("set_override")
        ? QObject::tr("Set Property Override") : QObject::tr("Clear Property Override");
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

bool claimsSoundItemProperty(ProjectItem* item, const QString& propertyName)
{
    return item->type == ProjectItem::Type::Sound
        && (propertyName == QStringLiteral("sources")
            || propertyName == QStringLiteral("scheduleOffsetSec")
            || propertyName == QStringLiteral("distinguishLanguage"));
}

struct SoundAuthoringState
{
    SoundSources sources;
    double scheduleOffsetSec = 0.0;
    bool distinguishLanguage = false;
};

SoundAuthoringState captureSoundAuthoringState(const VSound& sound)
{
    return {sound.sources, sound.scheduleOffsetSec, sound.distinguishLanguage};
}

void applySoundAuthoringState(const QUuid& itemGuid, const SoundAuthoringState& state,
                              const QString& propertyName,
                              const QObject* originator = nullptr)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(itemGuid);
    auto* sound = item ? item->comp<VSound>() : nullptr;
    if (!sound) return;
    sound->sources = state.sources;
    for (auto* set : SoundSourceSemantics::sourceSets(sound->sources))
        for (auto& source : set->entries)
            SoundSourceSemantics::clampFadesToAsset(
                source, AssetRegistry::instance().getAsset(source.sourceId));
    sound->scheduleOffsetSec = state.scheduleOffsetSec;
    sound->distinguishLanguage = state.distinguishLanguage;
    SoundSourceEditing::syncActiveProjection(
        *item, PlatformContextService::instance().context().primary,
        SoundSourceEditing::previewLanguage(
            *item, LanguageContextService::instance().language()));
    item->markDirty();
    emit manager.itemPropertyChanged(item, propertyName, originator);
    ProjectManager::resyncItemToRuntime(item);
}

void applySoundSourceNames(const QUuid& itemGuid, const SoundSources& sources,
                           const QObject* originator = nullptr)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(itemGuid);
    auto* sound = item ? item->comp<VSound>() : nullptr;
    if (!sound) return;
    for (const auto* set : SoundSourceSemantics::sourceSets(sources))
        for (const auto& source : set->entries)
            if (auto* entry = SoundSourceSemantics::findEntry(sound->sources, source.entryId))
                entry->name = source.name;
    item->markDirty();
    emit manager.itemPropertyChanged(item, QStringLiteral("sourceName"), originator);
}

ActionResult handleSoundItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                     const QString& propertyName,
                                     const QJsonObject& args,
                                     const QObject* originator)
{
    auto* sound = item->comp<VSound>();
    if (!sound)
        return {false, {}, "UNKNOWN_PROPERTY", "Sound component is unavailable"};
    const SoundAuthoringState oldState = captureSoundAuthoringState(*sound);
    SoundAuthoringState newState = oldState;
    QJsonValue canonicalValue;
    bool namesOnly = false;
    if (propertyName == QStringLiteral("scheduleOffsetSec")) {
        const QJsonValue value = args.value(QStringLiteral("value"));
        if (!value.isDouble() || !std::isfinite(value.toDouble())
            || value.toDouble() < 0.0)
            return {false, {}, "INVALID_ARGS",
                    "scheduleOffsetSec must be a finite non-negative number"};
        newState.scheduleOffsetSec = value.toDouble();
        canonicalValue = newState.scheduleOffsetSec;
    } else if (propertyName == QStringLiteral("distinguishLanguage")) {
        const QJsonValue value = args.value(QStringLiteral("value"));
        if (!value.isBool())
            return {false, {}, "INVALID_ARGS",
                    "distinguishLanguage must be a boolean"};
        newState.distinguishLanguage = value.toBool();
        canonicalValue = newState.distinguishLanguage;
    } else {
        const QJsonValue value = args.value(QStringLiteral("value"));
        if (!value.isObject())
            return {false, {}, "INVALID_ARGS", "sources value must be an object"};
        QString error;
        const auto parsed = SoundSourceSemantics::fromJson(value.toObject(), &error);
        if (!parsed) return {false, {}, "INVALID_ARGS", error};
        for (const auto* set : SoundSourceSemantics::sourceSets(*parsed)) {
            for (const auto& source : set->entries) {
                if (!AssetRegistry::instance().contains(source.sourceId))
                    return {false, {}, "INVALID_ASSET",
                            QStringLiteral("Source asset %1 does not exist").arg(source.sourceId)};
            }
            if (!ProjectPlatformSemantics::validateIds(
                    set->platforms.keys(), projectManager->currentProject()->platforms, &error))
                return {false, {}, "INVALID_ARGS", error};
        }
        const QStringList languages = ProjectLanguageSemantics::buildLanguages(
            *projectManager->currentProject());
        for (auto it = parsed->localized.cbegin(); it != parsed->localized.cend(); ++it) {
            if (!languages.contains(it.key())
                && (!oldState.sources.localized.contains(it.key())
                    || oldState.sources.localized.value(it.key()) != it.value()))
                return {false, {}, "INVALID_ARGS",
                        QStringLiteral("source language is not a project language")};
        }
        newState.sources = *parsed;
        const auto resolveAsset = [](uint32_t sourceId) {
            return AssetRegistry::instance().getAsset(sourceId);
        };
        std::vector<SoundSourceDef> previous;
        for (const auto* set : SoundSourceSemantics::sourceSets(oldState.sources))
            previous.insert(previous.end(), set->entries.begin(), set->entries.end());
        for (auto* set : SoundSourceSemantics::sourceSets(newState.sources)) {
            for (auto& source : set->entries) {
                const auto before = std::find_if(previous.begin(), previous.end(),
                    [&](const auto& entry) { return entry.entryId == source.entryId; });
                const QString previousName = before == previous.end() ? QString() : before->name;
                if (source.name.isEmpty())
                    source.name = before != previous.end() ? previousName
                        : SoundSourceSemantics::defaultName(resolveAsset(source.sourceId)->relativePath);
                NameValidator::Result nameResult;
                if (source.name != previousName
                    && !NameValidator::validateDisplayName(source.name, &nameResult))
                    return {false, {}, "INVALID_ARGS", NameValidator::resultMessage(nameResult)};
            }
        }
        const auto prepareSet = [&](SoundSourceSet& set, const SoundSourceSet& before) {
            for (auto& source : set.entries)
                SoundSourceSemantics::clampFadesToAsset(source, resolveAsset(source.sourceId));
            if (set.entries == before.entries) return;
            SoundSourceSemantics::settleLoopProvenance(set.entries, resolveAsset);
            SoundSourceSemantics::stampAuthoringAnchors(set.entries, previous, resolveAsset);
        };
        namesOnly = newState.sources != oldState.sources
            && SoundSourceSemantics::sameExceptNames(newState.sources, oldState.sources);
        if (!namesOnly) {
            prepareSet(newState.sources.plain, oldState.sources.plain);
            for (auto it = newState.sources.localized.begin(); it != newState.sources.localized.end(); ++it)
                prepareSet(it.value(), oldState.sources.localized.value(it.key()));
        }
        canonicalValue = SoundSourceSemantics::toJson(newState.sources);
    }

    ActionResult result;
    result.success = true;
    result.data = QJsonObject{
        {QStringLiteral("name"), item->name()},
        {QStringLiteral("object_id"), static_cast<qint64>(itemShortID(item))},
        {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {QStringLiteral("property"), propertyName},
        {QStringLiteral("value"), canonicalValue}};
    if (newState.sources == oldState.sources
        && newState.scheduleOffsetSec == oldState.scheduleOffsetSec
        && newState.distinguishLanguage == oldState.distinguishLanguage)
        return result;
    const QUuid itemGuid = item->guid();
    result.authoringWriteSet = QSet<QUuid>{itemGuid};
    if (namesOnly) {
        applySoundSourceNames(itemGuid, newState.sources, originator);
        result.undoFn = [itemGuid, sources = oldState.sources] { applySoundSourceNames(itemGuid, sources); };
        result.redoFn = [itemGuid, sources = newState.sources] { applySoundSourceNames(itemGuid, sources); };
        result.undoText = QStringLiteral("Rename Source");
        return result;
    }
    applySoundAuthoringState(itemGuid, newState, propertyName, originator);
    result.undoFn = [itemGuid, oldState, propertyName]() {
        applySoundAuthoringState(itemGuid, oldState, propertyName);
    };
    result.redoFn = [itemGuid, newState, propertyName]() {
        applySoundAuthoringState(itemGuid, newState, propertyName);
    };
    result.undoText = QStringLiteral("Set %1").arg(propertyName);
    return result;
}

bool claimsColorItemProperty(ProjectItem* , const QString& propertyName)
{
    return propertyName == QStringLiteral("color");
}

ActionResult handleColorItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                     const QString& propertyName, const QJsonObject& args,
                                     const QObject* originator)
{
    Q_UNUSED(projectManager);
    Q_UNUSED(originator);
    if (!AuthoringPolicy::supportsObjectColorEditing())
        return {false, {}, "COLOR_EDITING_UNAVAILABLE", "Object color editing is not available."};
    const uint32_t color = static_cast<uint32_t>(args["value"].toVariant().toLongLong());
    ProjectManager::instance().setItemColor(item, color);

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleForCurrentProject(item))},
        {"property", propertyName},
        {"value", args["value"]}
    };
    return r;
}

bool claimsNotesItemProperty(ProjectItem* , const QString& propertyName)
{
    return propertyName == QStringLiteral("notes");
}

ActionResult handleNotesItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                     const QString& propertyName, const QJsonObject& args,
                                     const QObject* originator)
{
    const QString newNotes = args["value"].toString();
    const QString oldNotes = item->notes;

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {"property", propertyName},
        {"value", newNotes}
    };
    if (newNotes == oldNotes)
        return r;

    item->notes = newNotes;
    item->markDirty();
    emit projectManager->itemPropertyChanged(item, propertyName, originator);

    auto applyFn = [](const QUuid& guid, const QString& notes) {
        auto& pm = ProjectManager::instance();
        ProjectItem* pi = pm.findItemByGuid(guid);
        if (!pi) return;
        pi->notes = notes;
        pi->markDirty();
        emit pm.itemPropertyChanged(pi, QStringLiteral("notes"));
    };
    const QUuid itemGuid = item->guid();
    r.undoFn = [applyFn, itemGuid, oldNotes]() { applyFn(itemGuid, oldNotes); };
    r.redoFn = [applyFn, itemGuid, newNotes]() { applyFn(itemGuid, newNotes); };
    r.undoText = QObject::tr("Edit Notes");
    r.authoringWriteSet = QSet<QUuid>{item->guid()};
    return r;
}

namespace {

struct VariableDeclarationState {
    VariableKind kind;
    float rangeMin;
    float rangeMax;
    float defaultValue;
    std::vector<VariableLabel> labels;
};

VariableDeclarationState captureVariableDeclaration(const VVariable& var)
{
    return {var.kind, var.rangeMin, var.rangeMax, var.defaultValue, var.labels};
}

void assignVariableDeclaration(VVariable& var, const VariableDeclarationState& state)
{
    var.kind = state.kind;
    var.rangeMin = state.rangeMin;
    var.rangeMax = state.rangeMax;
    var.defaultValue = state.defaultValue;
    var.labels = state.labels;
}

QJsonArray invalidDiscreteGridCellDetails(
    ProjectManager* projectManager,
    const std::vector<InvalidDiscreteGridCell>& invalidCells)
{
    QJsonArray details;
    for (const InvalidDiscreteGridCell& invalid : invalidCells) {
        ProjectItem* host = projectManager->findItemByGuid(invalid.hostGuid);
        const auto* selection = host ? host->comp<VSelection>() : nullptr;
        ProjectItem* target = nullptr;
        if (selection && invalid.rowIndex >= 0
            && invalid.rowIndex
                < static_cast<int>(selection->matchGrid(invalid.platform).rows.size())) {
            target = projectManager->findItemByGuid(
                selection->matchGrid(invalid.platform).rows[invalid.rowIndex].target);
        }
        const auto* platform = invalid.platform ? ProjectPlatformSemantics::find(
            projectManager->currentProject()->platforms, *invalid.platform) : nullptr;
        details.append(QJsonObject{
            {QStringLiteral("grid_name"),
             host ? host->name() : QObject::tr("Missing Grid")},
            {QStringLiteral("grid_guid"),
             invalid.hostGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("row"), invalid.rowIndex + 1},
            {QStringLiteral("row_name"),
             target ? target->name() : QObject::tr("Missing target")},
            {QStringLiteral("column"), invalid.axisIndex + 1},
            {QStringLiteral("value"), invalid.value},
            {QStringLiteral("platform"), platform ? platform->name : QObject::tr("Shared")},
        });
    }
    return details;
}

bool variableLabelsEqual(const std::vector<VariableLabel>& a, const std::vector<VariableLabel>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].anchor != b[i].anchor || a[i].name != b[i].name || a[i].id != b[i].id) return false;
    return true;
}

QStringList diffVariableDeclarations(const VariableDeclarationState& a,
                                     const VariableDeclarationState& b)
{
    QStringList out;
    if (a.kind != b.kind)
        out << QStringLiteral("kind");
    if (a.rangeMin != b.rangeMin)
        out << QStringLiteral("rangeMin");
    if (a.rangeMax != b.rangeMax)
        out << QStringLiteral("rangeMax");
    if (a.defaultValue != b.defaultValue)
        out << QStringLiteral("defaultValue");
    if (!variableLabelsEqual(a.labels, b.labels))
        out << QStringLiteral("labels");
    return out;
}

void applyVariableDeclaration(const QUuid& itemGuid, const VariableDeclarationState& state,
                              const QStringList& changedFields,
                              const VariableRangeConsumerState& consumers,
                              const QObject* originator = nullptr, const QString& propertyName = {})
{
    auto& pm = ProjectManager::instance();
    ProjectItem* pi = pm.findItemByGuid(itemGuid);
    auto* var = pi ? pi->comp<VVariable>() : nullptr;
    if (!var) return;

    assignVariableDeclaration(*var, state);
    pi->markDirty();
    for (auto it = consumers.selections.cbegin(); it != consumers.selections.cend(); ++it) {
        auto* host = pm.findItemByGuid(it.key());
        auto* selection = host ? host->comp<VSelection>() : nullptr;
        if (!selection) continue;
        selection->selections = it.value();
        host->markDirty();
    }
    for (auto it = consumers.bindings.cbegin(); it != consumers.bindings.cend(); ++it) {
        auto* host = pm.findItemByGuid(it.key());
        auto* mix = host ? host->comp<VMixNode>() : nullptr;
        if (!mix) continue;
        mix->bindings = it.value();
        host->markDirty();
    }
    for (auto it = consumers.actions.cbegin(); it != consumers.actions.cend(); ++it) {
        auto* host = pm.findItemByGuid(it.key());
        auto* action = host ? host->comp<VAction>() : nullptr;
        if (!action) continue;
        action->steps = it.value();
        host->markDirty();
    }
    for (const QString& field : changedFields)
        emit pm.itemPropertyChanged(pi, field, field == propertyName ? originator : nullptr);
    for (auto it = consumers.selections.cbegin(); it != consumers.selections.cend(); ++it)
        emit pm.itemPropertyChanged(pm.findItemByGuid(it.key()), QStringLiteral("selections"));
    for (auto it = consumers.bindings.cbegin(); it != consumers.bindings.cend(); ++it)
        emit pm.itemPropertyChanged(pm.findItemByGuid(it.key()), QStringLiteral("bindings"));
    for (auto it = consumers.actions.cbegin(); it != consumers.actions.cend(); ++it)
        emit pm.itemPropertyChanged(pm.findItemByGuid(it.key()), QStringLiteral("steps"));
}

}

bool claimsVariableItemProperty(ProjectItem* item, const QString& propertyName)
{
    static const QSet<QString> kDeclarationProps = {
        QStringLiteral("kind"), QStringLiteral("rangeMin"), QStringLiteral("rangeMax"),
        QStringLiteral("range"), QStringLiteral("defaultValue"),
        QStringLiteral("labels")};
    return item->comp<VVariable>() != nullptr && kDeclarationProps.contains(propertyName);
}

ActionResult handleVariableItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                        const QString& propertyName, const QJsonObject& args,
                                        const QObject* originator)
{
    auto* var = item->comp<VVariable>();
    const VariableDeclarationState oldState = captureVariableDeclaration(*var);

    auto proposed = *var;
    if (!proposed.setField(propertyName, args["value"].toVariant()))
    {
        if (propertyName == QLatin1String("range") || propertyName == QLatin1String("rangeMin")
            || propertyName == QLatin1String("rangeMax") || propertyName == QLatin1String("kind"))
            return {false, {}, "INVALID_VARIABLE_RANGE",
                QObject::tr("The minimum must be non-negative and strictly less than the maximum, "
                            "including after Step rounding.")};
        ActionResult failed;
        failed.errorCode = QStringLiteral("SET_PROPERTY_FAILED");
        failed.errorMessage = QString("Failed to set '%1' on '%2'").arg(propertyName, item->name());
        return failed;
    }

    VariableDeclarationState newState = captureVariableDeclaration(proposed);

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {"property", propertyName},
        {"value", args["value"]}
    };

    QStringList changedFields = diffVariableDeclarations(oldState, newState);
    if (changedFields.isEmpty())
        return r;

    if (changedFields.contains(QStringLiteral("labels"))) {
        for (const auto& consumer : VariableConsumerSemantics::consumersOf(
                 projectManager->currentProject(), item->guid())) {
            if (consumer.kind != VariableConsumerKind::DiscreteGridAxis) continue;
            const auto* host = projectManager->findItemByGuid(consumer.hostGuid);
            const auto* selection = host ? host->comp<VSelection>() : nullptr;
            if (!selection) continue;
            for (const auto* table : selection->selections.match.tables()) {
                const auto grid = table->matchGrid(selection->selections.matchAxes);
                for (int row = 0; row < static_cast<int>(grid.rows.size()); ++row) {
                    const auto cell = grid.cellAt(row, consumer.axisIndex);
                    if (!cell) continue;
                    const auto* previous = cell->labelId.isNull()
                        ? VariableSemantics::labelAtIndex(oldState.labels, cell->legacyValue)
                        : VariableSemantics::labelById(oldState.labels, cell->labelId);
                    if (previous && !VariableSemantics::labelById(newState.labels, previous->id)) {
                        return {false, {}, "VARIABLE_LABEL_REFERENCED",
                            QObject::tr("Label '%1' is referenced by Grid '%2', row %3.")
                                .arg(previous->name.isEmpty() ? QString::number(previous->anchor) : previous->name,
                                     host->name()).arg(row + 1)};
                    }
                }
            }
        }
    }

    VariableRangeEditPlan rangePlan;
    if (changedFields.contains(QStringLiteral("rangeMin"))
        || changedFields.contains(QStringLiteral("rangeMax"))) {
        r.data[QStringLiteral("range_min")] = newState.rangeMin;
        r.data[QStringLiteral("range_max")] = newState.rangeMax;
        r.data[QStringLiteral("old_range_min")] = oldState.rangeMin;
        r.data[QStringLiteral("old_range_max")] = oldState.rangeMax;
        const auto requestedPolicy = args.value(QStringLiteral("range_policy"));
        if (!requestedPolicy.isUndefined()
            && requestedPolicy != QJsonValue(QStringLiteral("stretch"))
            && requestedPolicy != QJsonValue(QStringLiteral("fix")))
            return {false, {}, "INVALID_ARGS", "range_policy must be stretch or fix"};
        if (requestedPolicy.isUndefined())
            return {false, r.data, "VARIABLE_RANGE_POLICY_REQUIRED",
                QObject::tr("Choose Stretch or Fix to change the Variable range.")};

        const auto consumers = VariableConsumerSemantics::consumersOf(
            projectManager->currentProject(), item->guid());
        const auto invalidCells = VariableConsumerSemantics::invalidDiscreteGridCells(
            projectManager->currentProject(), item->guid(),
            newState.rangeMin, newState.rangeMax, &newState.labels, &consumers);
        r.data[QStringLiteral("invalid_reference_count")] =
            static_cast<qint64>(invalidCells.size());
        r.data[QStringLiteral("invalid_references")] = invalidDiscreteGridCellDetails(projectManager, invalidCells);
        r.data[QStringLiteral("range_policy")] = requestedPolicy;
        rangePlan = VariableRangeEditing::prepare(*projectManager->currentProject(),
            *item, proposed, requestedPolicy.toString() == QLatin1String("stretch")
                ? VariableRangePolicy::Stretch : VariableRangePolicy::Fix, consumers);
        if (!rangePlan.error.isEmpty())
            return {false, r.data, "VARIABLE_RANGE_CURVE_CONFLICT", rangePlan.error};
        if (!invalidCells.empty()
            && !args.value(QStringLiteral("allow_invalid_references")).toBool()) {
            ActionResult failed;
            failed.errorCode = QStringLiteral("VARIABLE_RANGE_CONFLICT");
            failed.errorMessage = QObject::tr(
                "Range [%1, %2] would make %3 discrete Grid cell(s) unreachable.")
                .arg(newState.rangeMin)
                .arg(newState.rangeMax)
                .arg(static_cast<qulonglong>(invalidCells.size()));
            failed.data = r.data;
            return failed;
        }
        newState.defaultValue = rangePlan.defaultValue;
        changedFields = diffVariableDeclarations(oldState, newState);
    }

    const QUuid itemGuid = item->guid();
    applyVariableDeclaration(itemGuid, newState, changedFields, rangePlan.after, originator, propertyName);
    r.undoFn = [itemGuid, oldState, changedFields, consumers = rangePlan.before]() {
        applyVariableDeclaration(itemGuid, oldState, changedFields, consumers);
    };
    r.redoFn = [itemGuid, newState, changedFields, consumers = rangePlan.after]() {
        applyVariableDeclaration(itemGuid, newState, changedFields, consumers);
    };
    r.undoText = QString("Set %1").arg(propertyName);
    r.authoringWriteSet = QSet<QUuid>{item->guid()};
    for (const auto& guid : rangePlan.after.selections.keys()) r.authoringWriteSet.insert(guid);
    for (const auto& guid : rangePlan.after.bindings.keys()) r.authoringWriteSet.insert(guid);
    for (const auto& guid : rangePlan.after.actions.keys()) r.authoringWriteSet.insert(guid);
    return r;
}

bool claimsSelectionItemProperty(ProjectItem* item, const QString& propertyName)
{
    return (propertyName == QStringLiteral("mode") || propertyName == QStringLiteral("behavior")
            || propertyName == QStringLiteral("playType")
            || propertyName == QStringLiteral("variableResponse")
            || propertyName == QStringLiteral("selections")
            || propertyName == QStringLiteral("spliceByMarker")
            || propertyName == QStringLiteral("transitions"))
        && item->comp<VSelection>() != nullptr;
}

bool claimsTimelineItemProperty(ProjectItem* item, const QString& propertyName)
{
    return (propertyName == QStringLiteral("clips")
            && item->comp<VTrack>() != nullptr)
        || ((propertyName == QStringLiteral("segmentTime")
             || propertyName == QStringLiteral("markers"))
            && item->comp<VSegment>() != nullptr);
}

bool claimsEffectsItemProperty(ProjectItem* item, const QString& propertyName)
{
    return propertyName == QStringLiteral("effects")
        && item->comp<VMixNode>() != nullptr;
}

bool claimsEffectParameterItemProperty(ProjectItem* item, const QString& propertyName)
{
    return item->comp<VEffect>() && std::any_of(VEffect::schema().begin(), VEffect::schema().end(),
        [&propertyName](const PropertyDescriptor& field) { return field.field == propertyName; });
}

ActionResult handleEffectParameterItemProperty(ProjectManager* manager, ProjectItem* item,
                                               const QString& propertyName, const QJsonObject& args,
                                               const QObject* originator)
{
    if (args.contains(QStringLiteral("platform_ids"))
        || args.contains(QStringLiteral("override_operation")))
        return {false, {}, "INVALID_ARGS", "Effect preset parameters are shared across platforms"};
    PropertyEditSession::cancelActiveFor(item, QStringLiteral("parameters"));
    auto* effect = item->comp<VEffect>();
    auto candidate = *effect;
    if (!args.value(QStringLiteral("value")).isDouble()
        || !candidate.setField(propertyName, args.value(QStringLiteral("value")).toVariant()))
        return {false, {}, "INVALID_ARGS", "Effect parameter is outside its valid range"};
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{{"property", propertyName},
                              {"value", QJsonValue::fromVariant(candidate.getField(propertyName))}};
    const auto before = effect->definition;
    const auto after = candidate.definition;
    if (before.toJson() == after.toJson()) return result;
    const auto projectId = manager->currentProject()->projectId;
    const auto apply = [manager, projectId, guid = item->guid()](
                           const EffectDefinition& definition, const QObject* origin) {
        const auto* project = manager->currentProject();
        if (!project || project->projectId != projectId) return;
        auto* target = manager->findItemByGuid(guid);
        auto* targetEffect = target ? target->comp<VEffect>() : nullptr;
        if (!targetEffect) return;
        PropertyEditSession::cancelActiveFor(target, QStringLiteral("parameters"));
        targetEffect->definition = definition;
        target->markDirty();
        emit manager->itemPropertyChanged(target, QStringLiteral("parameters"), origin);
    };
    apply(after, originator);
    result.undoFn = [apply, before] { apply(before, nullptr); };
    result.redoFn = [apply, after] { apply(after, nullptr); };
    result.undoText = QStringLiteral("Set %1").arg(propertyName);
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

namespace {

bool gridAxesAreUnique(const std::vector<QUuid>& axes)
{
    for (size_t i = 0; i < axes.size(); ++i)
        for (size_t j = i + 1; j < axes.size(); ++j)
            if (axes[i] == axes[j])
                return false;
    return true;
}

bool finiteNumber(const QJsonValue& value)
{
    return value.isDouble() && std::isfinite(value.toDouble());
}

bool validGridTableJson(ProjectManager* projectManager, ProjectItem* owner,
                        const QJsonObject& table)
{
    const QJsonValue axesValue = table.value(QStringLiteral("axes"));
    const QJsonValue rowsValue = table.value(QStringLiteral("rows"));
    if ((!axesValue.isUndefined() && !axesValue.isArray())
        || (!rowsValue.isUndefined() && !rowsValue.isArray())) return false;
    const QJsonArray axes = axesValue.toArray();
    for (const QJsonValue& axisValue : axes) {
        if (!axisValue.isString()) return false;
        const QUuid axis = QUuid::fromString(axisValue.toString());
        const ProjectItem* variable = projectManager->findItemByGuid(axis);
        if (axis.isNull() || !variable
            || variable->type != ProjectItem::Type::Variable) return false;
    }
    for (const QJsonValue& rowValue : rowsValue.toArray()) {
        if (!rowValue.isObject()) return false;
        const QJsonObject row = rowValue.toObject();
        const QJsonValue targetValue = row.value(QStringLiteral("target"));
        if (!targetValue.isNull()
            && (!targetValue.isString() || !GridSemantics::isGridTargetCandidate(
                *owner, QUuid::fromString(targetValue.toString())))) return false;
        const QJsonValue cellsValue = row.value(QStringLiteral("cells"));
        if (!cellsValue.isArray()) return false;
        const QJsonArray cells = cellsValue.toArray();
        if (cells.size() != axes.size()) return false;
        for (const QJsonValue& cell : cells) {
            if (!cell.isNull()) {
                if (cell.isObject()) {
                    const auto reference = cell.toObject();
                    if (reference.size() != 1
                        || QUuid(reference.value(QStringLiteral("labelId")).toString()).isNull()) return false;
                    continue;
                }
                if (!finiteNumber(cell)) return false;
                const double number = cell.toDouble();
                if (std::trunc(number) != number
                    || number < 0
                    || number > VariableSemantics::kStepExactIntBound) return false;
            }
        }
    }
    return true;
}

TimelineValidation validateSelectionActivation(const ProjectItem& item, const VSelection& candidate)
{
    return AuthoringPolicy::validateTransitionActivation(item, candidate);
}

void applySelectionTransitions(const QUuid& itemGuid,
                               const TransitionTableDef& transitions)
{
    auto& pm = ProjectManager::instance();
    ProjectItem* item = pm.findItemByGuid(itemGuid);
    auto* selection = item ? item->comp<VSelection>() : nullptr;
    if (!selection) return;
    selection->transitions = transitions;
    item->markDirty();
    emit pm.itemPropertyChanged(item, QStringLiteral("transitions"));
}

ActionResult handleSelectionTransitionsProperty(
    ProjectManager* projectManager, ProjectItem* item,
    const QJsonObject& args, const QObject* originator)
{
    const QJsonValue value = args.value(QStringLiteral("value"));
    if (!value.isObject())
        return {false, {}, "INVALID_ARGS",
                "Property 'transitions' value must be a JSON object"};

    QString parseError;
    auto parsed = TransitionTableDef::fromJson(value.toObject(), &parseError);
    if (!parsed)
        return {false, {}, "INVALID_ARGS", parseError};

    auto* selection = item->comp<VSelection>();
    const TransitionTableDef oldTransitions = selection->transitions;
    const auto authoring = AuthoringPolicy::validateTransitions(*parsed, &oldTransitions);
    if (!authoring)
        return {false, {}, "AUTHORING_RESTRICTED", authoring.message};

    for (size_t index = 0; index < parsed->rules.size(); ++index) {
        const TransitionRuleDef& rule = parsed->rules[index];
        const auto previous = std::find_if(oldTransitions.rules.begin(), oldTransitions.rules.end(),
            [&](const auto& old) { return old.source == rule.source && old.target == rule.target; });
        const bool retained = previous != oldTransitions.rules.end() && *previous == rule;
        if (!retained)
            for (const auto* reference : {&rule.source, &rule.target}) {
                if (!*reference) continue;
                const auto validity = validateAuthoredReference(
                    projectManager, projectManager->findItemByGuid(**reference));
                if (!validity)
                    return {false, {}, "AUTHORING_RESTRICTED", validity.message};
            }
        for (const auto* endpoint : {&rule.source, &rule.target}) {
            if (!*endpoint) continue;
            const ProjectItem* candidate = projectManager->findItemByGuid(**endpoint);
            if (!candidate
                || !TransitionSemantics::isEndpointCandidate(*item, *candidate)) {
                return {false, {}, "INVALID_TARGET",
                        QStringLiteral("Owner '%1' (%2), Transition rule %3 endpoint %4: %5")
                            .arg(item->name(), item->guid().toString(QUuid::WithoutBraces))
                            .arg(index).arg((**endpoint).toString(QUuid::WithoutBraces),
                                candidate ? QStringLiteral("target is not a legal direct child")
                                          : QStringLiteral("target does not exist"))};
            }
        }
    }

    const QJsonObject oldJson = oldTransitions.toJson();
    const QJsonObject newJson = parsed->toJson();

    ActionResult result;
    result.success = true;
    result.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {"property", QStringLiteral("transitions")},
        {"value", newJson}
    };
    if (newJson == oldJson)
        return result;

    selection->transitions = *parsed;
    item->markDirty();
    emit projectManager->itemPropertyChanged(
        item, QStringLiteral("transitions"), originator);

    const QUuid itemGuid = item->guid();
    const TransitionTableDef newTransitions = std::move(*parsed);
    result.undoFn = [itemGuid, oldTransitions]() {
        applySelectionTransitions(itemGuid, oldTransitions);
    };
    result.redoFn = [itemGuid, newTransitions]() {
        applySelectionTransitions(itemGuid, newTransitions);
    };
    const QString undoText = args.value(QStringLiteral("undo_text")).toString();
    result.undoText = undoText.isEmpty()
        ? QStringLiteral("Set transitions") : undoText;
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}


}

void applySelectionBehavior(const QUuid& itemGuid, const SelectionBehaviorDef& behavior)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* item = manager.findItemByGuid(itemGuid);
    auto* selection = item ? item->comp<VSelection>() : nullptr;
    if (!selection) return;
    selection->behavior = behavior;
    item->markDirty();
    emit manager.itemPropertyChanged(item, QStringLiteral("behavior"));
}

ActionResult handleSelectionBehaviorProperty(ProjectManager* projectManager,
                                             ProjectItem* item,
                                             const QJsonObject& args,
                                             const QObject* originator)
{
    const QJsonValue value = args.value(QStringLiteral("value"));
    if (!value.isObject())
        return {false, {}, "INVALID_ARGS", "Property 'behavior' value must be an object"};
    auto* selection = item->comp<VSelection>();
    QString error;
    const auto parsed = ContainerBehaviorSemantics::fromJson(value.toObject(), &error);
    if (!parsed) return {false, {}, "INVALID_ARGS", error};
    VSelection candidate = *selection;
    candidate.behavior = *parsed;
    if (!ContainerBehaviorSemantics::validateSelections(candidate, &error))
        return {false, {}, "INVALID_ARGS", error};
    const SelectionBehaviorDef oldBehavior = selection->behavior;
    const QJsonObject canonical = ContainerBehaviorSemantics::toJson(*parsed);
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{
        {QStringLiteral("name"), item->name()},
        {QStringLiteral("object_id"), static_cast<qint64>(itemShortID(item))},
        {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {QStringLiteral("property"), QStringLiteral("behavior")},
        {QStringLiteral("value"), canonical}};
    if (*parsed == oldBehavior) return result;
    selection->behavior = *parsed;
    item->markDirty();
    emit projectManager->itemPropertyChanged(item, QStringLiteral("behavior"), originator);
    const QUuid itemGuid = item->guid();
    result.undoFn = [itemGuid, oldBehavior]() {
        applySelectionBehavior(itemGuid, oldBehavior);
    };
    result.redoFn = [itemGuid, newBehavior = *parsed]() {
        applySelectionBehavior(itemGuid, newBehavior);
    };
    result.undoText = QStringLiteral("Set behavior");
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

ActionResult handleSelectionsProperty(ProjectManager* manager, ProjectItem* item,
                                      const QJsonObject& args, const QObject* originator)
{
    if (!args.value(QStringLiteral("value")).isObject())
        return {false, {}, "INVALID_ARGS", "Selections value must be an object"};
    QString error;
    auto parsed = SelectionData::fromJson(args.value(QStringLiteral("value")).toObject(), &error);
    if (!parsed) return {false, {}, "INVALID_SELECTIONS", error};
    QStringList platformIds;
    for (const auto& platform : parsed->platformIds()) platformIds.append(ProjectPlatformSemantics::idString(platform));
    if (!ProjectPlatformSemantics::validateIds(platformIds, manager->currentProject()->platforms, &error))
        return {false, {}, "INVALID_SELECTIONS", error};
    const auto* selection = item->comp<VSelection>();
    const auto previousTables = selection->selections.tables();
    QHash<QUuid, std::vector<VariableLabel>> oldLabels;
    QHash<QUuid, std::vector<VariableLabel>> newLabels;
    if (!gridAxesAreUnique(parsed->matchAxes))
        return {false, {}, "INVALID_SELECTIONS", "Invalid selection conditions"};
    for (auto* table : parsed->tables()) {
        if (!PlayablePropertyAuthoringV1::validateContainerOccurrenceTargets(*item, *table, &error))
            return {false, {}, "INVALID_CHILD_REFERENCE", error};
        if (!validGridTableJson(manager, item, table->matchGrid(parsed->matchAxes).toJson()))
            return {false, {}, "INVALID_SELECTIONS", "Invalid selection conditions"};
        for (const auto& row : table->occurrenceRows()) {
            const bool existing = std::any_of(previousTables.cbegin(), previousTables.cend(), [&](const auto* previous) {
                const auto* member = previous->memberForOccurrence(row.stableOccurrenceOrdinal);
                return member && member->childGuid == row.childGuid;
            });
            if (existing) continue;
            const auto* child = manager->findItemByGuid(row.childGuid);
            const auto authoring = AuthoringPolicy::validateNewSubtree(*child, nullptr,
                [manager](const QUuid& guid) { return manager->findItemByGuid(guid); });
            if (!authoring) return {false, {}, "AUTHORING_RESTRICTED", authoring.message};
        }
    }
    for (const auto& variableGuid : parsed->matchAxes) {
        auto* variableItem = manager->findItemByGuid(variableGuid);
        auto* variable = variableItem ? variableItem->comp<VVariable>() : nullptr;
        if (!variable) return {false, {}, "INVALID_TARGET", "Selection axis has no Variable"};
        auto labels = variable->labels;
        const auto resolveCell = [&](DiscreteGridCell& cell) -> QString {
            if (!cell.labelId.isNull())
                return VariableSemantics::labelById(labels, cell.labelId)
                    ? QString{} : QStringLiteral("Selection Label does not belong to its Variable");
            const int value = cell.legacyValue;
            if (value < variable->rangeMin || value > variable->rangeMax)
                return QStringLiteral("Selection value is outside its Variable range");
            const auto* label = VariableSemantics::labelAtIndex(labels, value);
            if (!label) {
                labels.push_back({value, {}});
                label = &labels.back();
            }
            cell = DiscreteGridCell(label->id);
            return {};
        };
        for (auto* table : parsed->tables())
            for (auto& row : table->matchRows)
                if (const auto found = row.cells.find(variableGuid); found != row.cells.end())
                    if (const auto cellError = resolveCell(found->second); !cellError.isEmpty())
                        return {false, {}, "INVALID_VARIABLE_LABEL", cellError};
        if (!variableLabelsEqual(labels, variable->labels)) {
            std::sort(labels.begin(), labels.end(), [](const auto& a, const auto& b) { return a.anchor < b.anchor; });
            oldLabels.insert(variableGuid, variable->labels);
            newLabels.insert(variableGuid, std::move(labels));
        }
    }
    for (const auto& row : parsed->blendAxes) {
        if (row.variable.isNull()) continue;
        const auto* variable = manager->findItemByGuid(row.variable);
        if (!variable || !variable->comp<VVariable>())
            return {false, {}, "INVALID_TARGET", "Selection curve axis has no Variable"};
    }
    VSelection candidate = *selection;
    candidate.selections = *parsed;
    if (!ContainerBehaviorSemantics::validateSelections(candidate, &error))
        return {false, {}, "INVALID_SELECTIONS", error};
    const auto activation = validateSelectionActivation(*item, candidate);
    if (!activation) return {false, {}, "AUTHORING_RESTRICTED", activation.message};
    const auto before = selection->selections;
    const auto after = *parsed;
    ActionResult result;
    result.success = true;
    result.data = {{QStringLiteral("property"), QStringLiteral("selections")},
                   {QStringLiteral("value"), after.toJson()}};
    if (before == after && newLabels.isEmpty()) return result;
    const auto apply = [manager, guid = item->guid()](const SelectionData& value,
            const QHash<QUuid, std::vector<VariableLabel>>& labels, const QObject* source) {
        auto* owner = manager->findItemByGuid(guid);
        auto* selection = owner ? owner->comp<VSelection>() : nullptr;
        if (!selection) return;
        for (auto it = labels.cbegin(); it != labels.cend(); ++it) {
            auto* variableItem = manager->findItemByGuid(it.key());
            auto* variable = variableItem ? variableItem->comp<VVariable>() : nullptr;
            if (!variable) continue;
            variable->labels = it.value();
            variableItem->markDirty();
        }
        selection->selections = value;
        owner->markDirty();
        emit manager->itemPropertyChanged(owner, QStringLiteral("selections"), source);
        for (auto it = labels.cbegin(); it != labels.cend(); ++it)
            if (auto* variableItem = manager->findItemByGuid(it.key()))
                emit manager->itemPropertyChanged(variableItem, QStringLiteral("labels"));
    };
    apply(after, newLabels, originator);
    result.undoFn = [apply, before, oldLabels] { apply(before, oldLabels, nullptr); };
    result.redoFn = [apply, after, newLabels] { apply(after, newLabels, nullptr); };
    result.undoText = args.value(QStringLiteral("undo_text")).toString(QStringLiteral("Edit Selections"));
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    for (auto it = newLabels.cbegin(); it != newLabels.cend(); ++it)
        result.authoringWriteSet.insert(it.key());
    return result;
}

ActionResult handleSelectionItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                         const QString& propertyName, const QJsonObject& args,
                                         const QObject* originator)
{
    if (propertyName == QStringLiteral("selections"))
        return handleSelectionsProperty(projectManager, item, args, originator);
    if (propertyName == QStringLiteral("behavior"))
        return handleSelectionBehaviorProperty(projectManager, item, args, originator);
    if (propertyName == QStringLiteral("spliceByMarker")) {
        const QJsonValue value = args.value(QStringLiteral("value"));
        const auto* selection = item->comp<VSelection>();
        if (item->type != ProjectItem::Type::Container
            || !selection->isQueue())
            return {false, {}, "INVALID_TIMELINE_OWNER",
                    "spliceByMarker requires a Queue Container"};
        if (!value.isBool())
            return {false, {}, "INVALID_ARGS",
                    "Property 'spliceByMarker' value must be a boolean"};
        return TimelineEditing::setSpliceByMarker(
            projectManager, item, value.toBool(), originator,
            args.value(QStringLiteral("undo_text")).toString());
    }
    if (propertyName == QStringLiteral("transitions"))
        return handleSelectionTransitionsProperty(projectManager, item, args, originator);

    auto* sel = item->comp<VSelection>();
    if (propertyName == QStringLiteral("variableResponse")
        && sel->mode != SelectionMode::Match && sel->mode != SelectionMode::Blend)
        return {false, {}, "INVALID_ARGS", "Variable response requires Match or Blend mode"};
    const VSelection previous = *sel;
    VSelection candidate = *sel;

    if (!candidate.setField(propertyName, args["value"].toVariant()))
    {
        ActionResult failed;
        failed.errorCode = QStringLiteral("SET_PROPERTY_FAILED");
        failed.errorMessage = QString("Failed to set '%1' on '%2'").arg(propertyName, item->name());
        return failed;
    }
    const auto activation = validateSelectionActivation(*item, candidate);
    if (!activation)
        return {false, {}, "AUTHORING_RESTRICTED", activation.message};
    QString selectionError;
    if (!ContainerBehaviorSemantics::validateSelections(candidate, &selectionError))
        return {false, {}, "INVALID_SELECTIONS", selectionError};
    *sel = candidate;

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"name", item->name()},
        {"object_id", static_cast<qint64>(itemShortID(item))},
        {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(projectManager->currentProject(), item))},
        {"property", propertyName},
        {"value", args["value"]}
    };
    if (sel->toJson() == previous.toJson())
        return r;

    item->markDirty();
    emit projectManager->itemPropertyChanged(item, propertyName, originator);

    auto applyFn = [propertyName](const QUuid& itemGuid, const VSelection& value) {
        auto& pm = ProjectManager::instance();
        ProjectItem* pi = pm.findItemByGuid(itemGuid);
        auto* s = pi ? pi->comp<VSelection>() : nullptr;
        if (!s) return;
        *s = value;
        pi->markDirty();
        emit pm.itemPropertyChanged(pi, propertyName);
    };
    const QUuid itemGuid = item->guid();
    r.undoFn = [applyFn, itemGuid, previous]() { applyFn(itemGuid, previous); };
    r.redoFn = [applyFn, itemGuid, candidate]() { applyFn(itemGuid, candidate); };
    r.undoText = QString("Set %1").arg(propertyName);
    r.authoringWriteSet = QSet<QUuid>{item->guid()};
    return r;
}

ActionResult handleTimelineItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                        const QString& propertyName, const QJsonObject& args,
                                        const QObject* originator)
{
    const QJsonValue value = args.value(QStringLiteral("value"));
    const QString undoText = args.value(QStringLiteral("undo_text")).toString();
    if (propertyName == QStringLiteral("clips")) {
        if (!value.isObject())
            return {false, {}, "INVALID_ARGS",
                    "Property 'clips' value must be an exact ClipLedger object"};
        QString error;
        auto clips = ClipLedger::fromJson(value.toObject(), &error);
        if (!clips)
            return {false, {}, "INVALID_ARGS", error};
        return TimelineEditing::replaceClips(
            projectManager, item, *clips, originator, undoText);
    }
    if (propertyName == QStringLiteral("markers")) {
        if (!value.isArray())
            return {false, {}, "INVALID_ARGS",
                    "Property 'markers' value must be a JSON array"};
        QString error;
        auto markers = MarkerLedger::fromJson(value.toArray(), &error);
        if (!markers)
            return {false, {}, "INVALID_ARGS", error};
        return TimelineEditing::replaceMarkers(
            projectManager, item, *markers, originator, undoText);
    }
    if (!value.isObject())
        return {false, {}, "INVALID_ARGS",
                "Property 'segmentTime' value must be a JSON object"};
    QString error;
    auto segmentTime = SegmentTimeSpec::fromJson(value.toObject(), &error);
    if (!segmentTime)
        return {false, {}, "INVALID_ARGS", error};
    return TimelineEditing::replaceSegmentTime(
        projectManager, item, *segmentTime, originator, undoText);
}

ActionResult handleEffectsItemProperty(ProjectManager* projectManager, ProjectItem* item,
                                       const QString&, const QJsonObject& args,
                                       const QObject* originator)
{
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type))
        return {false, {}, "AUTHORING_RESTRICTED", "Use replace_field_group_effects for definition FX"};
    const auto operation = args.value(QStringLiteral("override_operation")).toString(QStringLiteral("set_override"));
    const bool reset = operation == QStringLiteral("clear_platform_override");
    if (!reset && operation != QStringLiteral("set_override"))
        return {false, {}, "INVALID_ARGS", "Unsupported effect override operation"};
    if (!reset && !args.value(QStringLiteral("value")).isArray())
        return {false, {}, "INVALID_ARGS", "'value' must be an effects array"};
    EffectChainLedger parsed = EffectChainLedger::fromJson(
        args.value(QStringLiteral("value")).toArray());
    std::vector<EffectEntry> entries = parsed.entries();
    const auto* project = projectManager->currentProject();
    for (EffectEntry& effect : entries) {
        if (effect.typed && harken::studio::types::IsNull(effect.runtimeId()))
            effect.guid = QUuid::createUuid();
        if (!project || !EffectChainSemantics::resolve(effect, *project))
            return {false, {}, "INVALID_ARGS", "Effect reference does not resolve"};
    }
    EffectChainLedger checked;
    if (!checked.replace(std::move(entries)))
        return {false, {}, "INVALID_ARGS", "Invalid typed effect chain"};
    const auto plan = parsePlayableLandingPlan(args, ProjectPlatformSemantics::ids(project->platforms));
    if (!plan.error.isEmpty()) return {false, {}, "INVALID_ARGS", plan.error};
    if (reset && plan.kind != PlayableLandingKind::Overlay)
        return {false, {}, "INVALID_ARGS", "clear_platform_override requires platform_ids"};
    PropertyEditSession::cancelActiveFor(item, QStringLiteral("effects"));
    auto* mix = item->comp<VMixNode>();
    const auto oldChain = mix->effects;
    const auto oldPlatforms = mix->effectPlatforms;
    auto newChain = oldChain;
    auto newPlatforms = oldPlatforms;
    if (plan.kind == PlayableLandingKind::Shared) {
        newChain = checked;
    } else {
        for (const auto& platform : plan.selected) {
            if (reset) newPlatforms.erase(platform);
            else newPlatforms[platform] = checked;
        }
    }
    const QJsonArray newValue = checked.toJson();
    ActionResult result;
    result.success = true;
    result.data = QJsonObject{{"property", QStringLiteral("effects")},
                              {"value", newValue}};
    if (oldChain == newChain && oldPlatforms == newPlatforms) return result;
    const auto& registry = project->registry();
    const QUuid ownerGuid = item->guid();
    auto validateChain = [&](const EffectChainLedger& ledger, QString* errorOut) {
        QSet<QUuid> chainGuids;
        for (const auto& effect : ledger.entries()) {
            if (!effect.typed || chainGuids.contains(effect.guid)) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Project contains an invalid effect in %1")
                                    .arg(item->name());
                }
                return false;
            }
            chainGuids.insert(effect.guid);
            if (runtimeObjectId(effect.guid) == harken::studio::types::kMasterBusObjectId) {
                if (errorOut) *errorOut = QStringLiteral("The Runtime output root UUID is reserved");
                return false;
            }
            if (effect.guid.isNull()) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Project contains a missing or duplicate object UUID: %1")
                                    .arg(effect.guid.toString(QUuid::WithoutBraces));
                }
                return false;
            }
            const ObjectEntry* existing = registry.entry(effect.guid);
            if (existing && !(existing->kind == ObjectKind::Effect && existing->owner == ownerGuid)) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Project contains a missing or duplicate object UUID: %1")
                                    .arg(effect.guid.toString(QUuid::WithoutBraces));
                }
                return false;
            }
        }
        return true;
    };
    QString identityError;
    bool valid = validateChain(newChain, &identityError);
    if (valid) {
        for (const auto& [platform, ledger] : newPlatforms) {
            if (!validateChain(ledger, &identityError)) {
                valid = false;
                break;
            }
        }
    }
    if (!valid) return {false, {}, "INVALID_ARGS", identityError};
    const QUuid guid = item->guid();
    auto apply = [guid](const EffectChainLedger& chain,
                        const std::map<ProjectPlatformId, EffectChainLedger>& platforms,
                        const QObject* origin) {
        ProjectItem* target = ProjectManager::instance().findItemByGuid(guid);
        auto* targetMix = target ? target->comp<VMixNode>() : nullptr;
        if (!targetMix) return;
        PropertyEditSession::cancelActiveFor(target, QStringLiteral("effects"));
        targetMix->effects = chain;
        targetMix->effectPlatforms = platforms;
        target->markDirty();
        emit ProjectManager::instance().itemPropertyChanged(
            target, QStringLiteral("effects"), origin);
        ProjectManager::instance().requestResync(target);
    };
    apply(newChain, newPlatforms, originator);
    result.undoFn = [apply, oldChain, oldPlatforms]() { apply(oldChain, oldPlatforms, nullptr); };
    result.redoFn = [apply, newChain, newPlatforms]() { apply(newChain, newPlatforms, nullptr); };
    result.undoText = QStringLiteral("Set effects");
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

namespace {

bool claimsAttenuationItemProperty(ProjectItem* item, const QString& propertyName)
{
    return item->comp<VAttenuation>()
        && (propertyName == QLatin1String("dimensions") || propertyName == QLatin1String("maxDistance"));
}

ActionResult handleAttenuationItemProperty(ProjectManager* manager, ProjectItem* item,
                                         const QString& propertyName, const QJsonObject& args,
                                         const QObject* originator)
{
    auto result = AttenuationStore::edit(manager, *item->comp<VAttenuation>(),
        {{propertyName, args.value("value")}}, QStringLiteral("Set %1").arg(propertyName), originator);
    if (result.success) {
        auto data = result.data;
        data.insert("property", propertyName);
        result.data = data;
    }
    return result;
}

struct ItemPropertyRoute {
    bool (*claims)(ProjectItem*, const QString&);
    ActionResult (*handle)(ProjectManager*, ProjectItem*, const QString&, const QJsonObject&,
                           const QObject*);
};

const ItemPropertyRoute kItemPropertyRoutes[] = {
    {claimsBusRoutesItemProperty,     handleBusRoutesItemProperty},
    {claimsPlayableItemProperty,      handlePlayableItemProperty},
    {claimsFilterItemProperty,        handleFilterItemProperty},
    {claimsSoundItemProperty,       handleSoundItemProperty},
    {claimsColorItemProperty,         handleColorItemProperty},
    {claimsNotesItemProperty,         handleNotesItemProperty},
    {claimsStepsItemProperty,         handleStepsItemProperty},
    {claimsBusItemProperty,           handleBusItemProperty},
    {claimsVariableItemProperty,      handleVariableItemProperty},
    {claimsAttenuationItemProperty,   handleAttenuationItemProperty},
    {claimsTimelineItemProperty,      handleTimelineItemProperty},
    {claimsSelectionItemProperty,     handleSelectionItemProperty},
    {claimsEffectsItemProperty,       handleEffectsItemProperty},
    {claimsEffectParameterItemProperty, handleEffectParameterItemProperty},
    {claimsAudioItemProperty,         handleAudioItemProperty},
};

}

void registerProjectActions(ActionManager& mgr,
                           ProjectManager* projectManager,
                           std::function<bool(PhysicalFolder*)> selectFolder)
{
    registerProjectPlatformActions(mgr, projectManager);
    registerFieldGroupActions(mgr, projectManager);
    registerConversionActions(mgr, projectManager);
    {
        ActionDef def;
        def.id = "list_project_templates";
        def.displayName = "List Project Templates";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [](const QJsonObject&) -> ActionResult {
            ActionResult result{};
            result.success = true;
            result.data = {{"templates", ProjectTemplateLoader::catalog()}};
            return result;
        };
        mgr.registerAction(def);
    }
    {
        ActionDef def;
        def.id = "move_track_clips";
        def.displayName = "Move Track Clips";
        def.category = "timeline";
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            auto* project = projectManager ? projectManager->currentProject() : nullptr;
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            std::vector<TimelineEditing::ClipMove> moves;
            for (const auto& value : args.value("moves").toArray()) {
                const auto row = value.toObject();
                const auto source = resolveProjectSelector(project, row.value("source_track").toString(), ProjectItem::Type::Track);
                if (!source.ok) return {false, {{"candidates", source.candidates}}, source.errorCode, source.errorMessage};
                const auto destination = resolveProjectSelector(project, row.value("destination_track").toString(), ProjectItem::Type::Track);
                if (!destination.ok) return {false, {{"candidates", destination.candidates}}, destination.errorCode, destination.errorMessage};
                if (source.item != destination.item && (!source.item->parent() || source.item->parent() != destination.item->parent()
                        || source.item->parent()->type != ProjectItem::Type::Segment))
                    return {false, {}, "INVALID_ARGUMENTS", "A cross-track move requires tracks of the same Segment"};
                moves.push_back({source.item->guid(), destination.item->guid(), QUuid(row.value("clip_guid").toString()),
                                 row.value("start").toInteger(-1)});
            }
            QString error;
            auto command = TimelineEditing::makeClipMoveCommand(projectManager, moves, &error);
            if (!error.isEmpty()) return {false, {}, "INVALID_ARGUMENTS", error};
            const bool changed = command != nullptr;
            if (command) {
                if (!command->tryReplay(true))
                    return {false, {}, "MOVE_CLIPS_FAILED", "The track clips could not be moved"};
                UndoRedoManager::instance().push(command.release());
            }
            return {true, {{"changed", changed}}};
        };
        mgr.registerAction(def);
    }
    for (const auto* name : {"save_project", "save_project_as"}) {
        ActionDef def;
        def.id = QLatin1String(name);
        def.paramSchema = commandInputSchema(def.id);
        const bool saveAs = def.id == QStringLiteral("save_project_as");
        def.displayName = saveAs ? QStringLiteral("Save Project As") : QStringLiteral("Save Project");
        def.category = "project";
        def.undoable = false;
        def.handler = [projectManager, saveAs](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            if (saveAs) {
                QString error;
                if (!projectManager->saveProjectAs(args.value("path").toString(), &error))
                    return {false, {}, "SAVE_PROJECT_FAILED", error};
                return {true, {{"success", true}, {"path", projectManager->currentProject()->projectPath}}};
            }
            if (!projectManager->saveProject())
                return {false, {}, "SAVE_PROJECT_FAILED", "Failed to save the project"};
            return {true, QJsonObject{{"success", true}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "create_project";
        def.displayName = "Create Project";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE",
                        "ProjectManager is not available"};

            ProjectConfig config;
            config.name        = args.value("name").toString();
            config.location    = args.value("location").toString();
            if (config.name.isEmpty() || config.location.isEmpty())
                return {false, {}, "INVALID_ARGS",
                        "Required: name, location"};
            if (config.name == QStringLiteral(".") || config.name == QStringLiteral("..")
                || config.name.contains('/') || config.name.contains('\\'))
                return {false, {}, "INVALID_ARGS", "name must be a single directory name"};
            const QString projectRoot = QDir::cleanPath(QDir(config.location).absoluteFilePath(config.name));
            if (QFileInfo::exists(projectRoot))
                return {false, {}, "PROJECT_EXISTS", QString("The project directory already exists: %1").arg(projectRoot)};

            config.sampleRate  = args.value("sample_rate").toInt(48000);
            if (args.contains("sample_rate")
                && (!args.value("sample_rate").isDouble()
                    || args.value("sample_rate").toDouble() != config.sampleRate
                    || config.sampleRate <= 0))
                return {false, {}, "INVALID_ARGS", "sample_rate must be a positive integer"};

            if (args.contains("channel_config") && !args.value("channel_config").isString())
                return {false, {}, "INVALID_ARGS", "channel_config must be a string"};
            const QString cc = args.value("channel_config").toString("stereo").toLower();
            if      (cc == QStringLiteral("mono"))           config.channelConfig = AudioChannelConfig::Mono;
            else if (cc == QStringLiteral("stereo"))         config.channelConfig = AudioChannelConfig::Stereo_2_0;
            else if (cc == QStringLiteral("5_1"))            config.channelConfig = AudioChannelConfig::Surround_5_1;
            else if (cc == QStringLiteral("7_1"))            config.channelConfig = AudioChannelConfig::Surround_7_1;
            else if (cc == QStringLiteral("atmos_7_1_4"))    config.channelConfig = AudioChannelConfig::Atmos_7_1_4;
            else
                return {false, {}, "INVALID_ARGS", "channel_config must be mono, stereo, 5_1, 7_1, or atmos_7_1_4"};

            if (args.contains("target_platforms"))
                return {false, {}, "UNSUPPORTED_PLATFORM_FORMAT", "Use platform instance definitions in 'platforms'"};
            QString platformError;
            if (args.contains("platforms")
                && !ProjectPlatformSemantics::platformsFromJson(args.value("platforms"), &config.platforms, &platformError))
                return {false, {}, "INVALID_ARGS", platformError};

            config.templateId   = args.value("template_id").toString();
            if (args.contains("template_data") && !args.value("template_data").isObject())
                return {false, {}, "INVALID_ARGS", "template_data must be a JSON object"};
            config.templateData = args.value("template_data").toObject();
            if (!config.templateId.isEmpty() && !args.contains("template_data")) {
                ProjectTemplateLoader::ensureUserTemplatesSeeded();
                const auto installed = ProjectTemplateLoader::load(config.templateId);
                if (!installed)
                    return {false, {}, "TEMPLATE_NOT_FOUND", "The selected project template is unavailable"};
                config.templateData = installed->toJson();
            }

            if (!projectManager->createProject(config))
                return {false, {}, "CREATE_PROJECT_FAILED",
                        "Failed to create project (check location is writable)"};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success",          true},
                {"path",             QDir(projectRoot).filePath(config.name + QStringLiteral(".hsp"))},
                {"closing",          projectManager->isClosing()},
                {"template_applied", !config.templateId.isEmpty()
                                     && !config.templateData.isEmpty()}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "close_project";
        def.paramSchema = commandInputSchema(def.id);
        def.displayName = "Close Project";
        def.category = "project";
        def.undoable = false;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            Q_UNUSED(args);
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};

            if (!projectManager->closeProject())
                return {false, {}, "CLOSE_PROJECT_FAILED", "Cannot close the active project"};
            return {true, QJsonObject{{"success", true}, {"closing", projectManager->isClosing()}}};
        };
        mgr.registerAction(def);
    }

    for (const QString& command : {QStringLiteral("create_folder"),
             QStringLiteral("rename_folder"), QStringLiteral("delete_folder"),
             QStringLiteral("move_folder"), QStringLiteral("get_folder_info"),
             QStringLiteral("list_folders"), QStringLiteral("select_folder")}) {
        ActionDef def;
        def.id = command;
        def.displayName = command;
        def.requiresDesktop = command == QLatin1String("select_folder");
        def.category = "project";
        def.undoable = false;
        def.paramSchema = def.requiresDesktop ? desktopCommandInputSchema(def.id) : commandInputSchema(def.id);
        def.handler = [projectManager, selectFolder, command](
                         const QJsonObject& args) -> ActionResult {
            ProjectData* project = projectManager ? projectManager->currentProject() : nullptr;
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            QString bucket;
            QString relative;
            if (!parseFolderPath(args.value("path").toString(), &bucket, &relative))
                return {false, {}, "INVALID_PATH", "path must start with a folder-enabled bucket"};
            const auto describe = [project, &bucket](const PhysicalFolder* folder) {
                return QJsonObject{{"name", folder->name}, {"bucket", bucket},
                    {"path", bucket + QLatin1Char('/') + project->folderRelPath(folder)}};
            };
            PhysicalFolder* folder = relative.isEmpty() ? nullptr
                : project->findFolderByPath(bucket, relative);
            if (command == QLatin1String("create_folder")) {
                if (relative.isEmpty())
                    return {false, {}, "INVALID_PATH", "A directory name is required after the bucket"};
                if (folder)
                    return {false, {}, "FOLDER_EXISTS", "The directory already exists"};
                const qsizetype slash = relative.lastIndexOf(QLatin1Char('/'));
                PhysicalFolder* parent = slash < 0 ? nullptr
                    : project->findFolderByPath(bucket, relative.left(slash));
                if (slash >= 0 && !parent)
                    return {false, {}, "PARENT_NOT_FOUND", "The parent directory does not exist"};
                folder = projectManager->createFolder(parent, relative.mid(slash + 1), bucket);
                if (!folder)
                    return {false, {}, "CREATE_FOLDER_FAILED", "Failed to create directory"};
                return {true, describe(folder)};
            }
            if (!folder && (!relative.isEmpty() || command != QLatin1String("list_folders")))
                return {false, {}, "FOLDER_NOT_FOUND", "The directory does not exist"};
            if (command == QLatin1String("list_folders")) {
                QJsonArray children;
                if (folder) {
                    for (const auto& child : folder->children) children.append(describe(child.get()));
                } else {
                    for (const PhysicalFolder* root : project->folderRootsForBucket(bucket))
                        children.append(describe(root));
                }
                return {true, {{"folders", children}}};
            }
            if (command == QLatin1String("get_folder_info")) {
                QJsonObject info = describe(folder);
                QJsonArray children;
                for (const auto& child : folder->children) children.append(describe(child.get()));
                QJsonArray items;
                for (const auto* binding : project->allDocumentBindings()) {
                    const auto* item = projectManager->findItemByGuid(binding->guid);
                    if (binding->folder == folder && item)
                        items.append(project->itemPath(item));
                }
                info.insert("folders", children);
                info.insert("items", items);
                return {true, info};
            }
            if (command == QLatin1String("rename_folder")) {
                QString error;
                const QString name = args.value("new_name").toString();
                if (!projectManager->validateFolderRename(folder, name, &error))
                    return {false, {}, "INVALID_NAME", error};
                if (!projectManager->renameFolder(folder, name))
                    return {false, {}, "RENAME_FAILED", "Failed to rename directory"};
                return {true, describe(folder)};
            }
            if (command == QLatin1String("delete_folder")) {
                const QString path = bucket + QLatin1Char('/') + project->folderRelPath(folder);
                if (!projectManager->deleteEntries({}, {folder}))
                    return {false, {}, "DELETE_FAILED", "The directory could not be deleted"};
                return {true, {{"deleted_path", path}}};
            }
            if (command == QLatin1String("move_folder")) {
                QString destinationBucket;
                QString destination;
                if (!parseFolderPath(args.value("new_parent").toString(), &destinationBucket, &destination)
                    || destinationBucket != bucket)
                    return {false, {}, "INVALID_PATH", "new_parent must be in the same bucket"};
                PhysicalFolder* parent = destination.isEmpty() ? nullptr
                    : project->findFolderByPath(bucket, destination);
                if (!destination.isEmpty() && !parent)
                    return {false, {}, "PARENT_NOT_FOUND", "The parent directory does not exist"};
                if (!projectManager->moveFolder(folder, parent, bucket))
                    return {false, {}, "MOVE_FAILED", "Failed to move directory"};
                return {true, describe(folder)};
            }
            const bool explorerSelected = selectFolder && selectFolder(folder);
            if (!explorerSelected)
                return {false, {}, "FOLDER_NOT_VISIBLE", "The directory is not visible in Explorer"};
            QJsonObject selected = describe(folder);
            selected.insert("selected", true);
            return {true, selected};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "create_item";
        def.displayName = "Create Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString parentPath = args["parent"].toString();
            QString name = args["name"].toString();
            QString typeStr = args["type"].toString();

            if (name.isEmpty() || typeStr.isEmpty())
                return {false, {}, "INVALID_ARGS", "Item name and type are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            ProjectItem* parent = nullptr;
            if (!parentPath.isEmpty()) {
                const auto selected = resolveProjectSelector(project, parentPath);
                if (!selected.ok)
                    return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
                parent = selected.item;
            }

            const auto parsedType = stringToItemType(typeStr);
            if (!parsedType)
                return {false, {}, "INVALID_TYPE",
                        QString("Unknown item type '%1'").arg(typeStr)};
            ProjectItem::Type type = *parsedType;

            if (type == ProjectItem::Type::Bus)
                return {false, {}, "USE_BUS_API",
                        "Use create_bus / harken_create_bus for bus creation, not create_item"};

            // create_item covers every menu-creatable type except Bus, which is
            // split off to create_bus by the guard above.
            static const QSet<ProjectItem::Type> kCreatableTypes = [] {
                QSet<ProjectItem::Type> types;
                for (const ItemTypeCatalog::CreationSpec& spec : ItemTypeCatalog::creationSpecs()) {
                    if (!spec.comingSoon)
                        types.insert(spec.type);
                }
                types.remove(ProjectItem::Type::Bus);
                return types;
            }();
            if (!kCreatableTypes.contains(type))
                return {false, {}, "TYPE_NOT_SUPPORTED",
                        QString("Item type '%1' cannot be created").arg(typeStr)};

            NameValidator::Result vr;
            if (!NameValidator::validateItemName(name, type, &vr))
                return {false, {}, "INVALID_NAME", NameValidator::resultMessage(vr)};

            VariableKind variableKind = VariableKind::Smooth;
            if (args.contains(QStringLiteral("kind"))) {
                const QString kind = args.value(QStringLiteral("kind")).toString();
                if (type != ProjectItem::Type::Variable
                    || (kind != QStringLiteral("Step") && kind != QStringLiteral("Smooth")))
                    return {false, {}, "INVALID_ARGS", "Variable kind must be Step or Smooth"};
                variableKind = kind == QStringLiteral("Step") ? VariableKind::Step : VariableKind::Smooth;
            }
            QString folder;
            if (args.contains("folder")) {
                QString bucket;
                if (parent || !parseFolderPath(args.value("folder").toString(), &bucket, &folder)
                    || bucket != ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(type))
                    || (!folder.isEmpty() && !project->findFolderByPath(bucket, folder)))
                    return {false, {}, "INVALID_FOLDER", "folder must identify an existing directory in the item's bucket"};
            }
            ProjectItem* item = projectManager->createItem(parent, name, type, folder, {}, nullptr, variableKind);
            if (item)
            {
                ActionResult r;
                r.success = true;
                r.data = QJsonObject{
                    {"success", true},
                    {"name", item->name()},
                    {"type", itemTypeToString(item->type)},
                    {"object_id", static_cast<qint64>(itemShortID(item))},
                    {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, item))},
                    {"guid", item->guid().toString(QUuid::WithoutBraces)},
                    {"path", buildItemFullPath(project, item)}
                };
                return r;
            }
            else
            {
                return {false, {}, "CREATE_ITEM_FAILED", "Failed to create item"};
            }
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "rename_item";
        def.displayName = "Rename Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString path = args["guid"].toString(args["path"].toString());
            uint32_t handle = static_cast<uint32_t>(args["object_id"].toInteger(
                                    static_cast<qint64>(args["object_id"].toDouble(0))));
            QString newName = args["new_name"].toString();

            if ((path.isEmpty() && handle == 0) || newName.isEmpty())
                return {false, {}, "INVALID_ARGS", "path/object_id and new_name are required"};

            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            ProjectItem* item = resolveItemByPathOrHandle(project, path, handle);
            if (handle == 0) {
                const auto selected = resolveProjectSelector(project, path);
                if (!selected.ok)
                    return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
                item = selected.item;
            }
            if (!item)
                return {false, {}, "ITEM_NOT_FOUND",
                        QString("Item '%1' (id=%2) not found").arg(path).arg(handle)};

            NameValidator::Result vr;
            if (!NameValidator::validateItemName(newName, item->type, &vr))
                return {false, {}, "INVALID_NAME", NameValidator::resultMessage(vr)};

            QString oldName = item->name();
            if (!projectManager->renameItem(item, newName))
                return {false, {}, "RENAME_FAILED",
                        QString("Failed to rename '%1' to '%2'").arg(oldName, newName)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success", true},
                {"old_name", oldName},
                {"new_name", item->name()}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "delete_item";
        def.displayName = "Delete Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            QString path = args["path"].toString();
            uint32_t handle = static_cast<uint32_t>(args["object_id"].toInteger(0));

            if (path.isEmpty() && handle == 0)
                return {false, {}, "INVALID_ARGS", "path or object_id is required"};

            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            if (!path.isEmpty() && handle != 0)
            {
                ProjectItem* byPath = findItemByPathInProject(project, path);
                ProjectItem* byID = findItemByLegacyHandle(project, handle);
                if (byPath && byID && byPath != byID)
                    return {false, {}, "INVALID_ARGS", "path and object_id refer to different items"};
            }

            ProjectItem* item = resolveItemByPathOrHandle(project, path, handle);
            if (!path.isEmpty()) {
                const auto selected = resolveProjectSelector(project, path);
                if (!selected.ok)
                    return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
                item = selected.item;
            }

            if (!item)
            {
                return {false, {}, "ITEM_NOT_FOUND",
                        handle != 0
                            ? QString("Item with object_id '%1' not found").arg(handle)
                            : QString("Item '%1' not found").arg(path)};
            }


            QString attenuationReferenceError;
            ProjectManager::isReferencedAttenuation(item, nullptr, &attenuationReferenceError);
            if (!attenuationReferenceError.isEmpty())
                return {false, {}, "INVALID_PROJECT", attenuationReferenceError};

            const QString deletedPath = buildItemFullPath(project, item);
            const qint64 deletedID = static_cast<qint64>(itemShortID(item));
            const qint64 deletedHandle = static_cast<qint64>(LegacySessionHandles::handleFor(project, item));
            if (!projectManager->deleteItem(item)) {
                ActionResult failed;
                failed.errorCode = QStringLiteral("DELETE_FAILED");
                failed.errorMessage = QStringLiteral("The item could not be deleted");
                return failed;
            }

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"success", true},
                {"deleted_object_id", deletedID},
                {"deleted_authoring_handle", deletedHandle},
                {"deleted_path", deletedPath}
            };
            return r;
        };
        mgr.registerAction(def);
    }



    {
        ActionDef def;
        def.id = "select_project_item";
        def.requiresDesktop = true;
        def.displayName = "Select Project Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = desktopCommandInputSchema(def.id);

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "select_item";
        def.requiresDesktop = true;
        def.displayName = "Select Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = desktopCommandInputSchema(def.id);

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "move_item";
        def.displayName = "Move Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            QString path = args["path"].toString().trimmed();
            uint32_t handle = static_cast<uint32_t>(args["object_id"].toDouble(0));
            QString newParentPath = args["new_parent"].toString().trimmed();
            uint32_t newParentID = static_cast<uint32_t>(args["new_parent_id"].toDouble(0));

            if (path.isEmpty() && handle == 0)
                return {false, {}, "INVALID_ARGS", "path or object_id is required"};
            if (newParentPath.isEmpty() && newParentID == 0 && !args.contains("folder"))
                return {false, {}, "INVALID_ARGS", "new_parent, new_parent_id or folder is required"};

            ProjectItem* item = resolveItemByPathOrHandle(project, path, handle);
            if (!item)
                return {false, {}, "ITEM_NOT_FOUND",
                        QString("Item '%1' (id=%2) not found").arg(path).arg(handle)};

            if (args.contains("folder")) {
                QString bucket, relative;
                if (!newParentPath.isEmpty() || newParentID != 0
                    || !parseFolderPath(args.value("folder").toString(), &bucket, &relative)
                    || !projectManager->moveEntriesToFolder({item}, {}, bucket, relative))
                    return {false, {}, "MOVE_FAILED", "Cannot move the item into the requested project directory"};
                return {true, {{"guid", item->guid().toString(QUuid::WithoutBraces)},
                               {"path", project->itemPath(item)}, {"folder", args.value("folder")}}};
            }
            ProjectItem* newParent = resolveItemByPathOrHandle(project, newParentPath, newParentID);
            if (!newParent)
                return {false, {}, "PARENT_NOT_FOUND",
                        QString("New parent '%1' (id=%2) not found").arg(newParentPath).arg(newParentID)};

            bool success = projectManager->moveItem(item, newParent);
            if (!success)
                return {false, {}, "MOVE_FAILED",
                        QString("Failed to move '%1' to '%2'").arg(item->name(), newParent->name())};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"name", item->name()},
                {"object_id", static_cast<qint64>(itemShortID(item))},
                {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, item))},
                {"new_parent", newParent->name()},
                {"new_parent_id", static_cast<qint64>(itemShortID(newParent))},
                {"new_parent_authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, newParent))}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    for (const auto* name : {"duplicate_items", "create_parent"}) {
        ActionDef def;
        def.id = QLatin1String(name);
        def.displayName = def.id == "create_parent" ? "Create Parent" : "Duplicate Items";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [projectManager, id = def.id](const QJsonObject& args) -> ActionResult {
            auto* project = projectManager ? projectManager->currentProject() : nullptr;
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            QList<ProjectItem*> items;
            const auto resolved = resolveItemList(project, args.value("items").toArray(), items);
            if (!resolved.success) return resolved;
            const auto describe = [project](const ProjectItem* item) {
                return QJsonObject{{"guid", item->guid().toString(QUuid::WithoutBraces)}, {"name", item->name()},
                    {"path", project->itemPath(item)}, {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, item))}};
            };
            if (id == "create_parent") {
                const auto type = stringToItemType(args.value("type").toString());
                QString error;
                if (!type || !projectManager->canCreateParentContainer(items, *type, &error))
                    return {false, {}, "INVALID_PARENT", error};
                auto* parent = projectManager->createParentContainer(items, *type, args.value("name").toString());
                if (!parent) return {false, {}, "CREATE_FAILED", "Cannot create the requested parent"};
                return {true, describe(parent)};
            }
            const auto roots = projectManager->normalizeSubtreeItems(items);
            if (roots.isEmpty() || !projectManager->canDuplicateItems(roots))
                return {false, {}, "NOT_ELIGIBLE", "The selected objects cannot be duplicated"};
            QJsonArray copies;
            for (const auto* item : projectManager->duplicateItems(roots))
                copies.append(describe(item));
            if (copies.size() != roots.size())
                return {false, {{"items", copies}}, "DUPLICATE_FAILED", "Could not duplicate every selected object"};
            return {true, {{"items", copies}}};
        };
        mgr.registerAction(def);
    }

    for (const auto& kind : { std::make_pair(QString("copy_item"), ProjectManager::ClipboardOp::Copy),
                              std::make_pair(QString("cut_item"),  ProjectManager::ClipboardOp::Cut) })
    {
        ActionDef def;
        def.id = kind.first;
        def.paramSchema = commandInputSchema(def.id);
        def.displayName = (kind.second == ProjectManager::ClipboardOp::Copy) ? "Copy Item" : "Cut Item";
        def.category = "project";
        def.undoable = false;
        const ProjectManager::ClipboardOp op = kind.second;
        def.handler = [projectManager, op](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            QList<ProjectItem*> items;
            if (args.contains("items")) {
                const auto resolved = resolveItemList(project, args.value("items").toArray(), items);
                if (!resolved.success) return resolved;
            } else {
                const QString path = args.value("path").toString().trimmed();
                const auto handle = static_cast<uint32_t>(args.value("object_id").toInteger());
                auto* item = resolveItemByPathOrHandle(project, path, handle);
                if (!item)
                    return {false, {}, "ITEM_NOT_FOUND",
                            QString("Item '%1' (id=%2) not found").arg(path).arg(handle)};
                items.append(item);
            }
            const int stored = projectManager->setClipboard(items, op);
            if (stored == 0)
                return {false, {}, "NOT_ELIGIBLE", "The selected objects cannot be placed on the clipboard"};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"stored", stored},
                {"op", (op == ProjectManager::ClipboardOp::Copy) ? "copy" : "cut"}
            };
            if (items.size() == 1) {
                const auto* item = items.front();
                r.data["name"] = item->name();
                r.data["object_id"] = static_cast<qint64>(itemShortID(item));
                r.data["type"] = itemTypeToString(item->type);
            }
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "paste_item";
        def.displayName = "Paste Item";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            QString targetPath = args["target_path"].toString().trimmed();
            uint32_t targetID = static_cast<uint32_t>(args["target_object_id"].toDouble(0));
            const QString bucket = args.value("target_bucket").toString();
            if (!bucket.isEmpty() && !project->getBucketForFolder(bucket))
                return {false, {}, "INVALID_PATH", "Unknown project bucket: " + bucket};
            ProjectItem* target = bucket.isEmpty() ? resolveItemByPathOrHandle(project, targetPath, targetID) : nullptr;
            if (bucket.isEmpty() && !target)
                return {false, {}, "PARENT_NOT_FOUND",
                        QString("Target '%1' (id=%2) not found").arg(targetPath).arg(targetID)};

            QString srcPath = args["source_path"].toString().trimmed();
            uint32_t srcID = static_cast<uint32_t>(args["source_object_id"].toDouble(0));
            if (!srcPath.isEmpty() || srcID != 0) {
                ProjectItem* src = resolveItemByPathOrHandle(project, srcPath, srcID);
                if (!src)
                    return {false, {}, "SOURCE_NOT_FOUND",
                            QString("Source '%1' (id=%2) not found").arg(srcPath).arg(srcID)};
                const QString opStr = args["op"].toString().trimmed().toLower();
                const ProjectManager::ClipboardOp op = (opStr == "cut")
                    ? ProjectManager::ClipboardOp::Cut : ProjectManager::ClipboardOp::Copy;
                if (!bucket.isEmpty() && op == ProjectManager::ClipboardOp::Cut)
                    return {false, {}, "PASTE_FAILED", "Cut objects require an object destination"};
                if (projectManager->setClipboard(QList<ProjectItem*>{ src }, op) == 0)
                    return {false, {}, "NOT_ELIGIBLE",
                            QString("'%1' cannot be placed on the clipboard.").arg(src->name())};
            }

            if (!bucket.isEmpty() && projectManager->clipboardOp() == ProjectManager::ClipboardOp::Cut)
                return {false, {}, "PASTE_FAILED", "Cut objects require an object destination"};
            const int expected = projectManager->clipboardCount();
            const auto created = bucket.isEmpty() ? projectManager->pasteClipboard(target)
                                                  : projectManager->pasteClipboardAtBucketRoot(bucket);
            if (created.empty())
                return {false, {}, "PASTE_FAILED", "Nothing was pasted (empty clipboard or incompatible target)"};

            QJsonArray items;
            for (ProjectItem* it : created) {
                items.append(QJsonObject{
                    {"name", it->name()},
                    {"object_id", static_cast<qint64>(itemShortID(it))},
                    {"authoring_handle", static_cast<qint64>(LegacySessionHandles::handleFor(project, it))},
                    {"guid", it->guid().toString(QUuid::WithoutBraces)},
                    {"path", buildItemFullPath(project, it)}
                });
            }
            ActionResult r;
            r.success = true;
            r.data = QJsonObject{ {"pasted", static_cast<int>(created.size())}, {"items", items} };
            if (items.size() != expected)
                return {false, r.data, "PASTE_FAILED", "Only part of the clipboard selection was pasted"};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "paste_properties";
        def.displayName = "Paste Properties";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager)
                return {false, {}, "PROJECT_MANAGER_NOT_AVAILABLE", "ProjectManager is not available"};
            if (!projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            ProjectData* project = projectManager->currentProject();
            if (!project)
                return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            QString srcPath = args["source_path"].toString().trimmed();
            uint32_t srcID = static_cast<uint32_t>(args["source_object_id"].toDouble(0));
            QString tgtPath = args["target_path"].toString().trimmed();
            uint32_t tgtID = static_cast<uint32_t>(args["target_object_id"].toDouble(0));
            QList<ProjectItem*> targets;
            if (args.contains("targets")) {
                const auto resolved = resolveItemList(project, args.value("targets").toArray(), targets);
                if (!resolved.success) return resolved;
            } else {
                auto* target = resolveItemByPathOrHandle(project, tgtPath, tgtID);
                if (!target)
                    return {false, {}, "ITEM_NOT_FOUND",
                            QString("Target '%1' (id=%2) not found").arg(tgtPath).arg(tgtID)};
                targets.append(target);
            }

            const ProjectItem* source = nullptr;
            if (srcPath.isEmpty() && srcID == 0) {
                const auto sources = projectManager->resolveClipboardSources();
                if (sources.size() != 1)
                    return {false, {}, "PASTE_PROPERTIES_FAILED", "Paste Properties requires one source on the clipboard"};
                source = sources.front();
            } else {
                source = resolveItemByPathOrHandle(project, srcPath, srcID);
                if (!source)
                    return {false, {}, "SOURCE_NOT_FOUND",
                            QString("Source '%1' (id=%2) not found").arg(srcPath).arg(srcID)};
            }
            if (!projectManager->pasteProperties(source, targets))
                return {false, {}, "PASTE_PROPERTIES_FAILED", "Cannot paste properties to the selected objects"};
            QJsonArray guids;
            for (const auto* target : targets)
                guids.append(target->guid().toString(QUuid::WithoutBraces));
            QJsonObject result{{"source", source->name()}, {"targets", guids}};
            if (targets.size() == 1) {
                result["target"] = targets.front()->name();
                result["target_object_id"] = static_cast<qint64>(itemShortID(targets.front()));
            }
            return {true, result};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_item_property";
        def.displayName = "Set Item Property";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            ProjectData* project = projectManager->currentProject();
            if (!project) return {false, {}, "NO_PROJECT_OPEN", "Project closed during command"};

            QString path = args["path"].toString().trimmed();
            uint32_t handle = static_cast<uint32_t>(args["object_id"].toInteger(
                                    static_cast<qint64>(args["object_id"].toDouble(0))));
            uint32_t authoringHandle = static_cast<uint32_t>(args["authoring_handle"].toInteger(
                                    static_cast<qint64>(args["authoring_handle"].toDouble(0))));
            QString propertyName = args["property"].toString().trimmed();

            if ((path.isEmpty() && handle == 0 && authoringHandle == 0) || propertyName.isEmpty())
                return {false, {}, "INVALID_ARGS",
                        "path/object_id/authoring_handle and property are required"};
            const QString overrideOperation = args.value(
                QStringLiteral("override_operation")).toString();
            const bool clearOverride =
                overrideOperation == QLatin1String("clear_override")
                || overrideOperation == QLatin1String("clear_platform_override");
            if (!args.contains(QStringLiteral("value")) && !clearOverride)
                return {false, {}, "INVALID_ARGS", "value is required"};

            ProjectItem* item = nullptr;
            if (authoringHandle != 0)
            {
                item = LegacySessionHandles::findItem(project, authoringHandle);
                if (!item)
                    return {false, {}, "ITEM_NOT_FOUND",
                            QString("Item with authoring_handle=%1 not found").arg(authoringHandle)};
            }
            if (!item && !path.isEmpty()) {
                const auto selected = resolveProjectSelector(project, path);
                if (!selected.ok)
                    return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
                item = selected.item;
            }
            if (!item)
                item = resolveItemByPathOrHandle(project, path, handle);
            if (!item)
                return {false, {}, "ITEM_NOT_FOUND",
                        QString("Item '%1' (id=%2) not found").arg(path).arg(handle)};
            if (claimsFieldGroupItemProperty(*item, propertyName))
                return {false, {}, "FIELD_GROUP_COMMAND_REQUIRED",
                        "Use field group commands to edit Output, Send, or Spatial Rating"};
            if (clearOverride && !claimsPlayableItemProperty(item, propertyName)
                && !claimsFilterItemProperty(item, propertyName)) {
                const bool busOutputVolume =
                    item->comp<VBus>() != nullptr
                    && propertyName == QStringLiteral("outputBusVolume");
                const bool busEffects = item->type == ProjectItem::Type::Bus
                    && propertyName == QStringLiteral("effects");
                if (!busOutputVolume && !busEffects)
                    return {false, {}, "INVALID_ARGS",
                            "Clear Override is only valid for generated playable properties"};
            }

            for (const auto& route : kItemPropertyRoutes) {
                if (route.claims(item, propertyName))
                    return route.handle(projectManager, item, propertyName, args,
                                        ActionManager::instance().executeOriginator());
            }
            return {false, {}, "UNKNOWN_PROPERTY",
                    QString("Unknown property '%1'").arg(propertyName)};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_pack_export_current_platform";
        def.displayName = "Set Pack Platform";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            if (args.contains("platform") || !args.value("platform_id").isString())
                return {false, {}, "INVALID_ARGS", "Use the 'platform_id' string argument"};

            const QString newValue = args.value("platform_id").toString();
            QString platformError;
            if (!ProjectPlatformSemantics::validateIds({newValue}, projectManager->currentProject()->platforms, &platformError))
                return {false, {}, "INVALID_ARGS", platformError};
            const QString oldValue = projectManager->getPackExportCurrentPlatform();

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"platform_id", newValue}};

            if (newValue == oldValue) {
                return r;
            }

            projectManager->setPackExportCurrentPlatformInternal(newValue);

            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_pack_export_selected_platforms";
        def.displayName = "Set Pack Platforms";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            if (args.contains("platforms") || !args.value("platform_ids").isArray())
                return {false, {}, "INVALID_ARGS", "Use the 'platform_ids' array argument"};

            QStringList newValue;
            for (const auto& v : args.value("platform_ids").toArray())
                newValue.append(v.toString());
            QString platformError;
            if (!ProjectPlatformSemantics::validateIds(newValue, projectManager->currentProject()->platforms, &platformError))
                return {false, {}, "INVALID_ARGS", platformError};

            const QStringList oldValue = projectManager->getPackExportSelectedPlatforms();

            ActionResult r;
            r.success = true;
            QJsonArray echo;
            for (const auto& p : newValue) echo.append(p);
            r.data = QJsonObject{{"platform_ids", echo}};

            if (newValue == oldValue) {
                return r;
            }

            projectManager->setPackExportSelectedPlatformsInternal(newValue);

            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_project_languages";
        def.displayName = "Set Target Languages";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            if (!args.contains("languages") || !args.value("languages").isArray())
                return {false, {}, "INVALID_ARGS", "'languages' array argument is required"};

            QStringList requested;
            for (const auto& v : args.value("languages").toArray())
                requested.append(v.toString());

            const auto normalized = ProjectLanguageSemantics::normalize(requested);
            if (!normalized.ok())
                return {false, {}, "INVALID_ARGS", normalized.error};

            const QStringList newValue = normalized.value;
            const QStringList oldValue = projectManager->getProjectLanguages();

            ActionResult r;
            r.success = true;
            QJsonArray echo;
            for (const auto& lang : newValue) echo.append(lang);
            r.data = QJsonObject{{"languages", echo}};

            if (newValue == oldValue) {
                return r;
            }

            projectManager->setProjectLanguagesInternal(newValue);

            r.undoFn = [oldValue]() {
                ProjectManager::instance().setProjectLanguagesInternal(oldValue);
            };
            r.redoFn = [newValue]() {
                ProjectManager::instance().setProjectLanguagesInternal(newValue);
            };
            r.undoText = QStringLiteral("Set Target Languages");
            r.projectMetadataWrite = true;
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_pack_build_output_dir";
        def.displayName = "Set Pack Build Output Directory";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            const QJsonValue path = args.value("path");
            if (!path.isString() || !PathUtils::isValidPackBuildOutputDir(path.toString(), projectManager->currentProject()->projectPath))
                return {false, {}, "INVALID_ARGS",
                        QStringLiteral("Pack output must use a valid directory path. ")
                            + PathUtils::packBuildOutputLocationError()};
            const QString newValue = PathUtils::normalizePackBuildOutputDir(
                path.toString(), projectManager->currentProject()->projectPath);
            const QString oldValue = projectManager->packBuildOutputDir();

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"path", newValue}};

            if (newValue == oldValue) {
                return r;
            }

            projectManager->setPackBuildOutputDir(newValue);

            r.undoFn = [oldValue]() {
                ProjectManager::instance().setPackBuildOutputDirInternal(oldValue);
            };
            r.redoFn = [newValue]() {
                ProjectManager::instance().setPackBuildOutputDir(newValue);
            };
            r.undoText = QStringLiteral("Set Pack Build Output Directory");
            r.projectMetadataWrite = true;
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_build_auto_clean_redundant_exports";
        def.displayName = "Set Auto-clean Redundant Exports";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            const QJsonValue enabled = args.value("enabled");
            if (!enabled.isBool())
                return {false, {}, "INVALID_ARGS", "'enabled' boolean argument is required"};
            const bool nextEnabled = enabled.toBool();
            const bool previousEnabled = projectManager->currentProject()->buildAutoCleanRedundantExports;
            ActionResult result;
            result.success = true;
            result.data = QJsonObject{{"enabled", nextEnabled}};
            if (nextEnabled == previousEnabled) return result;
            projectManager->setBuildAutoCleanRedundantExportsInternal(nextEnabled);
            result.undoFn = [previousEnabled]() {
                ProjectManager::instance().setBuildAutoCleanRedundantExportsInternal(previousEnabled);
            };
            result.redoFn = [nextEnabled]() {
                ProjectManager::instance().setBuildAutoCleanRedundantExportsInternal(nextEnabled);
            };
            result.undoText = QStringLiteral("Set Auto-clean Redundant Exports");
            result.projectMetadataWrite = true;
            return result;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_build_project_data_export";
        def.displayName = "Set Project Data Export";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            const QJsonValue enabled = args.value("enabled");
            if (!enabled.isBool())
                return {false, {}, "INVALID_ARGS", "'enabled' boolean argument is required"};
            const bool nextEnabled = enabled.toBool();
            const bool previousEnabled = projectManager->currentProject()->buildExportProjectData;
            ActionResult result;
            result.success = true;
            result.data = QJsonObject{{"enabled", nextEnabled}};
            if (nextEnabled == previousEnabled) return result;
            projectManager->setBuildProjectDataExportInternal(nextEnabled);
            result.undoFn = [previousEnabled]() {
                ProjectManager::instance().setBuildProjectDataExportInternal(previousEnabled);
            };
            result.redoFn = [nextEnabled]() {
                ProjectManager::instance().setBuildProjectDataExportInternal(nextEnabled);
            };
            result.undoText = QStringLiteral("Set Project Data Export");
            result.projectMetadataWrite = true;
            return result;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_build_pack_metadata_export";
        def.displayName = "Set Pack Metadata Export";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            const QJsonValue enabled = args.value("enabled");
            if (!enabled.isBool())
                return {false, {}, "INVALID_ARGS", "'enabled' boolean argument is required"};
            const bool nextEnabled = enabled.toBool();
            const bool previousEnabled = projectManager->currentProject()->buildExportPackMetadata;
            ActionResult result;
            result.success = true;
            result.data = QJsonObject{{"enabled", nextEnabled}};
            if (nextEnabled == previousEnabled) return result;
            projectManager->setBuildPackMetadataExportInternal(nextEnabled);
            result.undoFn = [previousEnabled]() {
                ProjectManager::instance().setBuildPackMetadataExportInternal(previousEnabled);
            };
            result.redoFn = [nextEnabled]() {
                ProjectManager::instance().setBuildPackMetadataExportInternal(nextEnabled);
            };
            result.undoText = QStringLiteral("Set Pack Metadata Export");
            result.projectMetadataWrite = true;
            return result;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_build_waveform_settings";
        def.displayName = "Set Waveform Export Settings";
        def.category = "project";
        def.undoable = true;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};
            const auto* project = projectManager->currentProject();
            const QJsonValue enabled = args.value("enabled");
            const QJsonValue path = args.value("path");
            if (!enabled.isBool() || !path.isString()
                || !PathUtils::isValidWaveformBuildOutputDir(path.toString(), project->projectPath))
                return {false, {}, "INVALID_ARGS",
                    "Waveform output must use a valid directory outside the project root and object directories."};
            const bool nextEnabled = enabled.toBool();
            const QString nextPath = PathUtils::normalizePackBuildOutputDir(path.toString(), project->projectPath);
            const bool previousEnabled = project->buildExportWaveforms;
            const QString previousPath = project->buildWaveformOutputDir;
            ActionResult result;
            result.success = true;
            result.data = QJsonObject{{"enabled", nextEnabled}, {"path", nextPath}};
            if (nextEnabled == previousEnabled && nextPath == previousPath) return result;
            projectManager->setBuildWaveformSettingsInternal(nextEnabled, nextPath);
            result.undoFn = [previousEnabled, previousPath]() {
                ProjectManager::instance().setBuildWaveformSettingsInternal(previousEnabled, previousPath);
            };
            result.redoFn = [nextEnabled, nextPath]() {
                ProjectManager::instance().setBuildWaveformSettingsInternal(nextEnabled, nextPath);
            };
            result.undoText = QStringLiteral("Set Waveform Export Settings");
            result.projectMetadataWrite = true;
            return result;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_action_pack_targeting";
        def.displayName = "Set Action Pack Targeting";
        def.category = "project";
        def.undoable = false;
        def.paramSchema = commandInputSchema(def.id);
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            if (args.contains("platforms")
                || (args.contains("platform_ids") && !args.value("platform_ids").isArray()))
                return {false, {}, "INVALID_ARGS", "Use the 'platform_ids' array argument"};

            harken::studio::types::ObjectId stableId{};
            if (!parseObjectIdJson(args.value("stableId"), &stableId) || harken::studio::types::IsNull(stableId))
                return {false, {}, "INVALID_ARGS", "'stableId' argument is required"};

            const std::set<harken::studio::types::ObjectId> validIds =
                ProjectPackExporter::CollectActionStableIds(*projectManager->currentProject());
            if (!validIds.count(stableId))
                return {false, {}, "ACTION_NOT_FOUND",
                        QStringLiteral("Stable id %1 does not resolve to an Action")
                            .arg(objectIdString(stableId))};

            QStringList platforms;
            for (const auto& v : args.value("platform_ids").toArray())
                platforms.append(v.toString());
            QString platformError;
            if (!ProjectPlatformSemantics::validateIds(platforms, projectManager->currentProject()->platforms, &platformError))
                return {false, {}, "INVALID_ARGS", platformError};

            const bool allPlatforms = args.contains("allPlatforms")
                ? args.value("allPlatforms").toBool()
                : platforms.isEmpty();

            std::optional<QString> language;
            if (args.contains("language")) {
                if (!args.value("language").isString())
                    return {false, {}, "INVALID_ARGS", "'language' must be a string"};
                language = args.value("language").toString();
                if (!language->isEmpty() && !ProjectLanguageSemantics::buildLanguages(
                        *projectManager->currentProject()).contains(*language))
                    return {false, {}, "INVALID_ARGS", "Unknown project language"};
            }

            std::vector<ActionPackTargeting> before = projectManager->getActionPackTargeting();
            std::vector<ActionPackTargeting> working = before;
            const ActionPackTargeting updated{stableId, allPlatforms,
                allPlatforms ? QStringList{} : platforms, language};
            if (language) {
                auto entry = std::find_if(working.begin(), working.end(), [&](const auto& value) {
                    return value.stableId == stableId && value.language == language;
                });
                if (entry == working.end()) working.push_back(updated);
                else *entry = updated;
            } else {
                working.erase(std::remove_if(working.begin(), working.end(),
                    [&](const auto& entry) { return entry.stableId == stableId; }), working.end());
                if (!allPlatforms) working.push_back(updated);
            }

            ActionResult r;
            r.success = true;
            QJsonArray echo;
            for (const auto& p : platforms) echo.append(p);
            r.data = QJsonObject{{"stableId", objectIdString(stableId)},
                                 {"allPlatforms", allPlatforms},
                                 {"platform_ids", echo}};

            if (language) r.data.insert("language", *language);

            if (working == before)
                return r;

            projectManager->setActionPackTargetingInternal(std::move(working));
            return r;
        };
        mgr.registerAction(def);
    }

}

}
