#include "ActionManager.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTime.h"
#include "Components/VTrack.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PartLayer.h"
#include "Core/Timeline/TimeInheritance.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "LanguageContextService.h"
#include "ProjectManager.h"
#include "UndoCommands.h"

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <functional>
#include <memory>
#include <vector>

namespace harken::studio {

class MusicAuthoringTest : public ::testing::Test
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
            {{QStringLiteral("authoring_handle"), static_cast<qint64>(item->objectID)},
             {QStringLiteral("property"), QString::fromLatin1(property)},
             {QStringLiteral("value"), value}}, ActionSource::GUI, nullptr);
    }

    static const TimelineBounds& bounds(const ProjectItem* item)
    {
        return *TimelineEditing::boundsOf(item);
    }

    static int64_t exitOf(const ProjectItem* item)
    {
        const Marker* exit = bounds(item).markers.find(MarkerKind::Exit);
        return exit ? exit->position : -1;
    }

    static std::vector<ProjectItem*> allItems()
    {
        std::vector<ProjectItem*> items;
        const std::function<void(ProjectItem*)> visit = [&](ProjectItem* item) {
            items.push_back(item);
            for (const auto& child : item->children) visit(child.get());
        };
        for (auto* binding : manager().currentProject()->allFileBindings())
            if (binding->rootItem) visit(binding->rootItem.get());
        return items;
    }

    static QJsonValue withoutCounters(const QJsonValue& value)
    {
        if (value.isArray()) {
            QJsonArray result;
            for (const auto& entry : value.toArray()) result.append(withoutCounters(entry));
            return result;
        }
        if (!value.isObject()) return value;
        QJsonObject result;
        const QJsonObject source = value.toObject();
        for (auto it = source.begin(); it != source.end(); ++it)
            if (!it.key().endsWith(QStringLiteral("HighWater"))) result.insert(it.key(), withoutCounters(it.value()));
        return result;
    }

    static std::string snapshot()
    {
        QJsonObject objects;
        for (const ProjectItem* item : allItems()) {
            QJsonObject components;
            item->components.forEach([&](const IComponent& component) {
                components.insert(QString::number(static_cast<int>(component.getType())), withoutCounters(component.toJson()));
            });
            QJsonArray children;
            for (const auto& child : item->children) children.append(child->guid.toString());
            objects.insert(item->guid.toString(), QJsonObject{
                {QStringLiteral("name"), item->name},
                {QStringLiteral("components"), components},
                {QStringLiteral("children"), children}});
        }
        return QJsonDocument(objects).toJson(QJsonDocument::Indented).toStdString();
    }

    static void expectSettled()
    {
        for (ProjectItem* item : allItems()) {
            SCOPED_TRACE(item->objectPath().toStdString());
            if (const auto* track = item->comp<VTrack>(); track && PartLayer::isPart(*item)) {
                EXPECT_TRUE(track->markers.empty());
                EXPECT_FALSE(track->exitFollowsContent);
            }
            if (TimelineEditing::boundsOf(item)) {
                TimelineState state = TimelineEditing::captureTimeline(*item);
                const TimelineState before = state;
                EXPECT_TRUE(state.settle());
                EXPECT_EQ(state, before);
                EXPECT_TRUE(state.bounds.markers.validate().ok());
            }
            if (TimeInheritance::carriesTime(*item)) {
                const auto& time = *item->comp<VTime>();
                const ProjectItem* source = TimeInheritance::source(*item);
                if (time.inherit) {
                    ASSERT_NE(source, nullptr);
                    EXPECT_EQ(time.effective, source->comp<VTime>()->effective);
                } else {
                    EXPECT_EQ(time.effective, time.local);
                }
                if (const auto* segment = item->comp<VSegment>())
                    EXPECT_EQ(segment->segmentTime, time.effective.clock());
            }
        }
    }

    void expectReversible(const char* what, const std::function<void()>& edit)
    {
        SCOPED_TRACE(what);
        auto& undo = UndoRedoManager::instance();
        const std::string before = snapshot();
        const int entries = undo.undoStack()->index();
        edit();
        expectSettled();
        const std::string after = snapshot();
        ASSERT_NE(before, after);
        ASSERT_EQ(undo.undoStack()->index(), entries + 1);
        ASSERT_TRUE(undo.undo());
        ASSERT_EQ(snapshot(), before);
        expectSettled();
        ASSERT_TRUE(undo.redo());
        ASSERT_EQ(snapshot(), after);
        expectSettled();
    }

    void place(ProjectItem* track, ProjectItem* child, int64_t start, int64_t duration)
    {
        const auto& clips = track->comp<VTrack>()->clips.items;
        const auto clip = std::find_if(clips.begin(), clips.end(),
            [child](const Clip& candidate) { return candidate.targetGuid == child->guid; });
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

TEST_F(MusicAuthoringTest, ExitFollowsContentUntilItIsEdited)
{
    auto* segment = create(nullptr, "Music", Type::Segment);
    auto* first = create(segment, "First", Type::Track);
    auto* second = create(segment, "Second", Type::Track);
    const int64_t empty = exitOf(segment);
    EXPECT_EQ(empty, TimelineCoordinates::fromSeconds(10.0, segment->comp<VSegment>()->segmentTime).value);

    auto* intro = create(first, "Intro", Type::Sound);
    auto* tail = create(second, "Tail", Type::Sound);
    expectReversible("resize", [&] { place(first, intro, 0, 1920); });
    expectReversible("extend on another track", [&] { place(second, tail, 960, 3840); });
    EXPECT_EQ(exitOf(segment), 4800);
    expectReversible("delete the longest content", [&] { ASSERT_TRUE(manager().deleteItem(second)); });
    EXPECT_EQ(exitOf(segment), 1920);
    expectReversible("clear the content", [&] { ASSERT_TRUE(manager().deleteItem(intro)); });
    EXPECT_EQ(exitOf(segment), 1920);

    auto* again = create(first, "Again", Type::Sound);
    expectReversible("move Exit", [&] { moveMarker(segment, MarkerKind::Exit, 960); });
    expectReversible("edit content after moving Exit", [&] { place(first, again, 0, 7680); });
    EXPECT_EQ(exitOf(segment), 960);
    expectReversible("follow again", [&] {
        ASSERT_TRUE(set(segment, "exitFollowsContent", true).success);
    });
    EXPECT_EQ(exitOf(segment), 7680);
}

TEST_F(MusicAuthoringTest, MovingEntryKeepsEverythingElseInPlace)
{
    for (const Type type : {Type::Segment, Type::Track}) {
        auto* owner = create(nullptr, type == Type::Segment ? "Bars" : "Seconds", type);
        auto* track = type == Type::Segment ? create(owner, "Part", Type::Track) : owner;
        auto* sound = create(track, "Hit", Type::Sound);
        place(track, sound, 0, 9600);
        const auto start = [&] { return track->comp<VTrack>()->clips.items.front().start; };
        expectReversible("move Entry", [&] { moveMarker(owner, MarkerKind::Entry, 960); });
        EXPECT_EQ(start(), -960);
        EXPECT_EQ(exitOf(owner), 9600 - 960);
        EXPECT_EQ(bounds(owner).markers.find(MarkerKind::Entry)->position, 0);
        expectReversible("move Entry back", [&] { moveMarker(owner, MarkerKind::Entry, -960); });
        EXPECT_EQ(start(), 0);

        const QUuid entry = bounds(owner).markers.find(MarkerKind::Entry)->markerGuid;
        moveMarker(owner, MarkerKind::Entry, 960);
        const auto removed = TimelineEditing::removeMarker(&manager(), owner, entry);
        ASSERT_TRUE(removed.success);
        EXPECT_EQ(start(), 0);
        expectSettled();
    }
}

TEST_F(MusicAuthoringTest, PartTracksHaveNoMarkersOfTheirOwn)
{
    auto* segment = create(nullptr, "Music", Type::Segment);
    auto* group = create(segment, "Lead", Type::Container);
    auto* track = create(group, "High", Type::Track);
    EXPECT_EQ(PartLayer::owningSegment(*track), segment);
    EXPECT_FALSE(set(track, "markers", QJsonArray{}).success);
    EXPECT_FALSE(set(track, "exitFollowsContent", true).success);
    EXPECT_FALSE(set(group, "time", QJsonObject{{QStringLiteral("inherit"), false}}).success);
    expectSettled();
}

TEST_F(MusicAuthoringTest, TimeIsInheritedOnlyFromParentContainers)
{
    auto* music = create(nullptr, "Music", Type::Container);
    auto* inner = create(music, "Inner", Type::Container);
    auto* segment = create(inner, "Loop", Type::Segment);
    auto* track = create(nullptr, "Seconds", Type::Track);
    EXPECT_FALSE(music->comp<VTime>()->inherit);
    EXPECT_TRUE(segment->comp<VTime>()->inherit);
    EXPECT_FALSE(set(music, "time", QJsonObject{{QStringLiteral("inherit"), true}}).success);
    EXPECT_FALSE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 90}}).success);

    auto* part = create(segment, "Part", Type::Track);
    auto* sound = create(part, "Hit", Type::Sound);
    place(part, sound, 0, 1920);
    const auto clips = part->comp<VTrack>()->clips;
    expectReversible("change the source tempo", [&] {
        ASSERT_TRUE(set(music, "time", QJsonObject{{QStringLiteral("tempo"), 90},
                                                   {QStringLiteral("timeSignature"), QStringLiteral("3/4")}}).success);
    });
    EXPECT_EQ(segment->comp<VTime>()->effective.timeSignature(), QStringLiteral("3/4"));
    EXPECT_NEAR(segment->comp<VTime>()->effective.tempo(), 90.0, 0.001);
    EXPECT_EQ(part->comp<VTrack>()->clips, clips);

    expectReversible("lose the source", [&] { ASSERT_TRUE(manager().moveItem(segment, track)); });
    EXPECT_FALSE(segment->comp<VTime>()->inherit);
    EXPECT_NEAR(segment->comp<VTime>()->effective.tempo(), 90.0, 0.001);
    expectReversible("override and edit at once", [&] {
        ASSERT_TRUE(set(inner, "time", QJsonObject{{QStringLiteral("inherit"), false},
                                                   {QStringLiteral("tempo"), 128}}).success);
    });
}

TEST_F(MusicAuthoringTest, SavedProjectsReadBackUnchanged)
{
    auto* music = create(nullptr, "Music", Type::Container);
    ASSERT_TRUE(set(music, "time", QJsonObject{{QStringLiteral("tempo"), 123.5},
                                               {QStringLiteral("timeSignature"), QStringLiteral("7/8")}}).success);
    auto* segment = create(music, "Loop", Type::Segment);
    auto* part = create(segment, "Part", Type::Track);
    auto* sound = create(part, "Hit", Type::Sound);
    place(part, sound, 0, 9600);
    moveMarker(segment, MarkerKind::Entry, 960);
    auto* seconds = create(nullptr, "Seconds", Type::Track);
    moveMarker(seconds, MarkerKind::Exit, 2500000000LL);

    const std::string saved = snapshot();
    const QString path = manager().currentProject()->projectPath;
    ASSERT_TRUE(manager().saveProject());
    manager().closeProject();
    ASSERT_TRUE(manager().loadProject(path));
    EXPECT_EQ(snapshot(), saved);
    expectSettled();
}

}
