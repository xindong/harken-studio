#include "ActionManager.h"
#include "AssetPipeline/ImportAssetsCommand.h"
#include "AssetPipeline/MediaPool.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTime.h"
#include "Components/VTrack.h"
#include "Components/VVariable.h"
#include "Core/IPC/IPCServer.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/PartLayer.h"
#include "Core/StructureSettlement.h"
#include "Core/Timeline/TimeInheritance.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "LanguageContextService.h"
#include "ProjectManager.h"
#include "UndoCommands.h"
#include "Widgets/Common/ValueSegmentedControl.h"
#include "Widgets/GridEditor/DiscreteGridWidget.h"
#include "Widgets/GridEditor/GridEditorPanel.h"
#include "Widgets/GridEditor/SelectionListWidget.h"
#include "Widgets/Inspector/InspectorCustomizationBootstrap.h"
#include "Widgets/Inspector/InspectorPanel.h"
#include "Widgets/Selector/ObjectRefWidget.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QDataStream>
#include <QDoubleSpinBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>

#include <algorithm>
#include <functional>
#include <memory>
#include <tuple>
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
            if (item->parent && PartLayer::owningSegmentUnder(item->parent)) {
                EXPECT_TRUE(item->type == Type::Track || item->type == Type::Container);
            }
            if (const auto* selection = item->comp<VSelection>()) {
                EXPECT_EQ(selection->isPart(), PartLayer::isPart(*item));
                EXPECT_FALSE(selection->isPart() && selection->isQueue());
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

TEST_F(MusicAuthoringTest, OnlySoundsAndQueuesLoop)
{
    auto* container = create(nullptr, "List", Type::Container);
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* track = create(nullptr, "Seconds", Type::Track);
    auto* sound = create(container, "Hit", Type::Sound);
    EXPECT_TRUE(set(sound, "loopCount", 0).success);
    for (ProjectItem* item : {container, segment, track}) EXPECT_FALSE(set(item, "loopCount", 2).success);
    ASSERT_TRUE(set(container, "playType", 1).success);
    EXPECT_TRUE(set(container, "loopCount", 0).success);
    EXPECT_FALSE(set(segment, "loopCount", 2).success);
}

TEST_F(MusicAuthoringTest, BlendAndQueueKeepSeparatePlayTypes)
{
    auto* container = create(nullptr, "List", Type::Container);
    auto& selection = *container->comp<VSelection>();
    ASSERT_TRUE(set(container, "playType", 1).success);
    ASSERT_TRUE(set(container, "mode", 5).success);
    EXPECT_FALSE(selection.isBlendByRegion());
    ASSERT_TRUE(set(container, "playType", 1).success);
    EXPECT_TRUE(selection.isBlendByRegion());
    ASSERT_TRUE(set(container, "playType", 0).success);
    ASSERT_TRUE(set(container, "mode", 0).success);
    EXPECT_TRUE(selection.isQueue());
    ASSERT_TRUE(set(container, "mode", 4).success);
    EXPECT_FALSE(set(container, "playType", 0).success);
}

TEST_F(MusicAuthoringTest, InspectorOffersWhatCanBeWritten)
{
    registerBuiltinInspectorCustomizations();
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* track = create(segment, "Part", Type::Track);
    auto* part = create(segment, "Lead", Type::Container);
    auto* container = create(nullptr, "List", Type::Container);
    auto* sound = create(container, "Hit", Type::Sound);
    InspectorPanel panel;
    const auto check = [&](ProjectItem* item) {
        panel.showItemInspector(item);
        for (const auto& [property, control, value] : {
                 std::tuple{"loopCount", "prop_loopCount", QJsonValue(3)},
                 std::tuple{"playType", "prop_playType", QJsonValue(1)},
                 std::tuple{"time", "section_time", QJsonValue(QJsonObject{{QStringLiteral("inherit"), false}})}}) {
            SCOPED_TRACE(property);
            const auto editors = panel.findChildren<QWidget*>(QString::fromLatin1(control));
            const bool offered = std::any_of(editors.begin(), editors.end(),
                [&](const QWidget* editor) { return editor->isVisibleTo(&panel); });
            UndoRedoManager::instance().clear();
            EXPECT_EQ(offered, set(item, property, value).success);
            UndoRedoManager::instance().undo();
        }
    };
    for (ProjectItem* item : {segment, track, sound}) {
        SCOPED_TRACE(item->name.toStdString());
        check(item);
    }
    for (ProjectItem* item : {container, part})
        for (const auto mode : {SelectionMode::Random, SelectionMode::Sequence, SelectionMode::Match, SelectionMode::Blend})
            for (const auto playType : {SelectionPlayType::Single, SelectionPlayType::Queue}) {
                SCOPED_TRACE(item->name.toStdString());
                SCOPED_TRACE(static_cast<int>(mode));
                SCOPED_TRACE(static_cast<int>(playType));
                item->comp<VSelection>()->mode = mode;
                item->comp<VSelection>()->playType = playType;
                check(item);
            }
}

TEST_F(MusicAuthoringTest, InspectorFollowsAContainerIntoASegment)
{
    registerBuiltinInspectorCustomizations();
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* container = create(nullptr, "List", Type::Container);
    InspectorPanel panel;
    panel.showItemInspector(container);
    const auto offered = [&](const char* name) {
        return panel.findChild<QWidget*>(QString::fromLatin1(name))->isVisibleTo(&panel);
    };
    const auto expectOffered = [&](bool value) {
        QApplication::processEvents();
        for (const char* name : {"prop_playType", "section_time"}) EXPECT_EQ(offered(name), value) << name;
    };
    expectOffered(true);
    ASSERT_TRUE(manager().moveItem(container, segment));
    expectOffered(false);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    expectOffered(true);
}

TEST_F(MusicAuthoringTest, InspectorTimeShowsAndEditsTheEffectiveValue)
{
    registerBuiltinInspectorCustomizations();
    auto* music = create(nullptr, "Music", Type::Container);
    auto* segment = create(music, "Loop", Type::Segment);
    InspectorPanel panel;
    panel.showItemInspector(segment);
    auto* inherit = panel.findChild<QCheckBox*>(QStringLiteral("inherit_Time"));
    auto* tempo = panel.findChild<QDoubleSpinBox*>(QStringLiteral("prop_tempo"));
    auto* numerator = panel.findChild<QSpinBox*>(QStringLiteral("prop_timeSignatureNumerator"));
    const auto expectShown = [&](bool inherited) {
        const auto& time = *segment->comp<VTime>();
        EXPECT_EQ(time.inherit, inherited);
        EXPECT_EQ(inherit->isChecked(), inherited);
        EXPECT_EQ(tempo->isEnabled(), !inherited);
        EXPECT_NEAR(tempo->value(), time.effective.tempo(), 0.001);
        EXPECT_EQ(numerator->value(), time.effective.numerator);
    };
    expectShown(true);
    ASSERT_TRUE(set(music, "time", QJsonObject{{QStringLiteral("tempo"), 97.5},
                                               {QStringLiteral("timeSignature"), QStringLiteral("7/8")}}).success);
    expectShown(true);
    const TimeSettings inherited = segment->comp<VTime>()->effective;
    expectReversible("turn inherit off", [&] { inherit->click(); });
    expectShown(false);
    EXPECT_EQ(segment->comp<VTime>()->effective, inherited);
    expectReversible("edit the tempo", [&] { tempo->setValue(133.0); });
    expectReversible("edit the time signature", [&] { numerator->setValue(5); });
    expectShown(false);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    expectShown(false);
    expectReversible("inherit again", [&] { inherit->click(); });
    expectShown(true);
    EXPECT_EQ(segment->comp<VTime>()->effective, inherited);
}

TEST_F(MusicAuthoringTest, QueueRowsEditRepeatInOneStep)
{
    auto* list = create(nullptr, "List", Type::Container);
    create(list, "First", Type::Sound);
    create(list, "Second", Type::Sound);
    ASSERT_TRUE(set(list, "playType", 1).success);
    SelectionListWidget editor;
    editor.setBoundItem(list);
    const auto controls = [&] {
        return editor.findChildren<ValueSegmentedControl*>(QStringLiteral("selectionBehaviorRepeat"));
    };
    const auto expectShown = [&](uint32_t first, uint32_t second) {
        const auto rows = list->comp<VSelection>()->activeRows();
        ASSERT_EQ(rows.size(), 2u);
        ASSERT_EQ(controls().size(), 2);
        EXPECT_EQ(rows[0].repeat, first);
        EXPECT_EQ(rows[1].repeat, second);
        for (size_t row = 0; row < rows.size(); ++row) EXPECT_EQ(controls()[row]->value().toUInt(), rows[row].repeat);
    };
    expectShown(1, 1);
    expectReversible("repeat endlessly", [&] {
        for (auto* button : controls().front()->findChildren<QToolButton*>())
            if (button->property("segmentPosition").toString() == QLatin1String("last")) button->click();
    });
    expectShown(0, 1);
    expectReversible("count the repeats", [&] { emit controls().back()->segmentPicked(4); });
    expectShown(0, 4);
}

TEST_F(MusicAuthoringTest, NoneRowsAreMatchedAndEditedLikeOthers)
{
    auto* state = create(nullptr, "State", Type::Variable);
    auto* music = create(nullptr, "Music", Type::Container);
    auto* explore = create(music, "Explore", Type::Sound);
    auto* battle = create(music, "Battle", Type::Sound);
    auto* other = create(nullptr, "Other", Type::Container);
    ASSERT_TRUE(set(music, "mode", 4).success);
    GridEditorPanel panel;
    panel.bindItem(music);
    auto& editor = *panel.discreteGrid();
    const auto expectTargets = [&](const std::vector<QUuid>& targets) {
        const auto rows = music->comp<VSelection>()->matchGrid().rows;
        ASSERT_EQ(rows.size(), targets.size());
        ASSERT_EQ(editor.table()->rowCount(), static_cast<int>(targets.size()));
        for (size_t row = 0; row < targets.size(); ++row) {
            EXPECT_EQ(rows[row].target, targets[row]);
            const auto* target = manager().findItemByGuid(targets[row]);
            const auto* reference = qobject_cast<ObjectRefWidget*>(editor.table()->cellWidget(static_cast<int>(row), 1));
            EXPECT_EQ(reference->currentObjectID(), target ? target->objectID : 0u);
        }
    };
    const auto edit = [&](const char* what, const std::function<bool()>& change) {
        expectReversible(what, [&] { ASSERT_TRUE(change()); });
        QApplication::processEvents();
    };
    edit("add a condition", [&] { return editor.commitAddAxis(state->guid); });
    while (editor.table()->rowCount() > 0) edit("start empty", [&] { return editor.commitRemoveRow(0); });
    edit("add a child", [&] { return editor.commitAddRow(explore->guid); });
    edit("add another child", [&] { return editor.commitAddRow(battle->guid); });
    edit("add None", [&] { return editor.commitAddRow({}); });
    edit("match None by default", [&] {
        return editor.commitCellEdit(2, 0, static_cast<int>(state->comp<VVariable>()->defaultValue));
    });
    expectTargets({explore->guid, battle->guid, {}});
    EXPECT_EQ(editor.winnerRow(), 2);
    edit("play a child instead", [&] { return editor.commitReplaceRow(2, explore->guid); });
    expectTargets({explore->guid, battle->guid, explore->guid});
    edit("back to None", [&] { return editor.commitReplaceRow(2, {}); });
    edit("move a child away", [&] { return manager().moveItem(battle, other); });
    expectTargets({explore->guid, {}, {}});
    edit("delete a child", [&] { return manager().deleteItem(explore); });
    expectTargets({{}, {}, {}});
    EXPECT_EQ(editor.winnerRow(), 2);
}

TEST_F(MusicAuthoringTest, EnteringASegmentWrapsContentAndKeepsReferences)
{
    auto* lead = create(nullptr, "Lead", Type::Container);
    auto* variable = create(nullptr, "Intensity", Type::Variable);
    auto* low = create(lead, "Low", Type::Sound);
    auto* high = create(lead, "High", Type::Sound);
    auto* fills = create(lead, "Fills", Type::Container);
    auto* fill = create(fills, "Fill", Type::Sound);
    ASSERT_NE(fill, nullptr);
    ASSERT_TRUE(set(fills, "playType", 1).success);
    ASSERT_TRUE(set(lead, "mode", 4).success);
    SelectionData selections = lead->comp<VSelection>()->selections;
    DiscreteGridDef grid;
    grid.addAxis(variable->guid);
    for (const QUuid& target : {low->guid, high->guid, fills->guid, QUuid{}}) {
        grid.addRow(target);
        grid.setCell(static_cast<int>(grid.rows.size()) - 1, 0, static_cast<int>(grid.rows.size()));
    }
    ASSERT_TRUE(selections.setMatchGrid(grid));
    ASSERT_TRUE(set(lead, "selections", selections.toJson()).success);
    ASSERT_TRUE(set(lead, "variableResponse", 1).success);

    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* drums = create(battle, "Drums", Type::Track);
    ASSERT_NE(drums, nullptr);
    UndoRedoManager::instance().clear();
    expectReversible("enter", [&] { ASSERT_TRUE(manager().moveItem(lead, battle)); });
    ASSERT_EQ(lead->children.size(), 3u);
    const auto rows = lead->comp<VSelection>()->matchGrid().rows;
    ASSERT_EQ(rows.size(), 4u);
    for (size_t index = 0; index < 3; ++index) {
        const ProjectItem& track = *lead->children[index];
        EXPECT_EQ(track.type, Type::Track);
        EXPECT_EQ(rows[index].target, track.guid);
        ASSERT_EQ(track.children.size(), 1u);
        EXPECT_EQ(track.name, track.children.front()->name);
        ASSERT_EQ(track.comp<VTrack>()->clips.items.size(), 1u);
        EXPECT_EQ(track.comp<VTrack>()->clips.items.front().start, 0);
    }
    EXPECT_TRUE(rows.back().target.isNull());
    EXPECT_TRUE(fills->comp<VSelection>()->isQueue());

    expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(lead, QStringLiteral("Layers"))); });
    for (const auto& child : lead->children) {
        EXPECT_EQ(child->type, Type::Track);
        EXPECT_EQ(exitOf(child.get()), 10 * TimelineCoordinates::kNanosecondsPerSecond);
        EXPECT_FALSE(bounds(child.get()).exitFollowsContent);
    }
    expectReversible("delete a referenced child", [&] { ASSERT_TRUE(manager().deleteItem(lead->children.front().get())); });
    EXPECT_TRUE(lead->comp<VSelection>()->matchGrid().rows.front().target.isNull());
    EXPECT_EQ(lead->comp<VSelection>()->matchGrid().rows.size(), 4u);
}

TEST_F(MusicAuthoringTest, MovingTracksBetweenLayersKeepsTheirTiming)
{
    auto* seconds = create(nullptr, "Lead", Type::Track);
    auto* hit = create(seconds, "Hit", Type::Sound);
    place(seconds, hit, -500000000LL, 4500000000LL);
    moveMarker(seconds, MarkerKind::Exit, 3000000000LL);
    auto* battle = create(nullptr, "Battle", Type::Segment);
    ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("tempo"), 90}}).success);
    const auto toTicks = [&](int64_t nanoseconds) {
        return TimelineCoordinates::fromNanoseconds(nanoseconds, battle->comp<VSegment>()->segmentTime).value;
    };
    const auto clip = [&]() -> const Clip& { return seconds->comp<VTrack>()->clips.items.front(); };

    expectReversible("enter an empty Segment", [&] { ASSERT_TRUE(manager().moveItem(seconds, battle)); });
    EXPECT_EQ(clip().start, toTicks(-500000000LL));
    EXPECT_EQ(exitOf(battle), toTicks(3000000000LL));
    EXPECT_FALSE(bounds(battle).exitFollowsContent);

    auto* other = create(nullptr, "Other", Type::Track);
    moveMarker(other, MarkerKind::Exit, 1000000000LL);
    expectReversible("enter a Segment that has parts", [&] { ASSERT_TRUE(manager().moveItem(other, battle)); });
    EXPECT_EQ(exitOf(battle), toTicks(3000000000LL));

    expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(seconds, QStringLiteral("Layers"))); });
    EXPECT_NEAR(static_cast<double>(clip().start), -500000000.0, 1e6);
    EXPECT_NEAR(static_cast<double>(exitOf(seconds)), 3000000000.0, 1e6);

    ASSERT_EQ(manager().setClipboard({seconds}, ProjectManager::ClipboardOp::Copy), 1);
    expectReversible("paste a copy", [&] { ASSERT_EQ(manager().pasteClipboard(battle).size(), 1u); });
    EXPECT_EQ(battle->children.back()->comp<VTrack>()->clips.items.front().start, toTicks(clip().start));
    ASSERT_EQ(manager().setClipboard({other}, ProjectManager::ClipboardOp::Copy), 1);
    ASSERT_TRUE(manager().deleteItem(battle));
    expectReversible("paste a part whose Segment is gone", [&] {
        ASSERT_EQ(manager().pasteClipboardAtBucketRoot(QStringLiteral("Layers")).size(), 1u);
    });
}

TEST_F(MusicAuthoringTest, CreatingInsideAPartContainerWrapsToo)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* group = create(battle, "Lead", Type::Container);
    EXPECT_FALSE(set(group, "playType", 1).success);
    expectReversible("create a Sound", [&] { create(group, "Hit", Type::Sound); });
    ASSERT_EQ(group->children.size(), 1u);
    EXPECT_EQ(group->children.front()->type, Type::Track);
    ProjectItem* track = group->children.front().get();
    expectReversible("group a part", [&] {
        ASSERT_NE(manager().createParentContainer({track}, Type::Container, QStringLiteral("Inner")), nullptr);
    });
    EXPECT_EQ(track->parent->name, QStringLiteral("Inner"));
    EXPECT_TRUE(PartLayer::isPart(*track->parent));
}

TEST_F(MusicAuthoringTest, ImportedAudioBecomesAPartOfItsOwnLength)
{
    MediaPool::instance();
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* lead = create(battle, "Lead", Type::Container);
    const QString path = directory_.filePath(QStringLiteral("OneSecond.wav"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 rate = 48000;
    const QByteArray samples(rate * 2, '\0');
    stream.writeRawData("RIFF", 4);
    stream << quint32(36 + samples.size());
    stream.writeRawData("WAVEfmt ", 8);
    stream << quint32(16) << quint16(1) << quint16(1) << rate << rate * 2 << quint16(2) << quint16(16);
    stream.writeRawData("data", 4);
    stream << quint32(samples.size());
    stream.writeRawData(samples.constData(), static_cast<int>(samples.size()));
    ASSERT_EQ(file.write(bytes), bytes.size());
    file.close();

    auto* binding = findFileBindingForItem(*manager().currentProject(), battle);
    expectReversible("import", [&] {
        ASSERT_EQ(ImportAssetsCommand::pushImport({path}, binding, lead)->importedIDs().size(), 1);
    });
    ASSERT_EQ(lead->children.size(), 1u);
    const auto& track = *lead->children.front();
    ASSERT_EQ(track.type, Type::Track);
    const Clip& clip = track.comp<VTrack>()->clips.items.front();
    EXPECT_EQ(clip.start, 0);
    EXPECT_EQ(clip.duration, TimelineCoordinates::fromSeconds(1.0, battle->comp<VSegment>()->segmentTime).value);
}

TEST_F(MusicAuthoringTest, GoingIntoASegmentAndOutAgainKeepsSelectionRowsAndRules)
{
    auto* intensity = create(nullptr, "Intensity", Type::Variable);
    auto* lead = create(nullptr, "Lead", Type::Container);
    auto* low = create(lead, "LeadLow", Type::Sound);
    auto* high = create(lead, "LeadHigh", Type::Sound);
    ASSERT_TRUE(set(lead, "mode", 4).success);
    ASSERT_TRUE(set(lead, "variableResponse", 1).success);
    SelectionData selections = lead->comp<VSelection>()->selections;
    DiscreteGridDef grid;
    grid.addAxis(intensity->guid);
    int value = 0;
    for (const QUuid& target : {low->guid, high->guid, QUuid{}}) {
        grid.addRow(target);
        grid.setCell(value, 0, value + 1);
        ++value;
    }
    ASSERT_TRUE(selections.setMatchGrid(grid));
    ASSERT_TRUE(set(lead, "selections", selections.toJson()).success);
    TransitionTableDef table = canonicalTransitionTable();
    table.rules.front().exitAt = TransitionExitAt::NextMeasure;
    TransitionRuleDef silence = canonicalTransitionRule();
    silence.target = TransitionEndpoint::none();
    silence.exitAt = TransitionExitAt::NextMeasure;
    silence.fadeOut.durationSeconds = 0.2f;
    ASSERT_TRUE(table.addRule(silence));
    ASSERT_TRUE(set(lead, "transitions", table.toJson()).success);
    auto* battle = create(nullptr, "Battle", Type::Segment);
    create(battle, "Drums", Type::Track);

    const auto& selection = *lead->comp<VSelection>();
    const auto enterAt = [&] {
        return TransitionSemantics::effectiveRule(selection, selection.transitions.rules.front()).enterAt.value;
    };
    expectReversible("drag into the Segment", [&] { ASSERT_TRUE(manager().moveItem(lead, battle)); });
    const auto rowsInside = selection.selections.match.shared.matchRows;
    EXPECT_EQ(rowsInside[0].target, lead->children[0]->guid);
    EXPECT_EQ(rowsInside[1].target, lead->children[1]->guid);
    EXPECT_TRUE(rowsInside[2].target.isNull());
    EXPECT_EQ(selection.transitions, table);
    EXPECT_EQ(enterAt(), TransitionEnterAt::SamePosition);

    const int64_t exit = exitOf(battle);
    expectReversible("drag out again", [&] {
        ASSERT_TRUE(manager().moveItemToBucketRoot(lead, QString::fromLatin1(ItemTypeCatalog::kLayersFolderName)));
    });
    EXPECT_EQ(selection.selections.match.shared.matchRows, rowsInside);
    EXPECT_EQ(selection.transitions, table);
    EXPECT_EQ(enterAt(), TransitionEnterAt::EntryPoint);
    for (const auto& child : lead->children) {
        ASSERT_EQ(child->type, Type::Track);
        EXPECT_EQ(TimelineCoordinates::fromNanoseconds(exitOf(child.get()),
                      battle->comp<VSegment>()->segmentTime).value, exit);
    }
}

TEST_F(MusicAuthoringTest, PartsKeepTheirPlaceWhenCutIntoAnotherSegment)
{
    auto* slow = create(nullptr, "Slow", Type::Segment);
    auto* fast = create(nullptr, "Fast", Type::Segment);
    ASSERT_TRUE(set(slow, "time", QJsonObject{{QStringLiteral("tempo"), 60}}).success);
    ASSERT_TRUE(set(fast, "time", QJsonObject{{QStringLiteral("tempo"), 180}}).success);
    auto* lead = create(slow, "Lead", Type::Container);
    auto* high = create(lead, "High", Type::Track);
    auto* hit = create(high, "Hit", Type::Sound);
    place(high, hit, 960, 1920);
    const auto seconds = [](const ProjectItem* segment, int64_t ticks) {
        return *TimelineCoordinates::toSeconds(ticks, segment->comp<VSegment>()->segmentTime);
    };
    const auto clip = [&]() -> const Clip& { return high->comp<VTrack>()->clips.items.front(); };
    const double start = seconds(slow, clip().start);
    const double duration = seconds(slow, clip().duration);
    const int64_t exit = 4800;
    moveMarker(fast, MarkerKind::Exit, exit);
    ASSERT_EQ(manager().setClipboard({lead}, ProjectManager::ClipboardOp::Cut), 1);
    expectReversible("cut and paste", [&] { ASSERT_EQ(manager().pasteClipboard(fast).size(), 1u); });
    EXPECT_NEAR(seconds(fast, clip().start), start, 1e-3);
    EXPECT_NEAR(seconds(fast, clip().duration), duration, 1e-3);
    EXPECT_EQ(exitOf(fast), exit);
}

TEST_F(MusicAuthoringTest, AnnouncedLayerChangesAreTheOnesThatHappen)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* group = create(battle, "Group", Type::Container);
    auto* lead = create(nullptr, "Lead", Type::Container);
    create(lead, "Low", Type::Sound);
    create(lead, "High", Type::Track);
    auto* fills = create(lead, "Fills", Type::Container);
    create(fills, "Fill", Type::Sound);
    auto* playlist = create(nullptr, "Playlist", Type::Container);
    create(playlist, "Song", Type::Segment);
    ASSERT_TRUE(set(playlist, "playType", 1).success);
    auto* solo = create(nullptr, "Solo", Type::Track);

    QStringList wrapped;
    QStringList detached;
    const auto connection = QObject::connect(&manager(), &ProjectManager::layersSettled,
        [&](const QStringList& tracks, const QStringList& released) {
            wrapped = tracks;
            detached = released;
        });
    const auto move = [&](ProjectItem* item, ProjectItem* destination) {
        SCOPED_TRACE(item->name.toStdString());
        QStringList announced;
        for (const ProjectItem* child : PartArrival::plan(*item, destination).wrapped) announced.append(child->name);
        wrapped.clear();
        detached.clear();
        ASSERT_TRUE(destination ? manager().moveItem(item, destination)
            : manager().moveItemToBucketRoot(item, QString::fromLatin1(ItemTypeCatalog::kLayersFolderName)));
        EXPECT_EQ(QSet<QString>(wrapped.begin(), wrapped.end()), QSet<QString>(announced.begin(), announced.end()));
    };
    move(lead, battle);
    EXPECT_EQ(wrapped.size(), 2);
    move(playlist, group);
    EXPECT_EQ(wrapped, QStringList{QStringLiteral("Playlist")});
    move(solo, group);
    EXPECT_TRUE(wrapped.isEmpty());
    move(lead, group);
    EXPECT_TRUE(wrapped.isEmpty() && detached.isEmpty());
    move(lead, nullptr);
    EXPECT_EQ(detached.size(), 3);
    QObject::disconnect(connection);
}

TEST_F(MusicAuthoringTest, RolledBackAutomationMovesRestoreBothLayers)
{
    auto* home = create(nullptr, "Home", Type::Layer);
    auto* lead = create(home, "Lead", Type::Container);
    auto* seconds = create(lead, "Seconds", Type::Track);
    auto* hit = create(seconds, "Hit", Type::Sound);
    place(seconds, hit, -500000000LL, 4500000000LL);
    create(lead, "Loose", Type::Sound);
    auto* battle = create(nullptr, "Battle", Type::Segment);
    ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("tempo"), 90}}).success);

    registerContainerActions(ActionManager::instance(), &manager());
    IPCServer server(nullptr, nullptr, CommandHost::Cli);
    server.setProjectManager(&manager());
    server.setAppState(IPCServer::AppState::Ready);
    const auto handle = [](const ProjectItem* item) { return item->guid.toString(QUuid::WithoutBraces); };
    const QJsonArray requests{
        QJsonObject{{QStringLiteral("cmd"), QStringLiteral("add_child_to_container")},
                    {QStringLiteral("args"), QJsonObject{{QStringLiteral("container_path"), handle(battle)},
                                                         {QStringLiteral("child_path"), handle(lead)}}}},
        QJsonObject{{QStringLiteral("cmd"), QStringLiteral("set_container_property")},
                    {QStringLiteral("args"), QJsonObject{{QStringLiteral("container_path"), handle(lead)},
                                                         {QStringLiteral("property"), QStringLiteral("volume")},
                                                         {QStringLiteral("value"), -6.0}}}}};
    const auto run = [&](const char* command, const QJsonObject& args) {
        const auto response = server.dispatchCommand(QString::fromLatin1(command), args);
        EXPECT_EQ(response.value(QStringLiteral("status")), QStringLiteral("ok"))
            << command << QJsonDocument(response).toJson().toStdString();
        return response.value(QStringLiteral("result")).toObject();
    };
    const std::string before = snapshot();
    const QJsonObject transaction{{QStringLiteral("tx_id"),
        run("preview_actions", {{QStringLiteral("actions"), requests}}).value(QStringLiteral("tx_id"))}};
    run("confirm_actions", transaction);
    run("apply_actions", transaction);
    EXPECT_EQ(lead->parent, battle);
    EXPECT_EQ(lead->children.back()->type, Type::Track);
    run("rollback_actions", transaction);
    EXPECT_EQ(snapshot(), before);
    expectSettled();
}

TEST_F(MusicAuthoringTest, OnlyEditableTransitionFieldsAcceptEdits)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* queue = create(nullptr, "Playlist", Type::Container);
    auto* places = create(nullptr, "Places", Type::Container);
    auto* lead = create(battle, "Lead", Type::Container);
    ASSERT_TRUE(set(queue, "playType", 1).success);
    for (ProjectItem* container : {places, lead}) {
        ASSERT_TRUE(set(container, "mode", 4).success);
        ASSERT_TRUE(set(container, "variableResponse", 1).success);
    }
    using Edit = std::pair<const char*, std::function<void(TransitionRuleDef&)>>;
    const std::vector<Edit> edits{
        {"exitAt", [](auto& rule) { rule.exitAt = TransitionExitAt::NextMeasure; }},
        {"enterAt", [](auto& rule) { rule.enterAt = TransitionEnterAt::SamePosition; }},
        {"fadeOut", [](auto& rule) { rule.fadeOut.durationSeconds = 1.0f; }},
        {"fadeIn", [](auto& rule) { rule.fadeIn.durationSeconds = 1.0f; }},
        {"postExit", [](auto& rule) { rule.postExit = false; }},
        {"preEntry", [](auto& rule) { rule.preEntry = false; }},
        {"whenLate", [](auto& rule) { rule.whenLate = TransitionWhenLate::StayOnTime; }}};
    for (ProjectItem* container : {queue, places, lead}) {
        auto* child = create(container, "First", container == lead ? Type::Track : Type::Sound);
        const auto& selection = *container->comp<VSelection>();
        const std::vector<TransitionEndpoint> endpoints{
            TransitionEndpoint::any(), TransitionEndpoint::none(), TransitionEndpoint::of(child->guid)};
        for (const auto& source : endpoints)
            for (const auto& target : endpoints) {
                TransitionTableDef table = canonicalTransitionTable();
                TransitionRuleDef rule = canonicalTransitionRule();
                rule.source = source;
                rule.target = target;
                if (!rule.isDefault()) table.rules.push_back(rule);
                SCOPED_TRACE((container->name + QStringLiteral(": ") + source.toString()
                              + QStringLiteral(" > ") + target.toString()).toStdString());
                const bool possible = !(source.isNone() && target.isNone());
                ASSERT_EQ(set(container, "transitions", table.toJson()).success, possible);
                if (!possible) continue;
                const QJsonObject effective = TransitionSemantics::effectiveJson(selection).last().toObject();
                for (const auto& [field, edit] : edits) {
                    SCOPED_TRACE(field);
                    const QString name = QString::fromLatin1(field);
                    const bool fixed = effective.value(QStringLiteral("locked")).toArray().contains(name)
                        || effective.value(QStringLiteral("unused")).toArray().contains(name);
                    TransitionTableDef edited = table;
                    edit(edited.rules.back());
                    EXPECT_EQ(set(container, "transitions", edited.toJson()).success, !fixed);
                    ASSERT_TRUE(set(container, "transitions", table.toJson()).success);
                }
            }
    }
}

TEST_F(MusicAuthoringTest, TransitionsFollowTheirLayerModeAndChildren)
{
    auto* places = create(nullptr, "Places", Type::Container);
    auto* forest = create(places, "Forest", Type::Track);
    auto* cave = create(places, "Cave", Type::Track);
    EXPECT_FALSE(set(places, "transitions", canonicalTransitionTable().toJson()).success);
    ASSERT_TRUE(set(places, "mode", 4).success);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    const auto& selection = *places->comp<VSelection>();
    TransitionTableDef table = canonicalTransitionTable();
    TransitionRuleDef rule = canonicalTransitionRule();
    rule.source = TransitionEndpoint::of(forest->guid);
    rule.target = TransitionEndpoint::none();
    rule.exitAt = TransitionExitAt::NextMeasure;
    ASSERT_TRUE(table.addRule(rule));
    rule.source = TransitionEndpoint::of(cave->guid);
    rule.exitAt.reset();
    ASSERT_TRUE(table.addRule(rule));
    ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
    const auto exits = [&] {
        std::vector<TransitionExitAt> result;
        for (const auto& row : selection.transitions.rules)
            result.push_back(TransitionSemantics::effectiveRule(selection, row).exitAt.value);
        return result;
    };
    using Exit = TransitionExitAt;
    EXPECT_EQ(exits(), (std::vector{Exit::ExitPoint, Exit::NextMeasure, Exit::ExitPoint}));

    auto* battle = create(nullptr, "Battle", Type::Segment);
    expectReversible("enter a Segment", [&] { ASSERT_TRUE(manager().moveItem(places, battle)); });
    EXPECT_EQ(selection.transitions, table);
    EXPECT_EQ(exits(), (std::vector{Exit::NextBeat, Exit::NextMeasure, Exit::NextBeat}));

    ASSERT_TRUE(set(places, "variableResponse", 0).success);
    EXPECT_FALSE(set(places, "transitions", canonicalTransitionTable().toJson()).success);
    EXPECT_EQ(selection.transitions, table);
    expectReversible("delete an endpoint", [&] { ASSERT_TRUE(manager().deleteItem(forest)); });
    EXPECT_EQ(selection.transitions.rules.size(), 2u);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    EXPECT_EQ(exits(), (std::vector{Exit::NextBeat, Exit::NextBeat}));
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
    auto* variable = create(nullptr, "Intensity", Type::Variable);
    SelectionData selections = music->comp<VSelection>()->selections;
    ASSERT_FALSE(selections.random.shared.entries.empty());
    selections.random.shared.entries.front().occurrences.front().repeat = 0;
    DiscreteGridDef grid;
    grid.addAxis(variable->guid);
    grid.addRow(segment->guid);
    grid.addRow(QUuid{});
    grid.setCell(0, 0, 1);
    grid.setCell(1, 0, 2);
    ASSERT_TRUE(selections.setMatchGrid(grid));
    ASSERT_TRUE(set(music, "selections", selections.toJson()).success);

    const std::string saved = snapshot();
    const QString path = manager().currentProject()->projectPath;
    ASSERT_TRUE(manager().saveProject());
    manager().closeProject();
    ASSERT_TRUE(manager().loadProject(path));
    EXPECT_EQ(snapshot(), saved);
    expectSettled();
}

}
