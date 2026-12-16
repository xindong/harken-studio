#include "MusicTrialCases.h"

#include "Core/AssetPipeline/ImportAssetsCommand.h"
#include "Core/Components/VAudio.h"
#include "Core/Components/VSegment.h"
#include "Core/Components/VSelection.h"
#include "Core/Components/VTrack.h"
#include "Core/Components/VVariable.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/ProjectManager.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "Core/UndoCommands.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace harken::studio {
namespace {

constexpr int kSampleRate = 48000;
constexpr double kBeat = 0.5;
constexpr double kBar = 2.0;

using Type = ProjectItem::Type;

void report(const QString& message)
{
    QFile file(QDir::temp().filePath(QStringLiteral("HarkenMusicTrial.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append)) file.write(message.toUtf8() + '\n');
}

struct Shape
{
    double pickup = 0.0;
    double body = 0.0;
    double tail = 0.0;
    double tone = 220.0;
};

struct Row
{
    ProjectItem* child = nullptr;
    std::optional<int> value;
};

class Builder
{
public:
    explicit Builder(QString directory) : directory_(std::move(directory)) { QDir().mkpath(directory_); }

    ProjectItem* layer(const QString& name) { return create(nullptr, name, Type::Layer); }
    ProjectItem* container(ProjectItem* parent, const QString& name) { return create(parent, name, Type::Container); }
    ProjectItem* track(ProjectItem* parent, const QString& name) { return create(parent, name, Type::Track); }

    ProjectItem* variable(const QString& name, const QStringList& labels)
    {
        auto* item = manager_.createItem(nullptr, name, Type::Variable, {}, {}, nullptr, VariableKind::Step);
        Q_ASSERT(item);
        auto* data = item->comp<VVariable>();
        data->rangeMin = 0.0f;
        data->rangeMax = float(labels.size() - 1);
        data->labels.clear();
        for (int index = 0; index < labels.size(); ++index)
            data->labels.push_back({index, labels[index]});
        touch(item, QStringLiteral("labels"));
        return item;
    }

    ProjectItem* sound(ProjectItem* parent, const QString& name, const Shape& shape)
    {
        const QString path = writeAudio(name, shape);
        auto* binding = findFileBindingForItem(*manager_.currentProject(), parent);
        auto* command = ImportAssetsCommand::pushImport({path}, binding, parent);
        if (!command || command->importedItemGuids().isEmpty()) return nullptr;
        return manager_.findItemByGuid(command->importedItemGuids().front());
    }

    ProjectItem* segment(ProjectItem* parent, const QString& name, const Shape& shape)
    {
        auto* item = create(parent, name, Type::Segment);
        voice(item, QStringLiteral("%1_Music").arg(name), shape);
        setExit(item, shape);
        return item;
    }

    ProjectItem* voice(ProjectItem* parent, const QString& name, const Shape& shape)
    {
        auto* lane = track(parent, name);
        auto* source = sound(lane, QStringLiteral("%1_Audio").arg(name), shape);
        if (source) place(lane, source, -shape.pickup, shape.pickup + shape.body + shape.tail);
        return lane;
    }

    void place(ProjectItem* lane, ProjectItem* target, double start, double duration)
    {
        const auto time = TimelineEditing::timeSpecForTrackParent(lane->parent);
        ClipLedger clips = lane->comp<VTrack>()->clips;
        auto clip = std::find_if(clips.items.begin(), clips.items.end(),
            [target](const Clip& entry) { return entry.targetGuid == target->guid; });
        if (clip == clips.items.end()) {
            Clip created{QUuid::createUuid(), target->guid, 0, 1};
            clips.mintOccurrenceOrdinal(&created);
            clips.items.push_back(created);
            clip = std::prev(clips.items.end());
        }
        clip->start = TimelineCoordinates::fromSeconds(start, time).value;
        clip->duration = TimelineCoordinates::fromSeconds(duration, time).value;
        TimelineEditing::replaceClips(&manager_, lane, clips);
    }

    void setExit(ProjectItem* owner, const Shape& shape)
    {
        if (shape.tail <= 0.0) return;
        const auto time = owner->type == Type::Segment ? owner->comp<VSegment>()->segmentTime : SegmentTimeSpec{};
        auto* bounds = TimelineEditing::boundsOf(owner);
        for (Marker& marker : bounds->markers.items)
            if (marker.kind == MarkerKind::Exit)
                marker.position = TimelineCoordinates::fromSeconds(shape.body, time).value;
        bounds->exitFollows = false;
        touch(owner, QStringLiteral("markers"));
    }

    void queue(ProjectItem* item, const QList<std::pair<ProjectItem*, uint32_t>>& rows, uint32_t loop = 1)
    {
        auto* selection = item->comp<VSelection>();
        selection->mode = SelectionMode::Sequence;
        selection->playType = SelectionPlayType::Queue;
        std::vector<SelectionEntry> entries;
        for (const auto& [child, repeat] : rows)
            entries.push_back({child->guid, uint32_t(entries.size() + 1), 50, repeat});
        selection->selections.setOccurrenceRows(SelectionMode::Sequence, entries);
        item->comp<VAudio>()->loopCount = loop;
        touch(item, QStringLiteral("mode"));
        touch(item, QStringLiteral("selections"));
    }

    void match(ProjectItem* item, ProjectItem* variable, const QList<Row>& rows, bool live = true)
    {
        auto* selection = item->comp<VSelection>();
        selection->mode = SelectionMode::Match;
        selection->matchResponse = live ? VariableResponse::Live : VariableResponse::AtStart;
        DiscreteGridDef grid;
        grid.addAxis(variable->guid);
        const auto& labels = variable->comp<VVariable>()->labels;
        for (const Row& row : rows) {
            grid.addRow();
            grid.rows.back().target = row.child ? row.child->guid : QUuid{};
            if (row.value) grid.setCell(int(grid.rows.size()) - 1, 0, DiscreteGridCell(labels[size_t(*row.value)].id));
        }
        selection->selections.setMatchGrid(grid);
        touch(item, QStringLiteral("mode"));
        touch(item, QStringLiteral("selections"));
    }

    void blend(ProjectItem* item)
    {
        item->comp<VSelection>()->mode = SelectionMode::Blend;
        touch(item, QStringLiteral("mode"));
    }

    void loopForever(ProjectItem* item)
    {
        if (!item) return;
        item->comp<VAudio>()->loopCount = 0;
        touch(item, QStringLiteral("loopCount"));
    }

    TransitionRuleDef& rule(ProjectItem* item, const std::optional<QUuid>& source, const std::optional<QUuid>& target)
    {
        auto& rules = item->comp<VSelection>()->transitions.rules;
        const auto found = std::find_if(rules.begin(), rules.end(), [&](const TransitionRuleDef& existing) {
            return existing.source == source && existing.target == target;
        });
        item->markDirty();
        if (found != rules.end()) return *found;
        TransitionRuleDef created = canonicalTransitionRule();
        created.source = source;
        created.target = target;
        rules.push_back(created);
        return rules.back();
    }

    static void exitAt(TransitionRuleDef& rule, TransitionExitTiming timing)
    {
        rule.exitTiming = timing;
        rule.exitAuthored = true;
    }

    static TransitionFadeDef fade(double start, double duration)
    {
        TransitionFadeDef result = canonicalTransitionFade(float(duration));
        result.offsetSeconds = float(start);
        return result;
    }

    void touch(ProjectItem* item, const QString& property)
    {
        item->markDirty();
        emit manager_.itemPropertyChanged(item, property);
    }

private:
    ProjectItem* create(ProjectItem* parent, const QString& name, Type type)
    {
        auto* item = manager_.createItem(parent, name, type);
        if (!item) {
            report(QStringLiteral("Cannot create %1 under %2").arg(name, parent ? parent->name : QString()));
            qFatal("Music trial case could not be created");
        }
        return item;
    }

    QString writeAudio(const QString& name, const Shape& shape)
    {
        const QString path = QDir(directory_).filePath(name + QStringLiteral(".wav"));
        const double total = shape.pickup + shape.body + shape.tail;
        const int frames = int(std::lround(total * kSampleRate));
        QByteArray samples;
        samples.reserve(frames * 2);
        QDataStream out(&samples, QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        for (int frame = 0; frame < frames; ++frame) {
            const double time = double(frame) / kSampleRate - shape.pickup;
            const double angle = 2.0 * std::numbers::pi * time;
            const int beat = int(std::floor(time / kBeat + 1e-9));
            const double inBeat = time - beat * kBeat;
            const bool strong = beat % 4 == 0;
            double value = 0.0;
            if (time < 0.0) {
                const double rise = (time + shape.pickup) / std::max(shape.pickup, 1e-6);
                value = 0.45 * rise * std::sin(angle * shape.tone * 2.0);
            } else if (time < shape.body) {
                const double hit = std::exp(-inBeat * (strong ? 9.0 : 16.0));
                value = (strong ? 0.75 : 0.4) * hit * std::sin(angle * shape.tone * (strong ? 1.0 : 1.5))
                    + 0.12 * std::sin(angle * shape.tone);
            } else {
                value = 0.5 * std::exp(-(time - shape.body) * 2.5 / std::max(shape.tail, 1e-6))
                    * std::sin(angle * shape.tone * 0.5);
            }
            out << qint16(std::lround(std::clamp(value, -1.0, 1.0) * 32000));
        }
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return path;
        QDataStream header(&file);
        header.setByteOrder(QDataStream::LittleEndian);
        file.write("RIFF");
        header << quint32(36 + samples.size());
        file.write("WAVEfmt ");
        header << quint32(16) << quint16(1) << quint16(1) << quint32(kSampleRate) << quint32(kSampleRate * 2)
               << quint16(2) << quint16(16);
        file.write("data");
        header << quint32(samples.size());
        file.write(samples);
        return path;
    }

    ProjectManager& manager_ = ProjectManager::instance();
    QString directory_;
};

QString text(const char* source)
{
    return QCoreApplication::translate("MusicTrial", source);
}

}

QList<MusicTrialCase> buildMusicTrialCases(const QString& audioDirectory)
{
    Builder build(audioDirectory);
    const auto reported = QObject::connect(&ProjectManager::instance(), &ProjectManager::errorOccurred,
        [](const QString& message) { report(message); });
    QList<MusicTrialCase> cases;
    const std::optional<QUuid> any;
    const std::optional<QUuid> none = TransitionSemantics::noneEndpoint();
    const auto add = [&cases](const char* title, const char* steps, ProjectItem* selection, ProjectItem* timeline) {
        cases.append({text(title), text(steps), selection ? selection->guid : QUuid{},
                      timeline ? timeline->guid : QUuid{}, {}});
    };

    auto* threat = build.variable(QStringLiteral("Threat"), {QStringLiteral("Calm"), QStringLiteral("Fight")});
    auto* state = build.variable(QStringLiteral("State"),
        {QStringLiteral("Explore"), QStringLiteral("Battle"), QStringLiteral("Victory"), QStringLiteral("Results")});
    auto* zone = build.variable(QStringLiteral("Zone"),
        {QStringLiteral("Forest"), QStringLiteral("Desert"), QStringLiteral("Ocean")});
    auto* daytime = build.variable(QStringLiteral("Time"), {QStringLiteral("Day"), QStringLiteral("Night")});
    auto* weather = build.variable(QStringLiteral("Weather"),
        {QStringLiteral("Clear"), QStringLiteral("Rain"), QStringLiteral("Storm")});
    auto* intensity = build.variable(QStringLiteral("Intensity"),
        {QStringLiteral("Off"), QStringLiteral("Low"), QStringLiteral("Mid"), QStringLiteral("High")});
    auto* mood = build.variable(QStringLiteral("Mood"),
        {QStringLiteral("Off"), QStringLiteral("Calm"), QStringLiteral("Tense")});
    auto* goal = build.variable(QStringLiteral("Goal"),
        {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")});

    {
        auto* root = build.layer(QStringLiteral("Case01"));
        auto* level = build.container(root, QStringLiteral("LevelBGM"));
        auto* intro = build.segment(level, QStringLiteral("Intro"), {0.0, 4 * kBar, 1.5, 196.0});
        auto* main = build.segment(level, QStringLiteral("Main"), {kBeat, 16 * kBar, 2.0, 262.0});
        build.queue(level, {{intro, 1}, {main, 0}});
        auto* stage = build.container(root, QStringLiteral("StageHost"));
        auto* host = build.segment(stage, QStringLiteral("Stage"), {0.0, 8 * kBar, 0.0, 147.0});
        auto* lane = build.track(host, QStringLiteral("Phrases"));
        auto* phrase = build.segment(lane, QStringLiteral("Phrase"), {kBeat, 2 * kBar, 1.0, 330.0});
        build.place(lane, phrase, 2 * kBar, 2 * kBar + 1.0);
        add("01 Level music: intro into loop", "Repeat of Main is Inf. Open Main in the Timeline: the pickup sits left of 0. Drag Entry, then Exit.", level, main);
        add("01b A Clip whose content has a pickup", "Select the Phrase Clip: the part before its Entry is sketched, but not played.", stage, host);
    }
    {
        auto* root = build.layer(QStringLiteral("Case03"));
        auto* chest = build.container(root, QStringLiteral("ChestOpen"));
        auto* latch = build.sound(chest, QStringLiteral("Latch"), {0.0, 0.4, 0.0, 520.0});
        auto* lid = build.sound(chest, QStringLiteral("LidCreak"), {0.0, 1.8, 0.0, 180.0});
        auto* reveal = build.track(chest, QStringLiteral("Reveal"));
        auto* rise = build.sound(reveal, QStringLiteral("RevealRise"), {0.3, 0.0, 0.0, 440.0});
        auto* hit = build.sound(reveal, QStringLiteral("RevealHit"), {0.0, 1.0, 0.0, 330.0});
        auto* shimmer = build.sound(reveal, QStringLiteral("RevealShimmer"), {0.0, 0.0, 1.5, 660.0});
        build.place(reveal, rise, -0.3, 0.3);
        build.place(reveal, hit, 0.0, 1.0);
        build.place(reveal, shimmer, 1.0, 1.5);
        build.setExit(reveal, {0.3, 1.0, 1.5});
        auto* practice = build.track(root, QStringLiteral("RevealPractice"));
        build.queue(chest, {{latch, 1}, {lid, 1}, {reveal, 1}});
        add("03 Chest: a Track with Entry and Exit", "Right-click Exit and turn on Follow Content, then lengthen the last Clip.", chest, reveal);
        add("03b Build Reveal yourself", "Drop the wav files from the trial's Audio folder into this empty Track one by one; Exit follows until you move it.", chest, practice);
    }
    {
        auto* root = build.layer(QStringLiteral("Case04"));
        auto* start = build.container(root, QStringLiteral("LevelStart"));
        auto* intro = build.segment(start, QStringLiteral("CommonIntro"), {0.0, 2 * kBar, 1.0, 196.0});
        auto* phrase = build.container(start, QStringLiteral("ZonePhrase"));
        auto* forest = build.segment(phrase, QStringLiteral("ForestPhrase"), {0.0, 2 * kBar, 1.0, 247.0});
        auto* desert = build.segment(phrase, QStringLiteral("DesertPhrase"), {0.0, 2 * kBar, 1.0, 294.0});
        auto* loop = build.segment(start, QStringLiteral("MainLoop"), {kBeat, 8 * kBar, 2.0, 262.0});
        build.match(phrase, zone, {{forest, 0}, {desert, 1}}, false);
        build.queue(start, {{intro, 1}, {phrase, 1}, {loop, 0}});
        add("04 Level start: delete a child", "Delete ForestPhrase in the tree: its Match row stays with the condition and an empty Child. Undo brings the child back.", phrase, loop);
    }
    const auto looped = [&build](ProjectItem* parent, const QString& name, const Shape& shape) {
        auto* queue = build.container(parent, name);
        auto* loop = build.segment(queue, name + QStringLiteral("Loop"), shape);
        build.queue(queue, {{loop, 0}});
        return queue;
    };
    {
        auto* root = build.layer(QStringLiteral("Case05"));
        auto* world = build.container(root, QStringLiteral("WorldMusic"));
        auto* explore = looped(world, QStringLiteral("Explore"), {0.0, 8 * kBar, 2.0, 220.0});
        auto* battle = build.segment(world, QStringLiteral("Battle"), {kBeat, 8 * kBar, 1.0, 330.0});
        build.match(world, threat, {{explore, 0}, {battle, 1}});
        auto& into = build.rule(world, explore->guid, battle->guid);
        Builder::exitAt(into, TransitionExitTiming::NextMeasure);
        into.sourceFadeOut = Builder::fade(-kBeat, kBeat);
        add("05 Explore and battle", "Open the Fade of Explore to Battle: the drum pickup is the Pre-Entry. Compare Postpone and Stay on Time.", world, battle);
        cases.back().fadeRule = {{explore->guid, battle->guid}};
    }
    {
        auto* root = build.layer(QStringLiteral("Case07"));
        auto* world = build.container(root, QStringLiteral("VictoryMusic"));
        auto* explore = looped(world, QStringLiteral("Explore"), {0.0, 8 * kBar, 2.0, 220.0});
        auto* battle = looped(world, QStringLiteral("Battle"), {kBeat, 8 * kBar, 1.0, 330.0});
        auto* victory = build.segment(world, QStringLiteral("Victory"), {0.0, 4 * kBar, 3.0, 392.0});
        build.match(world, state, {{explore, 0}, {battle, 1}, {victory, 2}});
        auto& wide = build.rule(world, any, victory->guid);
        Builder::exitAt(wide, TransitionExitTiming::NextBeat);
        wide.sourceFadeOut = Builder::fade(0.0, 0.5);
        auto& precise = build.rule(world, explore->guid, victory->guid);
        Builder::exitAt(precise, TransitionExitTiming::NextMeasure);
        precise.sourceFadeOut = Builder::fade(0.0, 0.5);
        add("07 Victory: which rule wins", "Explore to Victory comes before * to Victory. Change an endpoint with its arrow.", world, victory);
    }
    {
        auto* root = build.layer(QStringLiteral("Case08"));
        auto* field = build.container(root, QStringLiteral("FieldMusic"));
        auto* day = build.segment(field, QStringLiteral("DayLoop"), {0.0, 32 * kBar, 0.0, 247.0});
        auto* night = build.segment(field, QStringLiteral("NightLoop"), {0.0, 32 * kBar, 0.0, 185.0});
        build.match(field, daytime, {{day, 0}, {night, 1}});
        auto& cross = build.rule(field, any, any);
        Builder::exitAt(cross, TransitionExitTiming::NextBeat);
        cross.entryMode = TransitionEntryMode::SamePosition;
        cross.sourceFadeOut = Builder::fade(0.0, 1.0);
        cross.targetFadeIn = Builder::fade(0.0, 1.0);
        const TransitionRuleDef base = cross;
        auto& early = build.rule(field, day->guid, night->guid);
        early = base;
        early.source = day->guid;
        early.target = night->guid;
        early.targetFadeIn = Builder::fade(-0.8, 0.8);
        add("08 Day and night: Same Position", "Open both Fades: the default rule stands for any child, Day to Night names two and fades in before the sync point.", field, night);
        cases.back().fadeRule = {{day->guid, night->guid}};
    }
    {
        auto* root = build.layer(QStringLiteral("Case09"));
        auto* ambience = build.container(root, QStringLiteral("WeatherAmb"));
        auto* birds = build.sound(ambience, QStringLiteral("Birds"), {0.0, 8.0, 0.0, 880.0});
        auto* rain = build.sound(ambience, QStringLiteral("Rain"), {0.0, 10.0, 0.0, 110.0});
        auto* storm = build.container(ambience, QStringLiteral("Storm"));
        build.loopForever(build.sound(storm, QStringLiteral("HeavyRain"), {0.0, 9.0, 0.0, 98.0}));
        build.loopForever(build.sound(storm, QStringLiteral("Thunder"), {0.0, 7.0, 0.0, 65.0}));
        build.loopForever(birds);
        build.loopForever(rain);
        build.blend(storm);
        build.match(ambience, weather, {{birds, 0}, {rain, 1}, {storm, 2}});
        auto& cross = build.rule(ambience, any, any);
        Builder::exitAt(cross, TransitionExitTiming::Immediate);
        cross.sourceFadeOut = Builder::fade(0.0, 3.0);
        cross.targetFadeIn = Builder::fade(0.0, 3.0);
        const TransitionRuleDef base = cross;
        auto& named = build.rule(ambience, birds->guid, rain->guid);
        named = base;
        named.source = birds->guid;
        named.target = rain->guid;
        add("09 Weather: crossfade of loops", "Exit At is Immediate, so When Late is not used. Open the Fade of Birds to Rain.", ambience, nullptr);
        cases.back().fadeRule = {{birds->guid, rain->guid}};
    }
    const auto battleSegment = [&build](ProjectItem* parent, const QString& name) {
        auto* segment = build.segment(parent, name, {0.0, 8 * kBar, 0.0, 131.0});
        build.voice(segment, QStringLiteral("Bass"), {0.0, 8 * kBar, 0.0, 82.0});
        return segment;
    };
    {
        auto* root = build.layer(QStringLiteral("Case15"));
        auto* music = build.container(root, QStringLiteral("BattleMusic"));
        auto* battle = battleSegment(music, QStringLiteral("Battle"));
        auto* lead = build.container(battle, QStringLiteral("Lead"));
        auto* low = build.voice(lead, QStringLiteral("LeadLow"), {0.0, 8 * kBar, 0.0, 294.0});
        auto* high = build.voice(lead, QStringLiteral("LeadHigh"), {0.0, 8 * kBar, 0.0, 440.0});
        auto* off = build.track(lead, QStringLiteral("LeadOff"));
        build.match(lead, intensity, {{low, 1}, {high, 3}, {off, 0}});
        auto& basic = build.rule(lead, any, any);
        basic.sourceFadeOut = Builder::fade(0.0, 0.2);
        basic.targetFadeIn = Builder::fade(0.0, 0.2);
        auto& leave = build.rule(lead, any, off->guid);
        Builder::exitAt(leave, TransitionExitTiming::NextMeasure);
        leave.sourceFadeOut = Builder::fade(0.0, 0.2);
        auto& join = build.rule(lead, off->guid, any);
        Builder::exitAt(join, TransitionExitTiming::NextMeasure);
        join.targetFadeIn = Builder::fade(0.0, 0.2);
        build.queue(music, {{battle, 0}});
        add("15 Battle: voices inside a Segment", "Fold and unfold Lead. Ctrl-click two voices and group them from the context menu. In the rules, Enter At is locked to Same Position.", lead, battle);
    }
    {
        auto* root = build.layer(QStringLiteral("Case16"));
        auto* scene = build.container(root, QStringLiteral("CutsceneHost"));
        auto* cutscene = build.segment(scene, QStringLiteral("Cutscene"), {0.0, 25 * kBar, 0.0, 98.0});
        auto* lane = build.track(cutscene, QStringLiteral("MusicTrack"));
        auto* music = build.container(lane, QStringLiteral("CutMusic"));
        auto* calm = looped(music, QStringLiteral("Calm"), {0.0, 8 * kBar, 1.0, 208.0});
        auto* tense = looped(music, QStringLiteral("Tense"), {0.0, 8 * kBar, 1.0, 311.0});
        build.match(music, mood, {{calm, 1}, {tense, 2}, {nullptr, 0}});
        build.place(lane, music, 5.0, 40.0);
        auto& basic = build.rule(music, any, any);
        Builder::exitAt(basic, TransitionExitTiming::NextMeasure);
        auto& silence = build.rule(music, any, none);
        Builder::exitAt(silence, TransitionExitTiming::NextMeasure);
        silence.sourceFadeOut = Builder::fade(0.0, 2.0);
        add("16 Cutscene: None as a row and an endpoint", "The last Match row is None. Open the Fade of * to None: the target side is empty.", music, cutscene);
        cases.back().fadeRule = {{any, none}};
    }
    {
        auto* root = build.layer(QStringLiteral("Case17"));
        auto* announcer = build.container(root, QStringLiteral("Announcer"));
        auto* a = build.sound(announcer, QStringLiteral("LineA"), {0.0, 4.2, 0.0, 240.0});
        auto* b = build.sound(announcer, QStringLiteral("LineB"), {0.0, 3.6, 0.0, 270.0});
        auto* c = build.sound(announcer, QStringLiteral("LineC"), {0.0, 5.0, 0.0, 300.0});
        build.match(announcer, goal, {{a, 0}, {b, 1}, {c, 2}});
        auto& cut = build.rule(announcer, a->guid, b->guid);
        Builder::exitAt(cut, TransitionExitTiming::Immediate);
        cut.sourceFadeOut = Builder::fade(0.0, 0.1);
        add("17 Announcer: switch the mode", "Change Mode to Sequence with Play Type Queue: Exit At and Enter At lock. Switch back: Immediate returns.", announcer, nullptr);
    }
    {
        auto* root = build.layer(QStringLiteral("Case18"));
        auto* music = build.container(root, QStringLiteral("DropHere"));
        auto* battle = battleSegment(music, QStringLiteral("BattleB"));
        build.queue(music, {{battle, 0}});
        auto* lead = build.container(root, QStringLiteral("LeadStems"));
        auto* low = build.sound(lead, QStringLiteral("StemLow"), {0.0, 8 * kBar, 0.0, 294.0});
        auto* high = build.sound(lead, QStringLiteral("StemHigh"), {0.0, 8 * kBar, 0.0, 440.0});
        build.match(lead, intensity, {{low, 1}, {high, 3}, {nullptr, 0}});
        auto& basic = build.rule(lead, any, any);
        Builder::exitAt(basic, TransitionExitTiming::NextMeasure);
        auto& silence = build.rule(lead, any, none);
        Builder::exitAt(silence, TransitionExitTiming::NextMeasure);
        silence.sourceFadeOut = Builder::fade(0.0, 0.2);
        add("18 Drag stems into a Segment", "Drag LeadStems from the tree onto the empty area under the Tracks, or onto BattleB in the tree. Then undo.", lead, battle);
    }
    QObject::disconnect(reported);
    UndoRedoManager::instance().clear();
    return cases;
}

}
