#include "UnitTest/StudioObjectIdTestSupport.h"
#include "ObjectRegistry.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "FieldGroupProjectAdapter.h"
#include "Components/VAction.h"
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
    auto& registry = manager.currentProject()->registry();
    registry.touch({sound->guid(), track->guid(), segment->guid()});
    for (const auto id : {sound->runtimeId(), effect.runtimeId(), binding.runtimeId(),
                           clip.runtimeId(), marker.runtimeId()})
        ASSERT_NE(registry.entry(authoringUuid(id)), nullptr);
    EXPECT_EQ(registry.entry(authoringUuid(effect.runtimeId()))->kind, ObjectKind::Effect);
    EXPECT_EQ(registry.entry(authoringUuid(binding.runtimeId()))->kind, ObjectKind::Binding);
    EXPECT_EQ(registry.entry(authoringUuid(clip.runtimeId()))->kind, ObjectKind::Clip);
    EXPECT_EQ(registry.entry(authoringUuid(marker.runtimeId()))->kind, ObjectKind::Marker);
    EXPECT_EQ(registry.entry(authoringUuid(effect.runtimeId()))->owner, sound->guid());
    EXPECT_EQ(registry.entry(authoringUuid(clip.runtimeId()))->owner, track->guid());
    EXPECT_EQ(registry.entry(authoringUuid(marker.runtimeId()))->owner, segment->guid());
    auto detachedSound = registry.detach(sound->guid());
    ASSERT_NE(detachedSound, nullptr);
    EXPECT_EQ(registry.entry(authoringUuid(sound->runtimeId())), nullptr);
    EXPECT_EQ(registry.entry(authoringUuid(effect.runtimeId())), nullptr);
    EXPECT_EQ(registry.entry(authoringUuid(binding.runtimeId())), nullptr);
    ASSERT_NE(registry.entry(authoringUuid(clip.runtimeId())), nullptr);
    ASSERT_TRUE(registry.attachRoot(detachedSound, ItemTypeCatalog::Bucket::Layers));
    auto* duplicate = manager.createItem(nullptr, QStringLiteral("Duplicate"), ProjectItem::Type::Sound);
    ASSERT_NE(duplicate, nullptr);
    auto detachedDuplicate = registry.detach(duplicate->guid());
    ASSERT_NE(detachedDuplicate, nullptr);
    ASSERT_TRUE(registry.setDetachedIdentity(
        *detachedDuplicate, sound->guid(), detachedDuplicate->name()));
    ASSERT_TRUE(registry.appendLoadedRoot(
        detachedDuplicate, ItemTypeCatalog::Bucket::Layers));
    QString error;
    EXPECT_FALSE(ObjectRegistry::validateProject(*manager.currentProject(), &error));
    EXPECT_EQ(detachedDuplicate->guid(), sound->guid());
    registry.clearBucket(ItemTypeCatalog::Bucket::Layers);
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

TEST_F(ActionIdentityTest, ReferenceIndexMatchesRebuildAcrossDeleteAndUndo)
{
    auto& manager = ProjectManager::instance();
    auto* layer = manager.createItem(nullptr, QStringLiteral("Layer"), ProjectItem::Type::Layer);
    auto* sound = manager.createItem(layer, QStringLiteral("TargetSound"), ProjectItem::Type::Sound);
    auto* bus = manager.createItem(manager.getMasterBusItem(), QStringLiteral("SubBus"), ProjectItem::Type::Bus);
    auto* action = manager.createItem(nullptr, QStringLiteral("PlayTarget"), ProjectItem::Type::Action);
    auto* variable = manager.createItem(nullptr, QStringLiteral("GainVar"), ProjectItem::Type::Variable);
    auto* effectAsset = manager.createItem(nullptr, QStringLiteral("Verb"), ProjectItem::Type::Effect);
    ASSERT_NE(layer, nullptr);
    ASSERT_NE(sound, nullptr);
    ASSERT_NE(bus, nullptr);
    ASSERT_NE(action, nullptr);
    ASSERT_NE(variable, nullptr);
    ASSERT_NE(effectAsset, nullptr);

    VActionStep playStep;
    playStep.type = VActionStep::Type::Play;
    playStep.targetObjectID = sound->objectID;
    playStep.targetName = sound->name();
    playStep.quantize.referenceObjectID = sound->objectID;
    playStep.quantize.referenceName = sound->name();
    VActionStep varStep;
    varStep.type = VActionStep::Type::SetVariable;
    varStep.targetObjectID = variable->objectID;
    varStep.targetName = variable->name();
    action->comp<VAction>()->steps = {playStep, varStep};
    emit manager.itemPropertyChanged(action, QStringLiteral("steps"));

    layer->fieldGroups.output.shared.mode = FieldGroupMode::Local;
    layer->fieldGroups.output.shared.localHistory = OutputFieldGroup{toFieldGroupGuid(bus->guid()), 0.0f};
    EffectEntry preset;
    preset.guid = QUuid::createUuid();
    preset.mode = EffectMode::Preset;
    preset.effectGuid = effectAsset->guid();
    ASSERT_TRUE(layer->fieldGroups.effects.shared.localHistory->effects.replace({preset}));
    auto binding = BindingSemantics::defaultBinding(BindingSemantics::volumeAddress(), variable->guid());
    binding.guid = QUuid::createUuid();
    ASSERT_TRUE(layer->comp<VMixNode>()->bindings.upsert(binding));
    emit manager.itemPropertyChanged(layer, QStringLiteral("fieldGroups"));

    auto sortedRefs = [](std::vector<ObjectReference> refs) {
        std::sort(refs.begin(), refs.end(), [](const ObjectReference& a, const ObjectReference& b) {
            if (a.source != b.source) return a.source < b.source;
            if (a.sourceObject != b.sourceObject) return a.sourceObject < b.sourceObject;
            if (a.role != b.role) return static_cast<uint8_t>(a.role) < static_cast<uint8_t>(b.role);
            return a.target < b.target;
        });
        return refs;
    };

    const auto assertParity = [&](const std::vector<QUuid>& guids) {
        ObjectRegistry rebuilt;
        ASSERT_TRUE(rebuilt.loadFromProject(*manager.currentProject()));
        const auto& live = manager.currentProject()->registry();
        for (const QUuid& guid : guids) {
            EXPECT_EQ(sortedRefs(live.referencesTo(guid)), sortedRefs(rebuilt.referencesTo(guid)));
            EXPECT_EQ(sortedRefs(live.referencesFrom(guid)), sortedRefs(rebuilt.referencesFrom(guid)));
        }
    };

    const std::vector<QUuid> tracked{
        layer->guid(), sound->guid(), bus->guid(), action->guid(), variable->guid(), effectAsset->guid()
    };
    assertParity(tracked);
    EXPECT_EQ(ProjectManager::findReferencingActions(manager.currentProject(), sound->objectID).size(), 1u);

    const QUuid soundGuid = sound->guid();
    const uint32_t soundObjectId = sound->objectID;
    ASSERT_TRUE(manager.deleteItem(sound));
    EXPECT_EQ(action->comp<VAction>()->steps[0].targetObjectID, 0u);
    EXPECT_EQ(action->comp<VAction>()->steps[0].quantize.referenceObjectID, 0u);
    EXPECT_TRUE(manager.currentProject()->registry().referencesTo(soundGuid).empty());
    assertParity(tracked);

    UndoRedoManager::instance().undo();
    EXPECT_EQ(action->comp<VAction>()->steps[0].targetObjectID, soundObjectId);
    EXPECT_EQ(action->comp<VAction>()->steps[0].quantize.referenceObjectID, soundObjectId);
    EXPECT_EQ(ProjectManager::findReferencingActions(manager.currentProject(), soundObjectId).size(), 1u);
    assertParity(tracked);

    const QUuid varGuid = variable->guid();
    const uint32_t varObjectId = variable->objectID;
    ASSERT_TRUE(manager.deleteItem(variable));
    EXPECT_EQ(action->comp<VAction>()->steps[1].targetObjectID, 0u);
    EXPECT_TRUE(layer->comp<VMixNode>()->bindings.isEmpty());
    EXPECT_TRUE(manager.currentProject()->registry().referencesTo(varGuid).empty());
    assertParity(tracked);

    UndoRedoManager::instance().undo();
    EXPECT_EQ(action->comp<VAction>()->steps[1].targetObjectID, varObjectId);
    EXPECT_EQ(layer->comp<VMixNode>()->bindings.size(), 1u);
    assertParity(tracked);
}
