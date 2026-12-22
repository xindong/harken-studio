#include "TransitionRuleEditing.h"

#include "Core/ActionManager.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/Components/VSound.h"
#include "Core/Components/VSelection.h"
#include "Core/ItemTypeIcons.h"
#include "Core/LanguageContextService.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/SoundSourceEditing.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineSemantics.h"

#include <QCoreApplication>
#include <QJsonObject>

#include <algorithm>

namespace harken::studio {

namespace TransitionRuleEditing {

const TransitionTableDef* table(const ProjectItem* container)
{
    const auto* selection = container ? container->comp<VSelection>() : nullptr;
    return selection ? &selection->transitions : nullptr;
}

const TransitionRuleDef* find(const ProjectItem* container, const TransitionEndpoints& endpoints)
{
    const TransitionTableDef* rules = table(container);
    const int index = rules ? rules->indexOf(endpoints) : -1;
    return index < 0 ? nullptr : &rules->rules[static_cast<size_t>(index)];
}

bool commit(ProjectItem* container, const TransitionTableDef& candidate,
            const QString& undoText, QObject* source)
{
    if (!container)
        return false;
    return ActionManager::instance().execute(
        QStringLiteral("set_item_property"),
        QJsonObject{
            {QStringLiteral("authoring_handle"), static_cast<qint64>(container->objectID)},
            {QStringLiteral("property"), QStringLiteral("transitions")},
            {QStringLiteral("value"), candidate.toJson()},
            {QStringLiteral("undo_text"), undoText}},
        ActionSource::GUI, source).success;
}

bool update(ProjectItem* container, const TransitionEndpoints& endpoints,
            const std::function<void(TransitionRuleDef&)>& edit,
            const QString& undoText, QObject* source)
{
    const TransitionTableDef* rules = table(container);
    const int index = rules ? rules->indexOf(endpoints) : -1;
    if (index < 0)
        return false;
    TransitionRuleDef rule = rules->rules[static_cast<size_t>(index)];
    edit(rule);
    if (rule == rules->rules[static_cast<size_t>(index)])
        return false;
    TransitionTableDef candidate = *rules;
    return candidate.updateRule(index, rule) && commit(container, candidate, undoText, source);
}

}

namespace {

constexpr double kPlaceholderBodySeconds = 4.0;
constexpr double kPlaceholderEdgeSeconds = 2.0;

struct Extent
{
    double pickup = kPlaceholderEdgeSeconds;
    double body = kPlaceholderBodySeconds;
    double tail = kPlaceholderEdgeSeconds;
};

double seconds(int64_t coordinate, const SegmentTimeSpec& time)
{
    return std::max(0.0, TimelineCoordinates::toSeconds(coordinate, time).value_or(0.0));
}

Extent describe(const TransitionEndpoint& endpoint, TransitionPreviewClip* clip)
{
    Extent extent;
    if (endpoint.isAny()) {
        clip->name = QCoreApplication::translate("TransitionPreview", "* (Any)");
        return extent;
    }
    if (endpoint.isNone()) {
        clip->name = QCoreApplication::translate("TransitionPreview", "None");
        return {0.0, 0.0, 0.0};
    }
    auto& manager = ProjectManager::instance();
    const ProjectItem* item = manager.findItemByGuid(endpoint.child);
    if (!item) {
        clip->name = QCoreApplication::translate("TransitionPreview", "Missing");
        return extent;
    }
    clip->name = item->name;
    clip->icon = iconForItem(*item);
    if (item->color != 0)
        clip->color = QColor::fromRgba(item->color);
    if (item->comp<VSound>()) {
        const auto* source = SoundSourceEditing::activeSource(*item,
            PlatformContextService::instance().context().primary,
            SoundSourceEditing::previewLanguage(*item, LanguageContextService::instance().language()));
        const auto* asset = source ? AssetRegistry::instance().getAsset(source->sourceId) : nullptr;
        if (!asset || asset->absolutePath.isEmpty() || asset->metadata.totalSamples == 0
            || asset->metadata.sampleRate == 0)
            return extent;
        const SourceWaveformView view(*source, asset->metadata.totalSamples);
        if (view.endFrame() <= view.startFrame())
            return extent;
        clip->known = true;
        clip->waveformPath = asset->absolutePath;
        clip->waveformView = view;
        return {0.0, double(view.endFrame() - view.startFrame()) / asset->metadata.sampleRate, 0.0};
    }
    const TimelineSemanticsResult span = TimelineSemantics::nominalSpanOf(
        *item, [&manager](const QUuid& id) { return manager.findItemByGuid(id); });
    if (!span || span.nominal.end <= span.nominal.start)
        return extent;
    clip->known = true;
    return {seconds(span.pickup, span.time), seconds(span.nominal.end - span.nominal.start, span.time),
            seconds(span.tail, span.time)};
}

}

TransitionPreview buildTransitionPreview(const ProjectItem& container, const TransitionRuleDef& rule)
{
    const EffectiveTransitionRule effective = TransitionSemantics::effectiveRule(*container.comp<VSelection>(), rule);
    TransitionPreview preview;
    preview.fadeOut = effective.fadeOut.value;
    preview.fadeIn = effective.fadeIn.value;

    const Extent source = describe(rule.source, &preview.source);
    preview.source.start = -(source.pickup + source.body);
    preview.source.end = source.tail;
    preview.source.playedStart = preview.source.start;
    preview.source.playedEnd = effective.postExit.value ? preview.source.end : 0.0;

    const Extent target = describe(rule.target, &preview.target);
    preview.target.start = -target.pickup;
    preview.target.end = target.body + target.tail;
    preview.target.playedStart = effective.preEntry.value ? preview.target.start : 0.0;
    preview.target.playedEnd = preview.target.end;
    return preview;
}

}
