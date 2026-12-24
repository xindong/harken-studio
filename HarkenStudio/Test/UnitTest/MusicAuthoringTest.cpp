#include "ActionManager.h"
#include "AssetPipeline/ImportAssetsCommand.h"
#include "AssetPipeline/MediaPool.h"
#include "Components/VAction.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "Components/VVariable.h"
#include "Core/IPC/IPCServer.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/ObjectRegistry.h"
#include "Core/PartLayer.h"
#include "Core/StructureSettlement.h"
#include "Core/ThemeManager.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "LanguageContextService.h"
#include "PlatformContextService.h"
#include "ProjectManager.h"
#include "Tooling/Harkenizer/Core/CurrentWorldProjectAdapter.h"
#include "UndoCommands.h"
#include "Widgets/Common/CountSpinBox.h"
#include "Widgets/Common/ListFooter.h"
#include "Widgets/GridEditor/DiscreteGridWidget.h"
#include "Widgets/GridEditor/GridEditorPanel.h"
#include "Widgets/GridEditor/GridEditorWidget.h"
#include "Widgets/GridEditor/MixingEditorWidget.h"
#include "Widgets/GridEditor/SelectionListWidget.h"
#include "Widgets/GridEditor/TransitionRuleRow.h"
#include "Widgets/GridEditor/TransitionTableWidget.h"
#include "Widgets/Inspector/InspectorCustomizationBootstrap.h"
#include "Widgets/Inspector/InspectorPanel.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/Selector/SelectorWindow.h"
#include "Widgets/Shared/RefIdMime.h"
#include "Widgets/Timeline/TimelineEditorPanel.h"
#include "Widgets/TransitionFade/TransitionFadeEditor.h"
#include "Widgets/TransitionFade/TransitionFadeTimeline.h"

#include <gtest/gtest.h>

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDataStream>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <set>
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
            {{QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("property"), QString::fromLatin1(property)},
             {QStringLiteral("value"), value}}, ActionSource::GUI, nullptr);
    }

    static SelectorWindow* openPicker()
    {
        for (auto* window : QApplication::topLevelWidgets())
            if (auto* picker = qobject_cast<SelectorWindow*>(window); picker && picker->isVisible()) return picker;
        return nullptr;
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
            for (const auto& child : item->children()) visit(child.get());
        };
        for (auto* binding : manager().currentProject()->allFileBindings())
            if (binding->rootItem) visit(binding->rootItem.get());
        return items;
    }

    static QJsonObject rowsByRank(QJsonObject table)
    {
        QJsonArray entries = table.value(QStringLiteral("entries")).toArray();
        std::vector<int> orders;
        for (const auto& entry : entries)
            for (const auto& row : entry.toObject().value(QStringLiteral("occurrences")).toArray())
                orders.push_back(row.toObject().value(QStringLiteral("order")).toInt());
        std::sort(orders.begin(), orders.end());
        for (qsizetype index = 0; index < entries.size(); ++index) {
            QJsonObject entry = entries.at(index).toObject();
            QJsonArray rows = entry.value(QStringLiteral("occurrences")).toArray();
            for (qsizetype position = 0; position < rows.size(); ++position) {
                QJsonObject row = rows.at(position).toObject();
                row.insert(QStringLiteral("order"), static_cast<qint64>(
                    std::lower_bound(orders.begin(), orders.end(), row.value(QStringLiteral("order")).toInt())
                    - orders.begin()));
                rows.replace(position, row);
            }
            entry.insert(QStringLiteral("occurrences"), rows);
            entries.replace(index, entry);
        }
        if (!entries.isEmpty()) table.insert(QStringLiteral("entries"), entries);
        return table;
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
        const QJsonObject source = rowsByRank(value.toObject());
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
            for (const auto& child : item->children()) children.append(child->guid().toString());
            objects.insert(item->guid().toString(), QJsonObject{
                {QStringLiteral("name"), item->name()},
                {QStringLiteral("components"), components},
                {QStringLiteral("children"), children}});
        }
        return QJsonDocument(objects).toJson(QJsonDocument::Indented).toStdString();
    }

    static void expectSettled()
    {
        for (ProjectItem* item : allItems()) {
            SCOPED_TRACE(item->name().toStdString());
            if (const auto* track = item->comp<VTrack>(); track && PartLayer::isPart(*item)) {
                EXPECT_TRUE(track->markers.empty());
                EXPECT_FALSE(track->exitFollowsContent);
            }
            if (item->parent() && PartLayer::owningSegmentUnder(item->parent())) {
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
                for (const Marker& marker : state.bounds.markers.items) EXPECT_GE(marker.position, 0);
            }
            if (const auto* track = item->comp<VTrack>())
                for (const Clip& clip : track->clips.items)
                    EXPECT_LT(clip.stableOccurrenceOrdinal, track->clips.occurrenceOrdinalHighWater);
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

    static void expectIndexed()
    {
        const auto& project = *manager().currentProject();
        const auto& index = project.registry();
        ObjectRegistry rebuilt;
        ASSERT_TRUE(rebuilt.loadFromProject(project));
        ASSERT_EQ(index.size(), rebuilt.size());
        const auto links = [](const ObjectRegistry& registry, const QUuid& guid) {
            std::multiset<std::tuple<QUuid, QUuid, RefRole>> result;
            for (const auto& reference : registry.referencesFrom(guid))
                result.emplace(reference.sourceObject, reference.target, reference.role);
            return result;
        };
        for (const QUuid& guid : rebuilt.guids()) {
            ASSERT_NE(index.entry(guid), nullptr);
            EXPECT_EQ(index.entry(guid)->owner, rebuilt.entry(guid)->owner);
            EXPECT_EQ(links(index, guid), links(rebuilt, guid));
        }
    }

    static void expectReopensUnchanged()
    {
        const std::string saved = snapshot();
        const QString path = manager().currentProject()->projectPath;
        ASSERT_TRUE(manager().saveProject());
        ASSERT_TRUE(manager().closeProject());
        ASSERT_TRUE(manager().loadProject(path));
        ASSERT_EQ(snapshot(), saved);
        expectSettled();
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

TEST_F(MusicAuthoringTest, ExitFollowsContentUntilItIsEdited)
{
    auto* segment = create(nullptr, "Music", Type::Segment);
    auto* first = create(segment, "First", Type::Track);
    auto* second = create(segment, "Second", Type::Track);
    const int64_t empty = exitOf(segment);
    EXPECT_EQ(empty, TimelineCoordinates::fromSeconds(10.0, segment->comp<VSegment>()->clock()).value);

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
    EXPECT_FALSE(set(group, "time", QJsonObject{{QStringLiteral("tempo"), 90}}).success);
    expectSettled();

    place(track, create(track, "Theme", Type::Sound), -480, 5760);
    moveMarker(segment, MarkerKind::Exit, 3840);
    const TimelineItemResolver resolve = [](const QUuid& guid) { return manager().findItemByGuid(guid); };
    const auto part = TimelineSemantics::nominalSpanOf(*track, resolve);
    const auto whole = TimelineSemantics::nominalSpanOf(*segment, resolve);
    ASSERT_TRUE(part && whole);
    EXPECT_EQ(part.nominal, whole.nominal);
    EXPECT_EQ(part.pickup, 480);
    EXPECT_EQ(part.tail, 1440);
}

TEST_F(MusicAuthoringTest, OnlySegmentsHaveTimeAndKeepItWhereverTheyGo)
{
    auto* music = create(nullptr, "Music", Type::Container);
    auto* segment = create(music, "Loop", Type::Segment);
    auto* track = create(nullptr, "Seconds", Type::Track);
    const QJsonObject time{{QStringLiteral("tempo"), 90}, {QStringLiteral("timeSignature"), QStringLiteral("3/4")}};
    for (ProjectItem* item : {music, track}) EXPECT_FALSE(set(item, "time", time).success);
    EXPECT_FALSE(set(segment, "time", QJsonObject{}).success);
    EXPECT_FALSE(set(segment, "time", QJsonObject{{QStringLiteral("inherit"), true}}).success);

    auto* part = create(segment, "Part", Type::Track);
    place(part, create(part, "Hit", Type::Sound), 0, 1920);
    const auto clips = part->comp<VTrack>()->clips;
    expectReversible("set the time", [&] { ASSERT_TRUE(set(segment, "time", time).success); });
    EXPECT_EQ(part->comp<VTrack>()->clips, clips);
    expectReversible("change the tempo alone", [&] {
        ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 100}}).success);
    });
    const TimeSettings kept = segment->comp<VSegment>()->time;
    EXPECT_NEAR(kept.tempo(), 100.0, 0.001);
    EXPECT_EQ(kept.timeSignature(), QStringLiteral("3/4"));

    std::vector<ProjectItem*> copies;
    expectReversible("duplicate", [&] { ASSERT_EQ(manager().duplicateItems({segment}).size(), 1); });
    copies.push_back(music->children().back().get());
    ASSERT_EQ(manager().setClipboard({segment}, ProjectManager::ClipboardOp::Copy), 1);
    expectReversible("paste at the top level", [&] {
        const auto items = manager().pasteClipboardAtBucketRoot(QString::fromLatin1(ItemTypeCatalog::kLayersFolderName));
        ASSERT_EQ(items.size(), 1u);
        copies.push_back(items.front());
    });
    expectReversible("move", [&] { ASSERT_TRUE(manager().moveItem(segment, track)); });
    copies.push_back(segment);
    for (const ProjectItem* copy : copies) EXPECT_EQ(copy->comp<VSegment>()->time, kept);
    expectReopensUnchanged();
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
                 std::tuple{"playType", "prop_playType", QJsonValue(1)}}) {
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
        SCOPED_TRACE(item->name().toStdString());
        check(item);
    }
    for (ProjectItem* item : {container, part})
        for (const auto mode : {SelectionMode::Random, SelectionMode::Sequence, SelectionMode::Match, SelectionMode::Blend})
            for (const auto playType : {SelectionPlayType::Single, SelectionPlayType::Queue}) {
                SCOPED_TRACE(item->name().toStdString());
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
        EXPECT_EQ(offered("prop_playType"), value);
    };
    expectOffered(true);
    ASSERT_TRUE(manager().moveItem(container, segment));
    expectOffered(false);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    expectOffered(true);
}

TEST_F(MusicAuthoringTest, TimelineShowsAndEditsTheTimeOfTheSegment)
{
    auto* segment = create(nullptr, "Loop", Type::Segment);
    TimelineEditorPanel panel;
    panel.bindItem(segment);
    auto* tempo = panel.findChild<QDoubleSpinBox*>(QStringLiteral("timelineTempo"));
    auto* numerator = panel.findChild<QSpinBox*>(QStringLiteral("timelineTimeSignatureNumerator"));
    const auto expectShown = [&](double bpm, int beats) {
        QApplication::processEvents();
        const auto& time = segment->comp<VSegment>()->time;
        EXPECT_NEAR(time.tempo(), bpm, 0.001);
        EXPECT_EQ(time.numerator, beats);
        EXPECT_NEAR(tempo->value(), bpm, 0.001);
        EXPECT_EQ(numerator->value(), beats);
    };
    expectShown(120.0, 4);
    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 97.5},
                                                 {QStringLiteral("timeSignature"), QStringLiteral("7/8")}}).success);
    expectShown(97.5, 7);
    expectReversible("edit the tempo", [&] { tempo->setValue(133.0); });
    expectReversible("edit the time signature", [&] { numerator->setValue(5); });
    expectShown(133.0, 5);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    expectShown(133.0, 7);
}

TEST_F(MusicAuthoringTest, RowsRepeatWhereverOneRowPlaysAtATime)
{
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* list = create(nullptr, "List", Type::Container);
    auto* part = create(segment, "Part", Type::Container);
    SelectionListWidget editor;
    for (ProjectItem* container : {list, part}) {
        create(container, "Row", container == part ? Type::Track : Type::Sound);
        for (const auto mode : {SelectionMode::Random, SelectionMode::Sequence, SelectionMode::Match, SelectionMode::Blend})
            for (const auto playType : {SelectionPlayType::Single, SelectionPlayType::Queue}) {
                SCOPED_TRACE(testing::Message() << container->name().toStdString() << ' ' << int(mode) << ' ' << int(playType));
                auto& selection = *container->comp<VSelection>();
                selection.mode = mode;
                selection.playType = playType;
                const bool repeats = container == list && (mode == SelectionMode::Random || mode == SelectionMode::Sequence);
                EXPECT_EQ(selection.rowsRepeat(), repeats);
                editor.setBoundItem(nullptr);
                editor.setBoundItem(container);
                const auto* header = editor.findChild<QWidget*>(QStringLiteral("selectionChildRepeatHeader"));
                EXPECT_EQ(!header->isHidden(), repeats);
            }
    }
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
        return editor.findChildren<CountSpinBox*>(QStringLiteral("selectionBehaviorRepeat"));
    };
    const auto expectShown = [&](uint32_t first, uint32_t second) {
        const auto rows = list->comp<VSelection>()->activeRows();
        ASSERT_EQ(rows.size(), 2u);
        ASSERT_EQ(controls().size(), 2);
        EXPECT_EQ(rows[0].repeat, first);
        EXPECT_EQ(rows[1].repeat, second);
        for (size_t row = 0; row < rows.size(); ++row) EXPECT_EQ(static_cast<uint32_t>(controls()[row]->value()), rows[row].repeat);
    };
    expectShown(1, 1);
    expectReversible("repeat endlessly", [&] { controls().front()->stepDown(); });
    expectShown(0, 1);
    expectReversible("count the repeats", [&] { controls().back()->setValue(4); });
    expectShown(0, 4);
}

TEST_F(MusicAuthoringTest, CountsStepAndTypeBetweenEndlessAndNumbers)
{
    CountSpinBox count;
    count.resize(200, 24);
    count.show();
    auto& edit = *count.findChild<QLineEdit*>();
    int commits = 0;
    QObject::connect(&count, &QSpinBox::valueChanged, [&] { ++commits; });
    const auto type = [&](const QString& text) {
        edit.selectAll();
        edit.insert(text);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(&count, &enter);
    };
    count.setCount(5);
    EXPECT_EQ(commits, 0);
    count.stepBy(-10);
    EXPECT_EQ(count.value(), 1);
    count.stepDown();
    EXPECT_EQ(count.value(), 0);
    EXPECT_EQ(count.text(), QStringLiteral("Inf"));
    count.stepDown();
    EXPECT_EQ(count.value(), 0);
    count.stepUp();
    EXPECT_EQ(count.value(), 1);
    EXPECT_EQ(commits, 3);
    for (const auto& [text, value] : {std::pair{"12", 12}, std::pair{"inf", 0}, std::pair{"7", 7}, std::pair{"0", 0},
                                      std::pair{"3", 3}, std::pair{"in", 3}}) {
        SCOPED_TRACE(text);
        type(QString::fromLatin1(text));
        EXPECT_EQ(count.value(), value);
        EXPECT_EQ(count.text(), value == 0 ? QStringLiteral("Inf") : QString::number(value));
    }
    commits = 0;
    edit.selectAll();
    edit.insert(QStringLiteral("8"));
    count.stepUp();
    EXPECT_EQ(count.value(), 9);
    EXPECT_EQ(commits, 1);
    edit.selectAll();
    edit.insert(QStringLiteral("20"));
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&count, &escape);
    EXPECT_EQ(count.text(), QStringLiteral("9"));
    count.clearFocus();
    EXPECT_EQ(count.value(), 9);
    EXPECT_EQ(commits, 1);

    count.setMinimum(1);
    count.setCount(4);
    type(QStringLiteral("Inf"));
    EXPECT_EQ(count.value(), 4);
    count.stepBy(-10);
    EXPECT_EQ(count.value(), 1);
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
            const auto* reference = qobject_cast<ObjectRefWidget*>(editor.table()->cellWidget(static_cast<int>(row), 1));
            EXPECT_EQ(reference->currentGuid(), targets[row]);
        }
    };
    const auto edit = [&](const char* what, const std::function<bool()>& change) {
        expectReversible(what, [&] { ASSERT_TRUE(change()); });
        QApplication::processEvents();
    };
    edit("add a condition", [&] { return editor.commitAddAxis(state->guid()); });
    while (editor.table()->rowCount() > 0) edit("start empty", [&] { return editor.commitRemoveRow(0); });
    edit("add a child", [&] { return editor.commitAddRow(explore->guid()); });
    edit("add another child", [&] { return editor.commitAddRow(battle->guid()); });
    edit("add None", [&] { return editor.commitAddRow({}); });
    edit("match None by default", [&] {
        return editor.commitCellEdit(2, 0, static_cast<int>(state->comp<VVariable>()->defaultValue));
    });
    expectTargets({explore->guid(), battle->guid(), {}});
    EXPECT_EQ(editor.winnerRow(), 2);
    edit("play a child instead", [&] { return editor.commitReplaceRow(2, explore->guid()); });
    expectTargets({explore->guid(), battle->guid(), explore->guid()});
    edit("back to None", [&] { return editor.commitReplaceRow(2, {}); });
    edit("move a child away", [&] { return manager().moveItem(battle, other); });
    expectTargets({explore->guid(), {}, {}});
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
    grid.addAxis(variable->guid());
    for (const QUuid& target : {low->guid(), high->guid(), fills->guid(), QUuid{}}) {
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
    ASSERT_EQ(lead->children().size(), 3u);
    const auto rows = lead->comp<VSelection>()->matchGrid().rows;
    ASSERT_EQ(rows.size(), 4u);
    for (size_t index = 0; index < 3; ++index) {
        const ProjectItem& track = *lead->children()[index];
        EXPECT_EQ(track.type, Type::Track);
        EXPECT_EQ(rows[index].target, track.guid());
        ASSERT_EQ(track.children().size(), 1u);
        EXPECT_EQ(track.name(), track.children().front()->name());
        ASSERT_EQ(track.comp<VTrack>()->clips.items.size(), 1u);
        EXPECT_EQ(track.comp<VTrack>()->clips.items.front().start, 0);
    }
    EXPECT_TRUE(rows.back().target.isNull());
    EXPECT_TRUE(fills->comp<VSelection>()->isQueue());

    expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(lead, QStringLiteral("Layers"))); });
    for (const auto& child : lead->children()) {
        EXPECT_EQ(child->type, Type::Track);
        EXPECT_EQ(exitOf(child.get()), 10 * TimelineCoordinates::kNanosecondsPerSecond);
        EXPECT_FALSE(bounds(child.get()).exitFollowsContent);
    }
    expectReversible("delete a referenced child", [&] { ASSERT_TRUE(manager().deleteItem(lead->children().front().get())); });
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
    ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("tempo"), 90}, {QStringLiteral("base"), QStringLiteral("Musical")}}).success);
    const auto toTicks = [&](int64_t nanoseconds) {
        return TimelineCoordinates::fromNanoseconds(nanoseconds, battle->comp<VSegment>()->clock()).value;
    };
    const auto clip = [&]() -> const Clip& { return seconds->comp<VTrack>()->clips.items.front(); };

    expectReversible("enter an empty Segment", [&] { ASSERT_TRUE(manager().moveItem(seconds, battle)); });
    EXPECT_EQ(clip().start, toTicks(-500000000LL));
    EXPECT_EQ(clip().duration, 4500000000LL);
    EXPECT_EQ(exitOf(battle), toTicks(3000000000LL));
    EXPECT_FALSE(bounds(battle).exitFollowsContent);

    auto* other = create(nullptr, "Other", Type::Track);
    moveMarker(other, MarkerKind::Exit, 1000000000LL);
    expectReversible("enter a Segment that has parts", [&] { ASSERT_TRUE(manager().moveItem(other, battle)); });
    EXPECT_EQ(exitOf(battle), toTicks(3000000000LL));

    expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(seconds, QStringLiteral("Layers"))); });
    EXPECT_NEAR(static_cast<double>(clip().start), -500000000.0, 1e6);
    EXPECT_EQ(clip().duration, 4500000000LL);
    EXPECT_NEAR(static_cast<double>(exitOf(seconds)), 3000000000.0, 1e6);

    ASSERT_EQ(manager().setClipboard({seconds}, ProjectManager::ClipboardOp::Copy), 1);
    expectReversible("paste a copy", [&] { ASSERT_EQ(manager().pasteClipboard(battle).size(), 1u); });
    EXPECT_EQ(battle->children().back()->comp<VTrack>()->clips.items.front().start, toTicks(clip().start));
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
    ASSERT_EQ(group->children().size(), 1u);
    EXPECT_EQ(group->children().front()->type, Type::Track);
    ProjectItem* track = group->children().front().get();
    expectReversible("group a part", [&] {
        ASSERT_NE(manager().createParentContainer({track}, Type::Container, QStringLiteral("Inner")), nullptr);
    });
    EXPECT_EQ(track->parent()->name(), QStringLiteral("Inner"));
    EXPECT_TRUE(PartLayer::isPart(*track->parent()));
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
    ASSERT_EQ(lead->children().size(), 1u);
    const auto& track = *lead->children().front();
    ASSERT_EQ(track.type, Type::Track);
    const Clip& clip = track.comp<VTrack>()->clips.items.front();
    EXPECT_EQ(clip.start, 0);
    EXPECT_EQ(clip.duration, TimelineCoordinates::fromSeconds(1.0, battle->comp<VSegment>()->clock()).value);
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
    grid.addAxis(intensity->guid());
    int value = 0;
    for (const QUuid& target : {low->guid(), high->guid(), QUuid{}}) {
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
    EXPECT_EQ(rowsInside[0].target, lead->children()[0]->guid());
    EXPECT_EQ(rowsInside[1].target, lead->children()[1]->guid());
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
    for (const auto& child : lead->children()) {
        ASSERT_EQ(child->type, Type::Track);
        EXPECT_EQ(TimelineCoordinates::fromNanoseconds(exitOf(child.get()),
                      battle->comp<VSegment>()->clock()).value, exit);
    }
}

TEST_F(MusicAuthoringTest, PartsKeepTheirBeatBetweenMusicalSegmentsAndTheirTimeOtherwise)
{
    for (const TimeBase from : {TimeBase::Absolute, TimeBase::Musical})
        for (const TimeBase to : {TimeBase::Absolute, TimeBase::Musical}) {
            SCOPED_TRACE(::testing::Message() << timeBaseName(from).toStdString() << " to " << timeBaseName(to).toStdString());
            const auto segmentAt = [&](const char* name, double tempo, TimeBase base) {
                auto* segment = create(nullptr, name, Type::Segment);
                EXPECT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), tempo},
                                                             {QStringLiteral("base"), timeBaseName(base)}}).success);
                return segment;
            };
            auto* slow = segmentAt("Slow", 60, from);
            auto* fast = segmentAt("Fast", 180, to);
            auto* lead = create(slow, "Lead", Type::Container);
            auto* high = create(lead, "High", Type::Track);
            auto* hit = create(high, "Hit", Type::Sound);
            const auto stored = [](const ProjectItem* segment, int64_t nanoseconds) {
                return TimelineCoordinates::fromNanoseconds(nanoseconds, segment->comp<VSegment>()->clock()).value;
            };
            const int64_t second = TimelineCoordinates::kNanosecondsPerSecond;
            place(high, hit, stored(slow, second), 2 * second);
            const int64_t exit = stored(fast, 5 * second);
            moveMarker(fast, MarkerKind::Exit, exit);

            const auto clip = [&]() -> const Clip& { return high->comp<VTrack>()->clips.items.front(); };
            const bool keepsBeat = from == TimeBase::Musical && to == TimeBase::Musical;
            const int64_t expected = keepsBeat ? clip().start : stored(fast, second);
            ASSERT_EQ(manager().setClipboard({lead}, ProjectManager::ClipboardOp::Cut), 1);
            expectReversible("cut and paste", [&] { ASSERT_EQ(manager().pasteClipboard(fast).size(), 1u); });
            EXPECT_EQ(clip().start, expected);
            EXPECT_EQ(clip().duration, 2 * second);
            EXPECT_EQ(exitOf(fast), exit);
        }
}

TEST_F(MusicAuthoringTest, ATempoChangeKeepsTimesOrBeatsAndNeverTheLengthOfClips)
{
    const int64_t second = TimelineCoordinates::kNanosecondsPerSecond;
    for (const TimeBase base : {TimeBase::Absolute, TimeBase::Musical})
        for (const bool follows : {true, false}) {
            SCOPED_TRACE(::testing::Message() << timeBaseName(base).toStdString() << (follows ? " following" : " fixed"));
            auto* segment = create(nullptr, "Music", Type::Segment);
            ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("base"), timeBaseName(base)}}).success);
            const auto clock = [&] { return segment->comp<VSegment>()->clock(); };
            const auto stored = [&](double time) { return TimelineCoordinates::fromSeconds(time, clock()).value; };
            auto* verse = create(segment, "Verse", Type::Track);
            auto* chorus = create(segment, "Chorus", Type::Track);
            place(verse, create(verse, "First", Type::Sound), stored(-0.5), 4 * second);
            place(chorus, create(chorus, "Second", Type::Sound), stored(4.0), 4 * second);
            if (!follows) moveMarker(segment, MarkerKind::Exit, stored(6.0));

            const auto verseClips = verse->comp<VTrack>()->clips;
            const auto chorusClips = chorus->comp<VTrack>()->clips;
            for (const double tempo : {97.0, 240.0, 61.5}) {
                SCOPED_TRACE(tempo);
                expectReversible("change the tempo", [&] {
                    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), tempo}}).success);
                });
                EXPECT_EQ(verse->comp<VTrack>()->clips, verseClips);
                EXPECT_EQ(chorus->comp<VTrack>()->clips, chorusClips);
                const double scale = base == TimeBase::Musical ? 120.0 / segment->comp<VSegment>()->time.tempo() : 1.0;
                const auto at = [&](int64_t position) { return *TimelineCoordinates::toSeconds(position, clock()); };
                EXPECT_NEAR(at(verseClips.items.front().start), -0.5 * scale, 1e-6);
                EXPECT_NEAR(at(chorusClips.items.front().start), 4.0 * scale, 1e-6);
                EXPECT_NEAR(at(exitOf(segment)), follows ? 4.0 * scale + 4.0 : 6.0 * scale, 1e-3);
            }
            expectReversible("change the time signature", [&] {
                const int64_t exit = exitOf(segment);
                ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("timeSignature"), QStringLiteral("7/8")}}).success);
                EXPECT_EQ(chorus->comp<VTrack>()->clips, chorusClips);
                EXPECT_EQ(exitOf(segment), exit);
            });
        }
}

TEST_F(MusicAuthoringTest, SwitchingTheTimeBaseMovesNothing)
{
    auto* segment = create(nullptr, "Music", Type::Segment);
    auto* part = create(segment, "Part", Type::Track);
    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 97}}).success);
    place(part, create(part, "Hit", Type::Sound), -333333333LL, 4123456789LL);
    moveMarker(segment, MarkerKind::Exit, 3141592653LL);
    const auto placed = [&] {
        const auto clock = segment->comp<VSegment>()->clock();
        const auto span = TimelineSemantics::clipSpan(part->comp<VTrack>()->clips.items.front(), clock);
        return std::array{span.start, span.end - span.start,
                          TimelineCoordinates::toNanoseconds(exitOf(segment), clock).value};
    };
    const auto original = placed();
    const double halfTick = 0.5 * 60e9 / 97 / TimelineCoordinates::kPpq + 1;
    for (const TimeBase base : {TimeBase::Musical, TimeBase::Absolute, TimeBase::Musical}) {
        expectReversible("switch the base", [&] {
            ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("base"), timeBaseName(base)}}).success);
        });
        EXPECT_NEAR(double(placed()[0]), double(original[0]), halfTick);
        EXPECT_EQ(placed()[1], original[1]);
        EXPECT_NEAR(double(placed()[2]), double(original[2]), halfTick);
    }

    const int64_t beat = part->comp<VTrack>()->clips.items.front().start;
    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("base"), QStringLiteral("Absolute")}}).success);
    expectReversible("switch and change the tempo at once", [&] {
        ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 194},
                                                     {QStringLiteral("base"), QStringLiteral("Musical")}}).success);
    });
    EXPECT_EQ(part->comp<VTrack>()->clips.items.front().start, beat);
    EXPECT_FALSE(set(segment, "time", QJsonObject{{QStringLiteral("base"), QStringLiteral("Bars")}}).success);
    expectReopensUnchanged();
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
        SCOPED_TRACE(item->name().toStdString());
        QStringList announced;
        for (const ProjectItem* child : PartArrival::plan(*item, destination).wrapped) announced.append(child->name());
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

TEST_F(MusicAuthoringTest, BatchedMovesAreOneStepAndFailedOnesRestoreBothLayers)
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
    const auto command = [](const char* name, const QJsonObject& args) {
        return QJsonObject{{QStringLiteral("cmd"), QString::fromLatin1(name)}, {QStringLiteral("args"), args}};
    };
    const auto handle = [](const ProjectItem* item) { return item->guid().toString(QUuid::WithoutBraces); };
    const auto add = [&](const ProjectItem* parent, const ProjectItem* child) {
        return command("add_child_to_container",
            {{QStringLiteral("id"), handle(parent)}, {QStringLiteral("child_id"), handle(child)}});
    };
    const auto volume = command("set_container_property", {{QStringLiteral("id"), handle(lead)},
        {QStringLiteral("property"), QStringLiteral("volume")}, {QStringLiteral("value"), -6.0}});
    const auto run = [&](const QJsonArray& commands) {
        return server.dispatchCommand(QStringLiteral("batch"), {{QStringLiteral("commands"), commands}});
    };

    auto& undo = UndoRedoManager::instance();
    undo.clear();
    ASSERT_TRUE(manager().saveProject());
    const std::string before = snapshot();
    const auto failed = run({add(battle, lead), volume, add(lead, battle)});
    EXPECT_EQ(failed.value(QStringLiteral("index")).toInt(), 2) << QJsonDocument(failed).toJson().toStdString();
    EXPECT_EQ(snapshot(), before);
    expectSettled();
    EXPECT_FALSE(undo.canUndo());
    EXPECT_TRUE(undo.isClean());

    expectReversible("batch", [&] {
        const auto applied = run({add(battle, lead), volume});
        ASSERT_EQ(applied.value(QStringLiteral("status")), QStringLiteral("ok"))
            << QJsonDocument(applied).toJson().toStdString();
        EXPECT_EQ(lead->parent(), battle);
        EXPECT_EQ(lead->children().back()->type, Type::Track);
    });
}

TEST_F(MusicAuthoringTest, PartsPlacedOnATrackGetAClipOfTheirRealLength)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* group = create(battle, "Group", Type::Container);
    auto* part = create(group, "Part", Type::Track);
    auto* hit = create(part, "Hit", Type::Sound);
    constexpr int64_t expected = 2 * TimelineCoordinates::kNanosecondsPerSecond;
    place(part, hit, 0, expected / 2);
    moveMarker(battle, MarkerKind::Exit, expected);
    auto* seconds = create(nullptr, "Seconds", Type::Track);
    auto* fast = create(nullptr, "Fast", Type::Segment);
    ASSERT_TRUE(set(fast, "time", QJsonObject{{QStringLiteral("tempo"), 240}}).success);
    auto* bars = create(fast, "Bars", Type::Track);
    const auto lengthIn = [](const ProjectItem* track) { return track->comp<VTrack>()->clips.items.back().duration; };
    expectReversible("move to a Track", [&] { ASSERT_TRUE(manager().moveItem(group, seconds)); });
    EXPECT_EQ(lengthIn(seconds), expected);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    ASSERT_EQ(manager().setClipboard({group}, ProjectManager::ClipboardOp::Copy), 1);
    expectReversible("paste into a Track", [&] { ASSERT_EQ(manager().pasteClipboard(seconds).size(), 1u); });
    EXPECT_EQ(lengthIn(seconds), expected);
    expectReversible("move to a Track with another tempo", [&] { ASSERT_TRUE(manager().moveItem(group, bars)); });
    EXPECT_EQ(lengthIn(bars), expected);
    group->comp<VSelection>()->selections.random.shared.entries.front().occurrences.front().repeat = 3;
    EXPECT_EQ(TimelineEditing::initialClipLength(*seconds, *group), 3 * expected);
}

TEST_F(MusicAuthoringTest, PartsLeavingTogetherKeepTheSameExit)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* group = create(battle, "Group", Type::Container);
    std::vector<ProjectItem*> tracks;
    for (const int64_t length : {4, 1, 2}) {
        tracks.push_back(create(group, "Part", Type::Track));
        place(tracks.back(), create(tracks.back(), "Hit", Type::Sound), 0, length * TimelineCoordinates::kNanosecondsPerSecond);
    }
    const auto removed = TimelineEditing::removeMarker(
        &manager(), battle, bounds(battle).markers.find(MarkerKind::Exit)->markerGuid);
    ASSERT_TRUE(removed.success);
    expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(group, QStringLiteral("Layers"))); });
    for (const ProjectItem* track : tracks)
        EXPECT_EQ(exitOf(track), 4 * TimelineCoordinates::kNanosecondsPerSecond);
}

TEST_F(MusicAuthoringTest, APartThatLeavesTakesTheExitItPlayedWith)
{
    const int64_t second = TimelineCoordinates::kNanosecondsPerSecond;
    for (const TimeBase base : {TimeBase::Absolute, TimeBase::Musical}) {
        SCOPED_TRACE(timeBaseName(base).toStdString());
        auto* battle = create(nullptr, "Battle", Type::Segment);
        ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("base"), timeBaseName(base)}}).success);
        auto* longest = create(battle, "Long", Type::Track);
        auto* shorter = create(battle, "Short", Type::Track);
        place(longest, create(longest, "Hit", Type::Sound), 0, 8 * second);
        place(shorter, create(shorter, "Hit", Type::Sound), 0, 2 * second);
        expectReversible("leave", [&] { ASSERT_TRUE(manager().moveItemToBucketRoot(longest, QStringLiteral("Layers"))); });
        EXPECT_EQ(exitOf(longest), 8 * second);
        EXPECT_EQ(TimelineCoordinates::toNanoseconds(exitOf(battle), battle->comp<VSegment>()->clock()).value, 2 * second);
    }
}

TEST_F(MusicAuthoringTest, ClipsFitTheListOfTheCurrentPlatform)
{
    const PlatformScope platform = currentWorldPlatformScope(PlatformContextService::instance().context());
    ASSERT_TRUE(platform);
    auto* queue = create(nullptr, "Playlist", Type::Container);
    ASSERT_TRUE(set(queue, "playType", 1).success);
    auto* intro = create(queue, "Intro", Type::Segment);
    auto* loop = create(queue, "Loop", Type::Segment);
    moveMarker(intro, MarkerKind::Exit, TimelineCoordinates::kNanosecondsPerSecond);
    moveMarker(loop, MarkerKind::Exit, 4 * TimelineCoordinates::kNanosecondsPerSecond);
    auto& tables = queue->comp<VSelection>()->selections.random;
    tables.platforms[*platform] = tables.shared;
    tables.platforms[*platform].removeMembers([&](const SelectionMember& member) { return member.childGuid == intro->guid(); });
    auto* track = create(nullptr, "Seconds", Type::Track);
    ASSERT_TRUE(manager().moveItem(queue, track));
    EXPECT_EQ(track->comp<VTrack>()->clips.items.front().duration, 4 * TimelineCoordinates::kNanosecondsPerSecond);
}

TEST_F(MusicAuthoringTest, UnsupportedContentOnlyStopsWhatUsesIt)
{
    auto* list = create(nullptr, "List", Type::Container);
    auto* supported = create(list, "Bars", Type::Segment);
    auto* unsupported = create(list, "Grouped", Type::Segment);
    create(unsupported, "Group", Type::Container);
    CurrentWorldBuildOptions options;
    options.isolateUnavailable = true;
    const auto built = [&](const ProjectItem* item) {
        QString error;
        const auto request = buildCurrentWorldSyncRequest(
            *manager().currentProject(), std::nullopt, &error, nullptr, &options);
        EXPECT_NE(request, nullptr) << error.toStdString();
        return request && std::any_of(request->materializations.begin(), request->materializations.end(),
            [item](const auto& row) { return row.stableId == item->runtimeId(); });
    };
    EXPECT_FALSE(built(list));
    EXPECT_TRUE(built(supported));
    list->comp<VSelection>()->selections.random.shared.removeMembers(
        [&](const SelectionMember& member) { return member.childGuid == unsupported->guid(); });
    EXPECT_TRUE(built(list));
    EXPECT_FALSE(built(unsupported));
}

TEST_F(MusicAuthoringTest, DefaultHandOversPlayOnlyWhereTheEngineWaitsForExit)
{
    auto* queue = create(nullptr, "Playlist", Type::Container);
    ASSERT_TRUE(set(queue, "playType", 1).success);
    auto* segment = create(queue, "Verse", Type::Segment);
    auto* track = create(segment, "Part", Type::Track);
    auto* hit = create(track, "Hit", Type::Sound);
    place(track, hit, 0, 4 * TimelineCoordinates::kNanosecondsPerSecond);
    for (const auto& [exit, playable] : {std::pair{2, false}, std::pair{4, true}, std::pair{6, true}}) {
        SCOPED_TRACE(exit);
        moveMarker(segment, MarkerKind::Exit, exit * TimelineCoordinates::kNanosecondsPerSecond);
        for (const float fade : {0.0f, 1.0f}) {
            SCOPED_TRACE(fade);
            TransitionTableDef table = canonicalTransitionTable();
            table.rules.front().fadeOut.durationSeconds = fade;
            ASSERT_TRUE(set(queue, "transitions", table.toJson()).success);
            QString error;
            CurrentWorldBuildStatus status = CurrentWorldBuildStatus::Ready;
            const auto request = buildCurrentWorldSyncRequest(*manager().currentProject(), std::nullopt, &error, &status);
            EXPECT_EQ(request != nullptr, playable) << error.toStdString();
            if (!playable) EXPECT_EQ(status, CurrentWorldBuildStatus::CapabilityUnavailable);
        }
    }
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
    TransitionTableWidget rules;
    TransitionFadeEditor editor;
    const auto controlFor = [&](const QString& field, const TransitionEndpoints& endpoints) -> QWidget* {
        if (field.startsWith(QStringLiteral("fade")))
            return editor.findChild<QWidget*>(QStringLiteral("transitionFade%1Duration").arg(field.mid(4)));
        const QString name = QStringLiteral("transition") + field.at(0).toUpper() + field.mid(1);
        for (auto* row : rules.findChildren<TransitionRuleRow*>())
            if (row->endpoints() == endpoints) return row->findChild<QWidget*>(name);
        return nullptr;
    };
    const auto drive = [](QWidget* control) {
        if (auto* combo = qobject_cast<QComboBox*>(control)) {
            combo->setCurrentIndex((combo->currentIndex() + 1) % combo->count());
            emit combo->activated(combo->currentIndex());
        }
        else if (auto* button = qobject_cast<QAbstractButton*>(control)) button->click();
        else qobject_cast<QDoubleSpinBox*>(control)->setValue(1.0);
    };
    auto& undo = UndoRedoManager::instance();
    for (ProjectItem* container : {queue, places, lead}) {
        auto* child = create(container, "First", container == lead ? Type::Track : Type::Sound);
        const auto& selection = *container->comp<VSelection>();
        const std::vector<TransitionEndpoint> endpoints{
            TransitionEndpoint::any(), TransitionEndpoint::none(), TransitionEndpoint::of(child->guid())};
        for (const auto& source : endpoints)
            for (const auto& target : endpoints) {
                TransitionTableDef table = canonicalTransitionTable();
                TransitionRuleDef rule = canonicalTransitionRule();
                rule.source = source;
                rule.target = target;
                if (!rule.isDefault()) table.rules.push_back(rule);
                SCOPED_TRACE((container->name() + QStringLiteral(": ") + source.toString()
                              + QStringLiteral(" > ") + target.toString()).toStdString());
                const bool possible = !(source.isNone() && target.isNone());
                ASSERT_EQ(set(container, "transitions", table.toJson()).success, possible);
                if (!possible) continue;
                const QJsonObject effective = TransitionSemantics::effectiveJson(selection).last().toObject();
                rules.setBoundItem(container);
                editor.bindRule(container->guid(), rule);
                for (const auto& [field, edit] : edits) {
                    SCOPED_TRACE(field);
                    const QString name = QString::fromLatin1(field);
                    const bool fixed = effective.value(QStringLiteral("locked")).toArray().contains(name)
                        || effective.value(QStringLiteral("unused")).toArray().contains(name);
                    TransitionTableDef edited = table;
                    edit(edited.rules.back());
                    EXPECT_EQ(set(container, "transitions", edited.toJson()).success, !fixed);
                    ASSERT_TRUE(set(container, "transitions", table.toJson()).success);
                    QWidget* control = controlFor(name, rule);
                    ASSERT_NE(control, nullptr);
                    EXPECT_EQ(control->isEnabled() && !control->isHidden(), !fixed);
                    if (fixed) continue;
                    undo.clear();
                    drive(control);
                    EXPECT_NE(selection.transitions, table);
                    ASSERT_EQ(undo.undoStack()->index(), 1);
                    ASSERT_TRUE(undo.undo());
                    EXPECT_EQ(selection.transitions, table);
                    rules.setBoundItem(container);
                    editor.bindRule(container->guid(), rule);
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
    rule.source = TransitionEndpoint::of(forest->guid());
    rule.target = TransitionEndpoint::none();
    rule.exitAt = TransitionExitAt::NextMeasure;
    ASSERT_TRUE(table.addRule(rule));
    rule.source = TransitionEndpoint::of(cave->guid());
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

TEST_F(MusicAuthoringTest, EndpointMenusOfferExactlyTheLegalEndpoints)
{
    auto* places = create(nullptr, "Places", Type::Container);
    auto* forest = create(places, "Forest", Type::Sound);
    auto* cave = create(places, "Cave", Type::Container);
    ASSERT_TRUE(set(places, "mode", 4).success);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    const auto& selection = *places->comp<VSelection>();
    TransitionTableDef table = canonicalTransitionTable();
    const std::vector<TransitionEndpoints> endpoints{
        {TransitionEndpoint::of(forest->guid()), TransitionEndpoint::of(cave->guid())},
        {TransitionEndpoint::of(forest->guid()), TransitionEndpoint::none()},
        {TransitionEndpoint::none(), TransitionEndpoint::of(cave->guid())},
        {TransitionEndpoint::any(), TransitionEndpoint::of(cave->guid())}};
    for (const auto& pair : endpoints) {
        TransitionRuleDef rule = canonicalTransitionRule();
        rule.source = pair.source;
        rule.target = pair.target;
        ASSERT_TRUE(table.addRule(rule));
    }
    ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
    TransitionTableWidget rules;
    rules.setBoundItem(places);
    for (auto* row : rules.findChildren<TransitionRuleRow*>())
        for (const bool source : {true, false}) {
            auto* chevron = row->findChild<QAbstractButton*>(source ? QStringLiteral("transitionSourceChevron")
                                                                    : QStringLiteral("transitionTargetChevron"));
            const int index = selection.transitions.indexOf(row->endpoints());
            ASSERT_EQ(chevron->isEnabled(), !table.rules[static_cast<size_t>(index)].isDefault());
            if (!chevron->isEnabled()) continue;
            std::vector<std::pair<TransitionEndpoint, bool>> offered;
            chevron->click();
            auto* menu = chevron->findChild<QMenu*>();
            for (const QAction* action : menu->actions())
                if (const auto endpoint = TransitionEndpoint::fromString(action->data().toString()))
                    offered.emplace_back(*endpoint, action->isEnabled());
            menu->close();
            menu->actions().back()->trigger();
            QApplication::processEvents();
            auto* picker = openPicker();
            ASSERT_NE(picker, nullptr);
            for (QTreeWidgetItemIterator item(picker->findChild<QTreeWidget*>()); *item; ++item) {
                const auto ref = (*item)->data(0, kRoleRefId).value<RefId>();
                offered.emplace_back(ref.isNull() ? TransitionEndpoint::none() : TransitionEndpoint::of(ref.guid),
                                     (*item)->data(0, kRoleSelectable).toBool());
            }
            picker->close();
            for (const auto& endpoint : {TransitionEndpoint::any(), TransitionEndpoint::none(),
                                         TransitionEndpoint::of(forest->guid()), TransitionEndpoint::of(cave->guid())})
                EXPECT_TRUE(std::any_of(offered.begin(), offered.end(),
                                        [&](const auto& choice) { return choice.first == endpoint; }));
            for (const auto& [endpoint, enabled] : offered) {
                TransitionTableDef edited = table;
                auto& rule = edited.rules[static_cast<size_t>(index)];
                (source ? rule.source : rule.target) = endpoint;
                SCOPED_TRACE((row->endpoints().source.toString() + QStringLiteral(" > ")
                              + row->endpoints().target.toString() + QStringLiteral(": ") + endpoint.toString()).toStdString());
                EXPECT_EQ(set(places, "transitions", edited.toJson()).success, enabled);
                ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
            }
        }
}

TEST_F(MusicAuthoringTest, AnEndpointTakesADroppedOrPickedChildWhateverItShows)
{
    auto* places = create(nullptr, "Places", Type::Container);
    auto* forest = create(places, "Forest", Type::Sound);
    auto* cave = create(places, "Cave", Type::Sound);
    auto* lake = create(places, "Lake", Type::Sound);
    ASSERT_TRUE(set(places, "mode", 4).success);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    const auto& transitions = places->comp<VSelection>()->transitions;
    const auto drop = [&](const TransitionRuleRow& row, const QString& side) {
        QWidget* shown = nullptr;
        for (const char* part : {"Any", "Ref"})
            if (auto* widget = row.findChild<QWidget*>(side + QLatin1String(part)); !widget->isHidden()) shown = widget;
        QMimeData data;
        RefIdMime::writeGuids(&data, {forest->guid()});
        QDragEnterEvent enter({}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QDragMoveEvent move({}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QDropEvent release({}, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        for (QEvent* event : std::initializer_list<QEvent*>{&enter, &move, &release}) {
            QApplication::sendEvent(shown, event);
            EXPECT_TRUE(event->isAccepted());
        }
    };
    const auto pick = [&](const TransitionRuleRow& row, const QString& side) {
        row.findChild<ObjectRefWidget*>(side + QStringLiteral("Ref"))->openSelector();
        auto* picker = openPicker();
        ASSERT_NE(picker, nullptr);
        auto* tree = picker->findChild<QTreeWidget*>();
        for (QTreeWidgetItemIterator item(tree); *item; ++item)
            if ((*item)->data(0, kRoleRefId).value<RefId>().guid == forest->guid()) tree->setCurrentItem(*item);
        picker->accept();
    };
    using Gesture = std::function<void(const TransitionRuleRow&, const QString&)>;
    for (const Gesture& gesture : {Gesture(drop), Gesture(pick)})
        for (const auto& shown : {TransitionEndpoint::any(), TransitionEndpoint::none(), TransitionEndpoint::of(lake->guid())})
            for (const bool source : {true, false}) {
                SCOPED_TRACE((source ? QStringLiteral("source ") : QStringLiteral("target ")).append(shown.toString()).toStdString());
                TransitionRuleDef rule = canonicalTransitionRule();
                (source ? rule.source : rule.target) = shown;
                (source ? rule.target : rule.source) = TransitionEndpoint::of(cave->guid());
                TransitionTableDef table = canonicalTransitionTable();
                ASSERT_TRUE(table.addRule(rule));
                ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
                TransitionTableWidget rules;
                rules.setBoundItem(places);
                gesture(*rules.findChildren<TransitionRuleRow*>().front(),
                        source ? QStringLiteral("transitionSource") : QStringLiteral("transitionTarget"));
                (source ? rule.source : rule.target) = TransitionEndpoint::of(forest->guid());
                EXPECT_GE(transitions.indexOf(rule.endpoints()), 0);
                EXPECT_EQ(transitions.rules.size(), table.rules.size());
            }
}

TEST_F(MusicAuthoringTest, PickersThatAddAnObjectDoNotOfferNone)
{
    auto* intensity = create(nullptr, "Intensity", Type::Variable);
    auto* lead = create(nullptr, "Lead", Type::Container);
    auto* low = create(lead, "Low", Type::Sound);
    const auto add = [](const ProjectItem* item) {
        auto* picker = openPicker();
        ASSERT_NE(picker, nullptr);
        auto* tree = picker->findChild<QTreeWidget*>();
        for (QTreeWidgetItemIterator row(tree); *row; ++row) {
            const QVariant ref = (*row)->data(0, kRoleRefId);
            EXPECT_FALSE(ref.isValid() && ref.value<RefId>().isNull());
            if (ref.value<RefId>().guid == item->guid()) tree->setCurrentItem(*row);
        }
        picker->accept();
    };
    ASSERT_TRUE(set(lead, "mode", 4).success);
    DiscreteGridWidget match;
    match.setBoundItem(lead);
    match.openAddAxisSelector();
    add(intensity);
    EXPECT_GE(lead->comp<VSelection>()->matchGrid().axisIndex(intensity->guid()), 0);

    ASSERT_TRUE(set(lead, "mode", 5).success);
    MixingEditorWidget blend;
    blend.setBoundItem(lead);
    ASSERT_TRUE(blend.commitAddRow(intensity->guid()));
    QApplication::processEvents();
    blend.findChild<QWidget*>(QStringLiteral("mixingRow"))->findChild<ListFooter*>()->addButton()->click();
    add(low);
    ASSERT_EQ(blend.mixingDef().rows.front().children.size(), 1u);
    EXPECT_EQ(blend.mixingDef().rows.front().children.front().target, low->guid());
}

TEST_F(MusicAuthoringTest, FadeGesturesCommitWhatTheyShowInOneStep)
{
    auto* places = create(nullptr, "Places", Type::Container);
    auto* forest = create(places, "Forest", Type::Segment);
    auto* cave = create(places, "Cave", Type::Track);
    ASSERT_TRUE(set(places, "mode", 4).success);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    const auto& transitions = places->comp<VSelection>()->transitions;
    TransitionFadeEditor editor;
    editor.resize(800, 600);
    editor.show();
    editor.bindRule(places->guid(), canonicalTransitionRule());
    QApplication::processEvents();
    auto* canvas = editor.findChild<QWidget*>(QStringLiteral("transitionFadeTimeline"));
    ASSERT_NE(canvas, nullptr);
    const auto send = [canvas](QEvent::Type type, const QPoint& position, Qt::MouseButtons buttons) {
        QMouseEvent event(type, position, canvas->mapToGlobal(position),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    };
    const auto findHandle = [&](bool lower) -> std::optional<QPoint> {
        const int center = canvas->height() / 2;
        for (int y = lower ? center : 0; y < (lower ? canvas->height() : center); ++y) {
            const QPoint position(canvas->width() / 2, y);
            send(QEvent::MouseMove, position, Qt::NoButton);
            if (canvas->cursor().shape() == Qt::SizeHorCursor) return position;
        }
        return std::nullopt;
    };
    auto& undo = UndoRedoManager::instance();
    for (const bool target : {false, true})
        for (const bool cancelled : {true, false}) {
            SCOPED_TRACE(testing::Message() << "target " << target << ", cancelled " << cancelled);
            const auto stored = [&] { return target ? transitions.rules.front().fadeIn : transitions.rules.front().fadeOut; };
            const QString name = target ? QStringLiteral("transitionFadeIn") : QStringLiteral("transitionFadeOut");
            const auto* start = editor.findChild<QDoubleSpinBox*>(name + QStringLiteral("Start"));
            const auto* duration = editor.findChild<QDoubleSpinBox*>(name + QStringLiteral("Duration"));
            const auto handle = findHandle(target);
            ASSERT_TRUE(handle);
            const TransitionFadeDef before = stored();
            const int steps = undo.undoStack()->index();
            send(QEvent::MouseButtonPress, *handle, Qt::LeftButton);
            for (const int distance : {40, 90, 120})
                send(QEvent::MouseMove, *handle + QPoint(distance, 0) * (target ? -1 : 1), Qt::LeftButton);
            EXPECT_GT(duration->value(), 0.0);
            EXPECT_EQ(stored(), before);
            if (cancelled) {
                QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(canvas, &escape);
            }
            const double shownStart = start->value();
            const double shownDuration = duration->value();
            send(QEvent::MouseButtonRelease, *handle, Qt::NoButton);
            EXPECT_EQ(undo.undoStack()->index(), steps + (cancelled ? 0 : 1));
            EXPECT_EQ(stored() == before, cancelled);
            EXPECT_NEAR(stored().offsetSeconds, shownStart, 0.001);
            EXPECT_NEAR(stored().durationSeconds, shownDuration, 0.001);
        }

    TransitionTableDef table = transitions;
    TransitionRuleDef rule = canonicalTransitionRule();
    rule.source = TransitionEndpoint::of(forest->guid());
    rule.target = TransitionEndpoint::of(cave->guid());
    ASSERT_TRUE(table.addRule(rule));
    ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
    editor.bindRule(places->guid(), rule);
    table.rules.back().target = TransitionEndpoint::none();
    ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
    QApplication::processEvents();
    EXPECT_EQ(editor.endpoints(), table.rules.back().endpoints());
    ASSERT_TRUE(undo.undo());
    QApplication::processEvents();
    EXPECT_EQ(editor.endpoints(), rule.endpoints());

    auto* timeline = editor.findChild<TransitionFadeTimeline*>();
    table.rules.back() = rule;
    table.rules.back().fadeOut.durationSeconds = 400.0f;
    ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
    QApplication::processEvents();
    timeline->fitView();
    EXPECT_LE(timeline->viewStart(), 0.0);
    EXPECT_GE(timeline->viewStart() + timeline->viewSpan(), 400.0);
    timeline->zoomBy(0.8);
    EXPECT_GE(timeline->viewStart() + timeline->viewSpan(), 400.0);

    const auto handle = findHandle(true);
    ASSERT_TRUE(handle);
    const auto* duration = editor.findChild<QDoubleSpinBox*>(QStringLiteral("transitionFadeInDuration"));
    send(QEvent::MouseButtonPress, *handle, Qt::LeftButton);
    send(QEvent::MouseMove, *handle - QPoint(90, 0), Qt::LeftButton);
    EXPECT_GT(duration->value(), 0.0);
    editor.hide();
    editor.show();
    send(QEvent::MouseMove, *handle - QPoint(120, 0), Qt::NoButton);
    EXPECT_EQ(duration->value(), 0.0);
    EXPECT_EQ(transitions, table);
}

TEST_F(MusicAuthoringTest, FadeHandlesHugTheLaneAndOnlyHoverTintsThem)
{
    auto& themes = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { themes.cancelAppearancePreview(); });
    const QColor color(255, 0, 255);
    const QColor hover(0, 255, 0);
    auto look = themes.appearance();
    auto& colors = look.colors[look.themeId][look.paletteId];
    colors.insert(QStringLiteral("local.curve.fade"), color);
    colors.insert(QStringLiteral("global.overlay.hover"), hover);
    ASSERT_TRUE(themes.previewAppearance(look).ok());

    TransitionFadeTimeline timeline;
    timeline.resize(640, 300);
    TransitionPreview preview;
    preview.rule.fadeOut.value.offsetSeconds = preview.rule.fadeIn.value.offsetSeconds = -0.5f;
    preview.rule.fadeOut.value.durationSeconds = preview.rule.fadeIn.value.durationSeconds = 1.0f;
    timeline.setPreview(preview);
    timeline.show();
    timeline.fitView();
    const auto send = [&](QEvent::Type type, const QPoint& position, Qt::MouseButtons buttons) {
        QMouseEvent event(type, position, timeline.mapToGlobal(position),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
        QApplication::sendEvent(&timeline, &event);
    };
    const auto grabbable = [&](const QPoint& position) {
        send(QEvent::MouseMove, position, Qt::NoButton);
        return timeline.cursor().shape() == Qt::SizeHorCursor;
    };
    const auto leave = [&] { send(QEvent::MouseMove, {0, 0}, Qt::NoButton); };
    int handles = 0;
    for (const bool start : {true, false}) {
        const double seconds = start ? -0.5 : 0.5;
        const int x = int(std::lround((seconds - timeline.viewStart()) / timeline.viewSpan() * timeline.width()))
            + (start ? -3 : 3);
        for (int y = 0; y < timeline.height(); ++y) {
            if (!grabbable({x, y})) continue;
            const int first = y;
            while (y + 1 < timeline.height() && grabbable({x, y + 1})) ++y;
            leave();
            const bool top = timeline.grab().toImage().pixelColor(x, first) == color;
            const QPoint edge(x, top ? first : y);
            SCOPED_TRACE(::testing::Message() << (start ? "start" : "end") << " at " << edge.y());
            const auto shown = [&] { return timeline.grab().toImage().pixelColor(edge); };
            EXPECT_EQ(shown(), color) << "idle";
            send(QEvent::MouseMove, edge, Qt::NoButton);
            EXPECT_EQ(shown(), hover) << "hovered";
            send(QEvent::MouseButtonPress, edge, Qt::LeftButton);
            EXPECT_EQ(shown(), hover) << "pressed";
            send(QEvent::MouseButtonRelease, edge, Qt::NoButton);
            leave();
            EXPECT_EQ(shown(), color) << "selected";
            ++handles;
        }
    }
    EXPECT_EQ(handles, 4);
}

TEST_F(MusicAuthoringTest, OpenEditorsStayOnTheirOwnRule)
{
    auto* scene = create(nullptr, "Scene", Type::Container);
    auto* places = create(scene, "Places", Type::Container);
    auto* forest = create(places, "Forest", Type::Segment);
    auto* cave = create(places, "Cave", Type::Segment);
    ASSERT_TRUE(set(places, "mode", 4).success);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    const auto ruleFor = [](const TransitionEndpoint& source, const TransitionEndpoint& target) {
        TransitionRuleDef rule = canonicalTransitionRule();
        rule.source = source;
        rule.target = target;
        return rule;
    };
    const auto childOf = [](const ProjectItem* item) { return TransitionEndpoint::of(item->guid()); };
    const auto write = [&](const std::vector<TransitionRuleDef>& rules) {
        TransitionTableDef table = canonicalTransitionTable();
        table.rules.insert(table.rules.end(), rules.begin(), rules.end());
        ASSERT_TRUE(set(places, "transitions", table.toJson()).success);
        QApplication::processEvents();
    };
    const TransitionRuleDef fromForest = ruleFor(childOf(forest), TransitionEndpoint::any());
    const TransitionRuleDef forestToCave = ruleFor(childOf(forest), childOf(cave));
    write({fromForest});
    TransitionTableWidget rows;
    rows.setBoundItem(places);
    rows.show();
    auto* row = rows.findChildren<TransitionRuleRow*>().front();
    ASSERT_EQ(row->endpoints(), fromForest.endpoints());
    auto* choice = row->findChild<QComboBox*>(QStringLiteral("transitionExitAt"));
    choice->showPopup();
    ASSERT_TRUE(choice->view()->isVisible());
    write({fromForest, forestToCave});
    ASSERT_EQ(row->endpoints(), forestToCave.endpoints());
    EXPECT_FALSE(choice->view()->isVisible());

    emit choice->activated(choice->currentIndex());
    const auto stored = [&] { return places->comp<VSelection>()->transitions.rules.back().exitAt; };
    EXPECT_EQ(stored(), TransitionExitAt::ExitPoint);

    TransitionFadeEditor editor;
    bool shown = false;
    QObject::connect(&editor, &TransitionFadeEditor::ruleChanged, [&] { shown = editor.hasRule(); });
    editor.bindRule(places->guid(), forestToCave);
    ASSERT_TRUE(shown);
    write({fromForest, ruleFor(childOf(cave), TransitionEndpoint::none())});
    EXPECT_FALSE(shown);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    QApplication::processEvents();
    EXPECT_TRUE(shown);
    ASSERT_TRUE(manager().deleteItem(scene));
    QApplication::processEvents();
    EXPECT_FALSE(shown);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    QApplication::processEvents();
    EXPECT_TRUE(shown);

    auto* battle = create(nullptr, "Battle", Type::Segment);
    ASSERT_TRUE(manager().moveItem(manager().findItemByGuid(places->guid()), battle));
    QApplication::processEvents();
    EXPECT_TRUE(shown);
    EXPECT_EQ(editor.endpoints().source, childOf(battle->children().front()->children().front().get()));
    EXPECT_EQ(stored(), TransitionExitAt::ExitPoint);
}

TEST_F(MusicAuthoringTest, TransitionSectionShowsExactlyWhileItApplies)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* places = create(nullptr, "Places", Type::Container);
    create(places, "Cave", Type::Track);
    GridEditorWidget editor;
    editor.bindItem(places);
    const auto* section = editor.findChild<QWidget*>(QStringLiteral("selectionTransitionSection"));
    ASSERT_NE(section, nullptr);
    const auto expectSection = [&](const char* step, bool shown) {
        SCOPED_TRACE(step);
        QApplication::processEvents();
        EXPECT_EQ(TransitionSemantics::applies(*places), shown);
        EXPECT_EQ(section->isVisibleTo(&editor), shown);
        const auto* exitAt = editor.findChild<QComboBox*>(QStringLiteral("transitionExitAt"));
        if (shown && exitAt)
            EXPECT_EQ(exitAt->currentData().toInt(), static_cast<int>(TransitionSemantics::effectiveRule(
                *places->comp<VSelection>(), places->comp<VSelection>()->transitions.rules.front()).exitAt.value));
    };
    expectSection("Single", false);
    ASSERT_TRUE(set(places, "playType", 1).success);
    expectSection("Queue", true);
    ASSERT_TRUE(set(places, "mode", 4).success);
    expectSection("Match Fixed", false);
    ASSERT_TRUE(set(places, "variableResponse", 1).success);
    expectSection("Match Live", true);
    ASSERT_TRUE(manager().moveItem(places, battle));
    expectSection("Match Live in a Segment", true);
    ASSERT_TRUE(set(places, "mode", 0).success);
    expectSection("Random in a Segment", false);
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    expectSection("undone", true);
}

TEST_F(MusicAuthoringTest, SavedProjectsReadBackUnchanged)
{
    auto* music = create(nullptr, "Music", Type::Container);
    auto* segment = create(music, "Loop", Type::Segment);
    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("tempo"), 123.5},
                                                 {QStringLiteral("timeSignature"), QStringLiteral("7/8")}}).success);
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
    grid.addAxis(variable->guid());
    grid.addRow(segment->guid());
    grid.addRow(QUuid{});
    grid.setCell(0, 0, 1);
    grid.setCell(1, 0, 2);
    ASSERT_TRUE(selections.setMatchGrid(grid));
    ASSERT_TRUE(set(music, "selections", selections.toJson()).success);

    expectReopensUnchanged();
}

TEST_F(MusicAuthoringTest, ProjectsReopenFromEveryPointOfTheHistory)
{
    auto* music = create(nullptr, "Music", Type::Container);
    auto* segment = create(music, "Loop", Type::Segment);
    auto* part = create(segment, "Part", Type::Track);
    auto* seconds = create(nullptr, "Seconds", Type::Track);
    for (ProjectItem* track : {part, seconds}) {
        auto* first = create(track, "First", Type::Sound);
        auto* second = create(track, "Second", Type::Sound);
        place(track, first, 0, 1920);
        place(track, second, 1920, 960);
        moveMarker(TimelineEditing::timelineOwner(track), MarkerKind::Exit, 960);
    }
    auto& undo = UndoRedoManager::instance();
    int steps = 0;
    while (undo.undo()) ++steps;
    ASSERT_GT(steps, 10);
    for (int redone = 0; redone < steps; ++redone) ASSERT_TRUE(undo.redo());
    expectReopensUnchanged();
}

TEST_F(MusicAuthoringTest, ExitNeverFallsBeforeTheContentStart)
{
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* track = create(segment, "Part", Type::Track);
    auto* first = create(track, "First", Type::Sound);
    auto* second = create(track, "Second", Type::Sound);
    place(track, first, 0, 1920);
    place(track, second, 3840, 1920);
    moveMarker(segment, MarkerKind::Exit, 1920);
    const auto removed = TimelineEditing::removeMarker(
        &manager(), segment, bounds(segment).markers.find(MarkerKind::Entry)->markerGuid);
    ASSERT_TRUE(removed.success);
    UndoRedoManager::instance().push(new RuntimeActionCommand(removed.undoText, removed.undoFn, removed.redoFn));
    expectReversible("delete the first clip", [&] { ASSERT_TRUE(manager().deleteItem(first)); });
    EXPECT_EQ(exitOf(segment), 0);
    const auto add = [&](int64_t position) {
        return TimelineEditing::addMarker(&manager(), segment, {{}, MarkerKind::Entry, {}, position});
    };
    EXPECT_FALSE(add(960).success);
    EXPECT_TRUE(add(-960).success);
    expectReopensUnchanged();
}

TEST_F(MusicAuthoringTest, CopiedPartsKeepTheTimingTheyWereCopiedWith)
{
    auto* battle = create(nullptr, "Battle", Type::Segment);
    auto* lead = create(battle, "Lead", Type::Container);
    auto* high = create(lead, "High", Type::Track);
    auto* hit = create(high, "Hit", Type::Sound);
    ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("base"), QStringLiteral("Musical")}}).success);
    constexpr int64_t second = TimelineCoordinates::kNanosecondsPerSecond;
    place(high, hit, 2 * TimelineCoordinates::kPpq, second);
    const auto removed = TimelineEditing::removeMarker(
        &manager(), battle, bounds(battle).markers.find(MarkerKind::Exit)->markerGuid);
    ASSERT_TRUE(removed.success);
    ASSERT_EQ(manager().setClipboard({lead}, ProjectManager::ClipboardOp::Copy), 1);
    ASSERT_TRUE(set(battle, "time", QJsonObject{{QStringLiteral("tempo"), 60}}).success);
    ASSERT_TRUE(manager().deleteItem(battle));
    ProjectItem* pasted = nullptr;
    expectReversible("paste outside", [&] {
        const auto items = manager().pasteClipboardAtBucketRoot(QString::fromLatin1(ItemTypeCatalog::kLayersFolderName));
        ASSERT_EQ(items.size(), 1u);
        pasted = items.front();
    });
    ASSERT_NE(pasted, nullptr);
    const auto* track = pasted->children().front().get();
    EXPECT_EQ(track->comp<VTrack>()->clips.items.front().start, second);
    EXPECT_EQ(track->comp<VTrack>()->clips.items.front().duration, second);
    EXPECT_EQ(exitOf(track), 2 * second);
    expectReopensUnchanged();
}

TEST_F(MusicAuthoringTest, TheFirstTrackInASegmentBringsItsMarkers)
{
    auto* group = create(nullptr, "Group", Type::Container);
    create(group, "Loose", Type::Sound);
    auto* seconds = create(group, "Seconds", Type::Track);
    moveMarker(seconds, MarkerKind::Exit, 3 * TimelineCoordinates::kNanosecondsPerSecond);
    auto* battle = create(nullptr, "Battle", Type::Segment);
    expectReversible("enter", [&] { ASSERT_TRUE(manager().moveItem(group, battle)); });
    const int64_t exit = TimelineCoordinates::fromSeconds(3.0, battle->comp<VSegment>()->clock()).value;
    EXPECT_EQ(exitOf(battle), exit);
    EXPECT_FALSE(bounds(battle).exitFollowsContent);
    EXPECT_EQ(group->children().front()->comp<VTrack>()->clips.items.front().duration, exit);
}

TEST_F(MusicAuthoringTest, ActionsWaitForBarsOnlyWhereThePickupKeepsThemInPlace)
{
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* track = create(segment, "Part", Type::Track);
    auto* hit = create(track, "Hit", Type::Sound);
    auto* action = create(nullptr, "Go", Type::Action);
    for (const auto& [base, pickup, timing, playable] : {
             std::tuple{TimeBase::Musical, 0.0, QuantizeTiming::NextBar, true},
             std::tuple{TimeBase::Musical, 0.5, QuantizeTiming::NextBeat, false},
             std::tuple{TimeBase::Musical, 1.0, QuantizeTiming::NextBeat, true},
             std::tuple{TimeBase::Musical, 1.0, QuantizeTiming::NextBar, false},
             std::tuple{TimeBase::Absolute, 0.5, QuantizeTiming::NextBeat, false},
             std::tuple{TimeBase::Absolute, 1.0, QuantizeTiming::NextBeat, true},
             std::tuple{TimeBase::Absolute, 4.0, QuantizeTiming::NextBar, true}}) {
        SCOPED_TRACE(::testing::Message() << timeBaseName(base).toStdString() << ' ' << pickup);
        ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("base"), timeBaseName(base)}}).success);
        const auto clock = segment->comp<VSegment>()->clock();
        place(track, hit, TimelineCoordinates::fromSeconds(-pickup / 2.0, clock).value,
              TimelineCoordinates::fromSeconds(4.0 + pickup / 2.0, {}).value);
        VActionStep step;
        step.type = VActionStep::Type::Stop;
        step.targetGuid = segment->guid();
        step.quantize.timing = timing;
        step.quantize.referenceGuid = segment->guid();
        action->comp<VAction>()->steps = {step};
        QString error;
        CurrentWorldBuildStatus status = CurrentWorldBuildStatus::Ready;
        const auto request = buildCurrentWorldSyncRequest(*manager().currentProject(), std::nullopt, &error, &status);
        EXPECT_EQ(request != nullptr, playable) << error.toStdString();
        if (!playable) EXPECT_EQ(status, CurrentWorldBuildStatus::CapabilityUnavailable) << error.toStdString();
    }

    auto* seconds = create(nullptr, "Seconds", Type::Track);
    place(seconds, create(seconds, "Hit", Type::Sound), 0, 2 * TimelineCoordinates::kNanosecondsPerSecond);
    VActionStep& step = action->comp<VAction>()->steps.front();
    step.targetGuid = step.quantize.referenceGuid = seconds->guid();
    for (const auto& [timing, length, playable] : {
             std::tuple{QuantizeTiming::ExitMarker, 2, true}, std::tuple{QuantizeTiming::ExitMarker, 1, false},
             std::tuple{QuantizeTiming::ExitMarker, 3, false}, std::tuple{QuantizeTiming::Immediate, 3, true}}) {
        SCOPED_TRACE(length);
        moveMarker(seconds, MarkerKind::Exit, length * TimelineCoordinates::kNanosecondsPerSecond);
        step.quantize.timing = timing;
        QString error;
        const auto request = buildCurrentWorldSyncRequest(*manager().currentProject(), std::nullopt, &error);
        EXPECT_EQ(request != nullptr, playable) << error.toStdString();
    }
}

TEST_F(MusicAuthoringTest, TheTimeBaseLeavesThePackUnchanged)
{
    auto* segment = create(nullptr, "Music", Type::Segment);
    auto* part = create(segment, "Part", Type::Track);
    for (const auto& [start, length] : {std::pair{-0.5, 4.0}, std::pair{3.5, 4.0}, std::pair{8.0, 1.25}})
        place(part, create(part, "Hit", Type::Sound), TimelineCoordinates::fromSeconds(start, {}).value,
              TimelineCoordinates::fromSeconds(length, {}).value);
    moveMarker(segment, MarkerKind::Exit, 8 * TimelineCoordinates::kNanosecondsPerSecond);
    const auto packed = [&] {
        std::vector<int64_t> positions;
        QString error;
        const auto request = buildCurrentWorldSyncRequest(*manager().currentProject(), std::nullopt, &error);
        EXPECT_NE(request, nullptr) << error.toStdString();
        if (!request) return positions;
        for (const auto& node : request->project.nodes) {
            for (const auto& clip : node.clips) {
                positions.push_back(clip.time);
                positions.push_back(clip.duration);
            }
            for (const auto& marker : node.markers) positions.push_back(marker.position);
        }
        return positions;
    };
    const auto byTime = packed();
    ASSERT_TRUE(set(segment, "time", QJsonObject{{QStringLiteral("base"), QStringLiteral("Musical")}}).success);
    EXPECT_EQ(packed(), byTime);
    const int64_t beat = TimelineCoordinates::kPpq;
    for (const int64_t expected : {int64_t{0}, 8 * beat, 17 * beat, beat * 5 / 2})
        EXPECT_NE(std::find(byTime.begin(), byTime.end(), expected), byTime.end()) << expected;
}

TEST_F(MusicAuthoringTest, DeletingAllContentAtOnceLeavesExitWhereItWas)
{
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* track = create(segment, "Part", Type::Track);
    QList<ProjectItem*> sounds;
    for (int index = 0; index < 3; ++index) {
        sounds.append(create(track, "Hit", Type::Sound));
        place(track, sounds.back(), index * 1920, 1920);
    }
    expectReversible("delete everything", [&] { ASSERT_EQ(manager().deleteItems(sounds), 3); });
    EXPECT_EQ(exitOf(segment), 5760);
}

TEST_F(MusicAuthoringTest, ClipsMoveBetweenTracksWithTheirPickup)
{
    auto* segment = create(nullptr, "Bars", Type::Segment);
    auto* from = create(segment, "From", Type::Track);
    auto* to = create(segment, "To", Type::Track);
    auto* hit = create(from, "Hit", Type::Sound);
    place(from, hit, -960, 1920);
    const auto guid = [](const QUuid& value) { return value.toString(QUuid::WithoutBraces); };
    const QJsonObject move{{QStringLiteral("source_track_id"), guid(from->guid())},
                           {QStringLiteral("destination_track_id"), guid(to->guid())},
                           {QStringLiteral("clip_id"), guid(from->comp<VTrack>()->clips.items.front().clipGuid)},
                           {QStringLiteral("start"), -480}};
    ASSERT_TRUE(manager().saveProject());
    const auto result = ActionManager::instance().execute(QStringLiteral("move_track_clips"),
        {{QStringLiteral("moves"), QJsonArray{move}}}, ActionSource::GUI, nullptr);
    ASSERT_TRUE(result.success) << result.errorMessage.toStdString();
    EXPECT_EQ(to->comp<VTrack>()->clips.items.front().start, -480);
    expectSettled();
    EXPECT_TRUE(manager().hasUnsavedChanges());
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    EXPECT_FALSE(manager().hasUnsavedChanges());
}

TEST_F(MusicAuthoringTest, RandomEditsStaySettledReversibleAndSaveable)
{
    for (const uint32_t seed : {1u, 2u, 3u, 4u}) {
        SCOPED_TRACE(seed);
        QRandomGenerator random(seed);
        const auto pick = [&random](const std::vector<ProjectItem*>& items) {
            return items[random.bounded(static_cast<quint32>(items.size()))];
        };
        const std::vector<Type> types{Type::Container, Type::Segment, Type::Track, Type::Sound};
        for (const Type type : types) create(nullptr, "Seed", type);
        std::vector<std::string> states{snapshot()};
        UndoRedoManager::instance().clear();
        for (int step = 0; step < 60; ++step) {
            std::vector<ProjectItem*> items = allItems();
            std::erase_if(items, [&](const ProjectItem* item) {
                return std::find(types.begin(), types.end(), item->type) == types.end();
            });
            ProjectItem* item = pick(items);
            ProjectItem* other = pick(items);
            const int entries = UndoRedoManager::instance().undoStack()->index();
            switch (random.bounded(10)) {
            case 0: case 1: manager().createItem(item, QStringLiteral("New"), types[random.bounded(4)]); break;
            case 2: manager().moveItem(item, other); break;
            case 3:
                if (manager().setClipboard({item}, random.bounded(2) ? ProjectManager::ClipboardOp::Copy
                                                                    : ProjectManager::ClipboardOp::Cut) > 0)
                    manager().pasteClipboard(other);
                break;
            case 4: if (items.size() > 8) manager().deleteItem(item); break;
            case 5: manager().createParentContainer({item}, types[random.bounded(3)], QStringLiteral("Group")); break;
            case 6: manager().duplicateItems({item}); break;
            case 7: case 8: {
                std::vector<TimelineEditing::ClipMove> moves;
                for (ProjectItem* from : items)
                    if (from->type == Type::Track && !from->comp<VTrack>()->clips.empty()
                        && (other->type != Type::Track
                            || PartLayer::owningSegment(*from) == PartLayer::owningSegment(*other)))
                        moves.push_back({from->guid(), other->type == Type::Track ? other->guid() : from->guid(),
                                         from->comp<VTrack>()->clips.items.front().clipGuid,
                                         random.bounded(6) * 480 - 960});
                if (moves.empty()) break;
                std::swap(moves.front(), moves[random.bounded(static_cast<quint32>(moves.size()))]);
                moves.resize(1);
                if (auto command = TimelineEditing::makeClipMoveCommand(&manager(), moves))
                    UndoRedoManager::instance().push(command.release());
                break;
            }
            case 9:
                if (item->type == Type::Track && !item->comp<VTrack>()->clips.empty())
                    TimelineEditing::resizeClip(&manager(), item, item->comp<VTrack>()->clips.items.front().clipGuid,
                                                random.bounded(4) * 480 - 960, 480 * (1 + random.bounded(8)));
                else if (item->type == Type::Segment)
                    set(item, "time", QJsonObject{{QStringLiteral("tempo"), 60 + int(random.bounded(3)) * 60}});
                break;
            }
            expectSettled();
            if (step % 5 == 0) {
                expectIndexed();
                EXPECT_TRUE(manager().saveProject());
            }
            if (::testing::Test::HasFailure()) FAIL() << "step " << step;
            if (UndoRedoManager::instance().undoStack()->index() != entries) states.push_back(snapshot());
            else if (snapshot() != states.back()) {
                UndoRedoManager::instance().clear();
                states = {snapshot()};
            }
        }
        const auto last = states.size() - 1;
        for (size_t index = last; index-- > 0;) {
            ASSERT_TRUE(UndoRedoManager::instance().undo());
            ASSERT_EQ(snapshot(), states[index]) << "undo to " << index;
            if (index % 5 != 0) continue;
            expectIndexed();
            ASSERT_TRUE(manager().saveProject());
        }
        for (size_t index = 1; index <= last; ++index) {
            ASSERT_TRUE(UndoRedoManager::instance().redo());
            ASSERT_EQ(snapshot(), states[index]) << "redo to " << index;
        }
        expectReopensUnchanged();
        UndoRedoManager::instance().clear();
    }
}

}
