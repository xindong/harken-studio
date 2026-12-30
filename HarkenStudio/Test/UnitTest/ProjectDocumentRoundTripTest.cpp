#include "UnitTest/StudioObjectIdTestSupport.h"
#include "Core/BindingSemantics.h"
#include "Core/ActionManager.h"
#include "Core/ActionStepEditing.h"
#include "Core/EffectChainSemantics.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/Components/VBus.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VSegment.h"
#include "Core/ObjectRegistry.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectSerializer.h"
#include "Core/ProjectTypes.h"
#include "Core/UndoCommands.h"
#include "Support/ProjectDocumentTestUtils.h"
#include <harken_buildinfo.h>

#include <gtest/gtest.h>

#include <QApplication>
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <random>
#include <utility>

namespace {

using namespace harken::studio;

QByteArray readFile(const QString& path)
{
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << path.toStdString();
    return file.readAll();
}

QJsonObject readObject(const QString& path)
{
    const QJsonDocument document = QJsonDocument::fromJson(readFile(path));
    EXPECT_TRUE(document.isObject()) << path.toStdString();
    return document.object();
}

void writeObject(const QString& path, const QJsonObject& object)
{
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    ASSERT_EQ(file.write(bytes), bytes.size());
}

QMap<QString, QString> documentPathsById(const QString& projectDirectory)
{
    QMap<QString, QString> paths;
    QDirIterator files(projectDirectory,
                       QStringList{QStringLiteral("*.hsp"), QStringLiteral("*.vp")},
                       QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString id = HarkenTest::projectHeader(readObject(path))
                               .value(QStringLiteral("id")).toString();
        EXPECT_FALSE(id.isEmpty()) << path.toStdString();
        EXPECT_FALSE(paths.contains(id)) << id.toStdString();
        paths.insert(id, path);
    }
    return paths;
}

QJsonObject extensionMetadata(const QString& id)
{
    return {
        {QStringLiteral("futureAuthorNotes"), QJsonObject{
            {QStringLiteral("blob"), QString(4096, QLatin1Char('a'))},
            {QStringLiteral("document"), id},
            {QStringLiteral("values"), QJsonArray{
                QJsonValue::Null, true, QJsonValue(qint64(9007199254740993LL)),
                -2.5, QStringLiteral("Unedited metadata"), QJsonObject{}, QJsonArray{},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("Piece")},
                    {QStringLiteral("pieceTime"), QStringLiteral("piecetimeline")}},
            }},
        }},
    };
}

ProjectItem* findItem(ProjectData& project, const QUuid& guid)
{
    const auto find = [&](auto&& self, ProjectItem* item) -> ProjectItem* {
        if (!item) return nullptr;
        if (item->guid() == guid) return item;
        for (const auto& child : item->children())
            if (ProjectItem* found = self(self, child.get())) return found;
        return nullptr;
    };
    for (const ProjectFileBinding* binding : project.allFileBindings())
        if (ProjectItem* item = find(find, binding->rootItem.get())) return item;
    return nullptr;
}

TEST(ProjectDocumentModuleData, KnownBindingAndEffectEditsPreserveRawModuleFields)
{
    const QJsonObject futureData = extensionMetadata(QStringLiteral("module"));
    ParameterBindingDef binding = BindingSemantics::defaultBinding(
        BindingSemantics::volumeAddress(), QUuid::createUuid());
    binding.guid = harken::studio::authoringUuid(harkentest::StudioObjectId(41));
    binding.address.path = BindingPath{3};
    QJsonObject bindingJson = binding.toJson().toObject();
    QJsonObject address = bindingJson.value(QStringLiteral("address")).toObject();
    address.insert(QStringLiteral("futureAddressData"), futureData);
    bindingJson.insert(QStringLiteral("address"), address);
    ParameterBindingDef loadedBinding = ParameterBindingDef::fromJson(bindingJson);
    ASSERT_TRUE(loadedBinding.typed);
    loadedBinding.outputMax = 12.0f;
    loadedBinding.address.path.reset();
    const QJsonObject savedBinding = loadedBinding.toJson().toObject();
    const QJsonObject savedAddress = savedBinding.value(QStringLiteral("address")).toObject();
    EXPECT_EQ(savedAddress.value(QStringLiteral("futureAddressData")), futureData);
    const ParameterBindingDef reopenedBinding = ParameterBindingDef::fromJson(savedBinding);
    ASSERT_TRUE(reopenedBinding.typed);
    EXPECT_EQ(reopenedBinding.addressExtensions.value(QStringLiteral("futureAddressData")),
              futureData);

    const QJsonObject effectJson{
        {QStringLiteral("guid"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("effectGuid"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("bypass"), true},
        {QStringLiteral("futureEffectData"), futureData},
    };
    EffectEntry effect = EffectEntry::fromJson(effectJson);
    ASSERT_TRUE(effect.typed);
    effect.bypass = false;
    const QJsonObject savedEffect = effect.toJson().toObject();
    EXPECT_EQ(savedEffect.value(QStringLiteral("futureEffectData")), futureData);
    const EffectEntry reopenedEffect = EffectEntry::fromJson(savedEffect);
    ASSERT_TRUE(reopenedEffect.typed);
    EXPECT_EQ(reopenedEffect.extensions.value(QStringLiteral("futureEffectData")),
              futureData);
}

class ProjectDocumentRoundTripTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        if (!qApp) {
            static int argc = 1;
            static char executable[] = "harken_studio_tests";
            static char* argv[] = {executable, nullptr};
            static QApplication app(argc, argv);
        }
        ASSERT_TRUE(directory_.isValid());
        auto& manager = ProjectManager::instance();
        ProjectConfig config;
        config.name = QStringLiteral("MetadataRoundTrip");
        config.location = directory_.path();
        ASSERT_TRUE(manager.createProject(config));
        auto* layer = manager.createItem(
            nullptr, QStringLiteral("Main"), ProjectItem::Type::Layer);
        ASSERT_NE(layer, nullptr);
        auto* childLayer = manager.createItem(
            layer, QStringLiteral("Nested"), ProjectItem::Type::Layer);
        ASSERT_NE(childLayer, nullptr);
        ASSERT_NE(manager.createItem(childLayer, QStringLiteral("Tone"),
                                     ProjectItem::Type::Sound), nullptr);
        auto* segment = manager.createItem(layer, QStringLiteral("Piece"),
                                           ProjectItem::Type::Segment);
        ASSERT_NE(segment, nullptr);
        segmentGuid_ = segment->guid();
        ASSERT_NE(manager.createItem(segment, QStringLiteral("Timeline"),
                                     ProjectItem::Type::Track), nullptr);
        segment->comp<VSegment>()->markers.items.push_back(
            {QUuid::createUuid(), MarkerKind::Custom, QStringLiteral("pieceTime"), 1000000});
        auto* container = manager.createItem(layer, QStringLiteral("Choice"), ProjectItem::Type::Container);
        ASSERT_NE(container, nullptr);
        for (const auto& name : {QStringLiteral("First"), QStringLiteral("Second")})
            ASSERT_NE(manager.createItem(container, name, ProjectItem::Type::Sound), nullptr);
        containerGuid_ = container->guid();
        for (const auto& [name, type] : {
                 std::pair{QStringLiteral("Trigger"), ProjectItem::Type::Action},
                 std::pair{QStringLiteral("Space"), ProjectItem::Type::Attenuation},
                 std::pair{QStringLiteral("Intensity"), ProjectItem::Type::Variable},
             }) {
            auto* item = manager.createItem(nullptr, name, type);
            ASSERT_NE(item, nullptr);
        }
        ASSERT_NE(manager.createItem(nullptr, QStringLiteral("Limiter"),
                                     ProjectItem::Type::Effect), nullptr);
        auto* bus = manager.createItem(manager.getMasterBusItem(),
                                       QStringLiteral("Music"), ProjectItem::Type::Bus);
        ASSERT_NE(bus, nullptr);
        bus->comp<VBus>()->pan = 0.25f;
        bus->comp<VBus>()->channelConfig = 2;
        bus->comp<VBus>()->listenerRelativeRouting = true;
        ASSERT_TRUE(manager.saveProject());
        projectPath_ = manager.currentProject()->projectPath;
        projectDirectory_ = QFileInfo(projectPath_).absolutePath();
        ASSERT_TRUE(manager.closeProject());

        QDirIterator documents(projectDirectory_,
                                {QStringLiteral("*.hsp"), QStringLiteral("*.vp")},
                                QDir::Files, QDirIterator::Subdirectories);
        while (documents.hasNext()) {
            const QString path = documents.next();
            QJsonObject document = readObject(path);
            QJsonObject header = HarkenTest::projectHeader(document);
            const QString id = header.value(QStringLiteral("id")).toString();
            const QJsonObject metadata = extensionMetadata(id);
            header.insert(QStringLiteral("futureHeaderMetadata"), metadata);
            document.insert(QStringLiteral("harkenDocument"), header);
            writeObject(path, document);
            documentsById_.insert(id, document);
            pathsById_.insert(id, path);
        }
        ASSERT_FALSE(documentsById_.isEmpty());
    }

    void TearDown() override
    {
        ProjectManager::instance().closeProject();
    }

    void expectModelMetadata(ProjectData& project)
    {
        for (auto it = documentsById_.cbegin(); it != documentsById_.cend(); ++it) {
            const QJsonObject expectedHeader = HarkenTest::projectHeader(it.value());
            QJsonObject header;
            if (expectedHeader.value(QStringLiteral("type"))
                == QStringLiteral("project.root")) {
                header = project.documentHeader;
            } else {
                ProjectItem* item = findItem(project, QUuid::fromString(it.key()));
                ASSERT_NE(item, nullptr) << it.key().toStdString();
                header = item->documentHeader;
                if (const auto* bus = item->comp<VBus>())
                    EXPECT_EQ(bus->toJson(), HarkenTest::projectContent(it.value())
                        .value(QStringLiteral("components")).toObject().value(QStringLiteral("bus")).toObject());
            }
            EXPECT_EQ(header.value(QStringLiteral("futureHeaderMetadata")),
                      expectedHeader.value(QStringLiteral("futureHeaderMetadata")));
        }
    }

    QMap<QString, QByteArray> savedDocumentContent()
    {
        QMap<QString, QByteArray> result;
        const auto paths = documentPathsById(projectDirectory_);
        for (auto it = paths.cbegin(); it != paths.cend(); ++it)
            result.insert(it.value(), readFile(it.value()));
        return result;
    }

    QTemporaryDir directory_;
    QString projectPath_;
    QString projectDirectory_;
    QUuid segmentGuid_;
    QUuid containerGuid_;
    QMap<QString, QJsonObject> documentsById_;
    QMap<QString, QString> pathsById_;
};

TEST_F(ProjectDocumentRoundTripTest, AllDocumentMetadataSurvivesEditingSavingAndReopening)
{
    auto& manager = ProjectManager::instance();
    auto& actions = ActionManager::instance();
    actions.clearAllForTesting();
    const auto cleanup = qScopeGuard([&] {
        UndoRedoManager::instance().clearHistory();
        actions.clearAllForTesting();
    });
    registerProjectPlatformActions(actions, &manager);
    ASSERT_TRUE(manager.loadProject(projectPath_));
    ProjectData& project = *manager.currentProject();
    expectModelMetadata(project);
    for (auto it = pathsById_.cbegin(); it != pathsById_.cend(); ++it)
        EXPECT_EQ(readObject(it.value()), documentsById_.value(it.key()));

    project.name = QStringLiteral("Edited by the baseline reader");
    project.sampleRate = 44100;
    project.channelConfig = AudioChannelConfig::Surround_5_1;
    QJsonArray editedPlatforms;
    for (const auto& platform : project.platforms) {
        if (platform.basePlatform == BasePlatform::Windows || platform.basePlatform == BasePlatform::Android)
            editedPlatforms.append(platform.toJson());
    }
    ASSERT_EQ(editedPlatforms.size(), 2);
    const auto platformEdit = actions.execute(QStringLiteral("apply_project_platforms"), {
        {QStringLiteral("expected_platforms"), ProjectPlatformSemantics::platformsToJson(project.platforms)},
        {QStringLiteral("platforms"), editedPlatforms}});
    ASSERT_TRUE(platformEdit.success) << platformEdit.errorMessage.toStdString();
    ASSERT_TRUE(manager.addProjectLanguage(QStringLiteral("English")));
    ASSERT_TRUE(manager.addProjectLanguage(QStringLiteral("Japanese")));
    for (auto it = documentsById_.cbegin(); it != documentsById_.cend(); ++it) {
        const QJsonObject header = HarkenTest::projectHeader(it.value());
        if (header.value(QStringLiteral("type")) == QStringLiteral("project.root"))
            continue;
        ProjectItem* item = findItem(project, QUuid::fromString(it.key()));
        ASSERT_NE(item, nullptr);
        if (item == manager.getMasterBusItem()) continue;
        const QString name = QStringLiteral("Edited_") + item->name();
        ASSERT_TRUE(manager.renameItem(item, name));
    }
    ASSERT_TRUE(manager.saveProject());
    expectModelMetadata(project);
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    ProjectData& reopened = *manager.currentProject();
    expectModelMetadata(reopened);
    EXPECT_EQ(reopened.sampleRate, 44100);
    EXPECT_EQ(reopened.channelConfig, AudioChannelConfig::Surround_5_1);
    EXPECT_EQ(ProjectPlatformSemantics::platformsToJson(reopened.platforms),
              editedPlatforms);
    EXPECT_EQ(reopened.projectLanguages, (QStringList{"English", "Japanese"}));
    const auto savedPaths = documentPathsById(projectDirectory_);
    EXPECT_EQ(savedPaths.keys(), documentsById_.keys());
    for (auto it = savedPaths.cbegin(); it != savedPaths.cend(); ++it) {
        const QJsonObject document = readObject(it.value());
        const QJsonObject header = HarkenTest::projectHeader(document);
        EXPECT_EQ(header.value(QStringLiteral("futureHeaderMetadata")),
                  HarkenTest::projectHeader(documentsById_.value(it.key()))
                      .value(QStringLiteral("futureHeaderMetadata")));
    }
    ASSERT_TRUE(manager.removeProjectLanguage(QStringLiteral("English")));
    ASSERT_TRUE(manager.removeProjectLanguage(QStringLiteral("Japanese")));
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    EXPECT_TRUE(manager.currentProject()->projectLanguages.isEmpty());
}

TEST_F(ProjectDocumentRoundTripTest, RetiredFieldsAreDroppedWithoutLosingAuthoredContent)
{
    auto& manager = ProjectManager::instance();
    QMap<QString, QByteArray> beforeOpen;
    QMap<QString, QJsonObject> expectedProperties;
    const auto platforms = HarkenTest::projectContent(readObject(projectPath_))
        .value(QStringLiteral("deployPlatforms")).toArray();
    ASSERT_FALSE(platforms.isEmpty());
    const auto platformId = platforms.first().toObject().value(QStringLiteral("id"));
    ASSERT_TRUE(platformId.isString());
    for (auto it = documentsById_.cbegin(); it != documentsById_.cend(); ++it) {
        auto document = it.value();
        auto content = HarkenTest::projectContent(document);
        auto components = content.value(QStringLiteral("components")).toObject();
        if (content.value(QStringLiteral("playableProperties")).isObject()) {
            auto properties = content.value(QStringLiteral("playableProperties")).toObject();
            ASSERT_TRUE(properties.value(QStringLiteral("platformOverrides")).toArray().isEmpty());
            QJsonObject overlay{{QStringLiteral("platformId"), platformId},
                {QStringLiteral("presence"), QStringLiteral("0000000000000001")},
                {QStringLiteral("volume"), -3.0}};
            properties.insert(QStringLiteral("platformOverrides"), QJsonArray{overlay});
            expectedProperties.insert(it.key(), properties);
            bool validPresence = false;
            const auto presence = properties.value(QStringLiteral("presence")).toString()
                .toULongLong(&validPresence, 16);
            ASSERT_TRUE(validPresence);
            properties.insert(QStringLiteral("presence"),
                QStringLiteral("%1").arg(presence | 4, 16, 16, QLatin1Char('0')));
            properties.insert(QStringLiteral("makeUpGain"), 6.0);
            overlay.insert(QStringLiteral("presence"), QStringLiteral("0000000000000005"));
            overlay.insert(QStringLiteral("makeUpGain"), -12.0);
            properties.insert(QStringLiteral("platformOverrides"), QJsonArray{overlay});
            content.insert(QStringLiteral("playableProperties"), properties);
            auto mix = components.value(QStringLiteral("mixnode")).toObject();
            mix.insert(QStringLiteral("makeUpGain"), 9.0);
            components.insert(QStringLiteral("mixnode"), mix);
        }
        if (content.value(QStringLiteral("type")) == QStringLiteral("Segment")) {
            content.insert(QStringLiteral("type"), QStringLiteral("Piece"));
            auto timeline = components.take(QStringLiteral("segmenttimeline")).toObject();
            timeline.insert(QStringLiteral("pieceTime"), timeline.take(QStringLiteral("segmentTime")));
            components.insert(QStringLiteral("piecetimeline"), timeline);
        }
        if (!components.isEmpty()) content.insert(QStringLiteral("components"), components);
        document.insert(QStringLiteral("content"), content);
        const QString path = pathsById_.value(it.key());
        writeObject(path, document);
        beforeOpen.insert(path, readFile(path));
    }
    QString error;
    ASSERT_TRUE(manager.loadProject(projectPath_, false, &error)) << error.toStdString();
    UndoRedoManager::instance().clearHistory();
    expectModelMetadata(*manager.currentProject());
    auto* segment = manager.findItemByGuid(segmentGuid_);
    ASSERT_NE(segment, nullptr);
    EXPECT_EQ(segment->type, ProjectItem::Type::Segment);
    EXPECT_EQ(segment->name(), QStringLiteral("Piece"));
    ASSERT_NE(segment->comp<VSegment>(), nullptr);
    const auto& markers = segment->comp<VSegment>()->markers;
    const auto custom = std::find_if(markers.items.begin(), markers.items.end(),
        [](const Marker& marker) { return marker.kind == MarkerKind::Custom; });
    ASSERT_NE(custom, markers.items.end());
    EXPECT_EQ(custom->name, QStringLiteral("pieceTime"));
    for (auto it = beforeOpen.cbegin(); it != beforeOpen.cend(); ++it)
        EXPECT_EQ(readFile(it.key()), it.value());
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(manager.closeProject());
    const auto savedPaths = documentPathsById(projectDirectory_);
    EXPECT_EQ(savedPaths.keys(), documentsById_.keys());
    for (auto it = savedPaths.cbegin(); it != savedPaths.cend(); ++it) {
        const auto content = HarkenTest::projectContent(readObject(it.value()));
        const auto original = HarkenTest::projectContent(documentsById_.value(it.key()));
        if (expectedProperties.contains(it.key())) {
            EXPECT_EQ(content.value(QStringLiteral("playableProperties")), expectedProperties.value(it.key()));
            EXPECT_EQ(content.value(QStringLiteral("components")).toObject().value(QStringLiteral("mixnode")),
                      original.value(QStringLiteral("components")).toObject().value(QStringLiteral("mixnode")));
        }
        for (const auto* key : {"type", "name", "guid", "parentRef", "metadata", "audio",
                                "deployPlatforms", "deployLanguages"})
            EXPECT_EQ(content.value(QLatin1String(key)), original.value(QLatin1String(key)));
        if (it.key() == segmentGuid_.toString(QUuid::WithoutBraces))
            EXPECT_EQ(content.value(QStringLiteral("components")), original.value(QStringLiteral("components")));
    }
    const auto normalized = savedDocumentContent();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    UndoRedoManager::instance().clearHistory();
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), normalized);
}

TEST_F(ProjectDocumentRoundTripTest, VoiceLimitsSurviveSavingAndReopening)
{
    auto& manager = ProjectManager::instance();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    auto* project = manager.currentProject();
    ASSERT_GE(project->platforms.size(), 3);
    const auto minimal = project->platforms[0].id;
    const auto limited = project->platforms[1].id;
    const auto untouched = project->platforms[2].id;
    const VoiceLimit shared{true, 4, VoiceLimitScope::PerEmitter, VoiceLimitBehavior::StopOldest};
    const VoiceLimit disabledOverride{false, 7, VoiceLimitScope::Global, VoiceLimitBehavior::RejectNew};
    std::vector<QUuid> owners;
    for (const auto type : {ProjectItem::Type::Layer, ProjectItem::Type::Container, ProjectItem::Type::Sound,
                            ProjectItem::Type::Track, ProjectItem::Type::Segment}) {
        const auto items = project->registry().itemsOfType(type);
        ASSERT_FALSE(items.empty());
        owners.push_back(items.front()->guid());
    }
    const auto edit = [&](const auto& change) {
        for (const auto& guid : owners) {
            auto* item = manager.findItemByGuid(guid);
            ASSERT_NE(item, nullptr);
            change(*item);
            item->touch();
        }
    };
    const auto documents = [&] {
        QMap<QString, QJsonObject> result;
        for (const auto& path : documentPathsById(projectDirectory_)) result.insert(path, readObject(path));
        return result;
    };
    const auto original = documents();

    project->globalMaxVoiceInstances = {{minimal, 1}, {limited, 48}};
    edit([&](ProjectItem& item) {
        item.comp<VMixNode>()->ignoreParentVoiceLimit = true;
        item.comp<VMixNode>()->voiceLimit = shared;
        item.platformOverrides.ensure(limited)->voiceLimit = disabledOverride;
    });
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(manager.closeProject());

    ASSERT_TRUE(manager.loadProject(projectPath_));
    project = manager.currentProject();
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(minimal), 1);
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(limited), 48);
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(untouched), 256);
    for (const auto& guid : owners) {
        const auto* item = manager.findItemByGuid(guid);
        ASSERT_NE(item, nullptr);
        EXPECT_TRUE(item->comp<VMixNode>()->ignoreParentVoiceLimit);
        EXPECT_EQ(item->comp<VMixNode>()->voiceLimit, shared);
        ASSERT_NE(item->platformOverrides.find(limited), nullptr);
        EXPECT_EQ(item->platformOverrides.find(limited)->voiceLimit, disabledOverride);
    }

    project->globalMaxVoiceInstances.clear();
    edit([&](ProjectItem& item) {
        item.comp<VMixNode>()->ignoreParentVoiceLimit = false;
        item.comp<VMixNode>()->voiceLimit = {};
        item.platformOverrides.erase(limited);
    });
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(documents(), original);
}

TEST_F(ProjectDocumentRoundTripTest, InvalidVoiceLimitsAreRejectedWithTheirLocation)
{
    auto& manager = ProjectManager::instance();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    const auto platform = ProjectPlatformSemantics::idString(
        manager.currentProject()->platforms.first().id);
    const auto busId = std::as_const(*manager.currentProject()).busses().front()
        .rootItem->guid().toString(QUuid::WithoutBraces);
    ASSERT_TRUE(manager.closeProject());
    const QJsonObject valid = VoiceLimitSemantics::toJson({});
    const auto changed = [&](const QString& key, const QJsonValue& value) {
        auto limit = valid;
        if (value.isUndefined()) limit.remove(key);
        else limit.insert(key, value);
        return limit;
    };
    const auto expectRejected = [&](const QString& path, const QStringList& target,
                                    const QJsonValue& value, const QString& reason = {}) {
        const auto original = readFile(path);
        const auto insert = [&](const auto& self, QJsonObject object, qsizetype depth) -> QJsonObject {
            const auto& key = target[depth];
            object.insert(key, depth + 1 == target.size() ? value
                : QJsonValue(self(self, object.value(key).toObject(), depth + 1)));
            return object;
        };
        writeObject(path, insert(insert, readObject(path), 0));
        QString error;
        EXPECT_FALSE(manager.loadProject(path == projectPath_ ? path : projectPath_, false, &error))
            << target.join(QLatin1Char('/')).toStdString();
        EXPECT_TRUE(error.contains(reason.isEmpty() ? target.last() : reason)) << error.toStdString();
        manager.closeProject();
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(file.write(original), original.size());
    };
    const auto paths = documentPathsById(projectDirectory_);
    const auto containerPath = paths.value(containerGuid_.toString(QUuid::WithoutBraces));
    const QStringList mix{QStringLiteral("content"), QStringLiteral("components"), QStringLiteral("mixnode")};
    const QStringList limit = mix + QStringList{QStringLiteral("voiceLimit")};
    for (const auto& [key, value] : {
             std::pair{QStringLiteral("maxInstances"), QJsonValue(0)},
             std::pair{QStringLiteral("maxInstances"), QJsonValue(1001)},
             std::pair{QStringLiteral("maxInstances"), QJsonValue(2.5)},
             std::pair{QStringLiteral("scope"), QJsonValue(QStringLiteral("bus"))},
             std::pair{QStringLiteral("behavior"), QJsonValue(QJsonValue::Undefined)}})
        expectRejected(containerPath, limit, changed(key, value));
    expectRejected(containerPath, mix + QStringList{QStringLiteral("ignoreParentVoiceLimit")}, 1);

    const QStringList instances{QStringLiteral("content"), QStringLiteral("audio"),
                                QStringLiteral("globalMaxVoiceInstances")};
    expectRejected(projectPath_, instances, QJsonObject{{platform, 1001}});
    expectRejected(projectPath_, instances, QJsonObject{{platform, 0}});
    expectRejected(projectPath_, instances, QJsonObject{
        {ProjectPlatformSemantics::idString(QUuid::createUuid()), 32}}, QStringLiteral("unknown platform"));

    const auto busPath = paths.value(busId);
    expectRejected(busPath, limit, valid);
    expectRejected(busPath, mix + QStringList{QStringLiteral("ignoreParentVoiceLimit")}, false);
    const auto overrides = QStringList{QStringLiteral("content"), QStringLiteral("playableProperties"),
                                       QStringLiteral("platformOverrides")};
    expectRejected(busPath, overrides, QJsonArray{QJsonObject{
        {QStringLiteral("platformId"), platform},
        {QStringLiteral("presence"), QStringLiteral("0000000000000000")},
        {QStringLiteral("voiceLimit"), valid}}});
}

TEST_F(ProjectDocumentRoundTripTest, RenamingAnAncestorDoesNotRewriteDescendantDocuments)
{
    auto& manager = ProjectManager::instance();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    UndoRedoManager::instance().clearHistory();
    auto* segment = manager.findItemByGuid(segmentGuid_);
    ASSERT_NE(segment, nullptr);
    auto* ancestor = segment->parent();
    ASSERT_NE(ancestor, nullptr);
    const auto ancestorId = ancestor->guid().toString(QUuid::WithoutBraces);
    const auto committed = savedDocumentContent();
    QMap<QString, QDateTime> modificationTimes;
    for (auto it = pathsById_.cbegin(); it != pathsById_.cend(); ++it)
        modificationTimes.insert(it.key(), QFileInfo(it.value()).lastModified());
    ASSERT_TRUE(manager.renameItem(ancestor, QStringLiteral("RenamedMain")));
    EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*segment));
    ASSERT_TRUE(manager.saveProject());
    const auto renamedPaths = documentPathsById(projectDirectory_);
    for (auto it = pathsById_.cbegin(); it != pathsById_.cend(); ++it) {
        const auto path = renamedPaths.value(it.key());
        if (it.key() == ancestorId) {
            EXPECT_NE(readFile(path), committed.value(it.value()));
            continue;
        }
        EXPECT_EQ(readFile(path), committed.value(it.value())) << path.toStdString();
        EXPECT_EQ(QFileInfo(path).lastModified(), modificationTimes.value(it.key())) << path.toStdString();
    }
    const auto renamed = savedDocumentContent();
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    segment = manager.findItemByGuid(segmentGuid_);
    ASSERT_NE(segment, nullptr);
    ASSERT_NE(segment->parent(), nullptr);
    EXPECT_EQ(segment->parent()->name(), QStringLiteral("RenamedMain"));
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), renamed);
}

TEST_F(ProjectDocumentRoundTripTest, UnchangedDocumentsPreserveBytesAndModificationTimesAcrossSaves)
{
    auto& manager = ProjectManager::instance();
    auto& undo = UndoRedoManager::instance();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    ASSERT_TRUE(manager.saveProject());
    ASSERT_TRUE(manager.closeProject());

    const auto savedTime = QDateTime::fromString(QStringLiteral("2001-02-03T04:05:06Z"), Qt::ISODate);

    QMap<QString, QByteArray> committed;
    QMap<QString, QDateTime> modificationTimes;
    const auto paths = documentPathsById(projectDirectory_);
    const QString sparseId = containerGuid_.toString(QUuid::WithoutBraces);
    auto sparse = readObject(paths.value(sparseId));
    auto content = HarkenTest::projectContent(sparse);
    auto components = content.value(QStringLiteral("components")).toObject();
    ASSERT_EQ(components.value(QStringLiteral("mixnode")).toObject().keys(),
              QStringList{QStringLiteral("filter")});
    components.remove(QStringLiteral("mixnode"));
    content.insert(QStringLiteral("components"), components);
    sparse.insert(QStringLiteral("content"), content);
    writeObject(paths.value(sparseId), sparse);
    auto projectDocument = readObject(projectPath_);
    auto projectContent = HarkenTest::projectContent(projectDocument);
    auto audio = projectContent.value(QStringLiteral("audio")).toObject();
    ASSERT_TRUE(audio.take(QStringLiteral("defaultConversions")).isObject());
    projectContent.insert(QStringLiteral("audio"), audio);
    projectDocument.insert(QStringLiteral("content"), projectContent);
    writeObject(projectPath_, projectDocument);
    for (const auto& path : paths) {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadWrite)) << path.toStdString();
        ASSERT_TRUE(file.setFileTime(savedTime, QFileDevice::FileModificationTime))
            << path.toStdString();
        file.close();
        committed.insert(path, readFile(path));
        modificationTimes.insert(path, QFileInfo(path).lastModified());
    }

    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    EXPECT_FALSE(manager.hasUnsavedChanges());
    ASSERT_TRUE(manager.saveProject());
    for (auto it = committed.cbegin(); it != committed.cend(); ++it) {
        EXPECT_EQ(readFile(it.key()), it.value()) << it.key().toStdString();
        EXPECT_EQ(QFileInfo(it.key()).lastModified(), modificationTimes.value(it.key()))
            << it.key().toStdString();
    }

    ASSERT_TRUE(manager.closeProject());
    auto document = readObject(projectPath_);
    const auto currentHeader = HarkenTest::projectHeader(document);
    auto previousHeader = currentHeader;
    previousHeader.insert(QStringLiteral("studioVersion"), QStringLiteral("0.0.0"));
    previousHeader.insert(QStringLiteral("packSchemaVersion"), HARKEN_PACK_METADATA_VERSION + 1);
    document.insert(QStringLiteral("harkenDocument"), previousHeader);
    writeObject(projectPath_, document);
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    EXPECT_EQ(HarkenTest::projectHeader(readObject(projectPath_)), previousHeader);
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(HarkenTest::projectHeader(readObject(projectPath_)), currentHeader);
    for (auto it = committed.cbegin(); it != committed.cend(); ++it) {
        if (it.key() == projectPath_) continue;
        EXPECT_EQ(readFile(it.key()), it.value()) << it.key().toStdString();
        EXPECT_EQ(QFileInfo(it.key()).lastModified(), modificationTimes.value(it.key()))
            << it.key().toStdString();
    }

    const QString name = QStringLiteral("Edited after an unchanged save");
    manager.currentProject()->name = name;
    ASSERT_TRUE(manager.saveProject());
    const auto savedMetadata = HarkenTest::projectContent(readObject(projectPath_))
        .value(QStringLiteral("metadata")).toObject();
    EXPECT_EQ(savedMetadata.value(QStringLiteral("name")).toString(), name);
    EXPECT_GT(QFileInfo(projectPath_).lastModified(), modificationTimes.value(projectPath_));
    for (auto it = committed.cbegin(); it != committed.cend(); ++it) {
        if (it.key() == projectPath_) continue;
        EXPECT_EQ(readFile(it.key()), it.value()) << it.key().toStdString();
        EXPECT_EQ(QFileInfo(it.key()).lastModified(), modificationTimes.value(it.key()))
            << it.key().toStdString();
    }
    auto* container = manager.findItemByGuid(containerGuid_);
    ASSERT_NE(container, nullptr);
    ASSERT_TRUE(manager.renameItem(container, QStringLiteral("Renamed choice")));
    ASSERT_TRUE(manager.saveProject());
    const auto renamedPath = documentPathsById(projectDirectory_).value(sparseId);
    const auto renamed = HarkenTest::projectContent(readObject(renamedPath));
    EXPECT_EQ(renamed.value(QStringLiteral("components")), components);
    EXPECT_EQ(HarkenTest::projectContent(readObject(projectPath_)).value(QStringLiteral("audio")), audio);
    auto& actions = ActionManager::instance();
    actions.clearAllForTesting();
    const auto clearActions = qScopeGuard([&] { actions.clearAllForTesting(); });
    registerProjectActions(actions, &manager, nullptr);
    const auto edit = actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), container->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("filterLowPassFrequency")},
        {QStringLiteral("value"), 4812.0}});
    ASSERT_TRUE(edit.success) << edit.errorMessage.toStdString();
    ASSERT_TRUE(manager.saveProject());
    EXPECT_NE(HarkenTest::projectContent(readObject(renamedPath)), renamed);
    ASSERT_TRUE(undo.undo());
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(HarkenTest::projectContent(readObject(renamedPath)), renamed);
}

TEST_F(ProjectDocumentRoundTripTest, OrdinaryEditsAndUndoPreserveTheSameDocumentsAcrossSavePaths)
{
    auto& manager = ProjectManager::instance();
    auto& actions = ActionManager::instance();
    auto& undo = UndoRedoManager::instance();
    actions.clearAllForTesting();
    const auto cleanup = qScopeGuard([&] {
        undo.clearHistory();
        actions.clearAllForTesting();
    });
    registerProjectActions(actions, &manager, nullptr);
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    ASSERT_TRUE(manager.saveProject());
    const auto original = savedDocumentContent();
    QList<QUuid> edited;
    qsizetype editCount = 0;
    for (auto it = documentsById_.cbegin(); it != documentsById_.cend(); ++it) {
        if (HarkenTest::projectHeader(it.value()).value(QStringLiteral("type"))
            == QStringLiteral("project.root")) continue;
        auto* item = manager.findItemByGuid(QUuid(it.key()));
        ASSERT_NE(item, nullptr);
        SCOPED_TRACE(item->name().toStdString());
        QList<std::pair<QString, QJsonValue>> properties{
            {QStringLiteral("notes"), QStringLiteral("Edited after opening\n") + item->name()}};
        if (item->type == ProjectItem::Type::Bus) {
            properties.append({QStringLiteral("volume"), -6.0});
            if (item != manager.getMasterBusItem())
                properties.append({QStringLiteral("sidechains"), QJsonArray{QJsonObject{
                    {QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
                    {QStringLiteral("targetBusID"), manager.getMasterBusItem()->guid().toString(QUuid::WithoutBraces)},
                    {QStringLiteral("duckTarget"), false},
                    {QStringLiteral("sendLevel"), -6.0}}}});
        } else if (item->type == ProjectItem::Type::Action) {
            const auto* target = manager.findItemByGuid(segmentGuid_);
            ASSERT_NE(target, nullptr);
            VActionStep step;
            step.targetGuid = target->guid();
            properties.append({QStringLiteral("steps"), ActionStepEditing::stepsToJson({step})});
        }
        for (const auto& [property, value] : properties) {
            const auto result = actions.execute(QStringLiteral("set_item_property"), {
                {QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
                {QStringLiteral("property"), property}, {QStringLiteral("value"), value}});
            ASSERT_TRUE(result.success) << result.errorMessage.toStdString();
            ++editCount;
        }
        EXPECT_TRUE(harken::studio::ProjectManager::instance().isItemDirty(*item));
        edited.append(item->guid());
    }
    ASSERT_FALSE(edited.isEmpty());
    for (qsizetype i = 0; i < editCount; ++i) ASSERT_TRUE(undo.undo());
    for (const auto& guid : edited) EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*manager.findItemByGuid(guid)));
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), original);

    for (qsizetype i = 0; i < editCount; ++i) ASSERT_TRUE(undo.redo());
    ASSERT_TRUE(manager.saveProject());
    const auto saved = savedDocumentContent();
    const auto authoredItems = [&] {
        ProjectSerializer serializer;
        EXPECT_TRUE(serializer.prepareReferenceWrite(*manager.currentProject()));
        QMap<QUuid, QJsonObject> states;
        for (const auto& guid : edited) {
            const auto* item = manager.findItemByGuid(guid);
            EXPECT_NE(item, nullptr);
            if (item) {
                auto state = serializer.projectItemToJson(*item, false);
                if (const auto* mix = item->comp<VMixNode>())
                    state.insert(QStringLiteral("authoredSends"),
                                 QJsonValue::fromVariant(mix->getField(QStringLiteral("sends"))));
                states.insert(guid, state);
            }
        }
        return states;
    };
    const auto authored = authoredItems();
    EXPECT_NE(saved, original);
    EXPECT_EQ(saved.value(projectPath_), original.value(projectPath_));
    for (const auto& guid : edited) EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*manager.findItemByGuid(guid)));
    undo.clear();
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), saved);
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    expectModelMetadata(*manager.currentProject());
    EXPECT_EQ(authoredItems(), authored);
    for (const auto& guid : edited) {
        const auto* item = manager.findItemByGuid(guid);
        ASSERT_NE(item, nullptr);
        EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*item));
    }
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), saved);
}

TEST_F(ProjectDocumentRoundTripTest, StructuralEditsSaveTheSameFilesIncrementallyAndInFull)
{
    auto& manager = ProjectManager::instance();
    auto& undo = UndoRedoManager::instance();
    const auto cleanup = qScopeGuard([&] { undo.clearHistory(); });
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    const QDir root(projectDirectory_);
    const auto projectFiles = [&] {
        QMap<QString, QByteArray> files;
        QDirIterator it(root.path(), QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString relative = root.relativeFilePath(it.next());
            if (!relative.startsWith(QStringLiteral(".cache/"))) files.insert(relative, readFile(it.filePath()));
        }
        return files;
    };
    const auto expectSameFiles = [](const QMap<QString, QByteArray>& actual,
                                     const QMap<QString, QByteArray>& expected) {
        EXPECT_EQ(actual.keys(), expected.keys());
        for (auto it = expected.cbegin(); it != expected.cend(); ++it)
            EXPECT_EQ(actual.value(it.key()), it.value()) << it.key().toStdString();
    };
    const auto objects = [&](const auto& predicate) {
        QList<ProjectItem*> result;
        const auto visit = [&](const auto& self, ProjectItem& item) -> void {
            if (predicate(item)) result.append(&item);
            for (const auto& child : item.children()) self(self, *child);
        };
        for (const auto* binding : manager.currentProject()->allFileBindings())
            visit(visit, *binding->rootItem);
        return result;
    };
    std::mt19937 rng(20261218u);
    const auto pick = [&](const QList<ProjectItem*>& list) {
        return list.isEmpty() ? nullptr : list.at(static_cast<qsizetype>(rng() % list.size()));
    };
    const auto isLayerObject = [](const ProjectItem& item) {
        return ItemTypeCatalog::bucketOf(item.type) == ItemTypeCatalog::Bucket::Layers;
    };
    int counter = 0;
    for (int step = 0; step < 240; ++step) {
        SCOPED_TRACE(step);
        const auto parents = objects([](const ProjectItem& item) {
            return item.type == ProjectItem::Type::Layer || item.type == ProjectItem::Type::Container;
        });
        const auto nested = objects([&](const ProjectItem& item) { return isLayerObject(item) && item.parent(); });
        const auto busses = objects([](const ProjectItem& item) { return item.type == ProjectItem::Type::Bus; });
        const auto removable = objects([&](const ProjectItem& item) {
            return item.guid() != manager.getMasterBusItem()->guid()
                && (item.parent() || !isLayerObject(item) || item.type == ProjectItem::Type::Layer);
        });
        const QString name = QStringLiteral("Step%1").arg(counter++);
        switch (rng() % 10) {
        case 0:
        case 1:
            manager.createItem(pick(parents), name,
                               (rng() & 1u) ? ProjectItem::Type::Sound : ProjectItem::Type::Container);
            break;
        case 2: {
            constexpr std::array kRootTypes{ProjectItem::Type::Layer, ProjectItem::Type::Action,
                ProjectItem::Type::Variable, ProjectItem::Type::Attenuation};
            if (rng() & 1u) manager.createItem(nullptr, name, kRootTypes[rng() % kRootTypes.size()]);
            else manager.createItem(pick(busses), name, ProjectItem::Type::Bus);
            break;
        }
        case 3:
            if (auto* item = pick(removable)) manager.deleteItem(item);
            break;
        case 4:
            if (auto* item = pick(removable)) manager.renameItem(item, name);
            break;
        case 5:
            if (auto* item = pick(nested)) manager.moveItem(item, pick(parents));
            break;
        case 6:
            if (auto* item = pick(busses); item && item->parent()) manager.moveItem(item, pick(busses));
            break;
        case 7:
        case 8:
            undo.undo();
            break;
        default:
            undo.redo();
            break;
        }
        if (step % 6 == 5) {
            ASSERT_TRUE(manager.saveProject());
            const auto incremental = projectFiles();
            emit manager.packExternallyModified(root.filePath(QStringLiteral("Layers")));
            ASSERT_TRUE(manager.saveProject());
            expectSameFiles(projectFiles(), incremental);
        }
    }
    const auto saved = projectFiles();
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    emit manager.packExternallyModified(root.filePath(QStringLiteral("Layers")));
    ASSERT_TRUE(manager.saveProject());
    expectSameFiles(projectFiles(), saved);
}

#ifdef Q_OS_WIN
TEST_F(ProjectDocumentRoundTripTest, FailedObjectSaveRetainsEditsForRetryAndSubsequentUndo)
{
    auto& manager = ProjectManager::instance();
    auto& actions = ActionManager::instance();
    auto& undo = UndoRedoManager::instance();
    actions.clearAllForTesting();
    const auto cleanup = qScopeGuard([&] {
        undo.clearHistory();
        actions.clearAllForTesting();
    });
    registerProjectActions(actions, &manager, nullptr);
    ASSERT_TRUE(manager.loadProject(projectPath_));
    undo.clearHistory();
    ASSERT_TRUE(manager.saveProject());
    const auto committed = savedDocumentContent();
    const auto committedRoot = readFile(projectPath_);
    auto* item = manager.findItemByGuid(segmentGuid_);
    ASSERT_NE(item, nullptr);
    const QString occupiedPath = manager.currentProject()->objectFilePath(item);
    ASSERT_TRUE(committed.contains(occupiedPath));
    HANDLE occupied = CreateFileW(reinterpret_cast<LPCWSTR>(occupiedPath.utf16()),
        GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(occupied, INVALID_HANDLE_VALUE);
    const auto release = qScopeGuard([&] {
        if (occupied != INVALID_HANDLE_VALUE) CloseHandle(occupied);
    });
    const auto result = actions.execute(QStringLiteral("set_item_property"), {
        {QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("property"), QStringLiteral("notes")},
        {QStringLiteral("value"), QStringLiteral("Retained after failed save")}});
    ASSERT_TRUE(result.success) << result.errorMessage.toStdString();
    EXPECT_FALSE(manager.saveProject());
    EXPECT_EQ(savedDocumentContent(), committed);
    EXPECT_EQ(readFile(projectPath_), committedRoot);
    EXPECT_TRUE(harken::studio::ProjectManager::instance().isItemDirty(*item));
    EXPECT_FALSE(undo.isClean());
    ASSERT_TRUE(CloseHandle(occupied));
    occupied = INVALID_HANDLE_VALUE;
    ASSERT_TRUE(manager.saveProject());
    EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*item));
    EXPECT_TRUE(undo.isClean());
    EXPECT_NE(savedDocumentContent(), committed);
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(harken::studio::ProjectManager::instance().isItemDirty(*item));
    ASSERT_TRUE(manager.saveProject());
    const auto restored = savedDocumentContent();
    EXPECT_EQ(restored.keys(), committed.keys());
    for (auto it = committed.cbegin(); it != committed.cend(); ++it) {
        if (it.key() == occupiedPath)
            EXPECT_EQ(QJsonDocument::fromJson(restored.value(it.key())),
                      QJsonDocument::fromJson(it.value()));
        else
            EXPECT_EQ(restored.value(it.key()), it.value()) << it.key().toStdString();
    }
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(projectPath_));
    item = manager.findItemByGuid(segmentGuid_);
    ASSERT_NE(item, nullptr);
    EXPECT_TRUE(item->notes.isEmpty());
    expectModelMetadata(*manager.currentProject());
}

TEST_F(ProjectDocumentRoundTripTest, OccupiedFilesDoNotDamageCommittedContentWhenSavingFails)
{
    const QDir root(projectDirectory_);
    const QString folderPath = root.filePath(QStringLiteral("Layers/Occupied"));
    const QString emptyPath = QDir(folderPath).filePath(QStringLiteral("Empty"));
    const QString ordinaryPath = QDir(folderPath).filePath(QStringLiteral("000_locked.bin"));
    ASSERT_TRUE(QDir().mkpath(emptyPath));
    QFile ordinary(ordinaryPath);
    ASSERT_TRUE(ordinary.open(QIODevice::WriteOnly));
    ASSERT_EQ(ordinary.write("retained bytes"), 14);
    ordinary.close();

    auto& manager = ProjectManager::instance();
    ASSERT_TRUE(manager.loadProject(projectPath_));
    auto* sound = manager.createItem(nullptr, QStringLiteral("OccupiedSound"),
        ProjectItem::Type::Sound, QStringLiteral("Occupied"));
    ASSERT_NE(sound, nullptr);
    ASSERT_TRUE(manager.saveProject());
    const HANDLE occupied = CreateFileW(reinterpret_cast<LPCWSTR>(ordinaryPath.utf16()),
        GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(occupied, INVALID_HANDLE_VALUE);
    auto release = qScopeGuard([&] { CloseHandle(occupied); });
    QMap<QString, QByteArray> committed;
    QDirIterator files(projectDirectory_, {QStringLiteral("*.hsp"), QStringLiteral("*.vp")},
        QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        committed.insert(path, readFile(path));
    }
    auto* folder = manager.currentProject()->findFolderByPath(
        QStringLiteral("Layers"), QStringLiteral("Occupied"));
    ASSERT_NE(folder, nullptr);
    ASSERT_TRUE(manager.deleteEntries({}, {folder}));
    manager.currentProject()->name = QStringLiteral("Pending failed save");
    EXPECT_FALSE(manager.saveProject());
    for (auto it = committed.cbegin(); it != committed.cend(); ++it)
        EXPECT_EQ(readFile(it.key()), it.value()) << it.key().toStdString();
    EXPECT_EQ(readFile(ordinaryPath), QByteArray("retained bytes"));
    EXPECT_TRUE(QDir(emptyPath).exists());
}
#endif

TEST(ProjectDocumentScaleRoundTripTest, TenThousandObjectProjectRoundTripsByteIdentically)
{
    int argc = 1;
    char appName[] = "harken_studio_tests";
    char* argv[] = {appName, nullptr};
    std::unique_ptr<QApplication> ownedApp;
    if (!QCoreApplication::instance()) {
        ownedApp = std::make_unique<QApplication>(argc, argv);
    }

    QTemporaryDir workDir(QStringLiteral(HARKEN_TEMP_DIR "/roundtrip-10k-XXXXXX"));
    ASSERT_TRUE(workDir.isValid());

    const QString prebuiltDir = QStringLiteral(HARKEN_TEMP_DIR "/scale-projects/scale_10k");
    QString sourceDir;
    if (QFileInfo::exists(QDir(prebuiltDir).filePath(QStringLiteral("scale_10k.hsp")))) {
        sourceDir = prebuiltDir;
    } else {
        const QString genOut = workDir.filePath(QStringLiteral("generated"));
        ASSERT_TRUE(QDir().mkpath(genOut));
        const QString scriptPath = QDir(QStringLiteral(HARKEN_STUDIO_SOURCE_DIR))
            .filePath(QStringLiteral("Test/Benchmark/generate_scale_project.py"));
        QProcess proc;
        proc.start(QStringLiteral(HARKEN_PYTHON_EXECUTABLE), {
            scriptPath,
            QStringLiteral("--cli"), QStringLiteral(HARKEN_STUDIO_CLI_PATH),
            QStringLiteral("--output-dir"), genOut,
            QStringLiteral("--scales"), QStringLiteral("10000"),
            QStringLiteral("--seed"), QStringLiteral("20261215"),
            QStringLiteral("--skip-verify")
        });
        ASSERT_TRUE(proc.waitForFinished(180000)) << proc.readAllStandardError().toStdString();
        ASSERT_EQ(proc.exitCode(), 0) << proc.readAllStandardError().toStdString();
        sourceDir = QDir(genOut).filePath(QStringLiteral("scale_10k"));
    }

    const QString copyDir = workDir.filePath(QStringLiteral("scale_10k_copy"));
    ASSERT_TRUE(QDir().mkpath(copyDir));
    const QDir srcRoot(sourceDir);
    QDirIterator copyIt(sourceDir, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
    while (copyIt.hasNext()) {
        const QString srcPath = copyIt.next();
        const QString relPath = srcRoot.relativeFilePath(srcPath);
        if (relPath.startsWith(QStringLiteral(".cache")) || relPath.startsWith(QStringLiteral(".user")))
            continue;
        const QString dstPath = QDir(copyDir).filePath(relPath);
        if (copyIt.fileInfo().isDir()) {
            ASSERT_TRUE(QDir().mkpath(dstPath));
        } else {
            ASSERT_TRUE(QDir().mkpath(QFileInfo(dstPath).absolutePath()));
            ASSERT_TRUE(QFile::copy(srcPath, dstPath)) << srcPath.toStdString();
        }
    }

    auto snapshotDocs = [](const QString& dir) {
        QMap<QString, QByteArray> files;
        const QDir root(dir);
        QDirIterator it(dir, {QStringLiteral("*.hsp"), QStringLiteral("*.vp")},
                        QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            files.insert(root.relativeFilePath(path), readFile(path));
        }
        return files;
    };

    const QString hspPath = QDir(copyDir).filePath(QStringLiteral("scale_10k.hsp"));
    ASSERT_TRUE(QFileInfo::exists(hspPath));
    // Saving records the running Studio version, which a prebuilt project may predate.
    auto root = readObject(hspPath);
    auto header = root.value(QStringLiteral("harkenDocument")).toObject();
    header.insert(QStringLiteral("studioVersion"), QString::fromUtf8(
        Harken::BuildInfo::Version.data(), static_cast<qsizetype>(Harken::BuildInfo::Version.size())));
    root.insert(QStringLiteral("harkenDocument"), header);
    writeObject(hspPath, root);
    const auto initialDocs = snapshotDocs(copyDir);
    ASSERT_GT(initialDocs.size(), 100);

    auto& manager = ProjectManager::instance();
    if (manager.isProjectOpen()) manager.closeProject();
    const auto closeGuard = qScopeGuard([&] {
        UndoRedoManager::instance().clear();
        if (manager.isProjectOpen()) manager.closeProject();
    });

    ASSERT_TRUE(manager.loadProject(hspPath));
    ASSERT_GE(manager.currentProject()->registry().size(), 10000u);
    ASSERT_TRUE(manager.saveProject());
    const auto afterFirstSave = snapshotDocs(copyDir);
    ASSERT_EQ(afterFirstSave.keys(), initialDocs.keys());
    for (auto it = initialDocs.cbegin(); it != initialDocs.cend(); ++it) {
        EXPECT_EQ(afterFirstSave.value(it.key()), it.value()) << it.key().toStdString();
    }

    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(hspPath));
    ASSERT_TRUE(manager.saveProject());
    const auto afterSecondSave = snapshotDocs(copyDir);
    ASSERT_EQ(afterSecondSave.keys(), initialDocs.keys());
    for (auto it = initialDocs.cbegin(); it != initialDocs.cend(); ++it) {
        EXPECT_EQ(afterSecondSave.value(it.key()), it.value()) << it.key().toStdString();
    }
}

}
