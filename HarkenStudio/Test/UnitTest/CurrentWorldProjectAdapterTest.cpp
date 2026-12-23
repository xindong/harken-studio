#include "UnitTest/StudioObjectIdTestSupport.h"
#include <harken_project_schema/FrontEnd.h>
#include <harken_studio_build/WorldCodec.h>

#include "Tooling/Harkenizer/Core/CurrentWorldProjectAdapter.h"
#include "Tooling/Harkenizer/Core/CurrentWorldArtifactWriter.h"
#include "Tooling/Harkenizer/Core/CurrentWorldArtifactWriterInternal.h"
#include "Core/Build/CurrentWorldCompile.h"
#include "RuntimeBridge/CurrentWorldSyncBridgeInternal.h"
#include "PlayablePropertyAuthoringV1.h"
#include "ObjectRegistry.h"
#include "ProjectTypes.h"
#include "FieldGroupProjectAdapter.h"
#include "ContainerBehaviorSemantics.h"
#include "Components/VAction.h"
#include "Components/VMixNode.h"
#include "Components/VSelection.h"
#include "Components/VVariable.h"
#include "Support/ProjectPlatformTestUtils.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace harken::studio {
namespace {

std::shared_ptr<ProjectItem> makeItem(ObjectRegistry& registry,
                                      const QString& name,
                                      ProjectItem::Type type,
                                      uint32_t,
                                      harken::studio::types::ObjectId stableId)
{
    return registry.create(
        type, name, harken::studio::authoringUuid(harkentest::StudioObjectId(stableId)));
}

ProjectData makeRandomProject(std::shared_ptr<ProjectItem>* outContainer,
                              std::shared_ptr<ProjectItem>* outFirstSound)
{
    ProjectData project = HarkenTest::projectWithPlatforms(
        {QStringLiteral("Windows"), QStringLiteral("Android")});

    auto& registry = project.registry();
    auto master = makeItem(registry, QStringLiteral("Master"), ProjectItem::Type::Bus,
                           5, harkentest::StudioObjectId(0x4d4153544552));
    EXPECT_TRUE(registry.attachRoot(master, ItemTypeCatalog::Bucket::Busses));

    auto layer = makeItem(registry, QStringLiteral("Layer"), ProjectItem::Type::Layer,
                          1, harkentest::StudioObjectId(2));
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    auto container = makeItem(registry, QStringLiteral("Random"),
                              ProjectItem::Type::Container, 2, harkentest::StudioObjectId(3));
    auto first = makeItem(registry, QStringLiteral("First"), ProjectItem::Type::Sound,
                          3, harkentest::StudioObjectId(4));
    auto second = makeItem(registry, QStringLiteral("Second"), ProjectItem::Type::Sound,
                           4, harkentest::StudioObjectId(5));
    EXPECT_TRUE(registry.attachRoot(layer, ItemTypeCatalog::Bucket::Layers));
    EXPECT_TRUE(registry.attach(container, layer->guid()));
    EXPECT_TRUE(registry.attach(first, container->guid()));
    EXPECT_TRUE(registry.attach(second, container->guid()));
    HarkenTest::setSharedSoundSource(*first, 101);
    HarkenTest::setSharedSoundSource(*second, 102);
    EXPECT_TRUE(PlayablePropertyAuthoringV1::addContainerChildOccurrence(
        *container, first->guid()));
    EXPECT_TRUE(PlayablePropertyAuthoringV1::addContainerChildOccurrence(
        *container, second->guid()));

    auto* selection = container->comp<harken::studio::VSelection>();
    EXPECT_NE(selection, nullptr);
    selection->mode = SelectionMode::Random;
    selection->behavior.discipline = RandomDiscipline::Draw;
    selection->behavior.avoidRepeat = 0;
    selection->selections.random.shared.find(0)->weight = 0;
    selection->selections.random.shared.find(1)->weight = 3;

    if (outContainer != nullptr) *outContainer = container;
    if (outFirstSound != nullptr) *outFirstSound = first;
    return project;
}

enum class ArtifactFailureStage { Write, Commit };

ArtifactFailureStage artifactFailureStage = ArtifactFailureStage::Write;

class FailingArtifactFile final : public CurrentWorldArtifactFile
{
public:
    explicit FailingArtifactFile(const QString& targetPath)
        : file_(targetPath)
    {
    }

    void setDirectWriteFallback(bool enabled) override
    {
        file_.setDirectWriteFallback(enabled);
    }

    bool open() override
    {
        return file_.open(QIODevice::WriteOnly);
    }

    qint64 write(const char* data, qint64 byteCount) override
    {
        if (artifactFailureStage == ArtifactFailureStage::Write)
            return -1;
        return file_.write(data, byteCount);
    }

    bool commit() override
    {
        if (artifactFailureStage == ArtifactFailureStage::Commit) {
            file_.cancelWriting();
            return false;
        }
        return file_.commit();
    }

private:
    QSaveFile file_;
};

std::unique_ptr<CurrentWorldArtifactFile> makeFailingArtifactFile(
    const QString& targetPath)
{
    return std::make_unique<FailingArtifactFile>(targetPath);
}

struct ArtifactFileFactoryReset
{
    ~ArtifactFileFactoryReset()
    {
        setCurrentWorldArtifactFileFactoryForTesting(nullptr);
    }
};

}

TEST(CurrentWorldProjectAdapter, BusDuckingUsesSelectedPlatformAndFullWidthHandles)
{
    std::shared_ptr<ProjectItem> container, sound;
    auto project = makeRandomProject(&container, &sound);
    auto master = project.busses().front().rootItem;
    auto source = makeItem(project.registry(), QStringLiteral("Source"), ProjectItem::Type::Bus,
                           70, harkentest::StudioObjectId(70));
    auto target = makeItem(project.registry(), QStringLiteral("Target"), ProjectItem::Type::Bus,
                           0x80000001u, harkentest::StudioObjectId(71));
    ASSERT_TRUE(project.registry().attach(source, master->guid()));
    ASSERT_TRUE(project.registry().attach(target, master->guid()));
    const auto windows = HarkenTest::PlatformIds::Windows;
    source->comp<VMixNode>()->sidechains = {
        {QUuid::createUuid(), target->guid(), -6.0f, true, {{windows, {.sendLevelDb = -12.0f}}}}};
    CurrentWorldBuildOptions options;
    QString error;
    const auto shared = buildCurrentWorldSyncRequest(project, std::nullopt, &error, nullptr, &options, 1);
    ASSERT_NE(nullptr, shared) << error.toStdString();
    const auto selected = buildCurrentWorldSyncRequest(project, windows, &error, nullptr, &options, 2);
    ASSERT_NE(nullptr, selected) << error.toStdString();
    ASSERT_EQ(1u, shared->duckingSends.size());
    ASSERT_EQ(1u, selected->duckingSends.size());
    EXPECT_EQ(source->runtimeId(), selected->duckingSends[0].sourceId);
    EXPECT_EQ(target->runtimeId(), selected->duckingSends[0].targetBusId);
    EXPECT_EQ(harken::studio::build::SignalEndpointKindV1::Bus, selected->duckingSends[0].sourceKind);
    EXPECT_EQ(shared->duckingSends[0].stableId, selected->duckingSends[0].stableId);
    EXPECT_FLOAT_EQ(-6.0f, shared->duckingSends[0].sendGainDb);
    EXPECT_FLOAT_EQ(-12.0f, selected->duckingSends[0].sendGainDb);
}

TEST(CurrentWorldProjectAdapter, BusIdentityIndexIgnoresHandleValueAndSiblingOrder)
{
    std::shared_ptr<ProjectItem> container;
    std::shared_ptr<ProjectItem> sound;
    ProjectData project = makeRandomProject(&container, &sound);
    auto master = project.busses().front().rootItem;
    ASSERT_NE(master, nullptr);

    constexpr std::uint32_t kMatchingHandle = 71;
    constexpr std::uint32_t kDistinctHandle = 72;
    constexpr harken::studio::types::ObjectId kMatchingId{0, kMatchingHandle};
    constexpr harken::studio::types::ObjectId kDistinctId{
        UINT64_C(0x3da91a64b9474560), UINT64_C(0x100000048)};
    auto matching = makeItem(project.registry(), QStringLiteral("Matching"), ProjectItem::Type::Bus,
                             kMatchingHandle, kMatchingId);
    auto distinct = makeItem(project.registry(), QStringLiteral("Distinct"), ProjectItem::Type::Bus,
                             kDistinctHandle, kDistinctId);
    ASSERT_EQ(matching->runtimeId(), kMatchingId);
    ASSERT_EQ(distinct->runtimeId(), kDistinctId);
    ASSERT_NE(kDistinctId, harken::studio::types::ObjectId(0, kDistinctHandle));
    ASSERT_TRUE(project.registry().attach(matching, master->guid()));
    ASSERT_TRUE(project.registry().attach(distinct, master->guid()));

    const auto verify = [&](harken::studio::types::ObjectId expectedId) {
        QString error;
        const auto request = buildCurrentWorldSyncRequest(project, std::nullopt, &error);
        ASSERT_NE(request, nullptr) << error.toStdString();
        ASSERT_NE(request->identityIndex, nullptr);
        const auto* byStableId = request->identityIndex->find(expectedId);
        ASSERT_NE(byStableId, nullptr);
        EXPECT_EQ(byStableId->stableId, expectedId);
        EXPECT_EQ(byStableId->authoringGuid, expectedId);
        ASSERT_NE(request->busResult, nullptr);
        EXPECT_NE(std::find(request->busResult->idSet.ids.begin(),
                            request->busResult->idSet.ids.end(), expectedId),
                  request->busResult->idSet.ids.end());
    };
    verify(kMatchingId);
    verify(kDistinctId);

    ASSERT_TRUE(project.registry().reorderChildren(
        master->guid(), {master->children()[1], master->children()[0]}));
    verify(kMatchingId);
    verify(kDistinctId);
}

TEST(CurrentWorldProjectAdapter, SelectionHistoryAndOccurrencesSurviveAuthoringBeyondDefaultCapacity)
{
    std::shared_ptr<ProjectItem> container;
    std::shared_ptr<ProjectItem> sound;
    auto project = makeRandomProject(&container, &sound);
    auto* selection = container->comp<VSelection>();
    selection->selections.random.shared.find(0)->weight = 1;
    for (unsigned index = 2; index < 65; ++index)
        ASSERT_TRUE(PlayablePropertyAuthoringV1::addContainerChildOccurrence(*container, sound->guid()));
    selection->behavior.avoidRepeat = 64;
    const auto json = ContainerBehaviorSemantics::toJson(selection->behavior);
    const auto restored = ContainerBehaviorSemantics::fromJson(json);
    ASSERT_TRUE(restored);
    selection->behavior = *restored;
    EXPECT_EQ(64, ContainerBehaviorSemantics::effectiveAvoidRepeat(*selection, std::nullopt));
    std::unordered_map<harken::studio::types::ObjectId, std::uint64_t> revisions;
    std::uint64_t rev = 100;
    for (const auto& child : container->children()) revisions.emplace(child->runtimeId(), ++rev);
    CurrentWorldBuildOptions options;
    options.soundContentRevisions = &revisions;
    QString error;
    const auto request = buildCurrentWorldSyncRequest(project, std::nullopt, &error, nullptr, &options, 1);
    ASSERT_NE(nullptr, request) << error.toStdString();
    ASSERT_EQ(1u, request->containers.size());
    EXPECT_EQ(65u, request->containers[0].children.size());
    EXPECT_EQ(64u, request->containers[0].avoidLastN);
    EXPECT_TRUE(harken::studio::build::compileCurrentWorldRequest(*request, true).ok());
}

TEST(CurrentWorldProjectAdapter, ContentTheEngineCannotPlayYetIsReportedWithoutAffectingOthers)
{
    const auto queue = [](ProjectItem& container) -> VSelection& {
        auto& selection = *container.comp<VSelection>();
        selection.playType = SelectionPlayType::Queue;
        return selection;
    };
    const std::vector<std::pair<const char*, std::function<void(ProjectItem&)>>> cases{
        {"repeat in a queue", [&](ProjectItem& container) {
            queue(container).selections.random.shared.find(1)->repeat = 2;
        }},
        {"repeat of a single row", [&](ProjectItem& container) {
            container.comp<VSelection>()->selections.random.shared.find(1)->repeat = 2;
        }},
        {"fade offset", [&](ProjectItem& container) {
            queue(container).transitions.rules.front().fadeOut.offsetSeconds = 0.5f;
        }},
        {"post-exit", [&](ProjectItem& container) {
            queue(container).transitions.rules.front().postExit = false;
        }},
        {"None endpoint", [&](ProjectItem& container) {
            TransitionRuleDef rule = canonicalTransitionRule();
            rule.source = TransitionEndpoint::none();
            rule.preEntry = false;
            ASSERT_TRUE(queue(container).transitions.addRule(rule));
        }}};
    for (const auto& [name, author] : cases) {
        SCOPED_TRACE(name);
        std::shared_ptr<ProjectItem> container;
        std::shared_ptr<ProjectItem> sound;
        auto project = makeRandomProject(&container, &sound);
        author(*container);
        QString error;
        CurrentWorldBuildStatus status = CurrentWorldBuildStatus::Ready;
        EXPECT_EQ(buildCurrentWorldSyncRequest(project, std::nullopt, &error, &status), nullptr);
        EXPECT_EQ(status, CurrentWorldBuildStatus::CapabilityUnavailable);
        EXPECT_FALSE(error.isEmpty());

        std::unordered_map<harken::studio::types::ObjectId, std::uint64_t> revisions;
        for (const auto& child : container->children()) revisions[child->runtimeId()] = 1;
        CurrentWorldBuildOptions options;
        options.isolateUnavailable = true;
        options.soundContentRevisions = &revisions;
        const auto others = buildCurrentWorldSyncRequest(project, std::nullopt, &error, nullptr, &options);
        ASSERT_NE(others, nullptr) << error.toStdString();
        EXPECT_TRUE(others->containers.empty());
        EXPECT_TRUE(std::any_of(others->materializations.begin(), others->materializations.end(),
            [&](const auto& row) { return row.stableId == sound->runtimeId(); }));
        EXPECT_TRUE(harken::studio::build::compileCurrentWorldRequest(*others, true).ok());
    }
}

TEST(CurrentWorldProjectAdapter, PublicationSettingsPreservePreviewWorld)
{
    std::shared_ptr<ProjectItem> container;
    std::shared_ptr<ProjectItem> sound;
    auto project = makeRandomProject(&container, &sound);
    std::unordered_map<harken::studio::types::ObjectId, std::uint64_t> revisions;
    std::uint64_t rev = 100;
    for (const auto& child : container->children())
        revisions.emplace(child->runtimeId(), ++rev);
    CurrentWorldBuildOptions options;
    options.soundContentRevisions = &revisions;
    const auto scope = HarkenTest::PlatformIds::Windows;
    QString error;
    const auto request = buildCurrentWorldSyncRequest(project, scope, &error, nullptr, &options, 1);
    ASSERT_NE(request, nullptr) << error.toStdString();
    const auto baseline = build::compileCurrentWorldRequest(*request, true);
    ASSERT_TRUE(baseline.ok()) << static_cast<int>(baseline.status);
    for (const bool separate : {false, true}) {
        for (const bool stream : {false, true}) {
            sound->fieldGroups.mediaLoading.shared = {FieldGroupMode::Local, MediaLoadingValues{separate, stream}};
            const auto preview = buildCurrentWorldSyncRequest(project, scope, &error, nullptr, &options, 1);
            ASSERT_NE(preview, nullptr) << error.toStdString();
            const auto compiled = build::compileCurrentWorldRequest(*preview, true);
            ASSERT_TRUE(compiled.ok()) << static_cast<int>(compiled.status);
            EXPECT_EQ(compiled.body, baseline.body);
        }
    }
}

TEST(CurrentWorldProjectAdapter, ScalarUpdatesMatchFullCompilationAcrossPlatformsAndRestoration)
{
    namespace bridge = harken::studio::bridge;
    namespace build = harken::studio::build;
    using Authoring = PlayablePropertyAuthoringV1;
    using Property = harkenplayableproperties::PlayablePropertyIdV1;
    std::shared_ptr<ProjectItem> container;
    std::shared_ptr<ProjectItem> sound;
    auto project = makeRandomProject(&container, &sound);
    const PlatformScope scope = HarkenTest::PlatformIds::Windows;
    const auto soundLocator = Authoring::definitionLocator(*sound);
    const auto parentLocator = Authoring::definitionLocator(*container);
    ASSERT_TRUE(soundLocator);
    ASSERT_TRUE(parentLocator);
    const auto volume = static_cast<std::uint8_t>(Property::Volume);
    const auto pitch = static_cast<std::uint8_t>(Property::Pitch);
    const auto original = Authoring::readProperty(*sound, *soundLocator, volume, std::nullopt);
    ASSERT_TRUE(original);
    std::unordered_map<harken::studio::types::ObjectId, std::uint64_t> revisions;
    std::uint64_t rev = 100;
    for (const auto& child : container->children())
        revisions.emplace(child->runtimeId(), ++rev);
    CurrentWorldBuildOptions options;
    options.soundContentRevisions = &revisions;
    bridge::CurrentWorldSyncToken token{17, 1, 3, 1};
    QString error;
    auto baseline = buildCurrentWorldSyncRequest(project, scope, &error, nullptr, &options, 1);
    ASSERT_NE(baseline, nullptr) << error.toStdString();
    auto preparation = std::make_shared<bridge::CurrentWorldSoundPreparation>();
    preparation->contentRevisions = revisions;
    bridge::CurrentWorldSoundPreparation::Sound preparedSound;
    preparedSound.binding.soundId = sound->runtimeId();
    preparedSound.binding.sourceId = sound->sourceID;
    preparedSound.sourcePath = QStringLiteral("prepared.wav");
    preparedSound.samples = {0.125f, 0.25f};
    preparedSound.channels = 1;
    preparedSound.sampleRate = 48000;
    preparation->sounds.push_back(preparedSound);
    baseline->soundPreparation = preparation;
    build::CurrentWorldRequestCache cache;
    auto cached = cache.update(baseline, {}, token);
    ASSERT_NE(cached, nullptr);
    auto first = build::compileCurrentWorldRequest(*cached, true);
    ASSERT_TRUE(first.ok()) << static_cast<int>(first.status);
    const auto originalBody = first.body;
    auto wrongReceipt = token;
    ++wrongReceipt.runtimeEpoch;
    cache.acknowledgePublication(wrongReceipt);
    cached = cache.update({}, {}, token);
    EXPECT_EQ(cached->soundPreparation, preparation);
    cache.acknowledgePublication(token);
    cached = cache.update({}, {}, token);
    ASSERT_NE(cached, nullptr);
    const auto retainedPreparation = cached->soundPreparation;
    ASSERT_NE(retainedPreparation, nullptr);
    EXPECT_NE(retainedPreparation, preparation);
    ASSERT_EQ(retainedPreparation->sounds.size(), 1u);
    EXPECT_TRUE(retainedPreparation->sounds.front().samples.empty());
    EXPECT_EQ(retainedPreparation->sounds.front().binding.soundId, sound->runtimeId());
    EXPECT_EQ(retainedPreparation->sounds.front().binding.sourceId, sound->sourceID);
    EXPECT_EQ(retainedPreparation->sounds.front().sourcePath, preparedSound.sourcePath);
    EXPECT_EQ(retainedPreparation->sounds.front().channels, preparedSound.channels);
    EXPECT_EQ(retainedPreparation->sounds.front().sampleRate, preparedSound.sampleRate);
    EXPECT_EQ(retainedPreparation->contentRevisions, revisions);
    EXPECT_EQ(baseline->soundPreparation->sounds.front().samples, preparedSound.samples);

    const auto verify = [&](std::vector<std::pair<ProjectItem*, std::uint8_t>> fields) {
        std::vector<build::CurrentWorldScalarUpdate> updates;
        for (const auto& [item, property] : fields) {
            build::CurrentWorldScalarUpdate update;
            ASSERT_TRUE(readCurrentWorldScalarUpdate(*item, scope, property, &update));
            updates.push_back(update);
        }
        ++token.authoringRevision;
        ++token.submissionSerial;
        cached = cache.update({}, updates, token);
        ASSERT_NE(cached, nullptr);
        auto fresh = buildCurrentWorldSyncRequest(project, scope, &error, nullptr,
                                                  &options, token.authoringRevision);
        ASSERT_NE(fresh, nullptr) << error.toStdString();
        auto actual = build::compileCurrentWorldRequest(*cached, true);
        auto expected = build::compileCurrentWorldRequest(*fresh, true);
        ASSERT_TRUE(actual.ok()) << static_cast<int>(actual.status);
        ASSERT_TRUE(expected.ok()) << static_cast<int>(expected.status);
        EXPECT_EQ(actual.body, expected.body);
        EXPECT_EQ(actual.projection.fingerprint, expected.projection.fingerprint);
        EXPECT_EQ(actual.projection.projectGeneration, token.authoringRevision);
        EXPECT_EQ(cached->busResult->deterministicBytes, fresh->busResult->deterministicBytes);
        EXPECT_EQ(cached->soundPreparation, retainedPreparation);
    };

    ASSERT_TRUE(Authoring::setOverride(*sound, *soundLocator, volume, -6.0, std::nullopt));
    ASSERT_TRUE(Authoring::setOverride(*container, *parentLocator, volume, -3.0, std::nullopt));
    ASSERT_TRUE(Authoring::setOverride(*container, *parentLocator, pitch, 200.0, scope));
    verify({{sound.get(), volume}, {container.get(), volume}, {container.get(), pitch}});
    ASSERT_TRUE(Authoring::setOverride(*sound, *soundLocator, volume, -12.0,
                                     HarkenTest::PlatformIds::Android));
    verify({{sound.get(), volume}});
    ASSERT_TRUE(Authoring::setOverride(*sound, *soundLocator, volume, -18.0, scope));
    verify({{sound.get(), volume}});
    ASSERT_TRUE(Authoring::clearOverride(*sound, *soundLocator, volume, scope));
    verify({{sound.get(), volume}});
    ASSERT_TRUE(Authoring::restoreProperty(*sound, *soundLocator, volume, *original, std::nullopt));
    ASSERT_TRUE(Authoring::clearOverride(*container, *parentLocator, volume, std::nullopt));
    ASSERT_TRUE(Authoring::clearOverride(*container, *parentLocator, pitch, scope));
    verify({{sound.get(), volume}, {container.get(), volume}, {container.get(), pitch}});
    const auto restored = build::compileCurrentWorldRequest(*cached, true);
    EXPECT_EQ(restored.body, originalBody);
    EXPECT_EQ(baseline->busResult->projectGeneration, 1u);
    EXPECT_EQ(build::compileCurrentWorldRequest(*baseline, true).body, originalBody);
    const auto replacement = cache.update(baseline, {}, token);
    ASSERT_NE(replacement, nullptr);
    auto oldReceipt = token;
    --oldReceipt.submissionSerial;
    cache.acknowledgePublication(oldReceipt);
    const auto afterOldReceipt = cache.update({}, {}, token);
    ASSERT_NE(afterOldReceipt, nullptr);
    EXPECT_EQ(afterOldReceipt->soundPreparation, preparation);
    EXPECT_EQ(afterOldReceipt->soundPreparation->sounds.front().samples, preparedSound.samples);
}

TEST(CurrentWorldProjectAdapter, CachedInputsRejectForeignIdentityAndRequireReplacementAfterRestart)
{
    namespace bridge = harken::studio::bridge;
    namespace build = harken::studio::build;
    std::shared_ptr<ProjectItem> container;
    std::shared_ptr<ProjectItem> sound;
    auto project = makeRandomProject(&container, &sound);
    auto request = buildCurrentWorldSyncRequest(project, std::nullopt);
    ASSERT_NE(request, nullptr);
    build::CurrentWorldRequestCache cache;
    const bridge::CurrentWorldSyncToken initial{1, 1, 1, 1};
    ASSERT_NE(cache.update(request, {}, initial), nullptr);
    build::CurrentWorldScalarUpdate update;
    ASSERT_TRUE(readCurrentWorldScalarUpdate(*sound, std::nullopt, 1, &update));
    update.guid = {987, 654};
    EXPECT_EQ(cache.update({}, {update}, {1, 2, 1, 2}), nullptr);
    EXPECT_EQ(cache.update({}, {}, {2, 2, 1, 2}), nullptr);
    EXPECT_EQ(cache.update({}, {}, {1, 2, 2, 2}), nullptr);
    EXPECT_NE(cache.update(request, {}, {2, 2, 2, 2}), nullptr);
}

TEST(CurrentWorldArtifactWriter,
     WriteAndCommitFailuresPreserveExistingTargetWithoutDirectFallback)
{
    harken::studio::project_schema::ProjectInput input;
    const auto frontEnd = harken::studio::project_schema::CompileFrontEnd(input);
    ASSERT_TRUE(frontEnd.ok());
    ASSERT_TRUE(frontEnd.project.has_value());
    auto compiled = harkencurrentworldcompiler::CompileCurrentWorldV1(
        *frontEnd.project, {}, {}, {});
    ASSERT_TRUE(compiled.ok());
    ASSERT_NE(compiled.world, nullptr);

    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("existing.vnworld"));
    const QByteArray original("existing-current-world");
    QFile initial(path);
    ASSERT_TRUE(initial.open(QIODevice::WriteOnly));
    ASSERT_EQ(initial.write(original), original.size());
    initial.close();

    setCurrentWorldArtifactFileFactoryForTesting(&makeFailingArtifactFile);
    ArtifactFileFactoryReset reset;
    for (const ArtifactFailureStage stage : {
             ArtifactFailureStage::Write,
             ArtifactFailureStage::Commit}) {
        artifactFailureStage = stage;
        QString error;
        EXPECT_FALSE(WriteCurrentWorldArtifactV1(
            path, compiled.world->View(), &error));
        QFile preserved(path);
        ASSERT_TRUE(preserved.open(QIODevice::ReadOnly));
        EXPECT_EQ(preserved.readAll(), original);
    }
}

}
