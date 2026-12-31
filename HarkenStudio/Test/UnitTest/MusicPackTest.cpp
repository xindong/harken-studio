#include "Support/MusicProjectTest.h"
#include "Support/ProjectPlatformTestUtils.h"

#include "AssetPipeline/AssetConverter.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/PathUtils.h"
#include "ActionStepEditing.h"
#include "AudioEngine.h"
#include "AuditionManager.h"
#include "BindingEditing.h"
#include "Components/VAction.h"
#include "Components/VMixNode.h"
#include "Components/VSelection.h"
#include "Components/VSound.h"
#include "FieldGroupProjectAdapter.h"
#include "RuntimeSyncCoordinator.h"
#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"
#include "VariableRehearsal.h"

#include "harken/Harken.h"
#include "harken/HarkenDevelopment.h"
#include "harken_studio_build/PackImage.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QScopeGuard>

#include <cmath>
#include <map>
#include <optional>
#include <vector>

namespace harken::studio {

// Exports the project, plays it in the engine and compares every sample with a mix put together by hand.
// Studio has to sound the same when it auditions the project.
// Times are in seconds from the start of playback. Segments run at 120 BPM in 4/4, so a bar is two seconds.
class MusicPackTest : public MusicProjectTest
{
protected:
    static constexpr uint32_t kRate = 48000;
    static constexpr uint32_t kBlock = 256;

    struct Fade { bool out; double start; double length; };
    struct Voice { const ProjectItem* content; double at; double from; double to; std::vector<Fade> fades = {}; };
    struct Change { double time; const ProjectItem* variable; float value; };

    static int64_t frames(double seconds) { return std::llround(seconds * kRate); }
    static int64_t nanoseconds(double seconds) { return std::llround(seconds * 1e9); }

    // Every Sound has samples of its own, so the output shows which Sound plays and from where.
    ProjectItem* sound(ProjectItem* parent, const char* name, double seconds)
    {
        auto* item = create(parent, name, Type::Sound);
        AssetInfo asset;
        asset.sourceID = 1000 + static_cast<uint32_t>(samples_.size());
        QRandomGenerator random(asset.sourceID);
        std::vector<float> samples(static_cast<size_t>(frames(seconds)));
        for (float& sample : samples) sample = static_cast<float>(0.02 + random.bounded(0.1));
        asset.relativePath = QStringLiteral("%1.wav").arg(asset.sourceID);
        asset.absolutePath = QDir(PathUtils::getAudioSourcesDir(AssetRegistry::instance().projectRoot()))
            .filePath(asset.relativePath);
        EXPECT_TRUE(AssetConverter::writeFloatWav(asset.absolutePath, samples, 1, kRate));
        AssetImporter importer;
        asset.metadata = importer.analyzeFile(asset.absolutePath);
        asset.contentHash = AssetImporter::computeContentHash(asset.absolutePath);
        EXPECT_TRUE(AssetRegistry::instance().registerAsset(asset));
        AudioSourceData entry;
        entry.sourceID = asset.sourceID;
        entry.relativePath = asset.relativePath;
        manager().currentProject()->audioSources.push_back(entry);
        HarkenTest::setSharedSoundSource(*item, asset.sourceID);
        samples_.emplace(item, std::move(samples));
        return item;
    }

    // The Entry Point lies `pickup` into the Sound.
    ProjectItem* track(ProjectItem* parent, const char* name, double pickup, double rest)
    {
        auto* item = create(parent, name, Type::Track);
        auto* content = sound(item, name, pickup + rest);
        place(item, content, -nanoseconds(pickup), nanoseconds(pickup + rest));
        return item;
    }

    ProjectItem* phrase(ProjectItem* parent, const char* name, double pickup, double body, double tail)
    {
        auto* segment = create(parent, name, Type::Segment);
        track(segment, name, pickup, body + tail);
        moveMarker(segment, MarkerKind::Exit, nanoseconds(body));
        return segment;
    }

    ProjectItem* queue(ProjectItem* parent, const char* name, int loops = 1)
    {
        auto* item = create(parent, name, Type::Container);
        EXPECT_TRUE(set(item, "mode", static_cast<int>(SelectionMode::Sequence)).success);
        EXPECT_TRUE(set(item, "playType", static_cast<int>(SelectionPlayType::Queue)).success);
        EXPECT_TRUE(set(item, "loopCount", loops).success);
        return item;
    }

    void repeat(ProjectItem* list, const ProjectItem* child, uint32_t count)
    {
        auto selections = list->comp<VSelection>()->selections;
        selections.sequence.shared.member(child->guid())->occurrences.front().repeat = count;
        ASSERT_TRUE(set(list, "selections", selections.toJson()).success);
    }

    // Value 0 of the Variable picks the first target, 1 the second, and so on. A null target is a None row.
    void match(ProjectItem* container, const ProjectItem* variable, const std::vector<ProjectItem*>& targets, bool live)
    {
        ASSERT_TRUE(set(container, "mode", static_cast<int>(SelectionMode::Match)).success);
        ASSERT_TRUE(set(container, "variableResponse", live ? 1 : 0).success);
        DiscreteGridDef grid;
        ASSERT_TRUE(grid.addAxis(variable->guid()));
        for (int row = 0; row < static_cast<int>(targets.size()); ++row) {
            ASSERT_TRUE(grid.addRow(targets[row] ? targets[row]->guid() : QUuid{}));
            ASSERT_TRUE(grid.setCell(row, 0, row));
        }
        auto selections = container->comp<VSelection>()->selections;
        ASSERT_TRUE(selections.setMatchGrid(grid));
        ASSERT_TRUE(set(container, "selections", selections.toJson()).success);
    }

    // Progress is 0.25 halfway, so a fade that runs the wrong way does not go unnoticed.
    static TransitionFadeDef fade(float length, float offset = 0)
    {
        TransitionFadeDef result;
        result.durationSeconds = length;
        result.offsetSeconds = offset;
        result.curve = {{0, 0}, {0.5f, 0.25f}, {1, 1}};
        result.handles = {{1 / 6.0f, 0.25f / 3, 1 / 3.0f, 0.5f / 3}, {2 / 3.0f, 0.5f, 5 / 6.0f, 0.75f}};
        return result;
    }

    static double progress(double x)
    {
        x = std::clamp(x, 0.0, 1.0);
        return x < 0.5 ? x / 2 : 0.25 + (x - 0.5) * 1.5;
    }

    static TransitionRuleDef rule(TransitionEndpoint source, TransitionEndpoint target,
                                  std::optional<TransitionExitAt> exitAt = std::nullopt)
    {
        TransitionRuleDef result = canonicalTransitionRule();
        result.source = source;
        result.target = target;
        result.exitAt = exitAt;
        return result;
    }

    void rules(ProjectItem* container, const std::vector<TransitionRuleDef>& rows)
    {
        TransitionTableDef table = canonicalTransitionTable();
        for (const auto& row : rows) {
            if (row.isDefault()) table.rules.front() = row;
            else ASSERT_TRUE(table.addRule(row));
        }
        ASSERT_TRUE(set(container, "transitions", table.toJson()).success);
    }

    ProjectItem* play(const ProjectItem* target)
    {
        auto* action = create(nullptr, (target->name() + "Action").toUtf8().constData(), Type::Action);
        VActionStep step;
        step.targetGuid = target->guid();
        action->comp<VAction>()->steps.push_back(step);
        return action;
    }

    ProjectPackExporter::ExportResult exportPacks(std::vector<ProjectPackExporter::PackBuildRecord>* records = nullptr)
    {
        const auto& project = *manager().currentProject();
        ProjectPackExporter::ExportOptions options;
        options.platform = ProjectPlatformSemantics::idString(project.platforms.front().id);
        return ProjectPackExporter().ExportAllPacks(project, output_.path(), options, records);
    }

    QByteArray exportedPack(const QString& name)
    {
        const auto result = exportPacks();
        EXPECT_TRUE(result.success) << result.error.toStdString();
        QFile file(QDir(output_.path()).filePath(name + QStringLiteral(".bytes")));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    }

    static void setVolume(ProjectItem* item, float decibels)
    {
        item->comp<VMixNode>()->volume = decibels;
        item->playablePropertyPresence.Set(harkenplayableproperties::PlayablePropertyIdV1::Volume);
    }

    std::vector<double> mix(const std::vector<Voice>& voices, double seconds) const
    {
        std::vector<double> result(static_cast<size_t>(frames(seconds)));
        for (const Voice& voice : voices) {
            const ProjectItem* content = voice.content;
            while (content->type != Type::Sound) content = content->children().front().get();
            const auto& samples = samples_.at(content);
            const int64_t begin = frames(voice.at), skipped = frames(voice.from), end = frames(voice.to);
            for (int64_t frame = std::max<int64_t>(begin, 0); frame < std::min<int64_t>(end, result.size()); ++frame) {
                const auto source = static_cast<size_t>(frame - begin + skipped);
                if (source >= samples.size()) break;
                double gain = 1;
                for (const Fade& fade : voice.fades) {
                    const double done = progress((static_cast<double>(frame) / kRate - fade.start) / fade.length);
                    gain *= fade.out ? 1 - done : done;
                }
                result[frame] += gain * samples[source];
            }
        }
        return result;
    }

    void expectPlays(const ProjectItem* action, const std::vector<Change>& changes, const std::vector<Voice>& voices,
                     double seconds)
    {
        const auto expected = mix(voices, seconds);
        expectGamePlays(action, changes, expected);
        expectAuditionPlays(*action, changes, expected);
        if (const auto& steps = action->comp<VAction>()->steps; steps.size() == 1)
            expectAuditionPlays(*manager().findItemByGuid(steps.front().targetGuid), changes, expected);
    }

    // Without a sound device only the peak of each block can be read, and playback may start anywhere in a block.
    // With a `position` the audition moves there as soon as it plays, and it has to be silent until then. An Action can
    // also move by that much, which is `relative`.
    void expectAuditionPlays(const ProjectItem& item, const std::vector<Change>& changes, const std::vector<double>& expected,
                             std::optional<double> position = std::nullopt, std::optional<double> start = std::nullopt,
                             bool relative = false)
    {
        SCOPED_TRACE("auditioning " + item.name().toStdString());
        auto& engine = AudioEngine::instance();
        auto& rehearsal = manager().variableRehearsal();
        bridge::EngineSessionConfig config;
        config.sampleRate = kRate;
        config.bufferSize = kBlock;
        config.deviceMode = bridge::EngineDeviceMode::Null;
        ASSERT_TRUE(engine.initialize(config));
        const auto finish = qScopeGuard([&] {
            engine.shutdown();
            QCoreApplication::processEvents();
            rehearsal.clearAll();
        });
        uint64_t seek = 0;
        bridge::ActionSeekInfo seekInfo;
        const auto service = [&] {
            // Studio runs the mixer itself until a seek is applied.
            const bool mixed = engine.queryActionSeek(seek, seekInfo) == bridge::kEngineOk
                && seekInfo.state == bridge::ActionSeekState::Accepted;
            QMetaObject::invokeMethod(&engine, "onRuntimeServiceTimer", Qt::DirectConnection);
            QCoreApplication::processEvents();
            if (!mixed) VnPreview_PumpNullMixer(1);
        };
        ASSERT_TRUE(engine.startOutput());
        QElapsedTimer waiting;
        waiting.start();
        auto& coordinator = engine.runtimeSyncCoordinator();
        using State = RuntimeSyncCoordinator::RevisionBarrierState;
        const auto state = [&] { return coordinator.barrier(coordinator.currentAuthoringRevision()).state; };
        while (state() == State::Pending && waiting.elapsed() < 5000) {
            coordinator.flushPendingMutationNow();
            service();
        }
        ASSERT_EQ(state(), State::Ready);
        const auto peak = [] {
            VnPreviewChannelPeaksV1 peaks{};
            peaks.structSize = sizeof(peaks);
            EXPECT_EQ(VN_OK, VnPreview_TakeChannelPeaks(&peaks));
            const auto master = std::find(peaks.busIds, peaks.busIds + peaks.busCount, VN_BUS_MASTER) - peaks.busIds;
            return peaks.channelPeaks[master * VN_MAX_CHANNELS];
        };
        peak();
        AuditionManager audition(&engine);
        const uint32_t playing = audition.playItem(item, 0, start ? std::optional(frames(*start)) : std::nullopt);
        ASSERT_NE(0u, playing) << audition.lastPlayReason().toStdString();
        if (position) {
            waiting.restart();
            while (!seek && waiting.elapsed() < 5000) {
                service();
                const auto handle = audition.getAudition(playing).playbackHandle;
                seek = (item.type == Type::Action ? engine.seekAction(handle, {}, *position * 1000, relative)
                                                  : engine.seekPreviewPlayable(handle, *position * 1000)).operationId;
            }
            ASSERT_NE(0u, seek);
            peak();
        }
        std::vector<float> output;
        auto change = changes.begin();
        for (int silent = 0; output.size() * kBlock < expected.size() + kBlock;) {
            if (change != changes.end() && static_cast<int64_t>(output.size() * kBlock) >= frames(change->time)) {
                rehearsal.setOverride(change->variable->guid(), change->value);
                ++change;
            }
            service();
            const float heard = peak();
            if (heard == 0 && output.empty()) ASSERT_LT(++silent, 200) << "silent";
            else output.push_back(heard);
        }
        double least = 1;
        for (size_t start = 0; start < kBlock; ++start) {
            double worst = 0;
            for (size_t block = 0; block < output.size() && worst < least; ++block) {
                double loudest = 0;
                for (size_t frame = std::max(block * kBlock, start); frame < (block + 1) * kBlock; ++frame)
                    if (frame - start < expected.size()) loudest = std::max(loudest, std::abs(expected[frame - start]));
                if ((block + 1) * kBlock <= expected.size()) worst = std::max(worst, std::abs(output[block] - loudest));
            }
            least = std::min(least, worst);
        }
        EXPECT_LT(least, 1e-6);
        if (position) EXPECT_EQ(seekInfo.state, bridge::ActionSeekState::Applied);
    }

    // Activates every exported Pack at once, because several of them may hold a copy of the same object.
    void expectGamePlays(const ProjectItem* action, const std::vector<Change>& changes, const std::vector<double>& expected)
    {
        SCOPED_TRACE(action->name().toStdString());
        std::map<uint64_t, QByteArray> paths;
        uint64_t init = 0;
        for (const QFileInfo& file : QDir(output_.path()).entryInfoList({QStringLiteral("*.bytes")}, QDir::Files)) {
            QFile source(file.absoluteFilePath());
            ASSERT_TRUE(source.open(QIODevice::ReadOnly));
            const QByteArray bytes = source.readAll();
            build::PackCanonicalImage image;
            ASSERT_EQ(VN_OK, build::ParsePackCanonicalImage(
                reinterpret_cast<const uint8_t*>(bytes.constData()), static_cast<uint64_t>(bytes.size()), &image));
            if (image.packKind == HK_PACK_KIND_INIT) init = image.packStableId;
            paths.emplace(image.packStableId, file.absoluteFilePath().toUtf8());
        }
        std::vector<VnCanonicalPackSetMemberV2> members;
        const auto add = [&](uint64_t id, uint32_t kind) {
            VnCanonicalPackSetMemberV2 member{};
            member.structSize = sizeof(member);
            member.operation = VN_PACK_MEMBER_CONTENT;
            member.source.structSize = sizeof(member.source);
            member.source.packStableId = id;
            member.source.packKind = kind;
            member.source.utf8Path = paths.at(id).constData();
            members.push_back(member);
        };
        add(init, VN_CANONICAL_PACK_SET_MEMBER_INIT);
        for (const auto& [id, path] : paths)
            if (id != init) add(id, VN_CANONICAL_PACK_SET_MEMBER_CONTENT);
        std::vector<VnCanonicalPackSetMemberResultV1> results(members.size());
        for (auto& result : results) result.structSize = sizeof(result);

        VnConfig config{};
        config.structSize = sizeof(config);
        config.deviceMode = VN_DEVICE_HOST;
        config.sampleRate = kRate;
        config.blockFrames = kBlock;
        config.mixChannelLayout = config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        ASSERT_EQ(VN_OK, Vn_Init(&config));
        const auto terminate = qScopeGuard([] { Vn_Term(); });
        VnCanonicalPackSetActivationDescV2 load{};
        load.structSize = sizeof(load);
        load.setRevision = 1;
        load.memberCount = load.outputMemberCapacity = static_cast<uint32_t>(members.size());
        load.memberStructSize = sizeof(members[0]);
        load.members = members.data();
        load.outputMemberStructSize = sizeof(results[0]);
        load.outputMembers = results.data();
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        ASSERT_EQ(VN_OK, Vn_ActivateCanonicalPackSetV2(&load, &report));

        const auto id = [](const ProjectItem* item) { return VnObjectId{item->runtimeId().high, item->runtimeId().low}; };
        std::vector<float> output;
        const auto render = [&] {
            std::array<float, kBlock * 2> block{};
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(block.data(), kBlock, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (uint32_t frame = 0; frame < kBlock; ++frame) output.push_back(block[frame * 2]);
        };
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = id(action);
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        const auto heard = [](float sample) { return sample != 0; };
        while (output.size() < kRate && std::none_of(output.begin(), output.end(), heard))
            ASSERT_NO_FATAL_FAILURE(render());
        const auto start = std::find_if(output.begin(), output.end(), heard) - output.begin();
        auto change = changes.begin();
        while (output.size() < start + expected.size()) {
            if (change != changes.end() && static_cast<int64_t>(output.size()) >= start + frames(change->time)) {
                ASSERT_EQ(VN_OK, Vn_SetValue(id(change->variable), change->value));
                ++change;
            }
            ASSERT_NO_FATAL_FAILURE(render());
        }
        double worst = 0;
        size_t where = 0;
        for (size_t frame = 0; frame < expected.size(); ++frame) {
            const double difference = std::abs(output[start + frame] - expected[frame]);
            if (difference > worst) {
                worst = difference;
                where = frame;
            }
        }
        EXPECT_LT(worst, 1e-3) << "first at " << static_cast<double>(where) / kRate << " s";
    }

    std::map<const ProjectItem*, std::vector<float>> samples_;
    QTemporaryDir output_;
};

TEST_F(MusicPackTest, PhrasesKeepTheirPickupsTailsAndFades)
{
    auto* threat = create(nullptr, "Threat", Type::Variable);
    auto* world = create(nullptr, "World", Type::Container);
    auto* explore = queue(world, "Explore");
    auto* calm = phrase(explore, "Calm", 0, 4, 1);
    repeat(explore, calm, 0);
    auto* battle = queue(world, "Battle");
    auto* fight = phrase(battle, "Fight", 0.5, 4, 1);
    repeat(battle, fight, 0);
    match(world, threat, {explore, battle}, true);
    auto toBattle = rule(TransitionEndpoint::of(explore->guid()), TransitionEndpoint::of(battle->guid()),
                         TransitionExitAt::NextBar);
    toBattle.fadeOut = fade(0.5f, -0.5f);
    rules(world, {toBattle});
    const auto* action = play(world);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {{0.7, threat, 1}, {7.2, threat, 0}},
                {{calm, 0, 0, 2, {{true, 1.5, 0.5}}},
                 {fight, 1.5, 0, 7},
                 {fight, 5.5, 0, 11},
                 {calm, 10, 0, 15}}, 12);
}

TEST_F(MusicPackTest, PartsFollowTheirSegment)
{
    auto* intensity = create(nullptr, "Intensity", Type::Variable);
    auto* music = queue(nullptr, "Music", 0);
    auto* battle = create(music, "Battle", Type::Segment);
    auto* drums = track(battle, "Drums", 0, 4);
    auto* lead = create(battle, "Lead", Type::Container);
    auto* low = track(lead, "Low", 0, 5);
    auto* high = track(lead, "High", 0, 5);
    moveMarker(battle, MarkerKind::Exit, nanoseconds(4));
    match(lead, intensity, {low, high, nullptr}, true);
    auto change = rule(TransitionEndpoint::any(), TransitionEndpoint::any());
    change.fadeOut = change.fadeIn = fade(0.2f);
    rules(lead, {change, rule(TransitionEndpoint::any(), TransitionEndpoint::none(), TransitionExitAt::NextBar)});
    const auto* all = play(music);
    const auto* alone = play(high);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(all, {{0.7, intensity, 1}, {5.2, intensity, 2}},
                {{drums, 0, 0, 4}, {drums, 4, 0, 8}, {drums, 8, 0, 12},
                 {low, 0, 0, 1.2, {{true, 1, 0.2}}},
                 {high, 1, 1, 5, {{false, 1, 0.2}}},
                 {high, 4, 0, 6}}, 10);
    expectPlays(alone, {}, {{high, 0, 0, 5}}, 6);
}

TEST_F(MusicPackTest, APartThatItsContainerLeavesOutPlaysOnItsOwn)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* drums = track(battle, "Drums", 0, 2);
    auto* lead = create(battle, "Lead", Type::Container);
    auto* used = track(lead, "Used", 0, 2);
    auto* unused = track(lead, "Unused", 0, 2);
    auto selections = lead->comp<VSelection>()->selections;
    selections.removeMembers([&](const SelectionMember& member) { return member.childGuid == unused->guid(); });
    ASSERT_TRUE(set(lead, "selections", selections.toJson()).success);
    const auto* all = play(battle);
    const auto* alone = play(unused);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(all, {}, {{drums, 0, 0, 2}, {used, 0, 0, 2}}, 3);
    expectPlays(alone, {}, {{unused, 0, 0, 2}}, 3);
}

TEST_F(MusicPackTest, SoundsAndTracksJoinAtTheirMarkers)
{
    auto* chest = queue(nullptr, "Chest");
    auto* latch = sound(chest, "Latch", 0.4);
    auto* reveal = track(chest, "Reveal", 0.3, 1.5);
    moveMarker(reveal, MarkerKind::Exit, nanoseconds(0.5));
    auto* end = sound(chest, "End", 0.25);
    repeat(chest, latch, 2);
    const auto* action = play(chest);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {},
                {{latch, 0, 0, 0.4}, {latch, 0.4, 0, 0.8}, {reveal, 0.5, 0, 2.3}, {end, 1.3, 0, 1.55}}, 3);
}

// A repeat is not another pick, and joins like the rows of a Queue do.
TEST_F(MusicPackTest, ASingleRepeatsTheRowItPicked)
{
    auto* level = queue(nullptr, "Level");
    auto* verse = create(level, "Verse", Type::Container);
    ASSERT_TRUE(set(verse, "mode", static_cast<int>(SelectionMode::Sequence)).success);
    auto* first = phrase(verse, "First", 0.5, 2, 1);
    auto* second = phrase(verse, "Second", 0, 2, 0);
    repeat(verse, first, 2);
    repeat(level, verse, 2);
    auto* outro = phrase(level, "Outro", 0, 2, 0);
    const auto* action = play(level);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {},
                {{first, 0, 0, 3.5}, {first, 2, 0, 5.5}, {second, 4.5, 0, 6.5}, {outro, 6.5, 0, 8.5}}, 9.5);
}

// The Clip holds a list that changes with a Variable. It starts at 2 s, so second 7 is one second into the second pass.
TEST_F(MusicPackTest, AnAuditionMovesToAnyPosition)
{
    auto* mood = create(nullptr, "Mood", Type::Variable);
    auto* scene = create(nullptr, "Scene", Type::Segment);
    auto* score = create(scene, "Score", Type::Track);
    auto* music = create(score, "Music", Type::Container);
    auto* calm = queue(music, "Calm", 0);
    auto* rest = phrase(calm, "Rest", 0, 4, 0);
    auto* tense = queue(music, "Tense", 0);
    auto* chase = phrase(tense, "Chase", 0, 4, 0);
    match(music, mood, {tense, calm}, true);
    rules(music, {rule(TransitionEndpoint::any(), TransitionEndpoint::any(), TransitionExitAt::NextBar)});
    place(score, music, nanoseconds(2), nanoseconds(8));
    moveMarker(scene, MarkerKind::Exit, nanoseconds(12));
    const auto expected = mix({{chase, -1, 0, 1}, {rest, 1, 0, 3}}, 4);
    expectAuditionPlays(*play(scene), {{0.5, mood, 1}}, expected, 7);
    expectAuditionPlays(*scene, {{0.5, mood, 1}}, expected, 7);
    expectAuditionPlays(*scene, {{0.5, mood, 1}}, expected, std::nullopt, 7);
}

// The pickup lies before the Entry Point and the tail after the Exit Point. Both are part of the timeline, which begins
// with two silent seconds here.
TEST_F(MusicPackTest, AnAuditionReachesThePickupAndTheTail)
{
    auto* scene = create(nullptr, "Scene", Type::Segment);
    auto* score = create(scene, "Score", Type::Track);
    place(score, create(score, "Rest", Type::Container), -nanoseconds(4), nanoseconds(2));
    auto* theme = sound(score, "Theme", 8);
    place(score, theme, -nanoseconds(2), nanoseconds(8));
    moveMarker(scene, MarkerKind::Exit, nanoseconds(4));
    auto* solo = track(nullptr, "Solo", 1, 2);
    const auto* action = play(scene);
    for (const double position : {-1.25, 1.5, 4.5}) {
        SCOPED_TRACE(position);
        const auto expected = mix({{theme, -2 - position, 0, 6 - position}}, 3);
        expectAuditionPlays(*action, {}, expected, position);
        expectAuditionPlays(*scene, {}, expected, position);
        expectAuditionPlays(*scene, {}, expected, std::nullopt, position);
    }
    expectAuditionPlays(*solo, {}, mix({{solo, -0.75, 0, 2.25}}, 3), std::nullopt, -0.25);
}

// The timeline begins 1.5 seconds before the Entry Point, half a second before the first sound.
TEST_F(MusicPackTest, AStepBackEndsAtTheStartOfTheTimeline)
{
    auto* scene = create(nullptr, "Scene", Type::Segment);
    auto* score = create(scene, "Score", Type::Track);
    place(score, create(score, "Rest", Type::Container), -nanoseconds(1.5), nanoseconds(0.5));
    auto* theme = sound(score, "Theme", 3);
    place(score, theme, -nanoseconds(1), nanoseconds(3));
    expectAuditionPlays(*play(scene), {}, mix({{theme, 0, 0, 3}}, 3), -60, std::nullopt, true);
}

TEST_F(MusicPackTest, ListsPassOverWhatHasNothingToPlay)
{
    auto* zone = create(nullptr, "Zone", Type::Variable);
    auto* level = queue(nullptr, "Level", 2);
    auto* intro = phrase(level, "Intro", 0, 2, 0.5);
    auto* chosen = create(level, "Chosen", Type::Container);
    auto* desert = phrase(chosen, "Desert", 0, 2, 0.5);
    match(chosen, zone, {nullptr, desert}, false);
    create(level, "Unfinished", Type::Container);
    auto* main = phrase(level, "Main", 0.5, 2, 0.5);
    const auto* action = play(level);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {{2.7, zone, 1}},
                {{intro, 0, 0, 2.5}, {main, 1.5, 0, 4.5}, {intro, 4, 0, 6.5}, {desert, 6, 0, 8.5}, {main, 7.5, 0, 10.5}}, 12);
}

// Clips and bodies last at least 0.125 ms, one sample at 8 kHz.
TEST_F(MusicPackTest, TheShortestClipsAndBodiesPlay)
{
    auto* chest = queue(nullptr, "Chest");
    auto* reveal = track(chest, "Reveal", 0, 0.5);
    auto* sliver = sound(reveal, "Sliver", 0.5);
    place(reveal, sliver, 0, 1);
    auto* swell = track(chest, "Swell", 0, 0.5);
    moveMarker(swell, MarkerKind::Exit, 1);
    auto* end = sound(chest, "End", 0.25);
    const auto* action = play(chest);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {},
                {{reveal, 0, 0, 0.5}, {sliver, 0, 0, 0.000125}, {swell, 0.5, 0, 1}, {end, 0.500125, 0, 0.750125}}, 2);
}

TEST_F(MusicPackTest, AnEmptyContainerStillWinsItsMatchRow)
{
    auto* zone = create(nullptr, "Zone", Type::Variable);
    auto* music = create(nullptr, "Music", Type::Container);
    auto* cave = create(music, "Cave", Type::Container);
    auto* field = queue(music, "Field");
    auto* tune = phrase(field, "Tune", 0, 2, 0);
    repeat(field, tune, 0);
    match(music, zone, {field, cave}, true);
    auto selections = music->comp<VSelection>()->selections;
    auto grid = selections.matchGrid();
    ASSERT_TRUE(grid.addRow(field->guid()));
    ASSERT_TRUE(selections.setMatchGrid(grid));
    ASSERT_TRUE(set(music, "selections", selections.toJson()).success);
    const auto* action = play(music);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {{2.7, zone, 1}}, {{tune, 0, 0, 2}, {tune, 2, 0, 4}}, 6);
}

TEST_F(MusicPackTest, AnActionMayOnlyReset)
{
    auto* list = create(nullptr, "List", Type::Container);
    ASSERT_TRUE(set(list, "mode", static_cast<int>(SelectionMode::Sequence)).success);
    auto* first = sound(list, "First", 0.2);
    sound(list, "Second", 0.2);
    auto* restart = create(nullptr, "Restart", Type::Action);
    VActionStep reset;
    reset.type = VActionStep::Type::Reset;
    reset.targetGuid = list->guid();
    restart->comp<VAction>()->steps.push_back(reset);
    auto* action = play(list);
    auto& steps = action->comp<VAction>()->steps;
    VActionStep post;
    post.type = VActionStep::Type::PostAction;
    post.targetGuid = restart->guid();
    post.delay = 500;
    VActionStep again = steps.front();
    again.delay = 1000;
    steps.insert(steps.end(), {post, again});
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {}, {{first, 0, 0, 0.2}, {first, 1, 0, 1.2}}, 2);
}

// No setting has to be changed for this, and Init does not depend on it. The game can still set the Variable as well.
TEST_F(MusicPackTest, AnActionSetsAVariableInTheGameAsInAnAudition)
{
    auto* mood = create(nullptr, "Mood", Type::Variable);
    auto* music = create(nullptr, "Music", Type::Container);
    auto* calm = queue(music, "Calm", 0);
    auto* rest = phrase(calm, "Rest", 0, 4, 0);
    auto* tense = queue(music, "Tense", 0);
    auto* chase = phrase(tense, "Chase", 0, 4, 0);
    match(music, mood, {calm, tense}, true);
    rules(music, {rule(TransitionEndpoint::any(), TransitionEndpoint::any(), TransitionExitAt::NextBar)});
    auto* action = play(music);
    const auto init = [&] { return exportedPack(QStringLiteral("Init")); };
    const auto definitions = init();
    const auto playOnly = action->comp<VAction>()->steps;
    const auto setFirst = [&](float delay) {
        VActionStep change;
        change.type = VActionStep::Type::SetVariable;
        change.targetGuid = mood->guid();
        change.scope = VariableScope::Global;
        change.value = 1;
        change.delay = delay;
        auto steps = playOnly;
        steps.insert(steps.begin(), change);
        ASSERT_TRUE(set(action, "steps", ActionStepEditing::stepsToJson(steps)).success);
        EXPECT_EQ(definitions, init());
    };
    ASSERT_NO_FATAL_FAILURE(setFirst(0));
    expectPlays(action, {{0.7, mood, 0}}, {{chase, 0, 0, 2}, {rest, 2, 0, 6}}, 5);
    ASSERT_NO_FATAL_FAILURE(setFirst(500));
    expectPlays(action, {}, {{rest, 0, 0, 2}, {chase, 2, 0, 6}}, 5);
    ASSERT_TRUE(set(action, "steps", ActionStepEditing::stepsToJson(playOnly)).success);
    EXPECT_EQ(definitions, init());
}

// Its Pack holds more Actions than the others, which know nothing of it.
TEST_F(MusicPackTest, AnActionThatPostsManyOthersPlaysNextToASmallOne)
{
    auto* tune = phrase(nullptr, "Tune", 0, 0.5, 0);
    auto* small = play(tune);
    auto* tick = sound(nullptr, "Tick", 0.01);
    auto* crowd = create(nullptr, "Crowd", Type::Action);
    std::vector<Voice> ticks;
    for (int index = 0; index < 64; ++index) {
        auto* one = create(nullptr, "One", Type::Action);
        VActionStep start;
        start.targetGuid = tick->guid();
        one->comp<VAction>()->steps.push_back(start);
        VActionStep post;
        post.type = VActionStep::Type::PostAction;
        post.targetGuid = one->guid();
        post.delay = 20.0f * index;
        crowd->comp<VAction>()->steps.push_back(post);
        ticks.push_back({tick, 0.02 * index, 0, 0.02 * index + 0.01});
    }
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(crowd, {}, ticks, 1.4);
    expectPlays(small, {}, {{tune, 0, 0, 0.5}}, 0.6);
}

TEST_F(MusicPackTest, AnActionPackPlaysAtTheVolumeItsBusHasInInit)
{
    auto* tune = phrase(nullptr, "Tune", 0, 0.5, 0);
    auto* action = play(tune);
    const auto exported = exportedPack(action->name());
    auto expected = mix({{tune, 0, 0, 0.5}}, 0.6);
    expectGamePlays(action, {}, expected);
    setVolume(manager().currentProject()->busses().front().rootItem.get(), -6);
    EXPECT_EQ(exportedPack(action->name()), exported);
    for (double& sample : expected) sample *= std::pow(10.0, -6 / 20.0);
    expectGamePlays(action, {}, expected);
    expectAuditionPlays(*action, {}, expected);
}

TEST_F(MusicPackTest, AnActionPackBringsTheSettingsOfItsLayersAndInitTheirCurves)
{
    auto* drive = create(nullptr, "Drive", Type::Variable);
    auto* outer = create(nullptr, "Outer", Type::Layer);
    auto* inner = create(outer, "Inner", Type::Layer);
    auto* tune = phrase(inner, "Tune", 0, 0.5, 0);
    auto* action = play(tune);
    const auto quieterBy = [&](double decibels) {
        auto expected = mix({{tune, 0, 0, 0.5}}, 0.6);
        for (double& sample : expected) sample *= std::pow(10.0, -decibels / 20.0);
        return expected;
    };
    const auto init = exportedPack(QStringLiteral("Init"));
    expectGamePlays(action, {}, quieterBy(0));
    setVolume(outer, -6);
    setVolume(inner, -3);
    EXPECT_EQ(exportedPack(QStringLiteral("Init")), init);
    expectGamePlays(action, {}, quieterBy(9));
    expectAuditionPlays(*action, {}, quieterBy(9));

    const auto exported = exportedPack(action->name());
    ParameterBindingDef quieter;
    quieter.guid = QUuid::createUuid();
    quieter.variable = drive->guid();
    quieter.address = BindingSemantics::volumeAddress(Type::Layer);
    quieter.curve = {{0, -4}, {100, -8}};
    quieter.handles = {{25, -5, 75, -7}};
    quieter.outputMin = -8;
    quieter.outputMax = -4;
    ASSERT_TRUE(BindingEditing::upsert(outer, quieter));
    EXPECT_EQ(exportedPack(action->name()), exported);
    expectGamePlays(action, {}, quieterBy(13));
}

TEST_F(MusicPackTest, ActionsThatDuckTheSameBusLoadTogether)
{
    auto* bus = create(manager().currentProject()->busses().front().rootItem.get(), "Music", Type::Bus);
    auto* tune = phrase(nullptr, "Tune", 0, 0.5, 0);
    auto* action = play(tune);
    const auto init = exportedPack(QStringLiteral("Init"));
    for (const char* name : {"Shout", "Siren"}) {
        auto* loud = sound(nullptr, name, 0.1);
        loud->fieldGroups.sidechain.shared = {FieldGroupMode::Local, SidechainFieldGroup{{{
            toFieldGroupGuid(QUuid::createUuid()), toFieldGroupGuid(bus->guid()), 0, true}}}};
        play(loud);
    }
    EXPECT_EQ(exportedPack(QStringLiteral("Init")), init);
    expectGamePlays(action, {}, mix({{tune, 0, 0, 0.5}}, 0.6));
}

TEST_F(MusicPackTest, APlayThatMissesItsProbabilityIsSkippedAlone)
{
    auto* skipped = sound(nullptr, "Skipped", 0.2);
    auto* heard = sound(nullptr, "Heard", 0.2);
    auto* action = play(skipped);
    auto& steps = action->comp<VAction>()->steps;
    steps.front().probability = 0;
    VActionStep always;
    always.targetGuid = heard->guid();
    steps.push_back(always);
    const auto result = exportPacks();
    ASSERT_TRUE(result.success) << result.error.toStdString();
    expectPlays(action, {}, {{heard, 0, 0, 0.2}}, 1);
}

TEST_F(MusicPackTest, WhatTheEngineCannotPlayFailsAloneAndIsNamed)
{
    play(sound(nullptr, "Hit", 0.1));
    auto* broken = queue(nullptr, "Broken");
    sound(broken, "Child", 0.1);
    auto& unfinished = broken->comp<VSelection>()->transitions.rules.front().fadeOut;
    unfinished = fade(1);
    unfinished.curve.front().value = 0.5f;
    play(broken);
    std::vector<ProjectPackExporter::PackBuildRecord> records;
    EXPECT_FALSE(exportPacks(&records).success);
    std::map<QString, QString> errors;
    for (const auto& record : records) errors[record.packName] = record.error;
    EXPECT_EQ(errors.at(QStringLiteral("HitAction")), QString());
    const QString error = errors.at(QStringLiteral("BrokenAction"));
    EXPECT_TRUE(error.contains(QStringLiteral("'Broken'"))) << error.toStdString();
}

}
