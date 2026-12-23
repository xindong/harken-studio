#include "AuthoringPolicy.h"

#include "ActionStepUtils.h"
#include "Components/VAction.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "ProjectTypes.h"

#include <QSet>

#include <algorithm>

namespace harken::studio::AuthoringPolicy {
namespace {

TimelineValidation validateDependencies(const ProjectItem& item,
                                        const TimelineItemResolver& resolve,
                                        const ObjectResolver& resolveObject,
                                        bool newAuthoring)
{
    QSet<const ProjectItem*> visited;
    std::vector<const ProjectItem*> pending{&item};
    while (!pending.empty()) {
        const ProjectItem* current = pending.back();
        pending.pop_back();
        if (!current || visited.contains(current)) continue;
        visited.insert(current);
        if (const auto* track = current->comp<VTrack>()) {
            if (resolve)
                for (const Clip& clip : track->clips.items)
                    pending.push_back(resolve(clip.targetGuid));
        }
        if (const auto* selection = current->comp<VSelection>()) {
            if (newAuthoring) {
                const auto validity = selection->transitions.validate();
                if (!validity)
                    return TimelineValidation::failure(
                        TimelineError::InvalidJson, validity.message, validity.index);
            }
            if (resolve)
                for (const TransitionRuleDef& rule : selection->transitions.rules)
                    for (const auto* endpoint : {&rule.source, &rule.target})
                        if (endpoint->isChild()) pending.push_back(resolve(endpoint->child));
        }
        if (const auto* action = current->comp<VAction>()) {
            const auto reference = [&](uint32_t objectID, const QString& name,
                                        VActionStep::Type stepType,
                                        const QString& field) -> TimelineValidation {
                const ProjectItem* target = objectID != 0 && resolveObject
                    ? resolveObject(objectID) : nullptr;
                if (newAuthoring && (objectID != 0 || !name.isEmpty())
                    && (!target || !EditorUtils::canActionStepReferenceObject(
                        stepType, target->type, target->objectID, current->objectID)))
                    return TimelineValidation::failure(
                        TimelineError::AuthoringRestricted,
                        QStringLiteral("New Action %1 must resolve to a compatible object identity; select the referenced object before authoring it.")
                            .arg(field));
                pending.push_back(target);
                return TimelineValidation::success();
            };
            for (const auto& step : action->steps) {
                const auto target = reference(step.targetObjectID, step.targetName,
                                              step.type, QStringLiteral("target"));
                if (!target) return target;
                const auto* catalogEntry =
                    EditorUtils::actionStepCatalogEntry(step.type);
                if (catalogEntry && catalogEntry->supportsQuantize) {
                    const auto timing = reference(step.quantize.referenceObjectID,
                        step.quantize.referenceName, VActionStep::Type::Play,
                        QStringLiteral("timing reference"));
                    if (!timing) return timing;
                }
            }
        }
        for (const auto& child : current->children)
            pending.push_back(child.get());
    }
    return TimelineValidation::success();
}

}

bool supportsObjectColorEditing()
{
    return false;
}

TimelineValidation validateTemplate(const QJsonObject& templateData)
{
    std::vector<QJsonObject> pending;
    for (const auto* section : {"content", "variables", "actions"})
        for (const auto& value : templateData.value(QLatin1String(section)).toArray())
            pending.push_back(value.toObject());
    while (!pending.empty()) {
        const QJsonObject item = pending.back();
        pending.pop_back();
        const auto components = item.value(QStringLiteral("components")).toObject();
        const auto selection = components.value(QStringLiteral("selection")).toObject();
        if (selection.contains(QStringLiteral("transitions"))) {
            QString error;
            if (!TransitionTableDef::fromJson(
                    selection.value(QStringLiteral("transitions")).toObject(), &error))
                return TimelineValidation::failure(TimelineError::InvalidJson, error);
        }
        for (const auto& child : item.value(QStringLiteral("children")).toArray())
            pending.push_back(child.toObject());
    }
    return TimelineValidation::success();
}

TimelineValidation validateTimeline(const ProjectItem& item,
                                    const TimelineItemResolver& resolve,
                                    const ObjectResolver& resolveObject)
{
    return validateDependencies(item, resolve, resolveObject, false);
}

TimelineValidation validateNewSubtree(const ProjectItem& item,
                                      const ProjectItem* destinationParent,
                                      const TimelineItemResolver& resolve,
                                      const ObjectResolver& resolveObject)
{
    if (destinationParent
        && (destinationParent->type == ProjectItem::Type::Track
            || destinationParent->type == ProjectItem::Type::Segment)) {
        const auto context = validateTimeline(*destinationParent, resolve, resolveObject);
        if (!context) return context;
    }
    return validateDependencies(item, resolve, resolveObject, true);
}

}
