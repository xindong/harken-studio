#include "UnitTest/StudioObjectIdTestSupport.h"
#include "ActionManager.h"
#include "ActionStepEditing.h"
#include "BindingSemantics.h"
#include "DetachedItemBuilder.h"
#include "ObjectRegistry.h"
#include "ProjectManager.h"
#include "ProjectSerializer.h"
#include "ProjectTypes.h"
#include "FieldGroupProjectAdapter.h"
#include "Components/VAction.h"
#include "Components/VMixNode.h"
#include "Components/VSpatial.h"
#include "FieldGroupDerivedView.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "Components/VVariable.h"
#include "Timeline/TimelineEditing.h"
#include "IPC/IPCServer.h"
#include "PhysicalFolderOperations.h"
#include "UndoCommands.h"
#include "Widgets/Blueprint/BlueprintConnectCommand.h"

#include "Support/AITestSupport.h"

#include <gtest/gtest.h>

#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <random>

using namespace harken::studio;

namespace {

struct DerivedSnapshot
{
    QUuid busGuid;
    types::ObjectId busRef{};
    float volume = 0.0f;
    std::vector<BusRoute> sends;
    std::vector<BusRoute> sidechains;
    float panning = 0.0f;
    bool is3D = false;
    float distanceScale = 1.0f;
    types::ObjectId attenuation{};

    bool operator==(const DerivedSnapshot&) const = default;
};

QHash<QUuid, DerivedSnapshot> captureDerived(const ProjectData& project)
{
    QHash<QUuid, DerivedSnapshot> snapshots;
    const auto& registry = project.registry();
    for (ProjectItem::Type type : {ProjectItem::Type::Layer, ProjectItem::Type::Sound,
                                   ProjectItem::Type::Container, ProjectItem::Type::Track,
                                   ProjectItem::Type::Segment}) {
        for (ProjectItem* item : registry.itemsOfType(type)) {
            if (!item) continue;
            DerivedSnapshot snapshot;
            if (const auto* mix = item->comp<VMixNode>()) {
                snapshot.busGuid = mix->outputBusGuid;
                snapshot.busRef = mix->outputBusRef;
                snapshot.volume = mix->outputBusVolume;
                snapshot.sends = mix->sends;
                snapshot.sidechains = mix->sidechains;
            }
            if (const auto* spatial = item->comp<VSpatial>()) {
                snapshot.panning = spatial->panning;
                snapshot.is3D = spatial->is3DEnabled;
                snapshot.distanceScale = spatial->attenuationDistanceScaling;
                snapshot.attenuation = spatial->attenuationRef;
            }
            snapshots.insert(item->guid(), snapshot);
        }
    }
    return snapshots;
}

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
    const QString firstGuidStr = first->guid().toString(QUuid::WithoutBraces);
    const QString secondGuidStr = second->guid().toString(QUuid::WithoutBraces);
    ASSERT_NE(firstGuidStr, secondGuidStr);
    ASSERT_TRUE(manager.saveProject());
    const QString secondPath = manager.currentProject()->objectFilePath(second);
    ASSERT_FALSE(secondPath.isEmpty());
    ASSERT_TRUE(manager.closeProject());

    QFile file(secondPath);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    QJsonObject doc = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QJsonObject header = doc.value(QStringLiteral("harkenDocument")).toObject();
    header.insert(QStringLiteral("id"), firstGuidStr);
    doc.insert(QStringLiteral("harkenDocument"), header);
    QJsonObject content = doc.value(QStringLiteral("content")).toObject();
    content.insert(QStringLiteral("guid"), firstGuidStr);
    doc.insert(QStringLiteral("content"), content);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_GT(file.write(QJsonDocument(doc).toJson(QJsonDocument::Indented)), 0);
    file.close();

    EXPECT_FALSE(manager.loadProject(projectPath_));
}

TEST_F(ActionIdentityTest, MissingPublishedActionIdRefuses)
{
    auto& manager = ProjectManager::instance();
    ProjectItem* action = createAction(QStringLiteral("Play_Published"));
    ASSERT_NE(action, nullptr);
    ASSERT_TRUE(manager.saveProject());
    const QString actionPath = manager.currentProject()->objectFilePath(action);
    ASSERT_FALSE(actionPath.isEmpty());
    ASSERT_TRUE(manager.closeProject());

    QFile file(actionPath);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    QJsonObject doc = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QJsonObject content = doc.value(QStringLiteral("content")).toObject();
    content.insert(QStringLiteral("guid"), QStringLiteral("00000000-0000-0000-0000-000000000000"));
    doc.insert(QStringLiteral("content"), content);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_GT(file.write(QJsonDocument(doc).toJson(QJsonDocument::Indented)), 0);
    file.close();

    EXPECT_FALSE(manager.loadProject(projectPath_));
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
    ASSERT_TRUE(DetachedItemBuilder::setIdentity(
        *detachedDuplicate, sound->guid(), detachedDuplicate->name()));
    EXPECT_FALSE(registry.attachRoot(detachedDuplicate, ItemTypeCatalog::Bucket::Layers));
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

TEST_F(ActionIdentityTest, RegistryMatchesRebuildAcross500MixedOperations)
{
    auto& manager = ProjectManager::instance();
    auto& actions = ActionManager::instance();
    auto& undo = UndoRedoManager::instance();
    actions.clearAllForTesting();
    const auto cleanup = qScopeGuard([&] {
        undo.clear();
        actions.clearAllForTesting();
    });
    registerProjectActions(actions, &manager, nullptr);
    registerMixerActions(actions, nullptr, &manager, nullptr);
    registerBindingActions(actions);
    registerContainerActions(actions, &manager);
    registerSpatialActions(actions, nullptr, &manager);

    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager);
    server.setAppState(IPCServer::AppState::Ready);

    auto* project = manager.currentProject();
    ASSERT_NE(project, nullptr);

    QSet<QUuid> seenGuids;
    std::array<bool, 15> seenRoles{};
    auto recordLiveGuids = [&]() {
        constexpr std::array<ProjectItem::Type, 11> kTypes{
            ProjectItem::Type::Layer, ProjectItem::Type::Sound, ProjectItem::Type::Container,
            ProjectItem::Type::Track, ProjectItem::Type::Segment, ProjectItem::Type::Bus,
            ProjectItem::Type::Action, ProjectItem::Type::Variable,
            ProjectItem::Type::Attenuation, ProjectItem::Type::Effect,
            ProjectItem::Type::Conversion
        };
        const auto& reg = project->registry();
        for (ProjectItem::Type type : kTypes) {
            for (const ProjectItem* item : reg.itemsOfType(type)) {
                seenGuids.insert(item->guid());
                for (const auto& ref : reg.referencesFrom(item->guid())) {
                    seenRoles[static_cast<size_t>(ref.role)] = true;
                    seenGuids.insert(ref.target);
                    if (!ref.sourceObject.isNull()) seenGuids.insert(ref.sourceObject);
                }
            }
        }
    };

    auto sortedRefs = [](std::vector<ObjectReference> refs) {
        std::sort(refs.begin(), refs.end(), [](const ObjectReference& a, const ObjectReference& b) {
            if (a.source != b.source) return a.source < b.source;
            if (a.sourceObject != b.sourceObject) return a.sourceObject < b.sourceObject;
            if (a.role != b.role) return static_cast<uint8_t>(a.role) < static_cast<uint8_t>(b.role);
            return a.target < b.target;
        });
        return refs;
    };

    auto assertFullParity = [&](int stepIndex) {
        recordLiveGuids();
        ObjectRegistry rebuilt;
        ASSERT_TRUE(rebuilt.loadFromProject(*project)) << "step=" << stepIndex;
        const auto& live = project->registry();
        ASSERT_EQ(live.size(), rebuilt.size()) << "step=" << stepIndex;

        constexpr std::array<ProjectItem::Type, 11> kTypes{
            ProjectItem::Type::Layer, ProjectItem::Type::Sound, ProjectItem::Type::Container,
            ProjectItem::Type::Track, ProjectItem::Type::Segment, ProjectItem::Type::Bus,
            ProjectItem::Type::Action, ProjectItem::Type::Variable,
            ProjectItem::Type::Attenuation, ProjectItem::Type::Effect,
            ProjectItem::Type::Conversion
        };
        QHash<QString, QVector<QUuid>> objectsByPath;
        for (ProjectItem::Type type : kTypes) {
            auto collectSorted = [](const std::vector<ProjectItem*>& items) {
                QVector<QUuid> guids;
                guids.reserve(static_cast<qsizetype>(items.size()));
                for (const ProjectItem* item : items) guids.push_back(item->guid());
                std::sort(guids.begin(), guids.end());
                return guids;
            };
            const auto liveGuids = collectSorted(live.itemsOfType(type));
            const auto rebuiltGuids = collectSorted(rebuilt.itemsOfType(type));
            ASSERT_EQ(liveGuids, rebuiltGuids)
                << "step=" << stepIndex << " type=" << static_cast<int>(type);

            for (const QUuid& guid : rebuiltGuids) {
                const auto* liveEntry = live.entry(guid);
                const auto* rebuiltEntry = rebuilt.entry(guid);
                ASSERT_NE(liveEntry, nullptr) << "step=" << stepIndex;
                ASSERT_NE(rebuiltEntry, nullptr) << "step=" << stepIndex;
                EXPECT_EQ(liveEntry->kind, rebuiltEntry->kind) << "step=" << stepIndex;
                EXPECT_EQ(liveEntry->item, rebuiltEntry->item) << "step=" << stepIndex;
                EXPECT_EQ(liveEntry->owner, rebuiltEntry->owner) << "step=" << stepIndex;
                if (type == ProjectItem::Type::Action || type == ProjectItem::Type::Variable) {
                    EXPECT_EQ(live.callable(type, rebuiltEntry->item->name()),
                              rebuilt.callable(type, rebuiltEntry->item->name()))
                        << "step=" << stepIndex;
                }
                objectsByPath[live.path(guid)].append(guid);
            }
        }

        for (auto it = objectsByPath.cbegin(); it != objectsByPath.cend(); ++it) {
            const auto resolved = live.resolve(it.key());
            if (it->size() == 1) {
                EXPECT_EQ(resolved.guid, it->front()) << "step=" << stepIndex;
            } else {
                EXPECT_EQ(resolved.errorCode, QStringLiteral("AMBIGUOUS_REFERENCE")) << "step=" << stepIndex;
            }
        }

        for (const QUuid& guid : seenGuids) {
            const auto* liveEntry = live.entry(guid);
            const auto* rebuiltEntry = rebuilt.entry(guid);
            ASSERT_EQ(liveEntry != nullptr, rebuiltEntry != nullptr) << "step=" << stepIndex;
            if (liveEntry && rebuiltEntry) {
                EXPECT_EQ(liveEntry->kind, rebuiltEntry->kind) << "step=" << stepIndex;
                EXPECT_EQ(liveEntry->item, rebuiltEntry->item) << "step=" << stepIndex;
                EXPECT_EQ(liveEntry->owner, rebuiltEntry->owner) << "step=" << stepIndex;
            }
            EXPECT_EQ(sortedRefs(live.referencesFrom(guid)),
                      sortedRefs(rebuilt.referencesFrom(guid)))
                << "step=" << stepIndex;
            EXPECT_EQ(sortedRefs(live.referencesTo(guid)),
                      sortedRefs(rebuilt.referencesTo(guid)))
                << "step=" << stepIndex;
        }

        QSet<uint32_t> sourceIds;
        for (const QUuid& guid : seenGuids) {
            const auto& liveMedia = live.mediaReferencesFrom(guid);
            const auto& rebuiltMedia = rebuilt.mediaReferencesFrom(guid);
            EXPECT_EQ(liveMedia, rebuiltMedia) << "step=" << stepIndex;
            for (uint32_t id : liveMedia) {
                if (id != 0) sourceIds.insert(id);
            }
            for (uint32_t id : rebuiltMedia) {
                if (id != 0) sourceIds.insert(id);
            }
        }
        for (uint32_t id : sourceIds) {
            EXPECT_EQ(live.mediaOwners(id), rebuilt.mediaOwners(id)) << "step=" << stepIndex << " source=" << id;
            EXPECT_EQ(live.isMediaReferenced(id), !rebuilt.mediaOwners(id).empty())
                << "step=" << stepIndex << " source=" << id;
        }

        const auto derivedBefore = captureDerived(*project);
        ASSERT_TRUE(rebuildFieldGroupDerivedViews(*project)) << "step=" << stepIndex;
        EXPECT_EQ(derivedBefore, captureDerived(*project)) << "step=" << stepIndex;
    };

    auto guidStr = [](const QUuid& guid) {
        return guid.toString(QUuid::WithoutBraces);
    };

    auto persistedStates = [&]() {
        QHash<QUuid, QJsonObject> states;
        harken::studio::ProjectSerializer serializer;
        const bool prepared = serializer.prepareReferenceWrite(*project);
        const auto visit = [&](const auto& self, const ProjectItem& item) -> void {
            QJsonObject state = prepared ? serializer.projectItemToJson(item, false) : QJsonObject{};
            QJsonArray children;
            for (const auto& child : item.children())
                children.append(guidStr(child->guid()));
            state.insert(QStringLiteral("children"), children);
            states.insert(item.guid(), state);
            for (const auto& child : item.children()) self(self, *child);
        };
        for (const auto* binding : project->allFileBindings())
            visit(visit, *binding->rootItem);
        return states;
    };

    auto assertJournalCovers = [&](const QHash<QUuid, QJsonObject>& before, quint64 revision, int stepIndex) {
        const auto changes = project->registry().changesSince(revision);
        if (!changes.complete) return;
        const auto after = persistedStates();
        const QSet<QUuid> journaled = changes.created | changes.removed | changes.moved
            | changes.renamed | changes.touched;
        QSet<QUuid> guids;
        for (auto it = before.cbegin(); it != before.cend(); ++it) guids.insert(it.key());
        for (auto it = after.cbegin(); it != after.cend(); ++it) guids.insert(it.key());
        for (const QUuid& guid : guids) {
            if (before.value(guid) == after.value(guid)) continue;
            EXPECT_TRUE(journaled.contains(guid)) << "step=" << stepIndex << " guid=" << guidStr(guid).toStdString();
        }
    };

    auto* masterBus = manager.getMasterBusItem();
    ASSERT_NE(masterBus, nullptr);
    auto* layerA = manager.createItem(nullptr, QStringLiteral("LayerA"), ProjectItem::Type::Layer);
    auto* layerB = manager.createItem(nullptr, QStringLiteral("LayerB"), ProjectItem::Type::Layer);
    auto* soundA = manager.createItem(layerA, QStringLiteral("SoundA"), ProjectItem::Type::Sound);
    auto* soundB = manager.createItem(layerA, QStringLiteral("SoundB"), ProjectItem::Type::Sound);
    auto* matchContainer = manager.createItem(layerA, QStringLiteral("MatchC"), ProjectItem::Type::Container);
    auto* matchChild = manager.createItem(matchContainer, QStringLiteral("MatchChild"), ProjectItem::Type::Sound);
    auto* blendContainer = manager.createItem(layerB, QStringLiteral("BlendC"), ProjectItem::Type::Container);
    auto* blendChild = manager.createItem(blendContainer, QStringLiteral("BlendChild"), ProjectItem::Type::Sound);
    auto* segment = manager.createItem(layerB, QStringLiteral("SegA"), ProjectItem::Type::Segment);
    auto* track = manager.createItem(segment, QStringLiteral("TrackA"), ProjectItem::Type::Track);
    auto* trackSound = manager.createItem(track, QStringLiteral("TrackSoundA"), ProjectItem::Type::Sound);
    auto* busA = manager.createItem(masterBus, QStringLiteral("BusA"), ProjectItem::Type::Bus);
    auto* busB = manager.createItem(masterBus, QStringLiteral("BusB"), ProjectItem::Type::Bus);
    auto* actA = manager.createItem(nullptr, QStringLiteral("ActA"), ProjectItem::Type::Action);
    auto* varDiscrete = manager.createItem(nullptr, QStringLiteral("VarDiscrete"), ProjectItem::Type::Variable);
    auto* varContinuous = manager.createItem(nullptr, QStringLiteral("VarContinuous"), ProjectItem::Type::Variable);
    auto* attenA = manager.createItem(nullptr, QStringLiteral("AttenA"), ProjectItem::Type::Attenuation);
    auto* fxA = manager.createItem(nullptr, QStringLiteral("FxA"), ProjectItem::Type::Effect);
    auto* convA = manager.createItem(nullptr, QStringLiteral("ConvA"), ProjectItem::Type::Conversion);
    ASSERT_TRUE(layerA && layerB && soundA && soundB && matchContainer && matchChild
                && blendContainer && blendChild && segment && track && trackSound
                && busA && busB && actA && varDiscrete && varContinuous
                && attenA && fxA && convA);

    {
        ASSERT_NE(manager.createItem(layerA, QStringLiteral("SavedBeforeFail_1"), ProjectItem::Type::Sound), nullptr);
        ASSERT_NE(manager.createItem(layerA, QStringLiteral("SavedBeforeFail_2"), ProjectItem::Type::Sound), nullptr);
        ASSERT_TRUE(undo.undo());
        ASSERT_TRUE(undo.canRedo());
        ASSERT_TRUE(manager.saveProject());
        ASSERT_TRUE(undo.isClean());
        ASSERT_FALSE(manager.hasUnsavedChanges());
        const QString redoTextBefore = undo.undoStack()->redoText();
        const auto statesBefore = persistedStates();

        const bool prevAutoClean = project->buildAutoCleanRedundantExports;
        const QJsonArray metaFailCommands{
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("set_build_auto_clean_redundant_exports")},
                {QStringLiteral("args"), QJsonObject{
                    {QStringLiteral("enabled"), !prevAutoClean}
                }}
            },
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("delete_item")},
                {QStringLiteral("args"), QJsonObject{
                    {QStringLiteral("id"), guidStr(QUuid::createUuid())}
                }}
            }
        };
        const QJsonObject metaResp = server.dispatchCommand(QStringLiteral("batch"), {
            {QStringLiteral("commands"), metaFailCommands},
            {QStringLiteral("label"), QStringLiteral("CleanRedoFailingMetaBatch")}
        });
        ASSERT_EQ(metaResp.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
        ASSERT_EQ(metaResp.value(QStringLiteral("code")).toString(), QStringLiteral("BATCH_FAILED"));
        EXPECT_EQ(project->buildAutoCleanRedundantExports, prevAutoClean);
        EXPECT_EQ(persistedStates(), statesBefore);
        assertFullParity(-2);
        EXPECT_TRUE(undo.canRedo());
        EXPECT_EQ(undo.undoStack()->redoText(), redoTextBefore);
        EXPECT_TRUE(undo.isClean());
        EXPECT_FALSE(manager.hasUnsavedChanges());

        undo.beginMacro(QStringLiteral("CancelTouchesWrites"));
        ASSERT_TRUE(actions.execute(QStringLiteral("set_build_auto_clean_redundant_exports"), {
            {QStringLiteral("enabled"), !prevAutoClean}
        }).success);
        const quint64 revBeforeCancelMeta = project->registry().revision();
        undo.cancelMacro();
        EXPECT_EQ(project->buildAutoCleanRedundantExports, prevAutoClean);
        EXPECT_GT(project->registry().revision(), revBeforeCancelMeta);
        EXPECT_TRUE(undo.canRedo());
        EXPECT_TRUE(undo.isClean());
        EXPECT_FALSE(manager.hasUnsavedChanges());

        undo.beginMacro(QStringLiteral("CancelTouchesReferenceWrite"));
        auto* actionComp = actA->comp<VAction>();
        ASSERT_NE(actionComp, nullptr);
        const auto savedSteps = actionComp->steps;
        VActionStep directStep;
        directStep.type = VActionStep::Type::Play;
        directStep.targetGuid = soundA->guid();
        actionComp->steps.push_back(directStep);
        undo.push(new RuntimeActionCommand(
            QStringLiteral("DirectStep"),
            [actA, savedSteps]() { actA->comp<VAction>()->steps = savedSteps; },
            [actA, directStep, savedSteps]() {
                auto next = savedSteps;
                next.push_back(directStep);
                actA->comp<VAction>()->steps = next;
            },
            0, nullptr, {}, QSet<QUuid>{actA->guid()}));
        const quint64 revBeforeCancelRef = project->registry().revision();
        undo.cancelMacro();
        EXPECT_GT(project->registry().revision(), revBeforeCancelRef);
        EXPECT_TRUE(project->registry().changesSince(revBeforeCancelRef).touched.contains(actA->guid()));
        assertFullParity(-3);
        EXPECT_TRUE(undo.canRedo());
        EXPECT_TRUE(undo.isClean());
        EXPECT_FALSE(manager.hasUnsavedChanges());
    }

    const auto addSource = [](SoundSourceSet& set, uint32_t sourceId) {
        SoundSourceDef entry;
        entry.entryId = QUuid::createUuid();
        entry.sourceId = sourceId;
        set.entries.push_back(entry);
    };
    addSource(soundA->comp<VSound>()->sources.plain, 11);
    addSource(soundA->comp<VSound>()->sources.plain, 11);
    addSource(soundA->comp<VSound>()->sources.plain, 0);
    addSource(soundB->comp<VSound>()->sources.plain, 22);
    addSource(soundB->comp<VSound>()->sources.localized[QStringLiteral("en")], 33);
    addSource(trackSound->comp<VSound>()->sources.plain, 22);
    soundA->touch();
    soundB->touch();
    trackSound->touch();
    ASSERT_TRUE(project->registry().isMediaReferenced(11));
    ASSERT_TRUE(project->registry().isMediaReferenced(22));
    ASSERT_TRUE(project->registry().isMediaReferenced(33));
    ASSERT_FALSE(project->registry().isMediaReferenced(0));

    ASSERT_TRUE(actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), varDiscrete->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("kind")},
        {QStringLiteral("value"), static_cast<int>(VariableKind::Step)}
    }).success);
    const QUuid labelGuid = QUuid::createUuid();
    ASSERT_TRUE(actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), varDiscrete->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("labels")},
        {QStringLiteral("value"), QJsonArray{QJsonObject{
            {QStringLiteral("anchor"), 0},
            {QStringLiteral("id"), guidStr(labelGuid)},
            {QStringLiteral("name"), QStringLiteral("Default")}
        }}}
    }).success);

    ASSERT_TRUE(actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), matchContainer->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("mode")},
        {QStringLiteral("value"), static_cast<int>(SelectionMode::Match)}
    }).success);
    ASSERT_TRUE(actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), blendContainer->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("mode")},
        {QStringLiteral("value"), static_cast<int>(SelectionMode::Blend)}
    }).success);
    assertFullParity(-1);

    std::mt19937 rng(20261216u);
    int nameCounter = 1;
    auto pickItem = [&](ProjectItem::Type type, bool excludeMaster = true) -> ProjectItem* {
        std::vector<ProjectItem*> candidates;
        for (ProjectItem* candidate : project->registry().itemsOfType(type)) {
            if (excludeMaster && candidate == masterBus) continue;
            candidates.push_back(candidate);
        }
        if (candidates.empty()) return nullptr;
        std::sort(candidates.begin(), candidates.end(), [](const ProjectItem* a, const ProjectItem* b) {
            return a->guid() < b->guid();
        });
        return candidates[rng() % candidates.size()];
    };

    auto pickFieldGroupHost = [&]() -> ProjectItem* {
        std::vector<ProjectItem*> candidates;
        for (ProjectItem::Type type : {ProjectItem::Type::Layer, ProjectItem::Type::Sound,
                                       ProjectItem::Type::Container, ProjectItem::Type::Track,
                                       ProjectItem::Type::Segment}) {
            for (ProjectItem* candidate : project->registry().itemsOfType(type))
                candidates.push_back(candidate);
        }
        if (candidates.empty()) return nullptr;
        std::sort(candidates.begin(), candidates.end(), [](const ProjectItem* a, const ProjectItem* b) {
            return a->guid() < b->guid();
        });
        return candidates[rng() % candidates.size()];
    };

    auto applySelectionEdit = [&](ProjectItem* container, bool blendMode) {
        if (!container || container->children().empty()) return;
        auto* sel = container->comp<VSelection>();
        const auto* child = container->children().front().get();
        if (!sel || !child) return;
        SelectionData data = sel->selections;
        if (blendMode) {
            ProjectItem* var = nullptr;
            for (ProjectItem* candidate : project->registry().itemsOfType(ProjectItem::Type::Variable)) {
                if (candidate->comp<VVariable>() && candidate->comp<VVariable>()->kind == VariableKind::Smooth) {
                    var = candidate;
                    break;
                }
            }
            if (!var) return;
            MixingDef mixing = data.mixing();
            mixing.rows.clear();
            MixingRowDef row;
            row.guid = QUuid::createUuid();
            row.variable = var->guid();
            row.children.push_back(MixingChildDef::unity(child->guid(), 0.0f, 100.0f));
            mixing.rows.push_back(std::move(row));
            if (!data.setMixing(mixing)) return;
        } else {
            ProjectItem* discreteVar = nullptr;
            QUuid chosenLabel;
            for (ProjectItem* candidate : project->registry().itemsOfType(ProjectItem::Type::Variable)) {
                auto* comp = candidate->comp<VVariable>();
                if (comp && comp->kind == VariableKind::Step && !comp->labels.empty()) {
                    discreteVar = candidate;
                    chosenLabel = comp->labels.front().id;
                    break;
                }
            }
            if (!discreteVar || chosenLabel.isNull()) return;
            DiscreteGridDef grid = data.matchGrid();
            grid.axes = {discreteVar->guid()};
            DiscreteGridDef::Row row;
            row.target = child->guid();
            row.cells = {DiscreteGridCell(chosenLabel)};
            grid.rows = {row};
            if (!data.setMatchGrid(grid)) return;
        }
        actions.execute(QStringLiteral("set_item_property"), {
            {QStringLiteral("id"), container->guid().toString(QUuid::WithoutBraces)},
            {QStringLiteral("property"), QStringLiteral("selections")},
            {QStringLiteral("value"), data.toJson()}
        });
    };

    auto buildBatchWriteCommand = [&](bool requireReferenceWrite) -> QJsonObject {
        if (requireReferenceWrite) {
            if (auto* act = pickItem(ProjectItem::Type::Action)) {
                if (auto* target = pickItem(ProjectItem::Type::Sound)) {
                    VActionStep playStep;
                    playStep.type = VActionStep::Type::Play;
                    playStep.targetGuid = target->guid();
                    return QJsonObject{
                        {QStringLiteral("cmd"), QStringLiteral("set_item_property")},
                        {QStringLiteral("args"), QJsonObject{
                            {QStringLiteral("id"), guidStr(act->guid())},
                            {QStringLiteral("property"), QStringLiteral("steps")},
                            {QStringLiteral("value"), ActionStepEditing::stepsToJson({playStep})}
                        }}
                    };
                }
            }
        }
        switch (rng() % 5) {
        case 0: {
            if (auto* act = pickItem(ProjectItem::Type::Action)) {
                if (auto* target = pickItem(ProjectItem::Type::Sound)) {
                    VActionStep playStep;
                    playStep.type = VActionStep::Type::Play;
                    playStep.targetGuid = target->guid();
                    return QJsonObject{
                        {QStringLiteral("cmd"), QStringLiteral("set_item_property")},
                        {QStringLiteral("args"), QJsonObject{
                            {QStringLiteral("id"), guidStr(act->guid())},
                            {QStringLiteral("property"), QStringLiteral("steps")},
                            {QStringLiteral("value"), ActionStepEditing::stepsToJson({playStep})}
                        }}
                    };
                }
            }
            break;
        }
        case 1: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* var = pickItem(ProjectItem::Type::Variable)) {
                    auto binding = BindingSemantics::defaultBinding(
                        BindingSemantics::volumeAddress(), var->guid());
                    binding.guid = QUuid::createUuid();
                    return QJsonObject{
                        {QStringLiteral("cmd"), QStringLiteral("set_binding")},
                        {QStringLiteral("args"), QJsonObject{
                            {QStringLiteral("id"), guidStr(host->guid())},
                            {QStringLiteral("binding"), binding.toJson()}
                        }}
                    };
                }
            }
            break;
        }
        case 2: {
            if (auto* layer = pickItem(ProjectItem::Type::Layer)) {
                return QJsonObject{
                    {QStringLiteral("cmd"), QStringLiteral("create_item")},
                    {QStringLiteral("args"), QJsonObject{
                        {QStringLiteral("id"), guidStr(QUuid::createUuid())},
                        {QStringLiteral("name"), QStringLiteral("BatchCreated_%1").arg(nameCounter++)},
                        {QStringLiteral("type"), QStringLiteral("Sound")},
                        {QStringLiteral("parent_id"), guidStr(layer->guid())}
                    }}
                };
            }
            break;
        }
        case 3: {
            if (auto* snd = pickItem(ProjectItem::Type::Sound)) {
                return QJsonObject{
                    {QStringLiteral("cmd"), QStringLiteral("rename_item")},
                    {QStringLiteral("args"), QJsonObject{
                        {QStringLiteral("id"), guidStr(snd->guid())},
                        {QStringLiteral("new_name"), QStringLiteral("BatchRenamed_%1").arg(nameCounter++)}
                    }}
                };
            }
            break;
        }
        default: {
            if (auto* snd = pickItem(ProjectItem::Type::Sound)) {
                const double vol = -12.0 + static_cast<double>(rng() % 13);
                return QJsonObject{
                    {QStringLiteral("cmd"), QStringLiteral("set_item_property")},
                    {QStringLiteral("args"), QJsonObject{
                        {QStringLiteral("id"), guidStr(snd->guid())},
                        {QStringLiteral("property"), QStringLiteral("volume")},
                        {QStringLiteral("value"), vol}
                    }}
                };
            }
            break;
        }
        }
        return {};
    };

    auto buildFailingBatchCommand = [&]() -> QJsonObject {
        if ((rng() & 1u) == 0u) {
            return QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("delete_item")},
                {QStringLiteral("args"), QJsonObject{
                    {QStringLiteral("id"), guidStr(QUuid::createUuid())}
                }}
            };
        }
        if (auto* existing = pickItem(ProjectItem::Type::Sound)) {
            if (auto* layer = pickItem(ProjectItem::Type::Layer)) {
                return QJsonObject{
                    {QStringLiteral("cmd"), QStringLiteral("create_item")},
                    {QStringLiteral("args"), QJsonObject{
                        {QStringLiteral("id"), guidStr(existing->guid())},
                        {QStringLiteral("name"), QStringLiteral("BatchDuplicateId_%1").arg(nameCounter++)},
                        {QStringLiteral("type"), QStringLiteral("Sound")},
                        {QStringLiteral("parent_id"), guidStr(layer->guid())}
                    }}
                };
            }
        }
        return QJsonObject{
            {QStringLiteral("cmd"), QStringLiteral("delete_item")},
            {QStringLiteral("args"), QJsonObject{
                {QStringLiteral("id"), guidStr(QUuid::createUuid())}
            }}
        };
    };

    const QString variableBucket = ItemTypeCatalog::folderNameOf(
        ItemTypeCatalog::bucketOf(ProjectItem::Type::Variable));
    ASSERT_TRUE(ItemTypeCatalog::bucketAllowsFolder(variableBucket));
    std::vector<std::shared_ptr<PhysicalFolder>> variableFolders;
    int folderCounter = 0;

    for (int step = 0; step < 500; ++step) {
        const auto statesBefore = persistedStates();
        const quint64 revisionBefore = project->registry().revision();
        const int op = step < 15 ? step : (step == 15 ? 24 : (step == 16 ? 25 : static_cast<int>(rng() % 31)));
        switch (op) {
        case 0: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* bus = pickItem(ProjectItem::Type::Bus)) {
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("output")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("set_field_group_field"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("output")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("field"), QStringLiteral("outputBusRef")},
                        {QStringLiteral("value"), guidStr(bus->guid())}
                    });
                }
            }
            break;
        }
        case 1: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* bus = pickItem(ProjectItem::Type::Bus)) {
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("send")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("replace_field_group_sends"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("send")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("sends"), QJsonArray{QJsonObject{
                            {QStringLiteral("id"), guidStr(QUuid::createUuid())},
                            {QStringLiteral("targetBusID"), guidStr(bus->guid())},
                            {QStringLiteral("sendLevel"), -6.0}
                        }}}
                    });
                }
            }
            break;
        }
        case 2: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* bus = pickItem(ProjectItem::Type::Bus)) {
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("sidechain")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("replace_field_group_sidechains"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("sidechain")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("sidechains"), QJsonArray{QJsonObject{
                            {QStringLiteral("id"), guidStr(QUuid::createUuid())},
                            {QStringLiteral("targetBusID"), guidStr(bus->guid())},
                            {QStringLiteral("sendLevel"), -3.0},
                            {QStringLiteral("duckTarget"), false}
                        }}}
                    });
                }
            }
            break;
        }
        case 3: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* fx = pickItem(ProjectItem::Type::Effect)) {
                    EffectEntry entry;
                    entry.guid = QUuid::createUuid();
                    entry.mode = EffectMode::Preset;
                    entry.effectGuid = fx->guid();
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("effect")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("replace_field_group_effects"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("effect")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("effects"), QJsonArray{entry.toJson()}}
                    });
                }
            }
            break;
        }
        case 4: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* atten = pickItem(ProjectItem::Type::Attenuation)) {
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("spatialRating")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("set_field_group_field"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("spatialRating")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("field"), QStringLiteral("spatial.attenuationRef")},
                        {QStringLiteral("value"), guidStr(atten->guid())}
                    });
                }
            }
            break;
        }
        case 5: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* conv = pickItem(ProjectItem::Type::Conversion)) {
                    actions.execute(QStringLiteral("set_field_group_mode"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("conversion")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("mode"), QStringLiteral("Local")}
                    });
                    actions.execute(QStringLiteral("set_field_group_field"), {
                        {QStringLiteral("definition_id"), guidStr(host->guid())},
                        {QStringLiteral("group"), QStringLiteral("conversion")},
                        {QStringLiteral("scope"), QStringLiteral("Shared")},
                        {QStringLiteral("field"), QStringLiteral("settingsRef")},
                        {QStringLiteral("value"), guidStr(conv->guid())}
                    });
                }
            }
            break;
        }
        case 6: {
            auto* act = pickItem(ProjectItem::Type::Action);
            auto* target = pickItem(ProjectItem::Type::Sound);
            auto* var = pickItem(ProjectItem::Type::Variable);
            if (act && target && var) {
                VActionStep playStep;
                playStep.type = VActionStep::Type::Play;
                playStep.targetGuid = target->guid();
                playStep.quantize.referenceGuid = target->guid();
                VActionStep varStep;
                varStep.type = VActionStep::Type::SetVariable;
                varStep.targetGuid = var->guid();
                const QJsonArray steps = ActionStepEditing::stepsToJson({playStep, varStep});
                actions.execute(QStringLiteral("set_item_property"), {
                    {QStringLiteral("id"), act->guid().toString(QUuid::WithoutBraces)},
                    {QStringLiteral("property"), QStringLiteral("steps")},
                    {QStringLiteral("value"), steps}
                });
            }
            break;
        }
        case 7: {
            auto* host = pickFieldGroupHost();
            auto* var = pickItem(ProjectItem::Type::Variable);
            if (host && var) {
                auto binding = BindingSemantics::defaultBinding(
                    BindingSemantics::volumeAddress(), var->guid());
                binding.guid = QUuid::createUuid();
                actions.execute(QStringLiteral("set_binding"), {
                    {QStringLiteral("id"), guidStr(host->guid())},
                    {QStringLiteral("binding"), binding.toJson()}
                });
            }
            break;
        }
        case 8: {
            for (ProjectItem* c : project->registry().itemsOfType(ProjectItem::Type::Container)) {
                auto* sel = c->comp<VSelection>();
                if (sel && sel->mode == SelectionMode::Match && !c->children().empty()) {
                    applySelectionEdit(c, false);
                    break;
                }
            }
            break;
        }
        case 9: {
            for (ProjectItem* c : project->registry().itemsOfType(ProjectItem::Type::Container)) {
                auto* sel = c->comp<VSelection>();
                if (sel && sel->mode == SelectionMode::Blend && !c->children().empty()) {
                    applySelectionEdit(c, true);
                    break;
                }
            }
            break;
        }
        case 10: {
            auto* trk = pickItem(ProjectItem::Type::Track);
            if (trk && !trk->children().empty()) {
                const auto* child = trk->children().front().get();
                Clip clip;
                clip.clipGuid = QUuid::createUuid();
                clip.targetGuid = child->guid();
                clip.start = static_cast<int64_t>((step + 1) * 10000);
                clip.duration = 500;
                const auto res = TimelineEditing::addClip(&manager, trk, clip);
                if (res.success && res.undoFn && res.redoFn) {
                    undo.push(new RuntimeActionCommand(
                        res.undoText, res.undoFn, res.redoFn, 0, nullptr, {}, res.authoringWriteSet));
                }
            }
            break;
        }
        case 11: {
            auto* bus = pickItem(ProjectItem::Type::Bus);
            auto* fx = pickItem(ProjectItem::Type::Effect);
            if (bus && fx) {
                EffectEntry entry;
                entry.guid = QUuid::createUuid();
                entry.mode = EffectMode::Preset;
                entry.effectGuid = fx->guid();
                actions.execute(QStringLiteral("set_item_property"), {
                    {QStringLiteral("id"), bus->guid().toString(QUuid::WithoutBraces)},
                    {QStringLiteral("property"), QStringLiteral("effects")},
                    {QStringLiteral("value"), QJsonArray{entry.toJson()}}
                });
            }
            break;
        }
        case 12: {
            const QString name = QStringLiteral("DynBus_%1").arg(nameCounter++);
            actions.execute(QStringLiteral("create_bus"), {
                {QStringLiteral("name"), name},
                {QStringLiteral("parent_id"), masterBus->guid().toString(QUuid::WithoutBraces)}
            });
            break;
        }
        case 13: {
            if (auto* snd = pickItem(ProjectItem::Type::Sound)) {
                manager.duplicateItem(snd);
            }
            break;
        }
        case 14: {
            if (auto* snd = pickItem(ProjectItem::Type::Sound)) {
                if (auto* layer = pickItem(ProjectItem::Type::Layer)) {
                    manager.setClipboard({snd}, ProjectManager::ClipboardOp::Copy);
                    manager.pasteClipboard(layer);
                }
            }
            break;
        }
        case 15: {
            const std::array<ProjectItem::Type, 7> types{
                ProjectItem::Type::Sound, ProjectItem::Type::Layer,
                ProjectItem::Type::Bus, ProjectItem::Type::Action,
                ProjectItem::Type::Variable, ProjectItem::Type::Effect,
                ProjectItem::Type::Attenuation
            };
            const ProjectItem::Type type = types[rng() % types.size()];
            ProjectItem* parent = nullptr;
            if (type == ProjectItem::Type::Sound) parent = pickItem(ProjectItem::Type::Layer);
            else if (type == ProjectItem::Type::Bus) parent = masterBus;
            const QString name = QStringLiteral("Created_%1").arg(nameCounter++);
            if ((rng() & 1u) == 0u) {
                manager.createItem(parent, name, type);
            } else {
                QJsonObject args{
                    {QStringLiteral("name"), name},
                    {QStringLiteral("type"), ItemTypeCatalog::canonicalName(type)}
                };
                if (parent) args.insert(QStringLiteral("parent_id"), parent->guid().toString(QUuid::WithoutBraces));
                actions.execute(QStringLiteral("create_item"), args);
            }
            break;
        }
        case 16: {
            auto* snd = pickItem(ProjectItem::Type::Sound);
            auto* layer = pickItem(ProjectItem::Type::Layer);
            if (snd && layer && snd->parent() != layer) {
                if ((rng() & 1u) == 0u) {
                    manager.moveItem(snd, layer);
                } else {
                    actions.execute(QStringLiteral("move_item"), {
                        {QStringLiteral("id"), snd->guid().toString(QUuid::WithoutBraces)},
                        {QStringLiteral("parent_id"), layer->guid().toString(QUuid::WithoutBraces)}
                    });
                }
            }
            break;
        }
        case 17: {
            const std::array<ProjectItem::Type, 4> types{
                ProjectItem::Type::Sound, ProjectItem::Type::Action,
                ProjectItem::Type::Variable, ProjectItem::Type::Bus
            };
            if (auto* target = pickItem(types[rng() % types.size()])) {
                const QString newName = QStringLiteral("Renamed_%1").arg(nameCounter++);
                if ((rng() & 1u) == 0u) {
                    manager.renameItem(target, newName);
                } else {
                    actions.execute(QStringLiteral("rename_item"), {
                        {QStringLiteral("id"), target->guid().toString(QUuid::WithoutBraces)},
                        {QStringLiteral("new_name"), newName}
                    });
                }
            }
            break;
        }
        case 18: {
            const std::array<ProjectItem::Type, 6> types{
                ProjectItem::Type::Sound, ProjectItem::Type::Bus,
                ProjectItem::Type::Effect, ProjectItem::Type::Variable,
                ProjectItem::Type::Attenuation, ProjectItem::Type::Conversion
            };
            const ProjectItem::Type type = types[rng() % types.size()];
            if (project->registry().itemsOfType(type).size() > 2u) {
                if (auto* target = pickItem(type)) {
                    if ((rng() & 1u) == 0u) {
                        manager.deleteItem(target);
                    } else {
                        actions.execute(QStringLiteral("delete_item"), {
                            {QStringLiteral("id"), target->guid().toString(QUuid::WithoutBraces)}
                        });
                    }
                }
            }
            break;
        }
        case 19:
        case 20: {
            if (undo.canUndo()) undo.undo();
            break;
        }
        case 21:
        case 22: {
            if (undo.canRedo()) undo.redo();
            break;
        }
        case 23: {
            if (auto* snd = pickItem(ProjectItem::Type::Sound)) {
                if (auto* layer = pickItem(ProjectItem::Type::Layer)) {
                    manager.setClipboard({snd}, ProjectManager::ClipboardOp::Copy);
                    actions.execute(QStringLiteral("paste_item"), {
                        {QStringLiteral("target_id"), layer->guid().toString(QUuid::WithoutBraces)}
                    });
                }
            }
            break;
        }
        case 24: {
            const int count = 2 + static_cast<int>(rng() % 3);
            QJsonArray commands;
            for (int i = 0; i < count; ++i) {
                const QJsonObject cmd = buildBatchWriteCommand(false);
                if (!cmd.isEmpty()) commands.append(cmd);
            }
            if (!commands.isEmpty()) {
                const QJsonObject response = server.dispatchCommand(QStringLiteral("batch"), {
                    {QStringLiteral("commands"), commands},
                    {QStringLiteral("label"), QStringLiteral("MixedSuccessBatch")}
                });
                ASSERT_EQ(response.value(QStringLiteral("status")).toString(), QStringLiteral("ok"))
                    << "step=" << step << " " << QJsonDocument(response).toJson(QJsonDocument::Compact).toStdString();
            }
            break;
        }
        case 25: {
            const int count = 1 + static_cast<int>(rng() % 3);
            QJsonArray commands;
            for (int i = 0; i < count; ++i) {
                const QJsonObject cmd = buildBatchWriteCommand(i == 0);
                if (!cmd.isEmpty()) commands.append(cmd);
            }
            commands.append(buildFailingBatchCommand());
            const bool canRedoBefore = undo.canRedo();
            const QString redoTextBefore = undo.undoStack()->redoText();
            const bool cleanBefore = undo.isClean();
            const bool modifiedBefore = manager.hasUnsavedChanges();
            const QJsonObject response = server.dispatchCommand(QStringLiteral("batch"), {
                {QStringLiteral("commands"), commands},
                {QStringLiteral("label"), QStringLiteral("MixedFailingBatch")}
            });
            ASSERT_EQ(response.value(QStringLiteral("status")).toString(), QStringLiteral("error")) << "step=" << step;
            ASSERT_EQ(response.value(QStringLiteral("code")).toString(), QStringLiteral("BATCH_FAILED")) << "step=" << step;
            EXPECT_EQ(persistedStates(), statesBefore) << "step=" << step;
            EXPECT_EQ(undo.canRedo(), canRedoBefore) << "step=" << step;
            EXPECT_EQ(undo.undoStack()->redoText(), redoTextBefore) << "step=" << step;
            EXPECT_EQ(undo.isClean(), cleanBefore) << "step=" << step;
            EXPECT_EQ(manager.hasUnsavedChanges(), modifiedBefore) << "step=" << step;
            break;
        }
        case 26: {
            if (auto* host = pickFieldGroupHost()) {
                if (auto* bus = pickItem(ProjectItem::Type::Bus))
                    undo.push(new BlueprintConnectCommand(host->guid(), bus->guid(),
                        BlueprintConnectCommand::Effective::BusRoute));
            }
            break;
        }
        case 27: {
            if (auto* host = pickFieldGroupHost()) {
                const auto& output = host->fieldGroups.output.shared.localHistory;
                if (output) {
                    if (const auto* bus = manager.findItemByGuid(fromFieldGroupGuid(output->outputBusRef)))
                        undo.push(new BlueprintDisconnectCommand(host->guid(), bus->guid(),
                            BlueprintDisconnectCommand::Kind::BusRoute));
                }
            }
            break;
        }
        case 28: {
            if (rng() & 1u) undo.push(new BlueprintSendConnectCommand(busA->guid(), busB->guid()));
            else undo.push(new BlueprintSendDisconnectCommand(busA->guid(), busB->guid()));
            break;
        }
        case 29: {
            if (auto* bus = pickItem(ProjectItem::Type::Bus)) {
                if (bus != masterBus)
                    undo.push(new BlueprintOverrideToggleCommand(bus->guid(), (rng() & 1u) != 0u, masterBus->guid()));
            }
            break;
        }
        case 30: {
            std::vector<PhysicalFolder*> attached;
            for (const auto& folder : variableFolders)
                if (project->folderBucket(folder.get()) == variableBucket) attached.push_back(folder.get());
            const unsigned choice = attached.empty() ? 0u : rng() % 3u;
            if (choice == 0u) {
                auto folder = std::make_shared<PhysicalFolder>();
                folder->name = QStringLiteral("VarFolder%1").arg(folderCounter++);
                PhysicalFolder* parent = attached.empty() || (rng() & 1u) ? nullptr : attached[rng() % attached.size()];
                ASSERT_TRUE(createPhysicalFolder(parent, folder, variableBucket)) << "step=" << step;
                variableFolders.push_back(std::move(folder));
            } else if (choice == 1u) {
                ASSERT_TRUE(renamePhysicalFolder(attached[rng() % attached.size()],
                    QStringLiteral("VarFolder%1").arg(folderCounter++))) << "step=" << step;
            } else if (auto* variable = pickItem(ProjectItem::Type::Variable)) {
                PhysicalFolder* destination = (rng() & 1u) ? nullptr : attached[rng() % attached.size()];
                executePhysicalMoves({{variable, destination}}, {});
            }
            const auto changes = project->registry().changesSince(revisionBefore);
            EXPECT_TRUE(changes.complete) << "step=" << step;
            EXPECT_FALSE(changes.project) << "step=" << step;
            break;
        }
        }

        assertFullParity(step);
        assertJournalCovers(statesBefore, revisionBefore, step);
    }

    while (undo.canUndo()) {
        const auto statesBefore = persistedStates();
        const quint64 revisionBefore = project->registry().revision();
        undo.undo();
        assertFullParity(999);
        assertJournalCovers(statesBefore, revisionBefore, 999);
    }

    for (size_t roleIdx = 0; roleIdx < seenRoles.size(); ++roleIdx) {
        EXPECT_TRUE(seenRoles[roleIdx])
            << "RefRole not exercised: " << refRoleName(static_cast<RefRole>(roleIdx));
    }
}

TEST_F(ActionIdentityTest, BatchPreconditionSurvivesJournalEviction)
{
    auto& manager = ProjectManager::instance();
    auto& actions = ActionManager::instance();
    auto& undo = UndoRedoManager::instance();
    actions.clearAllForTesting();
    const auto cleanup = qScopeGuard([&] {
        undo.clear();
        actions.clearAllForTesting();
    });
    registerProjectActions(actions, &manager, nullptr);

    auto* project = manager.currentProject();
    ASSERT_NE(project, nullptr);
    auto* first = createAction(QStringLiteral("FirstAction"));
    auto* second = createAction(QStringLiteral("SecondAction"));
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    ActionDef touchMany;
    touchMany.id = QStringLiteral("test_touch_many");
    touchMany.undoable = true;
    touchMany.paramSchema = QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{
            {QStringLiteral("id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("count"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
        }},
        {QStringLiteral("required"), QJsonArray{QStringLiteral("id"), QStringLiteral("count")}},
        {QStringLiteral("additionalProperties"), false}
    };
    touchMany.handler = [project](const QJsonObject& args) -> ActionResult {
        const QUuid guid = QUuid::fromString(args.value(QStringLiteral("id")).toString());
        const int count = args.value(QStringLiteral("count")).toInt();
        for (int i = 0; i < count; ++i)
            project->registry().touch(guid);
        return {true, {}};
    };
    actions.registerAction(touchMany);

    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager);
    server.setAppState(IPCServer::AppState::Ready);

    const QString firstId = first->guid().toString(QUuid::WithoutBraces).toLower();
    const QString secondId = second->guid().toString(QUuid::WithoutBraces).toLower();
    const QString baseline = server.dispatchCommand(QStringLiteral("get_project_info"), {})
        .value(QStringLiteral("result")).toObject().value(QStringLiteral("revision")).toString();
    ASSERT_FALSE(baseline.isEmpty());

    ASSERT_EQ(server.dispatchCommand(QStringLiteral("rename_item"), {
        {QStringLiteral("id"), firstId},
        {QStringLiteral("new_name"), QStringLiteral("ExternallyEdited")}
    }).value(QStringLiteral("status")).toString(), QStringLiteral("ok"));

    const QJsonObject disjoint = server.dispatchCommand(QStringLiteral("batch"), {
        {QStringLiteral("revision"), baseline},
        {QStringLiteral("commands"), QJsonArray{
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("test_touch_many")},
                {QStringLiteral("args"), QJsonObject{{QStringLiteral("id"), secondId}, {QStringLiteral("count"), 70000}}}
            },
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("rename_item")},
                {QStringLiteral("args"), QJsonObject{{QStringLiteral("id"), secondId}, {QStringLiteral("new_name"), QStringLiteral("BatchCommitted")}}}
            }
        }}
    });
    ASSERT_EQ(disjoint.value(QStringLiteral("status")).toString(), QStringLiteral("ok"))
        << QJsonDocument(disjoint).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_EQ(second->name(), QStringLiteral("BatchCommitted"));

    const QString beforeConflict = server.dispatchCommand(QStringLiteral("get_project_info"), {})
        .value(QStringLiteral("result")).toObject().value(QStringLiteral("revision")).toString();
    ASSERT_EQ(server.dispatchCommand(QStringLiteral("rename_item"), {
        {QStringLiteral("id"), firstId},
        {QStringLiteral("new_name"), QStringLiteral("ExternallyEditedAgain")}
    }).value(QStringLiteral("status")).toString(), QStringLiteral("ok"));

    const QJsonObject conflicting = server.dispatchCommand(QStringLiteral("batch"), {
        {QStringLiteral("revision"), beforeConflict},
        {QStringLiteral("commands"), QJsonArray{
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("test_touch_many")},
                {QStringLiteral("args"), QJsonObject{{QStringLiteral("id"), secondId}, {QStringLiteral("count"), 70000}}}
            },
            QJsonObject{
                {QStringLiteral("cmd"), QStringLiteral("rename_item")},
                {QStringLiteral("args"), QJsonObject{{QStringLiteral("id"), firstId}, {QStringLiteral("new_name"), QStringLiteral("ShouldRollBack")}}}
            }
        }}
    });
    EXPECT_EQ(conflicting.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    EXPECT_EQ(conflicting.value(QStringLiteral("code")).toString(), QStringLiteral("REVISION_CHANGED"));
    EXPECT_EQ(conflicting.value(QStringLiteral("conflicts")).toArray(), QJsonArray{firstId});
    EXPECT_EQ(first->name(), QStringLiteral("ExternallyEditedAgain"));
}
