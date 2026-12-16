#include "TransitionRuleEditing.h"

#include "Core/ActionManager.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/Components/VSegment.h"
#include "Core/Components/VSelection.h"
#include "Core/Components/VSound.h"
#include "Core/Components/VTrack.h"
#include "Core/ItemTypeIcons.h"
#include "Core/LanguageContextService.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/SoundSourceEditing.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "Core/VoiceLayer.h"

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
    if (const TransitionTableDef* rules = table(container))
        for (const TransitionRuleDef& rule : rules->rules)
            if (rule.source == endpoints.first && rule.target == endpoints.second)
                return &rule;
    return nullptr;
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
    if (!rules)
        return false;
    for (size_t index = 0; index < rules->rules.size(); ++index) {
        TransitionRuleDef rule = rules->rules[index];
        if (rule.source != endpoints.first || rule.target != endpoints.second)
            continue;
        edit(rule);
        if (rule == rules->rules[index])
            return false;
        TransitionTableDef candidate = *rules;
        return candidate.updateRule(static_cast<int>(index), rule)
            && commit(container, candidate, undoText, source);
    }
    return false;
}

}

namespace {

constexpr double kPlaceholderBodySeconds = 4.0;
constexpr double kPlaceholderEdgeSeconds = 1.0;

struct Extent
{
    double pickup = kPlaceholderEdgeSeconds;
    double body = kPlaceholderBodySeconds;
    double tail = kPlaceholderEdgeSeconds;
};

double seconds(int64_t coordinate, const SegmentTimeSpec& time)
{
    return TimelineCoordinates::toSeconds(coordinate, time).value_or(0.0);
}

void collectParts(const ProjectItem& item, const SegmentTimeSpec& time, TransitionPreviewClip* clip)
{
    const auto include = [&](const ProjectItem& track) {
        const auto* timeline = track.comp<VTrack>();
        if (!timeline || timeline->clips.empty()) return;
        for (const Clip& part : timeline->clips.items)
            clip->parts.append({seconds(part.start, time), seconds(part.start + part.duration, time), clip->partRows});
        ++clip->partRows;
    };
    if (item.type == ProjectItem::Type::Track) include(item);
    else VoiceLayer::visitVoiceTracks(item, include);
}

Extent describe(const std::optional<QUuid>& guid, TransitionPreviewClip* clip)
{
    Extent extent;
    if (!guid) {
        clip->name = QCoreApplication::translate("TransitionPreview", "* (Any)");
        return extent;
    }
    if (TransitionSemantics::isNoneEndpoint(guid)) {
        clip->kind = TransitionPreviewClip::Kind::None;
        clip->name = QCoreApplication::translate("TransitionPreview", "None");
        return {0.0, 0.0, 0.0};
    }
    auto& manager = ProjectManager::instance();
    const ProjectItem* item = manager.findItemByGuid(*guid);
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
        clip->kind = TransitionPreviewClip::Kind::Object;
        clip->waveformPath = asset->absolutePath;
        clip->waveformView = view;
        return {0.0, double(view.endFrame() - view.startFrame()) / asset->metadata.sampleRate, 0.0};
    }
    if (item->type != ProjectItem::Type::Segment && item->type != ProjectItem::Type::Track)
        return extent;
    clip->kind = TransitionPreviewClip::Kind::Object;
    const ProjectItem* segment = VoiceLayer::owningSegment(*item);
    const ProjectItem& owner = segment ? *segment : *item;
    const SegmentTimeSpec time = item->type == ProjectItem::Type::Segment
        ? item->comp<VSegment>()->segmentTime : TimelineEditing::timeSpecForTrackParent(item->parent);
    collectParts(*item, time, clip);
    const auto content = TimelineEditing::contentSpan(*item);
    const auto* bounds = TimelineEditing::boundsOf(&owner);
    const Marker* exit = bounds->markers.find(MarkerKind::Exit);
    const int64_t end = exit ? exit->position : content ? content->end : 0;
    return {content ? std::max(0.0, -seconds(content->start, time)) : 0.0, seconds(end, time),
            content ? std::max(0.0, seconds(content->end, time) - seconds(end, time)) : 0.0};
}

void shiftParts(TransitionPreviewClip* clip, double offset)
{
    for (auto& part : clip->parts) {
        part.start += offset;
        part.end += offset;
    }
}

}

void refreshPlayedRange(TransitionPreview* preview, const TransitionRuleDef& rule)
{
    const auto fadeEnd = [](const TransitionFadeDef& fade) {
        return double(fade.offsetSeconds) + fade.durationSeconds;
    };
    TransitionPreviewClip& source = preview->source;
    source.playedStart = source.start;
    source.playedEnd = 0.0;
    if (source.kind != TransitionPreviewClip::Kind::None) {
        const bool fading = preview->fadeOut.durationSeconds > 0.0f;
        if (source.midBody)
            source.playedEnd = fading ? std::clamp(fadeEnd(preview->fadeOut), 0.0, source.end) : 0.0;
        else if (rule.sourceTail)
            source.playedEnd = fading ? std::clamp(fadeEnd(preview->fadeOut), 0.0, source.end) : source.end;
    }
    TransitionPreviewClip& target = preview->target;
    target.playedEnd = target.end;
    target.playedStart = 0.0;
    if (target.kind != TransitionPreviewClip::Kind::None) {
        const bool fading = preview->fadeIn.durationSeconds > 0.0f;
        const double fadeStart = std::min(0.0, double(preview->fadeIn.offsetSeconds));
        if (target.midBody)
            target.playedStart = fading ? std::max(fadeStart, target.start) : 0.0;
        else if (rule.targetLeadIn)
            target.playedStart = fading ? std::max(fadeStart, target.start) : target.start;
    }
}

TransitionPreview buildTransitionPreview(const ProjectItem& container, const TransitionRuleDef& rule)
{
    TransitionPreview preview;
    preview.effective = TransitionSemantics::effectiveTransition(container, rule);
    preview.fadeOut = preview.effective.fadeOut.applies() ? rule.sourceFadeOut : canonicalTransitionFade();
    preview.fadeIn = preview.effective.fadeIn.applies() ? rule.targetFadeIn : canonicalTransitionFade();
    preview.lateStart = rule.lateStart;

    const Extent source = describe(rule.source, &preview.source);
    preview.source.midBody = preview.effective.exitAt != TransitionExitTiming::ExitMarker
        && preview.effective.exitAt != TransitionExitTiming::NaturalEnd;
    const double remaining = preview.source.midBody ? source.body / 2.0 : 0.0;
    preview.source.start = remaining - source.body - source.pickup;
    preview.source.end = remaining + source.tail;
    preview.source.edgeStart = remaining;
    preview.source.edgeEnd = remaining + source.tail;
    if (preview.source.midBody && preview.source.kind == TransitionPreviewClip::Kind::Varies) {
        preview.source.end = remaining + kPlaceholderBodySeconds * 100.0;
        preview.source.edgeStart = preview.source.edgeEnd = 0.0;
    }
    shiftParts(&preview.source, remaining - source.body);

    const Extent target = describe(rule.target, &preview.target);
    preview.target.midBody = preview.effective.enterAt == TransitionEntryMode::SamePosition;
    const double entered = preview.target.midBody ? target.body / 2.0 : 0.0;
    preview.target.start = -entered - target.pickup;
    preview.target.end = target.body - entered + target.tail;
    preview.target.edgeStart = -entered - target.pickup;
    preview.target.edgeEnd = -entered;
    if (preview.target.midBody && preview.target.kind == TransitionPreviewClip::Kind::Varies) {
        preview.target.start = -kPlaceholderBodySeconds * 100.0;
        preview.target.edgeStart = preview.target.edgeEnd = 0.0;
    }
    shiftParts(&preview.target, -entered);

    refreshPlayedRange(&preview, rule);
    return preview;
}

}
