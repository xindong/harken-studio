#include "VoiceLayer.h"

#include "ActionManager.h"
#include "Components/VAudio.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "Components/VVariable.h"
#include "GridSemantics.h"
#include "LanguageContextService.h"
#include "PlatformContextService.h"
#include "ProjectManager.h"
#include "SoundSourceEditing.h"
#include "Timeline/TimelineCoordinates.h"
#include "Timeline/TimelineEditing.h"
#include "UndoCommands.h"
#include "VariableSemantics.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace harken::studio::VoiceLayer {
namespace {

QString trText(const char* source)
{
    return QCoreApplication::translate("VoiceLayer", source);
}

bool isQueue(const ProjectItem& item)
{
    const auto* selection = item.comp<VSelection>();
    return item.type == ProjectItem::Type::Container && selection && selection->isQueue();
}

bool needsTrack(const ProjectItem& item)
{
    return item.type == ProjectItem::Type::Sound || item.type == ProjectItem::Type::Segment || isQueue(item);
}

void planContainer(const ProjectItem& container, EntryPlan* plan)
{
    const auto* selection = container.comp<VSelection>();
    if (selection) {
        const auto tables = selection->selections.match.tables();
        if (std::any_of(tables.begin(), tables.end(), [](const SelectionTable* table) {
                return std::any_of(table->matchRows.begin(), table->matchRows.end(),
                                   [](const SelectionMatchRow& row) { return row.target.isNull(); });
            }))
            plan->noneOwners.push_back(&container);
    }
    for (const auto& child : container.children) {
        if (!child) continue;
        if (needsTrack(*child))
            plan->wrapped.push_back(child.get());
        else if (child->type == ProjectItem::Type::Container)
            planContainer(*child, plan);
    }
}

bool pushResult(ActionResult result, const QString& text)
{
    if (!result.success) return false;
    if (result.undoFn)
        UndoRedoManager::instance().push(new RuntimeActionCommand(
            text, std::move(result.undoFn), std::move(result.redoFn)));
    return true;
}

bool setProperty(ProjectItem* item, const QString& property, const QJsonObject& value)
{
    return ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("authoring_handle"), static_cast<qint64>(item->objectID)},
         {QStringLiteral("property"), property},
         {QStringLiteral("value"), value}}, ActionSource::GUI, nullptr).success;
}

void collectTracks(ProjectItem* item, std::vector<ProjectItem*>* tracks)
{
    if (item->type == ProjectItem::Type::Track) {
        tracks->push_back(item);
        return;
    }
    if (item->type != ProjectItem::Type::Container) return;
    for (const auto& child : item->children)
        if (child) collectTracks(child.get(), tracks);
}

bool convertTrack(ProjectItem* track, const SegmentTimeSpec& from, const SegmentTimeSpec& to,
                  const TimelineBounds& bounds, bool clipsConverted)
{
    auto& manager = ProjectManager::instance();
    if (!clipsConverted) {
        const auto clips = TimelineEditing::convertClipLedger(track->comp<VTrack>()->clips, from, to);
        if (!clips || !pushResult(TimelineEditing::replaceClips(&manager, track, *clips),
                                  trText("Convert Track time")))
            return false;
    }
    if (!pushResult(TimelineEditing::replaceMarkers(&manager, track, bounds.markers),
                    trText("Convert Track markers")))
        return false;
    return track->comp<VTrack>()->exitFollows == bounds.exitFollows
        || pushResult(TimelineEditing::setExitFollows(track, bounds.exitFollows), trText("Convert Track markers"));
}

TimelineBounds convertBounds(const TimelineBounds& source, const SegmentTimeSpec& from, const SegmentTimeSpec& to)
{
    TimelineBounds result;
    for (Marker marker : source.markers.items) {
        if (marker.kind == MarkerKind::Custom) continue;
        const auto position = TimelineCoordinates::convert(marker.position, from, to);
        if (!position) continue;
        marker.markerGuid = QUuid::createUuid();
        marker.position = position.value;
        result.markers.items.push_back(marker);
    }
    result.exitFollows = source.exitFollows;
    return result;
}

bool wrapVoices(ProjectItem* container, const EntryPlan& plan)
{
    auto& manager = ProjectManager::instance();
    auto* selection = container->comp<VSelection>();
    if (!selection) return true;
    SelectionData selections = selection->selections;
    const TransitionTableDef transitions = selection->transitions;
    QHash<QUuid, QUuid> replaced;
    const auto children = container->children;
    for (const auto& child : children) {
        if (std::find(plan.wrapped.begin(), plan.wrapped.end(), child.get()) != plan.wrapped.end()) {
            ProjectItem* track = manager.createParentContainer({child.get()}, ProjectItem::Type::Track, child->name);
            if (!track || !manager.renameItem(track, child->name)) return false;
            replaced.insert(child->guid, track->guid);
        } else if (child->type == ProjectItem::Type::Container && !wrapVoices(child.get(), plan)) {
            return false;
        }
    }
    QUuid silence;
    if (std::find(plan.noneOwners.begin(), plan.noneOwners.end(), container) != plan.noneOwners.end()) {
        auto* track = manager.createItem(container, trText("Silence"), ProjectItem::Type::Track);
        if (!track) return false;
        silence = track->guid;
        replaced.insert(TransitionSemantics::noneEndpoint(), silence);
    }
    if (replaced.isEmpty()) return true;

    const auto current = container->comp<VSelection>()->selections.tables();
    const auto tables = selections.tables();
    for (qsizetype index = 0; index < tables.size(); ++index) {
        SelectionTable* table = tables[index];
        if (index < current.size())
            table->occurrenceOrdinalHighWater = std::max(
                table->occurrenceOrdinalHighWater, current[index]->occurrenceOrdinalHighWater);
        for (auto& entry : table->entries) entry.childGuid = replaced.value(entry.childGuid, entry.childGuid);
        bool silent = false;
        for (auto& row : table->matchRows) {
            if (row.target.isNull()) {
                row.target = silence;
                silent = true;
            } else {
                row.target = replaced.value(row.target, row.target);
            }
        }
        if (silent && !table->member(silence)) {
            SelectionMember member;
            member.childGuid = silence;
            member.stableMemberOrdinal = static_cast<uint32_t>(table->occurrenceOrdinalHighWater++);
            member.occurrences.push_back({static_cast<uint32_t>(table->occurrenceOrdinalHighWater++),
                                          static_cast<uint32_t>(table->entries.size())});
            table->entries.push_back(std::move(member));
        }
    }
    QByteArray rules = QJsonDocument(transitions.toJson()).toJson(QJsonDocument::Compact);
    for (auto it = replaced.cbegin(); it != replaced.cend(); ++it)
        rules.replace(it.key().toString(QUuid::WithoutBraces).toUtf8(),
                      it.value().toString(QUuid::WithoutBraces).toUtf8());
    return setProperty(container, QStringLiteral("selections"), selections.toJson())
        && setProperty(container, QStringLiteral("transitions"), QJsonDocument::fromJson(rules).object());
}

QString names(const std::vector<const ProjectItem*>& items)
{
    QStringList result;
    for (const ProjectItem* item : items) {
        if (result.size() == 3) {
            result.append(QStringLiteral("…"));
            break;
        }
        result.append(item->name);
    }
    return result.join(QStringLiteral(", "));
}

}

Condition conditionOf(const ProjectItem& voice)
{
    const auto* container = voice.parent;
    const auto* selection = container ? container->comp<VSelection>() : nullptr;
    if (!selection || container->type != ProjectItem::Type::Container)
        return {};
    if (selection->mode == SelectionMode::Blend)
        return {trText("Always"), false};
    if (selection->mode != SelectionMode::Match) {
        const auto rows = selection->activeRows();
        const bool listed = std::any_of(rows.begin(), rows.end(),
            [&](const SelectionEntry& row) { return row.childGuid == voice.guid; });
        if (!listed) return {trText("Not listed"), true};
        return {selection->mode == SelectionMode::Random ? trText("Random") : trText("In turn"), false};
    }
    const DiscreteGridDef grid = selection->matchGrid();
    if (grid.axes.empty()) return {trText("No condition yet"), false};
    auto& manager = ProjectManager::instance();
    QStringList alternatives;
    for (int row = 0; row < static_cast<int>(grid.rows.size()); ++row) {
        if (grid.rows[row].target != voice.guid) continue;
        QStringList terms;
        for (int axis = 0; axis < static_cast<int>(grid.axes.size()); ++axis) {
            const auto cell = grid.cellAt(row, axis);
            if (!cell) continue;
            const auto* variableItem = manager.findItemByGuid(grid.axes[axis]);
            const auto* variable = variableItem ? variableItem->comp<VVariable>() : nullptr;
            const auto value = GridSemantics::discreteCellValue(*cell, variable);
            const QString text = !value ? trText("(missing)")
                : variable ? VariableSemantics::labelTextForValue(static_cast<float>(*value), variable->labels)
                                 .value_or(QString::number(*value))
                           : QString::number(*value);
            terms.append(QStringLiteral("%1 = %2").arg(
                variableItem ? variableItem->name : trText("(missing)"), text));
        }
        alternatives.append(terms.isEmpty() ? trText("Any other value") : terms.join(QStringLiteral(", ")));
    }
    if (alternatives.isEmpty()) return {trText("No match row"), true};
    return {alternatives.join(trText(" or ")), false};
}

EntryPlan planMove(const ProjectItem& item, const ProjectItem* destination)
{
    EntryPlan plan;
    const bool fromVoice = owningSegment(item) != nullptr;
    const bool toVoice = owningSegmentUnder(destination) != nullptr;
    if (!toVoice) {
        plan.leavesVoiceLayer = fromVoice;
        return plan;
    }
    plan.entersVoiceLayer = !fromVoice;
    if (needsTrack(item)) {
        plan.wrapsItself = true;
        plan.wrapped.push_back(&item);
    } else if (plan.entersVoiceLayer && item.type == ProjectItem::Type::Container) {
        planContainer(item, &plan);
    }
    return plan;
}

QStringList EntryPlan::summary() const
{
    QStringList lines;
    if (!wrapped.empty())
        lines.append(wrapped.size() == 1
            ? trText("%1 gets its own Track").arg(names(wrapped))
            : trText("%1 each get their own Track").arg(names(wrapped)));
    if (!noneOwners.empty())
        lines.append(trText("None in %1 becomes an empty Track").arg(names(noneOwners)));
    if (leavesVoiceLayer)
        lines.append(trText("Tracks are kept and copy the Segment's Entry and Exit"));
    return lines;
}

int64_t initialClipLength(const ProjectItem& track, const ProjectItem& child)
{
    const SegmentTimeSpec time = TimelineEditing::timeSpecForTrackParent(track.parent);
    const auto fromSeconds = [&time](double seconds) {
        return std::max<int64_t>(1, TimelineCoordinates::fromSeconds(seconds, time).value);
    };
    if (child.type == ProjectItem::Type::Sound) {
        const auto* audio = child.comp<VAudio>();
        const auto seconds = !audio || audio->loopCount == 1
            ? SoundSourceEditing::activeTrimmedDuration(child, PlatformContextService::instance().context().primary,
                  SoundSourceEditing::previewLanguage(child, LanguageContextService::instance().language()))
            : std::nullopt;
        if (seconds && *seconds > 0.0) return fromSeconds(*seconds);
    } else if (child.type == ProjectItem::Type::Segment) {
        const auto* segment = child.comp<VSegment>();
        const auto content = TimelineEditing::contentSpan(child);
        if (segment && content && content->end > 0) {
            const auto end = TimelineCoordinates::convert(content->end, segment->segmentTime, time);
            if (end && end.value > 0) return end.value;
        }
    }
    if (const ProjectItem* owner = owningSegment(track))
        if (const Marker* exit = owner->comp<VSegment>()->markers.find(MarkerKind::Exit); exit && exit->position > 0)
            return exit->position;
    return fromSeconds(1.0);
}

SegmentBefore describeSegment(const ProjectItem* segment)
{
    SegmentBefore result;
    if (!segment) return result;
    result.guid = segment->guid;
    visitVoiceTracks(*segment, [&result](const ProjectItem&) { result.hadTracks = true; });
    return result;
}

bool convertMoved(ProjectItem* item, const EntryPlan& plan,
                  const SegmentBefore& source, const SegmentBefore& destination)
{
    auto& manager = ProjectManager::instance();
    if (plan.wrapsItself) {
        auto* parent = item->parent;
        if (parent->type == ProjectItem::Type::Container) return wrapVoices(parent, plan);
        auto* track = manager.createParentContainer({item}, ProjectItem::Type::Track, item->name);
        return track && manager.renameItem(track, item->name);
    }
    const auto timeOf = [](const ProjectItem* segment) {
        const auto* timeline = segment ? segment->comp<VSegment>() : nullptr;
        return timeline ? timeline->segmentTime : SegmentTimeSpec{};
    };
    ProjectItem* from = manager.findItemByGuid(source.guid);
    ProjectItem* to = manager.findItemByGuid(destination.guid);
    std::vector<ProjectItem*> tracks;
    collectTracks(item, &tracks);
    if (plan.entersVoiceLayer) {
        if (!tracks.empty() && !destination.hadTracks) {
            const TimelineBounds bounds = convertBounds(*tracks.front()->comp<VTrack>(), {}, timeOf(to));
            if (bounds.markers.find(MarkerKind::Exit)
                && (!pushResult(TimelineEditing::replaceMarkers(&manager, to, bounds.markers), trText("Adopt Track markers"))
                    || !pushResult(TimelineEditing::setExitFollows(to, bounds.exitFollows), trText("Adopt Track markers"))))
                return false;
        }
        for (ProjectItem* track : tracks)
            if (!convertTrack(track, {}, timeOf(to), {}, track == item)) return false;
        return item->type != ProjectItem::Type::Container || wrapVoices(item, plan);
    }
    if (plan.leavesVoiceLayer && from) {
        for (ProjectItem* track : tracks) {
            TimelineBounds bounds = convertBounds(*from->comp<VSegment>(), timeOf(from), {});
            bounds.exitFollows = false;
            if (!convertTrack(track, timeOf(from), {}, bounds, track == item)) return false;
        }
    }
    return true;
}

}
