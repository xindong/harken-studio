#pragma once

#include "ActionManager.h"
#include "Components/VTrack.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/Timeline/TimelineEditing.h"
#include "LanguageContextService.h"
#include "ProjectManager.h"
#include "UndoCommands.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <algorithm>
#include <memory>

namespace harken::studio {

// A new project, authored the way the editor does it.
class MusicProjectTest : public ::testing::Test
{
protected:
    using Type = ProjectItem::Type;

    void SetUp() override
    {
        if (manager().isProjectOpen()) manager().closeProject();
        LanguageContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ActionManager::instance().clearAllForTesting();
        registerProjectActions(ActionManager::instance(), &manager(), nullptr);
        ASSERT_TRUE(directory_.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("Music");
        config.location = directory_.path();
        ASSERT_TRUE(manager().createProject(config));
        UndoRedoManager::instance().clear();
    }

    void TearDown() override
    {
        UndoRedoManager::instance().clear();
        if (manager().isProjectOpen()) manager().closeProject();
        ActionManager::instance().clearAllForTesting();
        LanguageContextService::instance().setStorageForTesting(SettingsStorageFactory::create(
            SettingsStorageFactory::StorageType::QSettings,
            QStringLiteral("HarkenSound"), QStringLiteral("HarkenStudio")));
    }

    static ProjectManager& manager() { return ProjectManager::instance(); }

    ProjectItem* create(ProjectItem* parent, const char* name, Type type)
    {
        ProjectItem* item = manager().createItem(parent, QString::fromLatin1(name), type);
        EXPECT_NE(item, nullptr) << name;
        return item;
    }

    ActionResult set(ProjectItem* item, const char* property, const QJsonValue& value)
    {
        return ActionManager::instance().execute(QStringLiteral("set_item_property"),
            {{QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("property"), QString::fromLatin1(property)},
             {QStringLiteral("value"), value}}, ActionSource::GUI, nullptr);
    }

    static const TimelineBounds& bounds(const ProjectItem* item)
    {
        return *TimelineEditing::boundsOf(item);
    }

    void place(ProjectItem* track, ProjectItem* child, int64_t start, int64_t duration)
    {
        const auto& clips = track->comp<VTrack>()->clips.items;
        const auto clip = std::find_if(clips.begin(), clips.end(),
            [child](const Clip& candidate) { return candidate.targetGuid == child->guid(); });
        ASSERT_NE(clip, clips.end());
        const auto result = TimelineEditing::resizeClip(&manager(), track, clip->clipGuid, start, duration);
        ASSERT_TRUE(result.success) << result.errorMessage.toStdString();
        if (result.undoFn)
            UndoRedoManager::instance().push(new RuntimeActionCommand(result.undoText, result.undoFn, result.redoFn));
    }

    void moveMarker(ProjectItem* owner, MarkerKind kind, int64_t position)
    {
        Marker marker = *bounds(owner).markers.find(kind);
        marker.position = position;
        const auto result = TimelineEditing::updateMarker(&manager(), owner, marker);
        ASSERT_TRUE(result.success) << result.errorMessage.toStdString();
        if (result.undoFn)
            UndoRedoManager::instance().push(new RuntimeActionCommand(result.undoText, result.undoFn, result.redoFn));
    }

    QTemporaryDir directory_;
};

}
