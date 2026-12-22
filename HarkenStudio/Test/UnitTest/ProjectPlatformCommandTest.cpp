#include "Core/ActionManager.h"
#include "Core/AssetPipeline/PathUtils.h"
#include "Core/Components/VConversion.h"
#include "Core/Components/VMixNode.h"
#include "Core/ConversionEditing.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/IPC/IPCServer.h"
#include "Core/ObjectCommand.h"
#include "Core/ObjectRegistry.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PlatformContextService.h"
#include "Core/PreviewMediaModeService.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectSerializer.h"
#include "Core/ProjectUserData.h"
#include "Core/UndoCommands.h"
#include "Core/VoiceLimitResolution.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace {
using namespace harken::studio;
namespace Platforms = ProjectPlatformSemantics;

class ProjectPlatformCommand : public testing::Test
{
protected:
    void SetUp() override
    {
        if (!qApp) {
            static int argc = 1;
            static char name[] = "harken_studio_tests";
            static char* argv[] = {name, nullptr};
            static QApplication app(argc, argv);
        }
        if (manager().isProjectOpen()) manager().closeProject();
        PlatformContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ASSERT_TRUE(directory.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("PlatformCommands");
        config.location = directory.path();
        config.platforms = {{QUuid::createUuid(), QStringLiteral("Windows"), BasePlatform::Windows}};
        ASSERT_TRUE(manager().createProject(config));
        ActionManager::instance().clearAllForTesting();
        registerProjectActions(ActionManager::instance(), &manager(), nullptr);
        undo().clear();
    }

    void TearDown() override
    {
        undo().clear();
        ActionManager::instance().clearAllForTesting();
        if (manager().isProjectOpen()) manager().closeProject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    ProjectManager& manager() { return ProjectManager::instance(); }
    ProjectData& project() { return *manager().currentProject(); }
    UndoRedoManager& undo() { return UndoRedoManager::instance(); }
    QJsonObject authoredState()
    {
        ProjectSerializer serializer;
        EXPECT_TRUE(serializer.prepareReferenceWrite(project()));
        QJsonObject items;
        for (const auto* item : Platforms::referenceOwners(project()))
            items.insert(item->guid().toString(), serializer.projectItemToJson(*item));
        QJsonArray targeting;
        for (const auto& row : manager().getActionPackTargeting()) targeting.append(row.toJson());
        QJsonObject defaults;
        for (auto it = project().defaultConversionRefs.cbegin(); it != project().defaultConversionRefs.cend(); ++it)
            defaults.insert(Platforms::idString(it.key()), it.value().toString(QUuid::WithoutBraces));
        QJsonObject globalMaxVoiceInstances;
        for (auto it = project().globalMaxVoiceInstances.cbegin(); it != project().globalMaxVoiceInstances.cend(); ++it)
            globalMaxVoiceInstances.insert(Platforms::idString(it.key()), it.value());
        return {{"platforms", Platforms::platformsToJson(project().platforms)}, {"items", items},
            {"defaultConversions", defaults},
            {"globalMaxVoiceInstances", globalMaxVoiceInstances},
            {"targeting", targeting},
            {"current", manager().getPackExportCurrentPlatform()},
            {"selected", QJsonArray::fromStringList(manager().getPackExportSelectedPlatforms())}};
    }
    void reopen()
    {
        const auto path = project().projectPath;
        ASSERT_TRUE(manager().saveProject());
        manager().closeProject();
        auto prepared = ProjectManager::prepareProject(path);
        ASSERT_NE(prepared.project, nullptr) << prepared.error.toStdString();
        ASSERT_TRUE(manager().commitPreparedProject(std::move(prepared)));
    }

    QTemporaryDir directory;
};

TEST_F(ProjectPlatformCommand, OldCommandCannotReplayIntoReopenedProjectWithSameIds)
{
    const auto lease = manager().currentProjectLease();
    const auto* command = ActionManager::instance().findAction("create_project_platform");
    ASSERT_NE(command, nullptr);
    const auto result = command->handler({{"name", "Android"}, {"base_platform", "Android"}});
    ASSERT_TRUE(result.success);
    ASSERT_TRUE(result.canReplay());
    reopen();
    EXPECT_NE(manager().currentProject(), lease.get());
    const auto before = authoredState();
    EXPECT_FALSE(result.canReplay());
    result.undoFn();
    EXPECT_EQ(authoredState(), before);
    result.redoFn();
    EXPECT_EQ(authoredState(), before);
}

TEST_F(ProjectPlatformCommand, ConversionCommandsValidateAtomicallyAndReplayWithAuthoredState)
{
    auto& actions = ActionManager::instance();
    const auto created = actions.execute("create_conversion", {{"name", "CommandConversion"}}, ActionSource::IPC);
    ASSERT_TRUE(created.success) << created.errorMessage.toStdString();
    const auto guid = QUuid(created.data.value("id").toString());
    auto* conversionItem = manager().findItemByGuid(guid);
    ASSERT_NE(conversionItem, nullptr);
    const auto initial = conversionItem->comp<VConversion>()->config;
    const auto platform = Platforms::idString(project().platforms.front().id);
    const QJsonObject edit{{"id", guid.toString(QUuid::WithoutBraces)},
        {"rules", QJsonArray{QJsonObject{{"max_bytes", 1024}, {"sample_rate", 0}, {"format", "PCM"}},
                             QJsonObject{{"max_bytes", QJsonValue::Null}, {"sample_rate", 24000}, {"format", "Vorbis"}, {"quality", 6}}}}};
    undo().clear();
    const auto changed = actions.execute("set_conversion_fields", edit, ActionSource::IPC);
    ASSERT_TRUE(changed.success) << changed.errorMessage.toStdString();
    const auto updated = conversionItem->comp<VConversion>()->config;
    EXPECT_NE(updated, initial);
    EXPECT_EQ(undo().undoStack()->count(), 1);
    auto invalid = edit;
    invalid.insert("platform_ids", QJsonArray{platform});
    EXPECT_FALSE(actions.execute("set_conversion_fields", invalid, ActionSource::IPC).success);
    invalid = edit;
    invalid.insert("rules", QJsonArray{QJsonObject{{"max_bytes", 1024}, {"sample_rate", 24000}, {"format", "PCM"}}});
    EXPECT_FALSE(actions.execute("set_conversion_fields", invalid, ActionSource::IPC).success);
    EXPECT_EQ(conversionItem->comp<VConversion>()->config, updated);
    EXPECT_EQ(undo().undoStack()->count(), 1);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(conversionItem->comp<VConversion>()->config, initial);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(conversionItem->comp<VConversion>()->config, updated);
    conversionItem->comp<VConversion>()->config.rules.back().vorbisQuality = 9;
    const auto externallyChanged = conversionItem->comp<VConversion>()->config;
    EXPECT_FALSE(undo().undo());
    EXPECT_EQ(conversionItem->comp<VConversion>()->config, externallyChanged);
    conversionItem->comp<VConversion>()->config = updated;
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(conversionItem->comp<VConversion>()->config, initial);
    ASSERT_TRUE(undo().redo());
    ASSERT_TRUE(manager().saveProject());
    reopen();
    ASSERT_NE(manager().findItemByGuid(guid), nullptr);
    EXPECT_EQ(manager().findItemByGuid(guid)->comp<VConversion>()->config, updated);
}

TEST_F(ProjectPlatformCommand, VoiceLimitCommandsEditWholeOverridesAndReplay)
{
    auto& actions = ActionManager::instance();
    auto* layer = manager().createItem(nullptr, "SFX", ProjectItem::Type::Layer);
    auto* sound = manager().createItem(layer, "Gunshot", ProjectItem::Type::Sound);
    ASSERT_TRUE(layer && sound);
    const auto platform = project().platforms.front().id;
    const auto platformIds = QJsonArray{Platforms::idString(platform)};
    const auto edit = [&](const ProjectItem& item, const char* property, const QJsonValue& value,
                          const QJsonObject& extra = {}) {
        QJsonObject args{{"id", item.guid().toString(QUuid::WithoutBraces)}, {"property", property}};
        if (!value.isUndefined()) args.insert("value", value);
        for (auto it = extra.begin(); it != extra.end(); ++it) args.insert(it.key(), it.value());
        return actions.execute("set_item_property", args, ActionSource::IPC);
    };
    const QJsonObject onPlatform{{"platform_ids", platformIds}};
    const auto& limit = sound->comp<VMixNode>()->voiceLimit;
    undo().clear();
    const auto initial = authoredState();

    for (const auto& [property, value] : {
             std::pair{"voiceLimitEnabled", QJsonValue(true)},
             std::pair{"voiceLimitMaxInstances", QJsonValue(3)},
             std::pair{"voiceLimitScope", QJsonValue("perEmitter")},
             std::pair{"voiceLimitBehavior", QJsonValue("stopOldest")},
             std::pair{"ignoreParentVoiceLimit", QJsonValue(true)}}) {
        const auto result = edit(*sound, property, value);
        ASSERT_TRUE(result.success) << property << ": " << result.errorMessage.toStdString();
    }
    const VoiceLimit shared{true, 3, VoiceLimitScope::PerEmitter, VoiceLimitBehavior::StopOldest};
    EXPECT_EQ(limit, shared);
    EXPECT_TRUE(sound->comp<VMixNode>()->ignoreParentVoiceLimit);
    ASSERT_TRUE(edit(*sound, "voiceLimitMaxInstances", 2, onPlatform).success);
    auto local = shared;
    local.maxInstances = 2;
    ASSERT_NE(sound->platformOverrides.find(platform), nullptr);
    EXPECT_EQ(sound->platformOverrides.find(platform)->voiceLimit, local);
    EXPECT_EQ(limit, shared);
    EXPECT_EQ(undo().undoStack()->count(), 6);
    const auto edited = authoredState();

    const auto rejected = [&](const ProjectItem& item, const char* property, const QJsonValue& value,
                              const QJsonObject& extra = {}) {
        EXPECT_FALSE(edit(item, property, value, extra).success) << property;
        EXPECT_EQ(authoredState(), edited) << property;
    };
    rejected(*sound, "voiceLimitMaxInstances", 0);
    rejected(*sound, "voiceLimitMaxInstances", 1001);
    rejected(*sound, "voiceLimitMaxInstances", 1.5);
    rejected(*sound, "voiceLimitScope", "bus");
    rejected(*sound, "voiceLimit", QJsonObject{{"enabled", true}});
    rejected(*sound, "ignoreParentVoiceLimit", false, onPlatform);
    rejected(*layer, "ignoreParentVoiceLimit", true);
    rejected(*manager().getMasterBusItem(), "voiceLimitEnabled", true);
    auto clearMember = onPlatform;
    clearMember.insert("override_operation", "clear_platform_override");
    rejected(*sound, "voiceLimitMaxInstances", QJsonValue::Undefined, clearMember);
    EXPECT_EQ(undo().undoStack()->count(), 6);

    const auto copies = manager().duplicateItems({sound});
    ASSERT_EQ(copies.size(), 1u);
    EXPECT_EQ(copies.front()->comp<VMixNode>()->voiceLimit, shared);
    EXPECT_TRUE(copies.front()->comp<VMixNode>()->ignoreParentVoiceLimit);
    ASSERT_NE(copies.front()->platformOverrides.find(platform), nullptr);
    EXPECT_EQ(copies.front()->platformOverrides.find(platform)->voiceLimit, local);
    ASSERT_TRUE(undo().undo());

    ASSERT_TRUE(edit(*sound, "voiceLimit", QJsonValue::Undefined, clearMember).success);
    EXPECT_EQ(sound->platformOverrides.find(platform), nullptr);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), edited);
    const QJsonObject reset{{"override_operation", "clear_override"}};
    ASSERT_TRUE(edit(*sound, "voiceLimitMaxInstances", QJsonValue::Undefined, reset).success);
    EXPECT_EQ(limit.maxInstances, VoiceLimit{}.maxInstances);
    EXPECT_EQ(limit.behavior, shared.behavior);
    ASSERT_TRUE(edit(*sound, "voiceLimit", QJsonValue::Undefined, reset).success);
    EXPECT_EQ(limit, VoiceLimit{});
    ASSERT_TRUE(edit(*sound, "ignoreParentVoiceLimit", QJsonValue::Undefined, reset).success);
    EXPECT_FALSE(sound->comp<VMixNode>()->ignoreParentVoiceLimit);
    for (int step = 0; step < 3; ++step) ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), edited);
    while (undo().undoStack()->canUndo()) ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), initial);
    for (int step = 0; step < 6; ++step) ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), edited);
    reopen();
    EXPECT_EQ(authoredState(), edited);
}

TEST_F(ProjectPlatformCommand, VoiceLimitPoolsFollowTheHierarchySwitchesAndPlatform)
{
    auto& actions = ActionManager::instance();
    ASSERT_TRUE(actions.execute("create_project_platform",
        {{"name", "Mobile"}, {"base_platform", "Android"}}, ActionSource::IPC).success);
    const PlatformScope pc = project().platforms.front().id;
    const PlatformScope mobile = project().platforms.back().id;
    auto* sfx = manager().createItem(nullptr, "SFX", ProjectItem::Type::Layer);
    auto* footsteps = manager().createItem(sfx, "Footsteps", ProjectItem::Type::Container);
    auto* step = manager().createItem(footsteps, "FS_1", ProjectItem::Type::Sound);
    auto* gunshot = manager().createItem(sfx, "Gunshot", ProjectItem::Type::Sound);
    auto* explosion = manager().createItem(sfx, "Explosion", ProjectItem::Type::Container);
    auto* boom = manager().createItem(explosion, "Boom_Low", ProjectItem::Type::Sound);
    auto* music = manager().createItem(nullptr, "Music", ProjectItem::Type::Layer);
    ASSERT_TRUE(sfx && footsteps && step && gunshot && explosion && boom && music);
    const auto edit = [&](const ProjectItem* item, const char* property, const QJsonValue& value,
                          PlatformScope platform = {}) {
        QJsonObject args{{"id", item->guid().toString(QUuid::WithoutBraces)}, {"property", property}, {"value", value}};
        if (platform) args.insert("platform_ids", QJsonArray{Platforms::idString(*platform)});
        const auto result = actions.execute("set_item_property", args, ActionSource::IPC);
        EXPECT_TRUE(result.success) << result.errorMessage.toStdString();
    };
    const auto limit = [&](const ProjectItem* item, int instances, PlatformScope platform = {}) {
        edit(item, "voiceLimit", QJsonObject{{"enabled", true}, {"maxInstances", instances},
            {"scope", "global"}, {"behavior", "rejectNew"}}, platform);
    };
    using Chain = std::vector<std::pair<QUuid, int>>;
    const auto chain = [](const std::vector<VoiceLimitPool>& pools) {
        Chain result;
        for (const auto& pool : pools) result.emplace_back(pool.owner, pool.limit.maxInstances);
        return result;
    };
    const auto pools = [&](const ProjectItem* item, PlatformScope platform) {
        return chain(VoiceLimitResolution::pools(*item, platform));
    };
    EXPECT_TRUE(pools(step, pc).empty());

    limit(sfx, 8);
    limit(gunshot, 3);
    EXPECT_EQ(pools(step, pc), (Chain{{sfx->guid(), 8}}));
    EXPECT_EQ(pools(gunshot, pc), (Chain{{gunshot->guid(), 3}, {sfx->guid(), 8}}));
    edit(gunshot, "ignoreParentVoiceLimit", true);
    EXPECT_EQ(pools(gunshot, pc), (Chain{{gunshot->guid(), 3}}));
    edit(gunshot, "voiceLimitEnabled", false);
    EXPECT_TRUE(pools(gunshot, pc).empty());

    limit(explosion, 4);
    edit(explosion, "ignoreParentVoiceLimit", true);
    limit(boom, 1);
    EXPECT_EQ(pools(boom, pc), (Chain{{boom->guid(), 1}, {explosion->guid(), 4}}));

    limit(footsteps, 4);
    limit(footsteps, 2, mobile);
    EXPECT_EQ(pools(step, pc), (Chain{{footsteps->guid(), 4}, {sfx->guid(), 8}}));
    EXPECT_EQ(pools(step, mobile), (Chain{{footsteps->guid(), 2}, {sfx->guid(), 8}}));

    ASSERT_TRUE(manager().moveItem(footsteps, music));
    EXPECT_EQ(pools(step, pc), (Chain{{footsteps->guid(), 4}}));
}

TEST_F(ProjectPlatformCommand, GlobalMaxVoiceInstancesArePerPlatformAndFollowUndoSaveAndDiscard)
{
    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    ASSERT_TRUE(ActionManager::instance().execute("create_project_platform",
        {{"name", "Handheld"}, {"base_platform", "Windows"}}, ActionSource::IPC).success);
    const auto desktop = Platforms::idString(project().platforms.front().id);
    const auto handheld = Platforms::idString(project().platforms.back().id);
    ASSERT_TRUE(manager().saveProject());
    undo().clear();

    const auto values = [&] {
        return server.dispatchCommand("get_project_info", {}).value("result").toObject()
            .value("global_max_voice_instances").toObject();
    };
    const auto edit = [&](const QString& platform, const QJsonValue& instances) {
        return server.dispatchCommand("set_global_max_voice_instances",
            {{"platform_id", platform}, {"max_voice_instances", instances}}).value("status") == "ok";
    };
    const QJsonObject initial{{desktop, 256}, {handheld, 256}};
    EXPECT_EQ(values(), initial);
    EXPECT_TRUE(edit(desktop, 256));
    EXPECT_EQ(undo().undoStack()->count(), 0);
    EXPECT_FALSE(manager().hasUnsavedChanges());

    const auto untouched = authoredState();
    ASSERT_TRUE(edit(desktop, 1000));
    ASSERT_TRUE(edit(handheld, 24));
    const QJsonObject changed{{desktop, 1000}, {handheld, 24}};
    EXPECT_EQ(values(), changed);
    EXPECT_TRUE(manager().hasUnsavedChanges());
    for (const auto& invalid : {QJsonValue(0), QJsonValue(1001), QJsonValue(1.5), QJsonValue("24"), QJsonValue()})
        EXPECT_FALSE(edit(desktop, invalid));
    EXPECT_FALSE(edit(Platforms::idString(QUuid::createUuid()), 24));
    EXPECT_FALSE(ActionManager::instance().findAction("set_global_max_voice_instances")
        ->handler({{"platform_id", desktop}}).success);
    EXPECT_EQ(values(), changed);
    EXPECT_EQ(undo().undoStack()->count(), 2);

    ASSERT_TRUE(undo().undo());
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), untouched);
    EXPECT_FALSE(manager().hasUnsavedChanges());
    ASSERT_TRUE(undo().redo());
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(values(), changed);
    {
        UndoCommand batch("Batch");
        ASSERT_TRUE(ActionManager::instance().execute("set_global_max_voice_instances",
            {{"platform_id", desktop}, {"max_voice_instances", 7}}, ActionSource::GUI, nullptr, &batch).success);
        EXPECT_EQ(undo().undoStack()->count(), 2);
        batch.undo();
        EXPECT_EQ(values(), changed);
    }
    reopen();
    EXPECT_EQ(values(), changed);

    ASSERT_TRUE(edit(desktop, 32));
    const auto path = project().projectPath;
    ASSERT_TRUE(manager().closeProject());
    auto discarded = ProjectManager::prepareProject(path);
    ASSERT_NE(discarded.project, nullptr) << discarded.error.toStdString();
    ASSERT_TRUE(manager().commitPreparedProject(std::move(discarded)));
    EXPECT_EQ(values(), changed);

    ASSERT_TRUE(edit(desktop, 32));
    QString error;
    ASSERT_TRUE(QDir(directory.path()).mkpath("Copy"));
    ASSERT_TRUE(manager().saveProjectAs(directory.filePath("Copy/Copy.hsp"), &error)) << error.toStdString();
    EXPECT_NE(project().projectPath, path);
    reopen();
    EXPECT_EQ(values(), (QJsonObject{{desktop, 32}, {handheld, 24}}));
}

TEST_F(ProjectPlatformCommand, ConversionBatchEditsRejectStaleMembersWithoutPartialWrites)
{
    auto* layer = manager().createItem(nullptr, "ConversionLayer", ProjectItem::Type::Layer);
    ASSERT_NE(layer, nullptr);
    auto* first = manager().createItem(layer, "First", ProjectItem::Type::Sound);
    auto* second = manager().createItem(nullptr, "Second", ProjectItem::Type::Sound);
    auto* conversionItem = manager().createItem(nullptr, "BatchConversion", ProjectItem::Type::Conversion);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_NE(conversionItem, nullptr);
    const QVector<QUuid> definitions{first->guid(), second->guid()};
    const QVector<FieldGroupDefinitionSnapshot> before{{first->guid(), first->fieldGroups}, {second->guid(), second->fieldGroups}};
    undo().clear();
    QString error;
    ASSERT_TRUE(ConversionEditing::setObjects(manager(), definitions, false, conversionItem->guid(), {}, before, nullptr, &error))
        << error.toStdString();
    const auto changed = authoredState();
    EXPECT_EQ(undo().undoStack()->count(), 1);
    EXPECT_FALSE(ConversionEditing::setObjects(manager(), definitions, true, {}, {}, before, nullptr, &error));
    EXPECT_EQ(authoredState(), changed);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(first->fieldGroups, before.front().groups);
    EXPECT_EQ(second->fieldGroups, before.back().groups);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), changed);
    EXPECT_FALSE(ConversionEditing::setObjects(manager(), {first->guid(), conversionItem->guid()}, false,
        QUuid{}, {}, {}, nullptr, &error));
    EXPECT_EQ(authoredState(), changed);
    auto& actions = ActionManager::instance();
    const auto effective = actions.execute("get_effective_conversion", {{"id", first->guid().toString(QUuid::WithoutBraces)}});
    ASSERT_TRUE(effective.success) << effective.errorMessage.toStdString();
    EXPECT_EQ(effective.data.value("conversion_id").toString(), conversionItem->guid().toString(QUuid::WithoutBraces));
    const auto platform = project().platforms.front().id;
    const auto previousDefault = project().defaultConversionFor(platform);
    ASSERT_TRUE(actions.execute("set_default_conversion", {{"platform_id", Platforms::idString(platform)},
        {"conversion_id", conversionItem->guid().toString(QUuid::WithoutBraces)}}).success);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(project().defaultConversionFor(platform), previousDefault);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(project().defaultConversionFor(platform), conversionItem->guid());
}

TEST_F(ProjectPlatformCommand, LocalPreviewModeFollowsProjectIdentityBeforeOpenedNotification)
{
    auto storage = std::make_unique<MemorySettingsStorage>();
    auto* persisted = storage.get();
    PreviewMediaModeService preview(std::move(storage));
    const auto firstPath = project().projectPath;
    const auto firstId = project().projectId;
    const auto initial = authoredState();
    preview.setMode(PreviewMediaMode::Converted);
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Converted);
    EXPECT_EQ(authoredState(), initial);
    ASSERT_TRUE(manager().saveProject());

    ProjectConfig config;
    config.name = QStringLiteral("SecondPreviewProject");
    config.location = directory.path();
    config.platforms = {{QUuid::createUuid(), QStringLiteral("Windows"), BasePlatform::Windows}};
    auto second = ProjectManager::prepareProject(config);
    ASSERT_NE(second.project, nullptr) << second.error.toStdString();
    const auto secondPath = second.project->projectPath;
    const auto secondId = second.project->projectId;
    ASSERT_TRUE(manager().commitPreparedProject(std::move(second)));
    EXPECT_NE(secondId, firstId);
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Original);
    preview.setMode(PreviewMediaMode::Converted);
    preview.setMode(PreviewMediaMode::Original);
    ASSERT_TRUE(manager().closeProject());
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Original);
    const auto saved = *persisted;
    preview.setMode(PreviewMediaMode::Converted);
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Original);
    EXPECT_EQ(persisted->allKeys(), saved.allKeys());
    for (const auto& key : saved.allKeys()) EXPECT_EQ(persisted->value(key), saved.value(key));

    auto first = ProjectManager::prepareProject(firstPath);
    ASSERT_NE(first.project, nullptr) << first.error.toStdString();
    ASSERT_TRUE(manager().commitPreparedProject(std::move(first)));
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Converted);
    manager().publishProjectOpened();
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Converted);
    PreviewMediaModeService restored(std::make_unique<MemorySettingsStorage>(*persisted));
    EXPECT_EQ(restored.mode(), PreviewMediaMode::Converted);

    ASSERT_TRUE(manager().closeProject());
    second = ProjectManager::prepareProject(secondPath);
    ASSERT_NE(second.project, nullptr) << second.error.toStdString();
    ASSERT_TRUE(manager().commitPreparedProject(std::move(second)));
    preview.setMode(PreviewMediaMode::Converted);
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Converted);
    ASSERT_TRUE(manager().closeProject());
    first = ProjectManager::prepareProject(firstPath);
    ASSERT_NE(first.project, nullptr) << first.error.toStdString();
    ASSERT_TRUE(manager().commitPreparedProject(std::move(first)));
    preview.setMode(PreviewMediaMode::Original);
    EXPECT_EQ(preview.mode(), PreviewMediaMode::Original);
    persisted->beginGroup(QStringLiteral("PreviewMedia/%1").arg(secondId));
    EXPECT_EQ(persisted->value(QStringLiteral("mode")).toString(), QStringLiteral("Converted"));
    persisted->endGroup();
}

TEST_F(ProjectPlatformCommand, PlatformMembershipEditsRoundTripAllAuthoredOwners)
{
    auto* conversionItem = manager().createItem(nullptr, "Custom", ProjectItem::Type::Conversion);
    auto* layer = manager().createItem(nullptr, "Layer", ProjectItem::Type::Layer);
    ASSERT_NE(conversionItem, nullptr);
    ASSERT_NE(layer, nullptr);
    auto* conversion = conversionItem->comp<VConversion>();
    ASSERT_NE(conversion, nullptr);
    conversion->config.rules = {{1024, 32000}, {std::nullopt, 22050}};
    layer->fieldGroups.conversion.shared.localHistory = ConversionFieldGroup{toFieldGroupGuid(conversionItem->guid())};
    layer->fieldGroups.output.platforms[toFieldGroupGuid(project().platforms.front().id)] = {
        FieldGroupMode::UseShared, OutputFieldGroup{toFieldGroupGuid(manager().getMasterBusItem()->guid()), -6.0f},
        FieldGroupPlatformMask(FieldGroupId::Output)};
    undo().clear();
    const auto initial = authoredState();
    const auto create = ActionManager::instance().execute("create_project_platform",
        {{"name", "Mobile"}, {"base_platform", "Android"}}, ActionSource::IPC);
    ASSERT_TRUE(create.success) << create.errorMessage.toStdString();
    QString error;
    ASSERT_TRUE(Platforms::validateProject(project(), &error)) << error.toStdString();
    auto created = authoredState();
    EXPECT_NE(created, initial);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), initial);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), created);

    const auto platform = create.data.value("platform_id");
    ASSERT_TRUE(ActionManager::instance().execute("set_item_property",
        {{"id", layer->guid().toString(QUuid::WithoutBraces)}, {"property", "voiceLimitEnabled"}, {"value", true},
         {"platform_ids", QJsonArray{platform}}}, ActionSource::IPC).success);
    EXPECT_EQ(project().globalMaxVoiceInstancesFor(QUuid(platform.toString())), 256);
    ASSERT_TRUE(ActionManager::instance().execute("set_global_max_voice_instances",
        {{"platform_id", platform}, {"max_voice_instances", 24}}, ActionSource::IPC).success);
    created = authoredState();
    const auto changeBase = ActionManager::instance().execute("set_project_platform_base",
        {{"platform_id", platform}, {"base_platform", "Linux"}}, ActionSource::IPC);
    ASSERT_TRUE(changeBase.success) << changeBase.errorMessage.toStdString();
    const auto changed = authoredState();
    auto expected = created;
    expected.insert("platforms", changed.value("platforms"));
    EXPECT_EQ(changed, expected);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), created);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), changed);

    QVector<int> announced;
    const auto listener = QObject::connect(&manager(), &ProjectManager::globalMaxVoiceInstancesChanged,
        [&](const QUuid& id, int instances) {
            if (id == QUuid(platform.toString())) announced.append(instances);
        });
    const auto remove = ActionManager::instance().execute("delete_project_platform",
        {{"platform_id", platform}}, ActionSource::IPC);
    ASSERT_TRUE(remove.success) << remove.errorMessage.toStdString();
    ASSERT_TRUE(Platforms::validateProject(project(), &error)) << error.toStdString();
    const auto removed = authoredState();
    EXPECT_EQ(layer->platformOverrides.find(QUuid(platform.toString())), nullptr);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), changed);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), removed);
    ASSERT_TRUE(undo().undo());
    QObject::disconnect(listener);
    EXPECT_EQ(announced, (QVector<int>{256, 24, 256, 24}));
    reopen();
    EXPECT_EQ(authoredState(), changed);
}

TEST_F(ProjectPlatformCommand, DeletingReferencedAssetsRestoresDefaultsAndInheritedHistory)
{
    auto* conversionItem = manager().createItem(nullptr, "Doomed", ProjectItem::Type::Conversion);
    ASSERT_NE(conversionItem, nullptr);
    const auto conversionGuid = conversionItem->guid();
    const auto platform = project().platforms.front().id;
    ASSERT_TRUE(manager().setDefaultConversion(platform, conversionGuid));
    auto* layer = manager().createItem(nullptr, "Layer", ProjectItem::Type::Layer);
    ASSERT_NE(layer, nullptr);
    ASSERT_TRUE(layer->fieldGroups.conversion.platforms.contains(toFieldGroupGuid(platform)));
    auto* inherited = manager().createItem(layer, "Inherited", ProjectItem::Type::Sound);
    auto* local = manager().createItem(layer, "Local", ProjectItem::Type::Sound);
    ASSERT_NE(inherited, nullptr);
    ASSERT_NE(local, nullptr);
    const ConversionFieldGroup reference{toFieldGroupGuid(conversionGuid)};
    inherited->fieldGroups.conversion.shared.localHistory = reference;
    local->fieldGroups.conversion.shared = {FieldGroupMode::Local, reference};
    project().registry().touch({inherited->guid(), local->guid()});
    undo().clear();
    const auto before = authoredState();
    ASSERT_TRUE(manager().deleteItem(conversionItem));
    EXPECT_EQ(manager().findItemByGuid(conversionGuid), nullptr);
    EXPECT_TRUE(project().defaultConversionFor(platform).isNull());
    const auto effective = buildFieldGroupEffectiveSnapshot(project(), toFieldGroupGuid(platform));
    ASSERT_TRUE(effective.ok());
    for (const auto* item : {layer, inherited, local})
        EXPECT_TRUE(harken::studio::project_schema::IsNull(
            effective.definitions.at(toFieldGroupGuid(item->guid())).conversion.settingsRef));
    const auto deleted = authoredState();
    ASSERT_TRUE(manager().saveProject());
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(authoredState(), before);
    ASSERT_TRUE(undo().redo());
    EXPECT_EQ(authoredState(), deleted);
    ASSERT_TRUE(undo().undo());
    reopen();
    EXPECT_EQ(authoredState(), before);
}

TEST_F(ProjectPlatformCommand, TransactionRollbackPreservesAuthoredPropertiesAcrossScopes)
{
    auto& actions = ActionManager::instance();
    registerMixerActions(actions, nullptr, &manager(), nullptr);
    registerContainerActions(actions, &manager());
    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    const auto created = server.dispatchCommand("create_bus", {{"name", "TransactionBus"}});
    ASSERT_EQ(created.value("status"), "ok") << QJsonDocument(created).toJson().toStdString();
    auto* bus = manager().findItemByGuid(QUuid::fromString(
        created.value("result").toObject().value("id").toString()));
    auto* container = manager().createItem(nullptr, "TransactionContainer", ProjectItem::Type::Container);
    ASSERT_NE(bus, nullptr);
    ASSERT_NE(container, nullptr);
    const auto busLocator = PlayablePropertyAuthoringV1::definitionLocator(*bus);
    const auto containerLocator = PlayablePropertyAuthoringV1::definitionLocator(*container);
    ASSERT_TRUE(busLocator);
    ASSERT_TRUE(containerLocator);
    const auto platformId = project().platforms.front().id;
    const QJsonObject busPatch{{"volume", -9.0}, {"pitch", 240.0}, {"outputBusVolume", -12.0},
        {"pan", 0.5}, {"mute", true}, {"solo", true}};
    const QJsonObject containerPatch{{"volume", -15.0}, {"pitch", 360.0}};
    auto snapshot = [&] {
        return QJsonObject{{"authored", authoredState()},
            {"mute", manager().auditionOverlay().isMuted(bus->runtimeId())},
            {"solo", manager().auditionOverlay().isSoloed(bus->runtimeId())}};
    };
    for (int initial = 0; initial < 3; ++initial) {
        SCOPED_TRACE(initial);
        for (auto* item : {bus, container}) {
            const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*item);
            for (const auto* name : {"volume", "pitch", "outputBusVolume"}) {
                if (item == container && QString::fromLatin1(name) == "outputBusVolume") continue;
                const auto* field = PlayablePropertyAuthoringV1::fieldByName(QString::fromLatin1(name));
                ASSERT_NE(field, nullptr);
                ASSERT_TRUE(PlayablePropertyAuthoringV1::clearOverride(*item, *locator, field->id, std::nullopt));
                ASSERT_TRUE(PlayablePropertyAuthoringV1::clearOverride(*item, *locator, field->id, platformId));
                if (initial > 0)
                    ASSERT_TRUE(PlayablePropertyAuthoringV1::setOverride(*item, *locator, field->id, -3.0, std::nullopt));
                if (initial > 1)
                    ASSERT_TRUE(PlayablePropertyAuthoringV1::setOverride(*item, *locator, field->id, -6.0, platformId));
            }
        }
        const auto initialized = server.dispatchCommand("set_bus_properties", {
            {"id", bus->guid().toString(QUuid::WithoutBraces)}, {"pan", initial ? -0.25 : 0.0},
            {"mute", initial != 0}, {"solo", initial != 0}});
        ASSERT_EQ(initialized.value("status"), "ok") << QJsonDocument(initialized).toJson().toStdString();
        QVector<QJsonArray> cases;
        QJsonArray combined;
        QJsonObject allBusFields{{"id", bus->guid().toString(QUuid::WithoutBraces)}};
        for (auto it = busPatch.begin(); it != busPatch.end(); ++it) {
            const QJsonValue value = it.value().isBool() ? QJsonValue(initial == 0) : it.value();
            const QJsonObject request{{"cmd", "set_bus_properties"},
                {"args", QJsonObject{{"id", bus->guid().toString(QUuid::WithoutBraces)}, {it.key(), value}}}};
            cases.append(QJsonArray{request});
            allBusFields.insert(it.key(), value);
        }
        combined.append(QJsonObject{{"cmd", "set_bus_properties"}, {"args", allBusFields}});
        for (auto it = containerPatch.begin(); it != containerPatch.end(); ++it) {
            const QJsonObject request{{"cmd", "set_container_property"},
                {"args", QJsonObject{{"id", container->guid().toString(QUuid::WithoutBraces)},
                    {"property", it.key()}, {"value", it.value()}}}};
            cases.append(QJsonArray{request});
            combined.append(request);
        }
        cases.append(combined);
        for (const auto& requests : cases) {
            SCOPED_TRACE(QJsonDocument(requests).toJson(QJsonDocument::Compact).toStdString());
            const auto before = snapshot();
            QJsonArray failing = requests;
            failing.append(QJsonObject{{"cmd", "set_container_property"},
                {"args", QJsonObject{{"id", container->guid().toString(QUuid::WithoutBraces)},
                    {"property", "spatializationMix"}, {"value", 0.5}}}});
            const auto rejected = server.dispatchCommand("batch", {{"commands", failing}, {"label", "reject"}});
            ASSERT_EQ(rejected.value("status"), "error") << QJsonDocument(rejected).toJson().toStdString();
            EXPECT_EQ(snapshot(), before);
            const auto applied = server.dispatchCommand("batch", {{"commands", requests}, {"label", "apply"}});
            ASSERT_EQ(applied.value("status"), "ok") << QJsonDocument(applied).toJson().toStdString();
            EXPECT_NE(snapshot(), before);
            const auto undone = server.dispatchCommand("undo", {});
            ASSERT_EQ(undone.value("status"), "ok") << QJsonDocument(undone).toJson().toStdString();
            EXPECT_EQ(snapshot(), before);
        }
    }
    const QJsonObject unavailable{{"spatializationMix", 0.5}, {"attenuationDistanceScaling", 2.0}, {"is3DEnabled", true}};
    for (auto it = unavailable.begin(); it != unavailable.end(); ++it) {
        const QJsonObject args{{"id", container->guid().toString(QUuid::WithoutBraces)},
            {"property", it.key()}, {"value", it.value()}};
        const auto before = snapshot();
        EXPECT_EQ(server.dispatchCommand("set_container_property", args).value("status"), "error");
        EXPECT_EQ(server.dispatchCommand("batch", {{"commands", QJsonArray{
            QJsonObject{{"cmd", "set_container_property"}, {"args", args}}}}}).value("status"), "error");
        EXPECT_EQ(snapshot(), before);
    }
}

TEST_F(ProjectPlatformCommand, PackExportSettingsReadbackRoundTripsAndFollowsUndo)
{
    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    ASSERT_TRUE(manager().saveProject());
    ASSERT_FALSE(manager().hasUnsavedChanges());

    const auto readSettings = [&]() -> QJsonObject {
        const auto resp = server.dispatchCommand("get_pack_export_settings", {});
        EXPECT_EQ(resp.value("status"), "ok") << QJsonDocument(resp).toJson().toStdString();
        return resp.value("result").toObject();
    };
    const auto writeSetting = [&](const QString& cmd, const QJsonObject& args) {
        const auto resp = server.dispatchCommand(cmd, args);
        ASSERT_EQ(resp.value("status"), "ok") << cmd.toStdString() << ": "
            << QJsonDocument(resp).toJson().toStdString();
    };

    const QJsonObject initial = readSettings();
    EXPECT_EQ(initial.value("auto_clean_redundant_exports"), true);
    EXPECT_EQ(initial.value("project_data_export"), false);
    EXPECT_EQ(initial.value("pack_metadata_export"), false);
    const QJsonObject initialWaveform = initial.value("waveform_export").toObject();
    EXPECT_EQ(initialWaveform.value("enabled"), false);
    EXPECT_EQ(initialWaveform.value("path"), QString());
    EXPECT_EQ(initialWaveform.value("root"),
              PathUtils::waveformBuildOutputRoot(project().projectPath, QString()));

    // Round-trip every read value back into its setter: must be a no-op with zero undo entries.
    writeSetting("set_build_auto_clean_redundant_exports",
                 {{"enabled", initial.value("auto_clean_redundant_exports")}});
    writeSetting("set_build_project_data_export",
                 {{"enabled", initial.value("project_data_export")}});
    writeSetting("set_build_pack_metadata_export",
                 {{"enabled", initial.value("pack_metadata_export")}});
    writeSetting("set_build_waveform_settings",
                 {{"enabled", initialWaveform.value("enabled")},
                  {"path", initialWaveform.value("path")}});
    EXPECT_EQ(undo().undoStack()->count(), 0);
    EXPECT_FALSE(manager().hasUnsavedChanges());
    EXPECT_EQ(readSettings(), initial);

    // Modify every publish setting, verify readback and round-trip idempotence.
    writeSetting("set_build_auto_clean_redundant_exports", {{"enabled", false}});
    writeSetting("set_build_project_data_export", {{"enabled", true}});
    writeSetting("set_build_pack_metadata_export", {{"enabled", true}});
    writeSetting("set_build_waveform_settings", {{"enabled", true}, {"path", "CustomWaveforms"}});
    EXPECT_EQ(undo().undoStack()->count(), 4);

    const QJsonObject updated = readSettings();
    EXPECT_EQ(updated.value("auto_clean_redundant_exports"), false);
    EXPECT_EQ(updated.value("project_data_export"), true);
    EXPECT_EQ(updated.value("pack_metadata_export"), true);
    const QJsonObject updatedWaveform = updated.value("waveform_export").toObject();
    EXPECT_EQ(updatedWaveform.value("enabled"), true);
    EXPECT_EQ(updatedWaveform.value("path"), QStringLiteral("CustomWaveforms"));
    EXPECT_EQ(updatedWaveform.value("root"),
              PathUtils::waveformBuildOutputRoot(project().projectPath, QStringLiteral("CustomWaveforms")));

    writeSetting("set_build_auto_clean_redundant_exports",
                 {{"enabled", updated.value("auto_clean_redundant_exports")}});
    writeSetting("set_build_project_data_export",
                 {{"enabled", updated.value("project_data_export")}});
    writeSetting("set_build_pack_metadata_export",
                 {{"enabled", updated.value("pack_metadata_export")}});
    writeSetting("set_build_waveform_settings",
                 {{"enabled", updatedWaveform.value("enabled")},
                  {"path", updatedWaveform.value("path")}});
    EXPECT_EQ(undo().undoStack()->count(), 4);
    EXPECT_EQ(readSettings(), updated);

    // Undo each modification and verify readback returns to original values.
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(readSettings().value("waveform_export").toObject(), initialWaveform);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(readSettings().value("pack_metadata_export"), false);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(readSettings().value("project_data_export"), false);
    ASSERT_TRUE(undo().undo());
    EXPECT_EQ(readSettings(), initial);
    EXPECT_FALSE(manager().hasUnsavedChanges());
}

TEST_F(ProjectPlatformCommand, PackExportSelectionReadbackRoundTripsWithoutRevisionChangeAndIsolatesUsers)
{
    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);

    const auto createMobile = server.dispatchCommand("create_project_platform",
        {{"name", "Mobile"}, {"base_platform", "Android"}});
    ASSERT_EQ(createMobile.value("status"), "ok");
    const QString winId = Platforms::idString(project().platforms.at(0).id);
    const QString mobileId = createMobile.value("result").toObject().value("platform_id").toString();
    ASSERT_FALSE(mobileId.isEmpty());

    ASSERT_EQ(server.dispatchCommand("set_project_languages",
        {{"languages", QJsonArray{"en_US", "ja_JP"}}}).value("status"), "ok");

    auto* actionA = manager().createItem(nullptr, "PlayA", ProjectItem::Type::Action);
    auto* actionB = manager().createItem(nullptr, "PlayB", ProjectItem::Type::Action);
    auto* actionC = manager().createItem(nullptr, "PlayC", ProjectItem::Type::Action);
    auto* sound = manager().createItem(nullptr, "Voice", ProjectItem::Type::Sound);
    ASSERT_NE(actionA, nullptr);
    ASSERT_NE(actionB, nullptr);
    ASSERT_NE(actionC, nullptr);
    ASSERT_NE(sound, nullptr);
    const QString actionAId = actionA->guid().toString(QUuid::WithoutBraces).toLower();
    const QString actionBId = actionB->guid().toString(QUuid::WithoutBraces).toLower();
    const QString actionCId = actionC->guid().toString(QUuid::WithoutBraces).toLower();
    const auto actionCRuntimeId = actionC->runtimeId();
    ASSERT_TRUE(manager().saveProject());
    undo().clear();
    ASSERT_FALSE(manager().hasUnsavedChanges());

    const auto readSelection = [&](const QJsonObject& args = {}) -> QJsonObject {
        const auto resp = server.dispatchCommand("get_pack_export_selection", args);
        EXPECT_EQ(resp.value("status"), "ok") << QJsonDocument(resp).toJson().toStdString();
        return resp.value("result").toObject();
    };

    // Initial selection: no explicit action targeting; ids query returns defaults with explicit=false.
    const QJsonObject initial = readSelection();
    EXPECT_EQ(initial.value("current_platform_id"), winId);
    EXPECT_EQ(initial.value("action_targeting").toArray().size(), 0);

    const QJsonObject initialByIds = readSelection({{"ids", QJsonArray{"Action:PlayA", actionBId}}});
    const QJsonArray initialRows = initialByIds.value("action_targeting").toArray();
    ASSERT_EQ(initialRows.size(), 2);
    EXPECT_EQ(initialRows.at(0).toObject(), (QJsonObject{
        {"id", actionAId}, {"all_platforms", true}, {"platform_ids", QJsonArray{}}, {"explicit", false}}));
    EXPECT_EQ(initialRows.at(1).toObject(), (QJsonObject{
        {"id", actionBId}, {"all_platforms", true}, {"platform_ids", QJsonArray{}}, {"explicit", false}}));

    // Reject non-Action references in ids.
    EXPECT_EQ(server.dispatchCommand("get_pack_export_selection",
        {{"ids", QJsonArray{sound->guid().toString(QUuid::WithoutBraces)}}}).value("code"),
        "INVALID_ARGUMENTS");

    // Mutate personal selection: must not bump revision token, appear in get_changes, or dirty project.
    const QString revBefore = revisionToken(&project());
    ASSERT_EQ(server.dispatchCommand("set_pack_export_current_platform",
        {{"platform_id", mobileId}}).value("status"), "ok");
    ASSERT_EQ(server.dispatchCommand("set_pack_export_selected_platforms",
        {{"platform_ids", QJsonArray{mobileId}}}).value("status"), "ok");
    ASSERT_EQ(server.dispatchCommand("set_action_pack_targeting",
        {{"id", "Action:PlayA"}, {"all_platforms", false}, {"platform_ids", QJsonArray{winId}}}).value("status"), "ok");
    ASSERT_EQ(server.dispatchCommand("set_action_pack_targeting",
        {{"id", "Action:PlayA"}, {"all_platforms", false}, {"platform_ids", QJsonArray{mobileId}},
         {"language", "en_US"}}).value("status"), "ok");
    ASSERT_EQ(server.dispatchCommand("set_action_pack_targeting",
        {{"id", actionBId}, {"all_platforms", false}, {"platform_ids", QJsonArray{mobileId}},
         {"language", "en_US"}}).value("status"), "ok");

    EXPECT_EQ(revisionToken(&project()), revBefore);
    EXPECT_FALSE(manager().hasUnsavedChanges());
    const QJsonObject changes = server.dispatchCommand("get_changes", {{"revision", revBefore}}).value("result").toObject();
    EXPECT_TRUE(changes.value("complete").toBool());
    EXPECT_FALSE(changes.value("project").toBool());
    EXPECT_FALSE(changes.value("folders").toBool());
    EXPECT_TRUE(changes.value("created").toArray().isEmpty());
    EXPECT_TRUE(changes.value("removed").toArray().isEmpty());
    EXPECT_TRUE(changes.value("moved").toArray().isEmpty());
    EXPECT_TRUE(changes.value("renamed").toArray().isEmpty());
    EXPECT_TRUE(changes.value("touched").toArray().isEmpty());

    // Without ids: only explicitly targeted Actions (PlayA global + en_US, PlayB en_US) are returned.
    const QJsonObject explicitOnly = readSelection();
    EXPECT_EQ(explicitOnly.value("current_platform_id"), mobileId);
    EXPECT_EQ(explicitOnly.value("selected_platform_ids").toArray(), QJsonArray{mobileId});
    const QJsonArray explicitRows = explicitOnly.value("action_targeting").toArray();
    ASSERT_EQ(explicitRows.size(), 3);
    EXPECT_EQ(explicitRows.at(0).toObject(), (QJsonObject{
        {"id", actionAId}, {"all_platforms", false}, {"platform_ids", QJsonArray{winId}}, {"explicit", true}}));
    EXPECT_EQ(explicitRows.at(1).toObject(), (QJsonObject{
        {"id", actionAId}, {"all_platforms", false}, {"platform_ids", QJsonArray{mobileId}},
        {"language", "en_US"}, {"explicit", true}}));
    EXPECT_EQ(explicitRows.at(2).toObject(), (QJsonObject{
        {"id", actionBId}, {"all_platforms", false}, {"platform_ids", QJsonArray{mobileId}},
        {"language", "en_US"}, {"explicit", true}}));

    // With ids including unset Action PlayC: PlayC returns default with explicit=false.
    const QJsonObject withIds = readSelection({{"ids", QJsonArray{actionAId, actionBId, "Action:PlayC"}}});
    const QJsonArray withIdsRows = withIds.value("action_targeting").toArray();
    ASSERT_EQ(withIdsRows.size(), 4);
    EXPECT_EQ(withIdsRows.at(0).toObject(), explicitRows.at(0).toObject());
    EXPECT_EQ(withIdsRows.at(1).toObject(), explicitRows.at(1).toObject());
    EXPECT_EQ(withIdsRows.at(2).toObject(), explicitRows.at(2).toObject());
    EXPECT_EQ(withIdsRows.at(3).toObject(), (QJsonObject{
        {"id", actionCId}, {"all_platforms", true}, {"platform_ids", QJsonArray{}}, {"explicit", false}}));

    // Round-trip contract: writing back just the global row of PlayA must preserve PlayA's en_US override,
    // and feeding every read value back into its setter produces zero state or order change.
    const PackExportSelection selectionBeforeRoundTrip = manager().packExportSelection();
    {
        QJsonObject globalOnlyArgs = withIdsRows.at(0).toObject();
        globalOnlyArgs.remove(QStringLiteral("explicit"));
        ASSERT_EQ(server.dispatchCommand("set_action_pack_targeting", globalOnlyArgs).value("status"), "ok");
        EXPECT_EQ(manager().packExportSelection(), selectionBeforeRoundTrip);
    }
    ASSERT_EQ(server.dispatchCommand("set_pack_export_current_platform",
        {{"platform_id", withIds.value("current_platform_id")}}).value("status"), "ok");
    ASSERT_EQ(server.dispatchCommand("set_pack_export_selected_platforms",
        {{"platform_ids", withIds.value("selected_platform_ids")}}).value("status"), "ok");
    for (const QJsonValue& rowVal : withIdsRows) {
        QJsonObject args = rowVal.toObject();
        args.remove(QStringLiteral("explicit"));
        ASSERT_EQ(server.dispatchCommand("set_action_pack_targeting", args).value("status"), "ok");
    }
    EXPECT_EQ(manager().packExportSelection(), selectionBeforeRoundTrip);
    EXPECT_EQ(readSelection(), explicitOnly);

    // Persists across close & reopen.
    const QString projectPath = project().projectPath;
    const QString projectRoot = QFileInfo(projectPath).absolutePath();
    reopen();
    EXPECT_EQ(readSelection(), explicitOnly);

    // Swapping .user/pack-export-selection.json simulates another team member's personal selection.
    ASSERT_TRUE(manager().closeProject());
    const QJsonObject otherMemberSelection{
        {QStringLiteral("currentPlatformId"), winId},
        {QStringLiteral("selectedPlatformIds"), QJsonArray{winId, mobileId}},
        {QStringLiteral("actionTargeting"), QJsonArray{
            ActionPackTargeting{actionCRuntimeId, false, {mobileId}, std::nullopt}.toJson()
        }}
    };
    ASSERT_TRUE(ProjectUserData::write(projectRoot, QLatin1String(ProjectUserData::kPackExportSelection),
                                       otherMemberSelection));
    auto prepared = ProjectManager::prepareProject(projectPath);
    ASSERT_NE(prepared.project, nullptr) << prepared.error.toStdString();
    ASSERT_TRUE(manager().commitPreparedProject(std::move(prepared)));

    const QJsonObject otherRead = readSelection();
    EXPECT_EQ(otherRead.value("current_platform_id"), winId);
    EXPECT_EQ(otherRead.value("selected_platform_ids").toArray(), (QJsonArray{winId, mobileId}));
    const QJsonArray otherRows = otherRead.value("action_targeting").toArray();
    ASSERT_EQ(otherRows.size(), 1);
    EXPECT_EQ(otherRows.at(0).toObject(), (QJsonObject{
        {"id", actionCId}, {"all_platforms", false}, {"platform_ids", QJsonArray{mobileId}}, {"explicit", true}}));
}

TEST_F(ProjectPlatformCommand, ProjectLevelChangesKeepItemSaveStateCacheAccurate)
{
    auto& actions = ActionManager::instance();
    const auto createMobile = actions.execute("create_project_platform",
        {{"name", "Mobile"}, {"base_platform", "Android"}}, ActionSource::IPC);
    ASSERT_TRUE(createMobile.success) << createMobile.errorMessage.toStdString();
    const QUuid mobileGuid(createMobile.data.value("platform_id").toString());
    ASSERT_FALSE(mobileGuid.isNull());

    auto* layer = manager().createItem(nullptr, "LayerA", ProjectItem::Type::Layer);
    auto* untouched = manager().createItem(nullptr, "LayerB", ProjectItem::Type::Layer);
    ASSERT_NE(layer, nullptr);
    ASSERT_NE(untouched, nullptr);
    const QString layerGuid = layer->guid().toString(QUuid::WithoutBraces);
    const QString mobileScope = Platforms::idString(mobileGuid);
    const auto setOverride = actions.execute("set_field_group_field", {
        {"definition_id", layerGuid}, {"group", "output"},
        {"platform_ids", QJsonArray{mobileScope}}, {"field", "outputBusVolume"}, {"value", -6.0}
    }, ActionSource::IPC);
    ASSERT_TRUE(setOverride.success) << setOverride.errorMessage.toStdString();
    ASSERT_TRUE(manager().saveProject());
    undo().clear();
    ASSERT_FALSE(manager().hasUnsavedChanges());
    EXPECT_FALSE(manager().isItemDirty(*layer));
    EXPECT_FALSE(manager().isItemDirty(*untouched));

    // Pure project-level edits mark the project unsaved without falsely dirtying objects.
    ASSERT_TRUE(actions.execute("set_pack_build_output_dir", {{"path", "OutPacks"}}, ActionSource::IPC).success);
    EXPECT_TRUE(manager().hasUnsavedChanges());
    EXPECT_FALSE(manager().isItemDirty(*layer));
    EXPECT_FALSE(manager().isItemDirty(*untouched));

    ASSERT_TRUE(actions.execute("set_project_languages", {{"languages", QJsonArray{"en_US"}}}, ActionSource::IPC).success);
    EXPECT_TRUE(manager().hasUnsavedChanges());
    EXPECT_FALSE(manager().isItemDirty(*layer));

    ASSERT_TRUE(actions.execute("rename_project_platform",
        {{"platform_id", Platforms::idString(mobileGuid)}, {"name", "Handheld"}}, ActionSource::IPC).success);
    EXPECT_TRUE(manager().hasUnsavedChanges());
    EXPECT_FALSE(manager().isItemDirty(*layer));

    // Deleting a platform that cleans an item's platform override still marks that item dirty.
    ASSERT_TRUE(actions.execute("delete_project_platform",
        {{"platform_id", Platforms::idString(mobileGuid)}}, ActionSource::IPC).success);
    EXPECT_TRUE(manager().hasUnsavedChanges());
    EXPECT_TRUE(manager().isItemDirty(*layer));
    EXPECT_FALSE(manager().isItemDirty(*untouched));

    // Undoing back through all project-level edits restores clean item and project states.
    ASSERT_TRUE(undo().undo());
    EXPECT_FALSE(manager().isItemDirty(*layer));
    EXPECT_TRUE(manager().hasUnsavedChanges());
    ASSERT_TRUE(undo().undo());
    ASSERT_TRUE(undo().undo());
    ASSERT_TRUE(undo().undo());
    EXPECT_FALSE(manager().isItemDirty(*layer));
    EXPECT_FALSE(manager().isItemDirty(*untouched));
    EXPECT_FALSE(manager().hasUnsavedChanges());
}

}
