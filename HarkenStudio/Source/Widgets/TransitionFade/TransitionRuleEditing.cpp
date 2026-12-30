#include "TransitionRuleEditing.h"
#include "TransitionText.h"

#include "Core/ActionManager.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/Components/VSound.h"
#include "Core/Components/VSelection.h"
#include "Core/Components/VTrack.h"
#include "Core/ItemTypeIcons.h"
#include "Core/LanguageContextService.h"
#include "Core/PartLayer.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/SoundSourceEditing.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "Core/Timeline/TimelineSemantics.h"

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

TransitionValidation validateEndpoints(const ProjectItem* container, const TransitionEndpoints& endpoints,
                                       const TransitionEndpoints& replacement)
{
    const TransitionTableDef* rules = table(container);
    const int index = rules ? rules->indexOf(endpoints) : -1;
    if (index < 0)
        return TransitionValidation::failure(TransitionError::RuleNotFound,
                                             QStringLiteral("Transition rule does not exist"));
    TransitionTableDef candidate = *rules;
    TransitionRuleDef rule = candidate.rules[static_cast<size_t>(index)];
    rule.source = replacement.source;
    rule.target = replacement.target;
    return candidate.updateRule(index, rule);
}

bool commit(ProjectItem* container, const TransitionTableDef& candidate,
            const QString& undoText, QObject* source)
{
    if (!container)
        return false;
    return ActionManager::instance().execute(
        QStringLiteral("set_item_property"),
        QJsonObject{
            {QStringLiteral("id"), container->guid().toString(QUuid::WithoutBraces)},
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

bool affectsRules(const QString& property)
{
    return property == QStringLiteral("transitions") || property == QStringLiteral("mode")
        || property == QStringLiteral("playType") || property == QStringLiteral("variableResponse");
}

bool affectsPreview(const QString& property)
{
    return property == QStringLiteral("time") || property == QStringLiteral("markers")
        || property == QStringLiteral("clips") || property == QStringLiteral("sources")
        || property == QStringLiteral("color");
}

}

namespace {

double seconds(int64_t nanoseconds)
{
    return double(nanoseconds) / TimelineCoordinates::kNanosecondsPerSecond;
}

void collectClips(const ProjectItem& item, const SegmentTimeSpec& time, TransitionPreviewLane* lane)
{
    const auto collect = [&](const ProjectItem& track) {
        const auto& clips = track.comp<VTrack>()->clips.items;
        for (const Clip& clip : clips) {
            const TimelineSpan span = TimelineSemantics::clipSpan(clip, time);
            lane->clips.append({seconds(span.start), seconds(span.end), lane->clipRows});
        }
        if (!clips.empty()) ++lane->clipRows;
    };
    if (item.type == ProjectItem::Type::Track) collect(item);
    else PartLayer::visitPartTracks(item, collect);
}

bool describeSound(const ProjectItem& sound, TransitionPreviewLane* lane)
{
    const auto* source = SoundSourceEditing::activeSource(sound,
        PlatformContextService::instance().context().primary,
        SoundSourceEditing::previewLanguage(sound, LanguageContextService::instance().language()));
    const auto* asset = source ? AssetRegistry::instance().getAsset(source->sourceId) : nullptr;
    if (!asset || asset->metadata.sampleRate == 0) return false;
    const SourceWaveformView view(*source, asset->metadata.totalSamples);
    if (view.endFrame() <= view.startFrame()) return false;
    lane->end = double(view.endFrame() - view.startFrame()) / asset->metadata.sampleRate;
    lane->waveformPath = asset->absolutePath;
    lane->waveformView = view;
    return true;
}

TransitionPreviewLane describe(const TransitionEndpoint& endpoint, bool source, bool atMarker)
{
    TransitionPreviewLane lane;
    lane.name = TransitionText::endpoint(endpoint);
    if (endpoint.isNone()) lane.content = TransitionPreviewLane::Content::None;
    auto& manager = ProjectManager::instance();
    const ProjectItem* item = endpoint.isChild() ? manager.findItemByGuid(endpoint.child) : nullptr;
    if (!item) return lane;
    lane.icon = iconForItem(*item);
    if (item->color != 0) lane.color = QColor::fromRgba(item->color);

    double origin = 0.0;
    if (item->type == ProjectItem::Type::Sound) {
        if (!describeSound(*item, &lane)) return lane;
        if (source) origin = lane.end;
    } else {
        const TimelineSemanticsResult span = TimelineSemantics::nominalSpanOf(
            *item, [&manager](const QUuid& id) { return manager.findItemByGuid(id); });
        if (!span) return lane;
        collectClips(*item, TimelineEditing::timeSpecOf(*item), &lane);
        lane.start = seconds(std::min(span.content.start, span.nominal.start));
        lane.end = seconds(std::max(span.content.end, span.nominal.end));
        lane.edge = seconds(source ? span.tail : span.pickup);
        if (source) origin = seconds(span.nominal.end);
    }
    if (!atMarker) return lane;
    lane.content = TransitionPreviewLane::Content::Placed;
    lane.start -= origin;
    lane.end -= origin;
    for (TransitionPreviewClip& clip : lane.clips) {
        clip.start -= origin;
        clip.end -= origin;
    }
    return lane;
}

}

TransitionPreview buildTransitionPreview(const ProjectItem& container, const TransitionRuleDef& rule)
{
    TransitionPreview preview;
    preview.rule = TransitionSemantics::effectiveRule(*container.comp<VSelection>(), rule);
    preview.source = describe(rule.source, true, preview.rule.exitAt.value == TransitionExitAt::ExitPoint);
    preview.target = describe(rule.target, false, preview.rule.enterAt.value == TransitionEnterAt::EntryPoint);
    return preview;
}

}
