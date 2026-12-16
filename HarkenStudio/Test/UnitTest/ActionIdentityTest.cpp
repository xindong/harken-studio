#include "UnitTest/StudioObjectIdTestSupport.h"
#include "ObjectRegistry.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "ProjectObjectIndex.h"
#include "FieldGroupProjectAdapter.h"
#include "Components/VMixNode.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "UndoCommands.h"

#include "Support/AITestSupport.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>

using namespace harken::studio;

namespace {

using TestSupport::ensureApp;

class ActionIdentityTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        auto& manager = ProjectManager::instance();
        if (manager.isProjectOpen()) manager.closeProject();
        ASSERT_TRUE(tempDir_.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("ActionIdentityProject");
        config.location = tempDir_.path();
        ASSERT_TRUE(manager.createProject(config));
        projectPath_ = manager.currentProject()->projectPath;
        UndoRedoManager::instance().clear();
    }

    void TearDown() override
    {
        UndoRedoManager::instance().clear();
        ProjectManager::instance().closeProject();
    }

    ProjectItem* createAction(const QString& name, const QString& path = QString())
    {
        return ProjectManager::instance().createItem(
            nullptr, name, ProjectItem::Type::Action, path);
    }

    void reopen()
    {
        auto& manager = ProjectManager::instance();
        ASSERT_TRUE(manager.closeProject());
        ASSERT_TRUE(manager.loadProject(projectPath_));
    }

    QTemporaryDir tempDir_;
    QString projectPath_;
};

}

TEST_F(ActionIdentityTest, ActionDuplicateStableIdsRefuse)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* first = createAction(QStringLiteral("Play_One"));
    ProjectItem* second = createAction(QStringLiteral("Play_Two"));
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    const harken::studio::types::ObjectId firstId = first->runtimeId();
    const harken::studio::types::ObjectId secondId = second->runtimeId();
    ASSERT_NE(firstId, secondId);
    auto detached = manager.currentProject()->registry().detach(second->guid());
    ASSERT_NE(detached, nullptr);
    ASSERT_TRUE(manager.currentProject()->registry().setDetachedIdentity(
        *detached, harken::studio::authoringUuid(harkentest::StudioObjectId(firstId)), detached->name()));
    ASSERT_TRUE(manager.currentProject()->registry().appendLoadedRoot(
        detached, ItemTypeCatalog::Bucket::Actions));
    QString error;
    EXPECT_FALSE(ObjectRegistry::validateProject(*manager.currentProject(), &error));
    EXPECT_EQ(first->runtimeId(), firstId);
    EXPECT_EQ(detached->runtimeId(), firstId);
    manager.currentProject()->registry().clearBucket(ItemTypeCatalog::Bucket::Actions);
}

TEST_F(ActionIdentityTest, MissingPublishedActionIdRefuses)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* action = createAction(QStringLiteral("Play_Published"));
    ASSERT_NE(action, nullptr);
    const harken::studio::types::ObjectId publishedId = action->runtimeId();
    ASSERT_NE(publishedId, harken::studio::types::ObjectId{});
    auto detached = manager.currentProject()->registry().detach(action->guid());
    ASSERT_NE(detached, nullptr);
    ASSERT_TRUE(manager.currentProject()->registry().setDetachedIdentity(
        *detached, harken::studio::authoringUuid(harkentest::StudioObjectId(0)), detached->name()));
    ASSERT_TRUE(manager.currentProject()->registry().appendLoadedRoot(
        detached, ItemTypeCatalog::Bucket::Actions));
    QString error;
    EXPECT_FALSE(ObjectRegistry::validateProject(*manager.currentProject(), &error));
    EXPECT_EQ(detached->runtimeId(), harken::studio::types::ObjectId{});
    manager.currentProject()->registry().clearBucket(ItemTypeCatalog::Bucket::Actions);
}

TEST_F(ActionIdentityTest, NestedObjectIndexRejectsAmbiguousOwners)
{
    auto& manager = ProjectManager::instance();
    auto* sound = manager.createItem(nullptr, QStringLiteral("Tone"), ProjectItem::Type::Sound);
    auto* track = manager.createItem(nullptr, QStringLiteral("Track"), ProjectItem::Type::Track);
    auto* segment = manager.createItem(nullptr, QStringLiteral("Segment"), ProjectItem::Type::Segment);
    auto* effectAsset = manager.createItem(nullptr, QStringLiteral("Limiter"), ProjectItem::Type::Effect);
    ASSERT_NE(sound, nullptr);
    ASSERT_NE(track, nullptr);
    ASSERT_NE(segment, nullptr);
    ASSERT_NE(effectAsset, nullptr);
    EffectEntry effect;
    effect.guid = QUuid::createUuid();
    effect.effectGuid = effectAsset->guid();
    auto* mix = sound->comp<VMixNode>();
    ASSERT_TRUE(sound->fieldGroups.effects.shared.localHistory->effects.replace({effect}));
    auto binding = BindingSemantics::defaultBinding(BindingSemantics::volumeAddress(), QUuid::createUuid());
    binding.guid = QUuid::createUuid();
    ASSERT_TRUE(mix->bindings.upsert(binding));
    Clip clip{QUuid::createUuid(), sound->guid(), 0, 1000000000};
    ASSERT_TRUE(track->comp<VTrack>()->clips.mintOccurrenceOrdinal(&clip));
    track->comp<VTrack>()->clips.items.push_back(clip);
    Marker marker{QUuid::createUuid(), MarkerKind::Custom, QStringLiteral("Accent"), 0};
    segment->comp<VSegment>()->markers.items.push_back(marker);
    const auto index = ProjectObjectIndex::fromProject(manager.currentProject());
    for (const auto id : {sound->runtimeId(), effect.runtimeId(), binding.runtimeId(),
                           clip.runtimeId(), marker.runtimeId()})
        ASSERT_NE(index.find(id), nullptr);
    EXPECT_EQ(index.find(effect.runtimeId())->kind, ProjectObjectLocation::Kind::Effect);
    EXPECT_EQ(index.find(binding.runtimeId())->kind, ProjectObjectLocation::Kind::Binding);
    EXPECT_EQ(index.find(clip.runtimeId())->kind, ProjectObjectLocation::Kind::Clip);
    EXPECT_EQ(index.find(marker.runtimeId())->kind, ProjectObjectLocation::Kind::Marker);
    EXPECT_EQ(index.find(effect.runtimeId())->ownerGuid, sound->guid());
    EXPECT_EQ(index.find(clip.runtimeId())->ownerGuid, track->guid());
    EXPECT_EQ(index.find(marker.runtimeId())->ownerGuid, segment->guid());
    const auto excluded = ProjectObjectIndex::fromProject(manager.currentProject(), sound);
    EXPECT_EQ(excluded.find(sound->runtimeId()), nullptr);
    EXPECT_EQ(excluded.find(effect.runtimeId()), nullptr);
    EXPECT_EQ(excluded.find(binding.runtimeId()), nullptr);
    ASSERT_NE(excluded.find(clip.runtimeId()), nullptr);
    auto* duplicate = manager.createItem(nullptr, QStringLiteral("Duplicate"), ProjectItem::Type::Sound);
    ASSERT_NE(duplicate, nullptr);
    auto detachedDuplicate = manager.currentProject()->registry().detach(duplicate->guid());
    ASSERT_NE(detachedDuplicate, nullptr);
    ASSERT_TRUE(manager.currentProject()->registry().setDetachedIdentity(
        *detachedDuplicate, sound->guid(), detachedDuplicate->name()));
    ASSERT_TRUE(manager.currentProject()->registry().appendLoadedRoot(
        detachedDuplicate, ItemTypeCatalog::Bucket::Layers));
    const auto ambiguous = ProjectObjectIndex::fromProject(manager.currentProject());
    EXPECT_EQ(ambiguous.find(sound->runtimeId()), nullptr);
    EXPECT_EQ(ambiguous.find(effect.runtimeId()), nullptr);
    EXPECT_EQ(ambiguous.find(binding.runtimeId()), nullptr);
    QString error;
    EXPECT_FALSE(ObjectRegistry::validateProject(*manager.currentProject(), &error));
    EXPECT_EQ(detachedDuplicate->guid(), sound->guid());
    manager.currentProject()->registry().clearBucket(ItemTypeCatalog::Bucket::Layers);
}

TEST_F(ActionIdentityTest, DuplicateMintsNestedUuidsAndSaveReloadKeepsThem)
{
    auto& manager = ProjectManager::instance();
    auto* sound = manager.createItem(nullptr, QStringLiteral("Tone"), ProjectItem::Type::Sound);
    auto* variable = manager.createItem(nullptr, QStringLiteral("Intensity"), ProjectItem::Type::Variable);
    auto* effectAsset = manager.createItem(nullptr, QStringLiteral("Limiter"), ProjectItem::Type::Effect);
    ASSERT_NE(sound, nullptr);
    ASSERT_NE(variable, nullptr);
    ASSERT_NE(effectAsset, nullptr);
    EffectEntry effect;
    effect.guid = QUuid::createUuid();
    effect.effectGuid = effectAsset->guid();
    auto binding = BindingSemantics::defaultBinding(BindingSemantics::volumeAddress(), variable->guid());
    binding.guid = QUuid::createUuid();
    EffectEntry custom;
    custom.guid = QUuid::createUuid();
    custom.mode = EffectMode::Custom;
    ASSERT_TRUE(sound->fieldGroups.effects.shared.localHistory->effects.replace({effect, custom}));
    const auto platform = toFieldGroupGuid(manager.currentProject()->platforms.front().id);
    sound->fieldGroups.effects.platforms[platform] = {FieldGroupMode::UseShared,
        sound->fieldGroups.effects.shared.localHistory};
    ASSERT_TRUE(sound->comp<VMixNode>()->bindings.upsert(binding));
    auto* copy = manager.duplicateItem(sound);
    ASSERT_NE(copy, nullptr);
    auto* copiedMix = copy->comp<VMixNode>();
    ASSERT_EQ(copy->fieldGroups.effects.shared.localHistory->effects.size(), 2u);
    ASSERT_EQ(copiedMix->bindings.size(), 1u);
    const auto copiedEffect = copy->fieldGroups.effects.shared.localHistory->effects.entries().front().runtimeId();
    const auto copiedCustom = copy->fieldGroups.effects.shared.localHistory->effects.entries().back();
    const auto copiedBinding = copiedMix->bindings.entries().front().runtimeId();
    const auto copiedGuid = copy->guid();
    EXPECT_NE(copy->guid(), sound->guid());
    EXPECT_NE(copiedEffect, effect.runtimeId());
    EXPECT_EQ(copy->fieldGroups.effects.platforms.at(platform).localHistory->effects.entries().front().runtimeId(), copiedEffect);
    EXPECT_TRUE(ObjectRegistry::validateProject(*manager.currentProject()));
    EXPECT_EQ(copy->fieldGroups.effects.shared.localHistory->effects.entries().front().effectGuid, effect.effectGuid);
    EXPECT_NE(copiedCustom.guid, custom.guid);
    EXPECT_EQ(copiedCustom.custom.toJson(), custom.custom.toJson());
    EXPECT_NE(copiedBinding, binding.runtimeId());
    EXPECT_EQ(copiedMix->bindings.entries().front().variable, variable->guid());
    ASSERT_TRUE(manager.saveProject());
    ASSERT_NO_FATAL_FAILURE(reopen());
    copy = manager.findItemByGuid(copiedGuid);
    ASSERT_NE(copy, nullptr);
    copiedMix = copy->comp<VMixNode>();
    ASSERT_NE(copiedMix, nullptr);
    EXPECT_EQ(copy->fieldGroups.effects.shared.localHistory->effects.entries().front().runtimeId(), copiedEffect);
    EXPECT_EQ(copy->fieldGroups.effects.shared.localHistory->effects.entries().front().effectGuid, effect.effectGuid);
    EXPECT_EQ(copy->fieldGroups.effects.shared.localHistory->effects.entries().back().toJson(), copiedCustom.toJson());
    EXPECT_EQ(copy->fieldGroups.effects.platforms.at(platform).localHistory->effects.entries().front().runtimeId(), copiedEffect);
    EXPECT_TRUE(ObjectRegistry::validateProject(*manager.currentProject()));
    EXPECT_EQ(copiedMix->bindings.entries().front().runtimeId(), copiedBinding);
}
