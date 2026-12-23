#include "Widgets/Timeline/TimelineEditorPanel.h"
#include "Widgets/Timeline/TimelineCanvas.h"
#include "Widgets/Timeline/TimelineRuler.h"
#include "Widgets/Timeline/TimelineClipCanvas.h"
#include "Widgets/Timeline/TimelineArrivalPreview.h"
#include "Widgets/Timeline/TimelineClipContent.h"
#include "Widgets/Timeline/TimelineTicks.h"
#include "Widgets/Timeline/TimelineHeaderColumn.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include "ActionManager.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "LanguageContextService.h"
#include "UndoCommands.h"
#include "Core/MemorySettingsStorage.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QTemporaryDir>
#include "Core/ToolTip.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace {

void ensureApp()
{
    if (qApp) return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}

void drainEvents()
{
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
}

int64_t seconds(const harken::studio::TimelineEditorPanel& panel, double value)
{
    return harken::studio::TimelineCoordinates::fromSeconds(value, panel.effectiveTimeSpec(0)).value;
}

void sendMouse(QWidget* widget, QEvent::Type type, const QPoint& position,
               Qt::MouseButton button, Qt::MouseButtons buttons,
               Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent event(type, position, widget->mapToGlobal(position), button, buttons, modifiers);
    QApplication::sendEvent(widget, &event);
}

}

class TimelineEditorPanelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        auto& manager = harken::studio::ProjectManager::instance();
        if (manager.isProjectOpen())
            manager.closeProject();
        harken::studio::LanguageContextService::instance().setStorageForTesting(
            std::make_unique<harken::studio::MemorySettingsStorage>());
        harken::studio::ActionManager::instance().clearAllForTesting();
        harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &manager, nullptr);

        ASSERT_TRUE(tempDir_.isValid());
        harken::studio::ProjectConfig config;
        config.name = QStringLiteral("TimelinePanelProject");
        config.location = tempDir_.path();
        ASSERT_TRUE(manager.createProject(config));

        auto* owner = manager.createItem(nullptr, QStringLiteral("TrackSegment"), harken::studio::ProjectItem::Type::Segment);
        ASSERT_NE(owner, nullptr);
        track_ = manager.createItem(owner, QStringLiteral("Track"),
                                    harken::studio::ProjectItem::Type::Track);
        segment_ = manager.createItem(nullptr, QStringLiteral("Segment"),
                                    harken::studio::ProjectItem::Type::Segment);
        sound_ = manager.createItem(track_, QStringLiteral("Sound"),
                                    harken::studio::ProjectItem::Type::Sound);
        ASSERT_NE(track_, nullptr);
        ASSERT_NE(segment_, nullptr);
        ASSERT_NE(sound_, nullptr);
        track_->comp<harken::studio::VTrack>()->clips = {};
        harken::studio::UndoRedoManager::instance().clear();
    }

    void TearDown() override
    {
        harken::studio::UndoRedoManager::instance().clear();
        auto& manager = harken::studio::ProjectManager::instance();
        if (manager.isProjectOpen())
            manager.closeProject();
        harken::studio::ActionManager::instance().clearAllForTesting();
        harken::studio::LanguageContextService::instance().setStorageForTesting(
            harken::studio::SettingsStorageFactory::create(
                harken::studio::SettingsStorageFactory::StorageType::QSettings,
                QStringLiteral("HarkenSound"), QStringLiteral("HarkenStudio")));
    }

    QTemporaryDir tempDir_;
    harken::studio::ProjectItem* track_ = nullptr;
    harken::studio::ProjectItem* segment_ = nullptr;
    harken::studio::ProjectItem* sound_ = nullptr;
};

class TimelineTrackHostTest : public TimelineEditorPanelTest,
                              public ::testing::WithParamInterface<bool>
{
protected:
    void SetUp() override
    {
        TimelineEditorPanelTest::SetUp();
        if (HasFatalFailure() || GetParam()) return;
        auto& manager = harken::studio::ProjectManager::instance();
        auto* layer = manager.createItem(nullptr, QStringLiteral("StandaloneTracks"),
            harken::studio::ProjectItem::Type::Layer);
        ASSERT_NE(layer, nullptr);
        ASSERT_TRUE(manager.moveItem(track_, layer));
        harken::studio::UndoRedoManager::instance().clear();
    }
};

INSTANTIATE_TEST_SUITE_P(TimelineHosts, TimelineTrackHostTest, ::testing::Bool(),
    [](const ::testing::TestParamInfo<bool>& info) { return info.param ? "Segment" : "Standalone"; });

TEST_F(TimelineEditorPanelTest, DeletingBoundItemClearsBinding)
{
    auto& manager = harken::studio::ProjectManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(segment_);
    ASSERT_EQ(panel.boundItem(), segment_);

    ASSERT_TRUE(manager.deleteItem(segment_));
    EXPECT_EQ(panel.boundItem(), nullptr);
}

TEST_P(TimelineTrackHostTest, TrackCursorDragEndsBeforePanelDestruction)
{
    for (const bool handle : {false, true}) {
        auto panel = std::make_unique<harken::studio::TimelineEditorPanel>();
        panel->setEditCursorVisible(true);
        panel->resize(900, 360);
        panel->bindItem(track_);
        panel->show();
        drainEvents();
        panel->setZoomPercent(200);
        panel->setEditCursor(seconds(*panel, 4.0), true);
        auto* canvas = panel->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
        auto* ruler = panel->findChild<harken::studio::TimelineRuler*>("timelineRuler");
        ASSERT_NE(canvas, nullptr);
        ASSERT_NE(ruler, nullptr);
        QPointer<QLabel> value = panel->findChild<QLabel*>("timelineCursorValue");
        QWidget* widget = handle ? static_cast<QWidget*>(ruler) : canvas;
        const int offset = handle ? panel->laneHeaderWidth() : 0;
        const int y = handle ? ruler->cursorHandleRect().center().y() : canvas->height() / 2;
        const QPoint from(offset + panel->pixelAtCoordinate(0, panel->editCursor()), y);
        const QPoint to(offset + canvas->width() + 50, y);
        QMouseEvent press(QEvent::MouseButtonPress, from, widget->mapToGlobal(from),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(widget, &press);
        QMouseEvent move(QEvent::MouseMove, to, widget->mapToGlobal(to),
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(widget, &move);
        ASSERT_TRUE(panel->isCursorDragActive());
        ASSERT_FALSE(value.isNull());
        panel.reset();
        drainEvents();
        EXPECT_TRUE(value.isNull());
    }
}

TEST_P(TimelineTrackHostTest, CoordinateSpaceTracksModelNotificationsAndUndoRedo)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    drainEvents();
    undo.clear();

    const int right = panel.timelineViewportWidth() - 1;
    const int64_t initialEnd = panel.coordinateAtPixel(0, right);
    const QUuid guid = panel.clipGuid(0, 0);
    const QUuid targetGuid = panel.clipTargetGuid(0, 0);
    EXPECT_EQ(panel.clipTarget(0, 0), manager.findItemByGuid(targetGuid));
    const int64_t duration = panel.clipDuration(0, 0);
    const int64_t distantStart = initialEnd * 2 + 123456789;
    panel.timeTicks();
    track_->comp<harken::studio::VTrack>()->clips.items.front().start = distantStart;
    emit manager.itemPropertyChanged(track_, QStringLiteral("clips"));

    EXPECT_GT(panel.coordinateAtPixel(0, right), distantStart + duration);
    EXPECT_EQ(panel.snapCoordinate(0, distantStart + 1, false), distantStart);
    const int64_t negativeStart = -initialEnd / 2;
    const int64_t distantOrigin = panel.viewOriginCoordinate();
    ASSERT_TRUE(panel.moveClip(0, guid, 0, negativeStart, true));
    EXPECT_LT(panel.viewOriginCoordinate(), negativeStart);
    EXPECT_EQ(panel.clipStart(0, 0), negativeStart);
    EXPECT_EQ(panel.coordinateAtPixel(0, 0), panel.viewOriginCoordinate());
    EXPECT_EQ(panel.snapCoordinate(0, negativeStart + 1, false), negativeStart);

    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(panel.viewOriginCoordinate(), distantOrigin);
    EXPECT_GT(panel.coordinateAtPixel(0, right), distantStart + duration);
    EXPECT_EQ(panel.snapCoordinate(0, distantStart + 1, false), distantStart);
    ASSERT_TRUE(undo.redo());
    EXPECT_LT(panel.viewOriginCoordinate(), negativeStart);
    EXPECT_EQ(panel.clipStart(0, 0), negativeStart);

    ASSERT_TRUE(panel.deleteClip(0, guid));
    EXPECT_GT(panel.viewOriginCoordinate(), negativeStart);
    EXPECT_EQ(panel.coordinateAtPixel(0, right), initialEnd);
    ASSERT_TRUE(undo.undo());
    EXPECT_LT(panel.viewOriginCoordinate(), negativeStart);
    EXPECT_EQ(panel.snapCoordinate(0, 1, false), 0);
    EXPECT_EQ(panel.clipTarget(0, 0), manager.findItemByGuid(targetGuid));

    ASSERT_TRUE(manager.deleteItem(sound_));
    EXPECT_EQ(manager.findItemByGuid(targetGuid), nullptr);
    EXPECT_EQ(panel.clipCount(0), 0);
    EXPECT_EQ(panel.clipTarget(0, 0), nullptr);
    ASSERT_TRUE(undo.undo());
    const int restoredClip = panel.findClipIndex(0, guid);
    ASSERT_GE(restoredClip, 0);
    ASSERT_NE(manager.findItemByGuid(targetGuid), nullptr);
    EXPECT_EQ(panel.clipTargetGuid(0, restoredClip), targetGuid);
    EXPECT_EQ(panel.clipTarget(0, restoredClip), manager.findItemByGuid(targetGuid));
}

TEST_F(TimelineEditorPanelTest, TrackReorderingAndDeletionPreserveLiveCoordinateMapping)
{
    auto& manager = harken::studio::ProjectManager::instance();
    harken::studio::registerContainerActions(harken::studio::ActionManager::instance(), &manager);
    auto* otherTrack = manager.createItem(track_->parent, QStringLiteral("OtherTrack"),
        harken::studio::ProjectItem::Type::Track);
    ASSERT_NE(otherTrack, nullptr);
    auto* otherSound = manager.createItem(otherTrack, QStringLiteral("OtherSound"),
        harken::studio::ProjectItem::Type::Sound);
    ASSERT_NE(otherSound, nullptr);
    otherTrack->comp<harken::studio::VTrack>()->clips = {};
    const QUuid firstTrackGuid = track_->guid;
    const QUuid otherTrackGuid = otherTrack->guid;

    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_->parent);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    drainEvents();
    const int right = panel.timelineViewportWidth() - 1;
    const int64_t initialEnd = panel.coordinateAtPixel(0, right);
    const int64_t distantStart = initialEnd * 2 + 123456789;
    ASSERT_TRUE(panel.placeItem(otherSound, 1, distantStart, true));
    const QUuid distantClip = panel.clipGuid(1, 0);
    const int64_t distantEnd = distantStart + panel.clipDuration(1, 0);
    EXPECT_GT(panel.coordinateAtPixel(0, right), distantEnd);

    ASSERT_TRUE(panel.reorderLane(1, 0)) << panel.lastInteractionError().toStdString();
    EXPECT_EQ(panel.laneGuid(0), otherTrackGuid);
    EXPECT_EQ(panel.findLaneOfClip(distantClip), 0);
    EXPECT_EQ(panel.clipStart(0, 0), distantStart);
    EXPECT_GT(panel.coordinateAtPixel(0, right), distantEnd);
    drainEvents();

    ASSERT_TRUE(manager.deleteItem(otherTrack));
    ASSERT_EQ(panel.laneCount(), 1);
    EXPECT_EQ(panel.laneGuid(0), firstTrackGuid);
    EXPECT_EQ(panel.findLaneOfClip(distantClip), -1);
    EXPECT_EQ(panel.coordinateAtPixel(0, right), initialEnd);
}

TEST_P(TimelineTrackHostTest, DragPreviewPreservesAuthoredStateUntilUndoableCommit)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_);
    panel.setEditCursorVisible(false);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, seconds(panel, 1.0), true));
    drainEvents();
    undo.clear();
    auto* canvas = panel.findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    const auto authored = track_->comp<harken::studio::VTrack>()->clips;
    const QUuid guid = panel.clipGuid(0, 0);
    const int64_t start = panel.clipStart(0, 0);
    const int64_t duration = panel.clipDuration(0, 0);
    const QPoint from(panel.viewportPixelAtCoordinate(0, start + duration / 2),
        panel.laneRect(0).center().y());
    const QPoint to = from + QPoint(canvas->width() / 5, 0);
    QMouseEvent press(QEvent::MouseButtonPress, from, canvas->mapToGlobal(from),
        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    QMouseEvent move(QEvent::MouseMove, to, canvas->mapToGlobal(to),
        Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    QApplication::sendEvent(canvas, &move);

    ASSERT_TRUE(canvas->isGestureActive());
    const int64_t preview = canvas->previewStart();
    EXPECT_NE(preview, start);
    EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, authored);
    EXPECT_EQ(undo.undoStack()->count(), 0);
    QMouseEvent release(QEvent::MouseButtonRelease, to, canvas->mapToGlobal(to),
        Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    QApplication::sendEvent(canvas, &release);

    EXPECT_FALSE(canvas->isGestureActive());
    EXPECT_EQ(panel.clipGuid(0, 0), guid);
    EXPECT_EQ(panel.clipStart(0, 0), preview);
    EXPECT_EQ(panel.clipDuration(0, 0), duration);
    EXPECT_EQ(undo.undoStack()->count(), 1);
    const auto committed = track_->comp<harken::studio::VTrack>()->clips;
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, authored);
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, committed);

    const int64_t firstStart = panel.clipStart(0, 0);
    const int64_t secondStart = firstStart + duration + seconds(panel, 1.0);
    ASSERT_TRUE(panel.placeItem(sound_, 0, secondStart, true));
    const QUuid secondGuid = panel.clipGuid(0, 1);
    const int64_t secondDuration = panel.clipDuration(0, 1);
    const int64_t spacing = secondStart - firstStart;
    const auto groupAuthored = track_->comp<harken::studio::VTrack>()->clips;
    drainEvents();

    for (const auto modifiers : {Qt::NoModifier, Qt::AltModifier}) {
        SCOPED_TRACE(modifiers == Qt::AltModifier ? "Unsnapped" : "Snapped");
        undo.clear();
        canvas->setSelectedClip(0, guid);
        const QPoint groupFrom(panel.viewportPixelAtCoordinate(0, secondStart + secondDuration / 2),
            panel.laneRect(0).center().y());
        QMouseEvent selectPress(QEvent::MouseButtonPress, groupFrom, canvas->mapToGlobal(groupFrom),
            Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
        QApplication::sendEvent(canvas, &selectPress);
        QMouseEvent selectRelease(QEvent::MouseButtonRelease, groupFrom, canvas->mapToGlobal(groupFrom),
            Qt::LeftButton, Qt::NoButton, Qt::ControlModifier);
        QApplication::sendEvent(canvas, &selectRelease);
        ASSERT_EQ(canvas->selectedClipGuids(), (QSet<QUuid>{guid, secondGuid}));

        const QPoint groupTo = groupFrom - QPoint(panel.viewportPixelAtCoordinate(0, firstStart)
            - panel.viewportPixelAtCoordinate(0, panel.viewOriginCoordinate() / 2), 0);
        QMouseEvent groupPress(QEvent::MouseButtonPress, groupFrom, canvas->mapToGlobal(groupFrom),
            Qt::LeftButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(canvas, &groupPress);
        QMouseEvent groupMove(QEvent::MouseMove, groupTo, canvas->mapToGlobal(groupTo),
            Qt::NoButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(canvas, &groupMove);

        ASSERT_TRUE(canvas->isGestureActive());
        const int64_t previewed = canvas->previewStart();
        EXPECT_LT(previewed, spacing);
        EXPECT_GT(previewed, spacing + panel.viewOriginCoordinate());
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, groupAuthored);
        EXPECT_EQ(undo.undoStack()->count(), 0);
        canvas->repaint();
        const auto& visuals = canvas->lastRenderData().clipItems;
        ASSERT_EQ(visuals.size(), 2);
        for (const auto& visual : visuals) {
            const int64_t expectedStart = visual.guid == guid ? previewed - spacing : previewed;
            EXPECT_EQ(visual.rect.left(), panel.viewportPixelAtCoordinate(0, expectedStart));
        }

        QMouseEvent groupRelease(QEvent::MouseButtonRelease, groupTo, canvas->mapToGlobal(groupTo),
            Qt::LeftButton, Qt::NoButton, modifiers);
        QApplication::sendEvent(canvas, &groupRelease);

        EXPECT_FALSE(canvas->isGestureActive());
        const int firstIndex = panel.findClipIndex(0, guid);
        const int secondIndex = panel.findClipIndex(0, secondGuid);
        ASSERT_GE(firstIndex, 0);
        ASSERT_GE(secondIndex, 0);
        EXPECT_EQ(panel.clipStart(0, firstIndex), previewed - spacing);
        EXPECT_EQ(panel.clipStart(0, secondIndex), previewed);
        EXPECT_EQ(panel.clipDuration(0, firstIndex), duration);
        EXPECT_EQ(panel.clipDuration(0, secondIndex), secondDuration);
        EXPECT_EQ(undo.undoStack()->count(), 1);
        const auto groupCommitted = track_->comp<harken::studio::VTrack>()->clips;
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, groupAuthored);
        ASSERT_TRUE(undo.redo());
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, groupCommitted);
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, groupAuthored);
    }
}

TEST_F(TimelineEditorPanelTest, BatchCommitFailureRollsBackWithoutUndoStep)
{
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(track_);
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    const int64_t originalStart = panel.clipStart(0, 0);
    const int64_t originalDuration = panel.clipDuration(0, 0);
    harken::studio::UndoRedoManager::instance().clear();
    const int undoCount = harken::studio::UndoRedoManager::instance().undoStack()->count();

    bool firstUndone = false;
    std::vector<harken::studio::ActionResult> results(2);
    results[0].success = true;
    results[0].undoFn = [&firstUndone, track = track_, originalStart]() {
        firstUndone = true;
        auto* timeline = track->comp<harken::studio::VTrack>();
        ASSERT_NE(timeline, nullptr);
        ASSERT_FALSE(timeline->clips.items.empty());
        timeline->clips.items.front().start = originalStart;
    };
    results[1].success = false;
    results[1].errorMessage = QStringLiteral("forced batch failure");
    track_->comp<harken::studio::VTrack>()->clips.items.front().start = originalStart + 123;

    EXPECT_FALSE(panel.commitTimelineActions(std::move(results), QStringLiteral("Move Clips")));
    EXPECT_TRUE(firstUndone);
    EXPECT_EQ(panel.clipStart(0, 0), originalStart);
    EXPECT_EQ(panel.clipDuration(0, 0), originalDuration);
    EXPECT_EQ(harken::studio::UndoRedoManager::instance().undoStack()->count(), undoCount);
}

TEST_F(TimelineEditorPanelTest, TempoChangesKeepMusicalCoordinates)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, 960, true));
    drainEvents();
    const auto clips = track_->comp<harken::studio::VTrack>()->clips;
    const auto markers = panel.bounds()->markers;
    const auto before = panel.effectiveTimeSpec(0);
    undo.clear();

    ASSERT_TRUE(panel.setTime({250000, 3, 4}));
    drainEvents();
    EXPECT_NE(panel.effectiveTimeSpec(0), before);
    EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);
    EXPECT_EQ(panel.bounds()->markers, markers);
    ASSERT_TRUE(undo.undo());
    drainEvents();
    EXPECT_EQ(panel.effectiveTimeSpec(0), before);
}

TEST_F(TimelineEditorPanelTest, AxisPresentationPreservesAuthoredCoordinatesAndViewportState)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_);
    panel.show();
    ASSERT_TRUE(panel.setTime({487805, 7, 8}));
    const auto spec = panel.effectiveTimeSpec(0);
    const auto start = harken::studio::TimelineCoordinates::fromSeconds(1.23, spec);
    const auto end = harken::studio::TimelineCoordinates::fromSeconds(10.0, spec);
    ASSERT_TRUE(start.ok());
    ASSERT_TRUE(end.ok());
    ASSERT_TRUE(panel.placeItem(sound_, 0, start.value, true));
    const auto exit = panel.bounds()->markers.find(harken::studio::MarkerKind::Exit)->markerGuid;
    ASSERT_TRUE(panel.moveMarker(exit, end.value, true));
    panel.setEditCursor(start.value + 137, true);
    drainEvents();
    panel.setZoomPercent(250.0);
    panel.panHorizontally(137.25);
    panel.setLaneHeight(0, 168);
    panel.zoomVertically(0, 1.25);
    drainEvents();
    const auto authoredTrack = track_->comp<harken::studio::VTrack>()->toJson();
    const auto authoredSegment = track_->parent->comp<harken::studio::VSegment>()->toJson();
    const auto cursor = panel.editCursor();
    const auto zoom = panel.zoomPercent();
    const auto verticalZoom = panel.verticalZoom();
    const auto laneHeight = panel.laneHeight(0);
    const auto scroll = panel.horizontalScroll();
    const auto left = panel.coordinateAtViewportPixel(0, 0.0);
    const auto center = panel.coordinateAtViewportPixel(0, panel.timelineViewportWidth() / 2.0);
    const auto clipPixel = panel.viewportPositionAtCoordinate(0, start.value);
    undo.clear();

    for (const auto mode : {harken::studio::TimelineEditorPanel::AxisMode::Seconds,
                           harken::studio::TimelineEditorPanel::AxisMode::MeasureBeats,
                           harken::studio::TimelineEditorPanel::AxisMode::SecondsWithMeasureBeats,
                           harken::studio::TimelineEditorPanel::AxisMode::MeasureBeatsWithSeconds}) {
        panel.setAxisMode(mode);
        ASSERT_FALSE(panel.timeTicks().ticks.isEmpty());
        const auto state = panel.snapshotState();
        panel.setAxisMode(mode == harken::studio::TimelineEditorPanel::AxisMode::Seconds
            ? harken::studio::TimelineEditorPanel::AxisMode::MeasureBeats : harken::studio::TimelineEditorPanel::AxisMode::Seconds);
        panel.fitClips();
        panel.zoomVertically(0, 0.5);
        panel.setLaneHeight(0, 112);
        panel.setEditCursor(0, true);
        panel.restoreState(state);
        drainEvents();
        EXPECT_EQ(panel.axisMode(), mode);
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->toJson(), authoredTrack);
        EXPECT_EQ(track_->parent->comp<harken::studio::VSegment>()->toJson(), authoredSegment);
        EXPECT_EQ(panel.editCursor(), cursor);
        EXPECT_DOUBLE_EQ(panel.zoomPercent(), zoom);
        EXPECT_DOUBLE_EQ(panel.verticalZoom(), verticalZoom);
        EXPECT_EQ(panel.laneHeight(0), laneHeight);
        EXPECT_DOUBLE_EQ(panel.horizontalScroll(), scroll);
        EXPECT_EQ(panel.coordinateAtViewportPixel(0, 0.0), left);
        EXPECT_EQ(panel.coordinateAtViewportPixel(0, panel.timelineViewportWidth() / 2.0), center);
        EXPECT_DOUBLE_EQ(panel.viewportPositionAtCoordinate(0, start.value), clipPixel);
        EXPECT_EQ(undo.undoStack()->count(), 0);
    }
}

class TimelineDomainTest : public TimelineEditorPanelTest,
                           public ::testing::WithParamInterface<harken::studio::TimelineDomain>
{
protected:
    void SetUp() override
    {
        TimelineEditorPanelTest::SetUp();
        if (HasFatalFailure() || GetParam() == harken::studio::TimelineDomain::Musical) return;
        auto& manager = harken::studio::ProjectManager::instance();
        auto* layer = manager.createItem(nullptr, QStringLiteral("StandaloneTracks"),
            harken::studio::ProjectItem::Type::Layer);
        ASSERT_NE(layer, nullptr);
        ASSERT_TRUE(manager.moveItem(track_, layer));
        harken::studio::UndoRedoManager::instance().clear();
    }

    harken::studio::TimelineBounds& bounds()
    {
        return *harken::studio::TimelineEditing::boundsOf(
            harken::studio::TimelineEditing::timelineOwner(track_));
    }
};

INSTANTIATE_TEST_SUITE_P(Clocks, TimelineDomainTest,
    ::testing::Values(harken::studio::TimelineDomain::Absolute, harken::studio::TimelineDomain::Musical),
    [](const ::testing::TestParamInfo<harken::studio::TimelineDomain>& info) {
        return info.param == harken::studio::TimelineDomain::Absolute ? "Absolute" : "Musical";
    });

TEST_P(TimelineDomainTest, CursorAndViewportStayWithinEditableRange)
{
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(panel.effectiveTimeSpec(0));
    drainEvents();
    harken::studio::UndoRedoManager::instance().clear();

    for (const auto mode : {harken::studio::TimelineEditorPanel::AxisMode::Seconds,
                           harken::studio::TimelineEditorPanel::AxisMode::MeasureBeats,
                           harken::studio::TimelineEditorPanel::AxisMode::SecondsWithMeasureBeats,
                           harken::studio::TimelineEditorPanel::AxisMode::MeasureBeatsWithSeconds}) {
        panel.setAxisMode(mode);
        EXPECT_EQ(panel.axisMode(), GetParam() == harken::studio::TimelineDomain::Musical
            ? mode : harken::studio::TimelineEditorPanel::AxisMode::Seconds);
        const int64_t origin = panel.viewOriginCoordinate();
        ASSERT_LT(origin, 0);
        for (const bool disableSnap : {false, true}) {
            panel.setEditCursor(origin - unit, disableSnap);
            EXPECT_GE(panel.editCursor(), origin);
            EXPECT_LT(panel.editCursor(), 0);
            panel.setEditCursor(unit * 2, true);
            panel.beginCursorDrag(panel.viewportPixelAtCoordinate(0, unit * 2), disableSnap, false);
            panel.updateCursorDrag(-100, disableSnap);
            EXPECT_GE(panel.editCursor(), origin);
            EXPECT_LT(panel.editCursor(), 0);
            panel.endCursorDrag(true);
            EXPECT_EQ(panel.editCursor(), unit * 2);
        }
        panel.setZoomPercent(200.0);
        panel.panHorizontally(100.0);
        panel.panHorizontally(-1000000.0);
        EXPECT_EQ(panel.coordinateAtViewportPixel(0, 0), origin);
        const auto restore = [&](int64_t cursor, int64_t start) {
            auto state = panel.snapshotState();
            state.insert(QStringLiteral("cursor"), QString::number(cursor));
            auto viewport = state.value(QStringLiteral("timelineViewport")).toMap();
            viewport.insert(QStringLiteral("startCoordinate"), QString::number(start));
            state.insert(QStringLiteral("timelineViewport"), viewport);
            panel.restoreState(state);
            drainEvents();
        };
        restore(origin / 2, origin / 3);
        EXPECT_EQ(panel.editCursor(), origin / 2);
        EXPECT_EQ(panel.coordinateAtViewportPixel(0, 0), origin / 3);
        restore(origin - unit, origin - unit);
        EXPECT_EQ(panel.editCursor(), origin);
        EXPECT_EQ(panel.coordinateAtViewportPixel(0, 0), origin);
        EXPECT_EQ(harken::studio::UndoRedoManager::instance().undoStack()->count(), 0);
    }
}

TEST_P(TimelineDomainTest, MarkerValueEditsExtendContentAndPreserveUndo)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto& undo = harken::studio::UndoRedoManager::instance();
    auto* segment = manager.createItem(nullptr, QStringLiteral("Empty"),
        GetParam() == harken::studio::TimelineDomain::Musical
            ? harken::studio::ProjectItem::Type::Segment : harken::studio::ProjectItem::Type::Track);
    ASSERT_NE(segment, nullptr);
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(segment);
    panel.show();
    drainEvents();
    auto* timeline = harken::studio::TimelineEditing::boundsOf(segment);
    const auto before = timeline->markers;
    const auto* entry = before.find(harken::studio::MarkerKind::Entry);
    const auto* exit = before.find(harken::studio::MarkerKind::Exit);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(exit, nullptr);
    const auto target = harken::studio::TimelineCoordinates::fromSeconds(20.0, panel.effectiveTimeSpec(0));
    ASSERT_TRUE(target);
    ASSERT_GT(target.value, exit->position);
    const bool musical = GetParam() == harken::studio::TimelineDomain::Musical;
    const double divisor = musical ? harken::studio::TimelineCoordinates::kPpq
        : harken::studio::TimelineCoordinates::kNanosecondsPerSecond;

    for (const double zoom : {100.0, 200.0}) {
        SCOPED_TRACE(zoom);
        panel.setZoomPercent(zoom);
        panel.setHorizontalScroll(0.0);
        undo.clear();
        panel.editMarkerValue(exit->markerGuid);
        auto* editor = panel.findChild<QDialog*>("timelineMarkerEditor");
        ASSERT_NE(editor, nullptr);
        auto* spin = editor->findChild<QDoubleSpinBox*>("timelineMarkerPositionSpin");
        ASSERT_NE(spin, nullptr);
        const auto maximum = musical ? harken::studio::TimelineCoordinates::beatsToTicks(spin->maximum())
            : harken::studio::TimelineCoordinates::fromSeconds(spin->maximum(), {});
        EXPECT_TRUE(maximum);
        spin->setValue(double(target.value) / divisor);
        editor->accept();
        drainEvents();
        EXPECT_EQ(timeline->markers.find(harken::studio::MarkerKind::Exit)->position, target.value);
        EXPECT_EQ(*timeline->markers.find(harken::studio::MarkerKind::Entry), *entry);
        EXPECT_TRUE(segment->children.empty());
        EXPECT_DOUBLE_EQ(panel.zoomPercent(), zoom);
        const int pixel = panel.viewportPixelAtCoordinate(0, target.value);
        EXPECT_GE(pixel, 0);
        EXPECT_LT(pixel, panel.timelineViewportWidth());
        EXPECT_EQ(undo.undoStack()->count(), 1);
        const auto extended = timeline->markers;
        ASSERT_TRUE(undo.undo());
        drainEvents();
        EXPECT_EQ(timeline->markers, before);
        panel.setZoomPercent(100.0);
        EXPECT_GT(panel.coordinateAtViewportPixel(0, panel.timelineViewportWidth() - 1), exit->position);
        ASSERT_TRUE(undo.redo());
        drainEvents();
        EXPECT_EQ(timeline->markers, extended);
        EXPECT_GT(panel.coordinateAtViewportPixel(0, panel.timelineViewportWidth() - 1), target.value);
        ASSERT_TRUE(undo.undo());
        drainEvents();
    }
    undo.clear();
    panel.editMarkerValue(entry->markerGuid);
    auto* editor = panel.findChild<QDialog*>("timelineMarkerEditor");
    ASSERT_NE(editor, nullptr);
    auto* spin = editor->findChild<QDoubleSpinBox*>("timelineMarkerPositionSpin");
    ASSERT_NE(spin, nullptr);
    spin->setValue(double(target.value) / divisor);
    EXPECT_DOUBLE_EQ(spin->value(), double(exit->position) / divisor);
    editor->reject();
    drainEvents();
    EXPECT_EQ(timeline->markers, before);
    EXPECT_EQ(undo.undoStack()->count(), 0);
}

TEST_P(TimelineDomainTest, MarkerDragPreviewCommitsOnceAndSharesViewportCoordinates)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    if (GetParam() == harken::studio::TimelineDomain::Musical)
        ASSERT_TRUE(panel.setTime({500000, 7, 8}));
    const auto spec = panel.effectiveTimeSpec(0);
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(spec);
    const int index = panel.markerKind(0) == harken::studio::MarkerKind::Exit ? 0 : 1;
    ASSERT_TRUE(panel.moveMarker(panel.markerGuid(index), unit * 2, true));
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), 0, unit * 6, true));
    panel.setEditCursor(unit * 8, true);
    drainEvents();
    undo.clear();
    auto* ruler = panel.findChild<harken::studio::TimelineMarkerRuler*>("timelineMarkerRuler");
    auto* canvas = panel.findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(ruler, nullptr);
    ASSERT_NE(canvas, nullptr);
    ASSERT_TRUE(ruler->isVisible());
    for (const auto& tick : panel.timeTicks().ticks) {
        const auto coordinate = GetParam() == harken::studio::TimelineDomain::Musical
            ? harken::studio::TimelineCoordinates::beatsToTicks(tick.value)
            : harken::studio::TimelineCoordinates::fromSeconds(tick.value, {});
        ASSERT_TRUE(coordinate.ok());
        EXPECT_EQ(panel.snapCoordinate(0, coordinate.value, false), coordinate.value);
    }
    const auto before = bounds().markers;
    const auto clips = track_->comp<harken::studio::VTrack>()->clips;
    const int clipY = panel.laneRect(0).center().y();
    const int blankY = canvas->height() - 16;
    if (GetParam() == harken::studio::TimelineDomain::Musical) ASSERT_GT(blankY, panel.laneRect(0).bottom());
    for (int surface = 0; surface < 3; ++surface) {
        SCOPED_TRACE(surface);
        undo.clear();
        QWidget* widget = surface == 0 ? static_cast<QWidget*>(ruler) : canvas;
        const int y = surface == 0 ? ruler->height() / 2 : surface == 1 ? clipY : blankY;
        const QPoint from(panel.viewportPixelAtCoordinate(0, unit * 2), y);
        const QPoint to(panel.viewportPixelAtCoordinate(0, unit * 4), y);
        sendMouse(widget, QEvent::MouseMove, from, Qt::NoButton, Qt::NoButton);
        EXPECT_TRUE(harken::studio::ToolTip::text().contains(QStringLiteral("Exit")));
        EXPECT_EQ(widget->cursor().shape(), Qt::SizeHorCursor);
        sendMouse(widget, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        ASSERT_TRUE(panel.isMarkerDragActive());
        ASSERT_FALSE(panel.isCursorDragActive());
        auto* value = panel.findChild<QLabel*>("timelineMarkerValue");
        ASSERT_NE(value, nullptr);
        EXPECT_TRUE(value->isVisible());
        sendMouse(widget, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        ASSERT_TRUE(panel.isMarkerDragging());
        const auto preview = panel.markerDragPreviewPosition();
        EXPECT_EQ(preview, panel.coordinateAtViewportPixel(0, to.x()));
        EXPECT_EQ(panel.markerDisplayPosition(index), preview);
        EXPECT_EQ(bounds().markers, before);
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);
        EXPECT_EQ(undo.undoStack()->count(), 0);
        EXPECT_TRUE(value->text().contains(QStringLiteral("Exit")));
        sendMouse(widget, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
        EXPECT_FALSE(panel.isMarkerDragActive());
        EXPECT_FALSE(value->isVisible());
        EXPECT_EQ(panel.markerPosition(index), preview);
        EXPECT_EQ(undo.undoStack()->count(), 1);
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(bounds().markers, before);
        ASSERT_TRUE(undo.redo());
        EXPECT_EQ(panel.markerPosition(index), preview);
        ASSERT_TRUE(undo.undo());
        undo.clear();

        sendMouse(widget, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        sendMouse(widget, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        QKeyEvent cancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(widget, &cancel);
        EXPECT_FALSE(panel.isMarkerDragActive());
        EXPECT_FALSE(value->isVisible());
        EXPECT_EQ(panel.markerDisplayPosition(index), unit * 2);
        EXPECT_EQ(bounds().markers, before);
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);
        EXPECT_EQ(undo.undoStack()->count(), 0);

        sendMouse(widget, QEvent::MouseButtonDblClick, from, Qt::LeftButton, Qt::LeftButton);
        auto* editor = panel.findChild<QDialog*>("timelineMarkerEditor");
        ASSERT_NE(editor, nullptr);
        auto* spin = editor->findChild<QDoubleSpinBox*>("timelineMarkerPositionSpin");
        ASSERT_NE(spin, nullptr);
        const double divisor = GetParam() == harken::studio::TimelineDomain::Musical
            ? harken::studio::TimelineCoordinates::kPpq : harken::studio::TimelineCoordinates::kNanosecondsPerSecond;
        spin->setValue(double(unit * 3) / divisor);
        editor->accept();
        drainEvents();
        EXPECT_EQ(panel.markerPosition(index), unit * 3);
        EXPECT_EQ(undo.undoStack()->count(), 1);
        ASSERT_TRUE(undo.undo());
        EXPECT_EQ(bounds().markers, before);
    }
    undo.clear();
    panel.setEditCursor(0, true);
    auto* axis = panel.findChild<harken::studio::TimelineRuler*>("timelineRuler");
    ASSERT_NE(axis, nullptr);
    const QPoint cursorGrip = axis->cursorHandleRect().center();
    sendMouse(axis, QEvent::MouseButtonPress, cursorGrip, Qt::LeftButton, Qt::LeftButton);
    EXPECT_TRUE(panel.isCursorDragActive());
    EXPECT_FALSE(panel.isMarkerDragActive());
    QKeyEvent cancelCursor(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(axis, &cancelCursor);
    const int entryX = panel.viewportPixelAtCoordinate(0, 0);
    for (const auto& [widget, position] : {std::pair<QWidget*, QPoint>{canvas, {entryX, clipY}},
                                           std::pair<QWidget*, QPoint>{ruler, {entryX, 4}}}) {
        sendMouse(widget, QEvent::MouseButtonPress, position, Qt::LeftButton, Qt::LeftButton);
        EXPECT_TRUE(panel.isMarkerDragActive());
        EXPECT_FALSE(panel.isCursorDragActive());
        QKeyEvent cancelMarker(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(widget, &cancelMarker);
        EXPECT_FALSE(panel.isMarkerDragActive());
    }
    EXPECT_EQ(panel.editCursor(), 0);
    EXPECT_EQ(bounds().markers, before);
    EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);
    EXPECT_EQ(undo.undoStack()->count(), 0);
    harken::studio::ToolTip::hideText();
}

TEST_P(TimelineDomainTest, CursorLineInteractionsShareStateAcrossSurfaces)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(panel.effectiveTimeSpec(0));
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), 0, unit * 6, true));
    const int index = panel.markerKind(0) == harken::studio::MarkerKind::Exit ? 0 : 1;
    ASSERT_TRUE(panel.moveMarker(panel.markerGuid(index), unit * 2, true));
    drainEvents();
    undo.clear();
    const auto authored = track_->comp<harken::studio::VTrack>()->clips;
    const auto markers = bounds().markers;
    auto* ruler = panel.findChild<harken::studio::TimelineRuler*>("timelineRuler");
    auto* band = panel.findChild<harken::studio::TimelineMarkerRuler*>("timelineMarkerRuler");
    auto* canvas = panel.findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(ruler, nullptr);
    ASSERT_NE(band, nullptr);
    ASSERT_NE(canvas, nullptr);
    for (int surface = 0; surface < 4; ++surface) {
        SCOPED_TRACE(surface);
        panel.setEditCursor(unit * 4, true);
        QWidget* widget = surface == 0 ? static_cast<QWidget*>(ruler)
            : surface == 1 ? static_cast<QWidget*>(band) : canvas;
        const int offset = surface == 0 ? panel.laneHeaderWidth() : 0;
        const int y = surface == 0 ? band->y() - 3 : surface == 1 ? band->height() / 2
            : surface == 2 ? panel.laneRect(0).center().y() : canvas->height() - 16;
        const QPoint from(offset + panel.viewportPixelAtCoordinate(0, unit * 4), y);
        const QPoint to(offset + panel.viewportPixelAtCoordinate(0, unit * 5), y);
        sendMouse(widget, QEvent::MouseMove, from, Qt::NoButton, Qt::NoButton);
        EXPECT_TRUE(panel.isCursorHovered());
        EXPECT_TRUE(harken::studio::ToolTip::text().contains(QStringLiteral("Cursor")));
        EXPECT_EQ(widget->cursor().shape(), Qt::SizeHorCursor);
        sendMouse(widget, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        ASSERT_TRUE(panel.isCursorDragActive());
        EXPECT_FALSE(panel.isMarkerDragActive());
        auto* value = panel.findChild<QLabel*>("timelineCursorValue");
        ASSERT_NE(value, nullptr);
        EXPECT_TRUE(value->isVisible());
        sendMouse(widget, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        EXPECT_EQ(panel.editCursor(), panel.coordinateAtViewportPixel(0, to.x() - offset));
        EXPECT_TRUE(value->text().contains(QStringLiteral("Cursor")));
        QKeyEvent cancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(widget, &cancel);
        EXPECT_FALSE(panel.isCursorDragActive());
        EXPECT_FALSE(value->isVisible());
        EXPECT_EQ(panel.editCursor(), unit * 4);
        EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, authored);
        EXPECT_EQ(bounds().markers, markers);
        EXPECT_EQ(undo.undoStack()->count(), 0);

        sendMouse(widget, QEvent::MouseButtonDblClick, from, Qt::LeftButton, Qt::LeftButton);
        auto* editor = panel.findChild<QDialog*>("timelineCursorValueEditor");
        ASSERT_NE(editor, nullptr);
        auto* spin = editor->findChild<QDoubleSpinBox*>("timelineCursorValueInput");
        ASSERT_NE(spin, nullptr);
        const double divisor = GetParam() == harken::studio::TimelineDomain::Musical
            ? harken::studio::TimelineCoordinates::kPpq : harken::studio::TimelineCoordinates::kNanosecondsPerSecond;
        spin->setValue(double(unit * 5) / divisor);
        editor->accept();
        drainEvents();
        EXPECT_EQ(panel.editCursor(), unit * 5);
        EXPECT_EQ(undo.undoStack()->count(), 0);
    }
    harken::studio::ToolTip::hideText();
}

TEST_P(TimelineDomainTest, EntryDragKeepsContentOnScreenAndPreviewsTheCommittedAxis)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(panel.effectiveTimeSpec(0));
    ASSERT_TRUE(panel.placeItem(sound_, 0, unit, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), unit, unit * 6, true));
    drainEvents();
    const int entry = panel.markerKind(0) == harken::studio::MarkerKind::Entry ? 0 : 1;
    const QUuid guid = panel.markerGuid(entry);
    const auto clipPixel = [&] { return panel.viewportPositionAtCoordinate(0, panel.clipStart(0, 0)); };
    const auto axis = [&] {
        QStringList labels;
        for (const auto& ticks : {panel.timeTicks(), panel.secondaryTicks()})
            for (const auto& tick : ticks.ticks)
                labels.append(QStringLiteral("%1:%2").arg(tick.pixel).arg(tick.label));
        return labels.join(QLatin1Char(' ')).toStdString();
    };

    for (const double zoom : {100.0, 180.0}) {
        for (const int64_t target : {unit * 3, -unit / 4}) {
            SCOPED_TRACE(::testing::Message() << "zoom " << zoom << " target " << target);
            panel.fitClips();
            panel.setZoomPercent(zoom);
            drainEvents();
            undo.clear();
            const auto clips = track_->comp<harken::studio::VTrack>()->clips;
            const double pixel = clipPixel();
            const double cursor = panel.viewportPositionAtCoordinate(0, panel.editCursor());
            const std::string restingAxis = axis();
            const int from = panel.viewportPixelAtCoordinate(0, 0);
            panel.beginMarkerDrag(guid, from, true);
            panel.updateMarkerDrag(panel.viewportPixelAtCoordinate(0, target), true);
            const int64_t previewed = panel.markerDragPreviewPosition();
            ASSERT_NE(previewed, 0);
            const double handle = panel.viewportPositionAtCoordinate(0, previewed);
            const std::string previewedAxis = axis();
            EXPECT_NE(previewedAxis, restingAxis);
            EXPECT_DOUBLE_EQ(clipPixel(), pixel);
            EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);

            const auto expectCommitted = [&] {
                EXPECT_EQ(panel.markerPosition(entry), 0);
                EXPECT_EQ(panel.clipStart(0, 0), clips.items.front().start - previewed);
                EXPECT_NEAR(clipPixel(), pixel, 1e-6);
                EXPECT_NEAR(panel.viewportPositionAtCoordinate(0, 0), handle, 1e-6);
                EXPECT_EQ(axis(), previewedAxis);
            };
            panel.endMarkerDrag();
            expectCommitted();
            drainEvents();
            expectCommitted();
            EXPECT_NEAR(panel.viewportPositionAtCoordinate(0, panel.editCursor()), cursor, 1e-6);
            EXPECT_EQ(undo.undoStack()->count(), 1);
            ASSERT_TRUE(undo.undo());
            drainEvents();
            EXPECT_EQ(track_->comp<harken::studio::VTrack>()->clips, clips);
            EXPECT_NEAR(clipPixel(), pixel, 1e-6);
            EXPECT_EQ(axis(), restingAxis);
            ASSERT_TRUE(undo.redo());
            drainEvents();
            expectCommitted();
            ASSERT_TRUE(undo.undo());
            drainEvents();
        }
    }
}

TEST_P(TimelineDomainTest, ContentWithoutEntryStaysWhereItIsDropped)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(panel.effectiveTimeSpec(0));
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), 0, unit * 4, true));
    ASSERT_TRUE(panel.deleteMarker(bounds().markers.find(harken::studio::MarkerKind::Entry)->markerGuid));
    panel.setEditCursorVisible(false);
    drainEvents();
    undo.clear();
    auto* canvas = panel.findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    const QPoint from(panel.viewportPixelAtCoordinate(0, unit * 2), panel.laneRect(0).center().y());
    for (const int step : {canvas->width() / 5, -canvas->width() / 30}) {
        SCOPED_TRACE(step);
        const QPoint to = from + QPoint(step, 0);
        sendMouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        sendMouse(canvas, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        const double previewed = panel.viewportPositionAtCoordinate(0, canvas->previewStart());
        sendMouse(canvas, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
        EXPECT_EQ(panel.clipStart(0, 0), 0);
        EXPECT_NEAR(panel.viewportPositionAtCoordinate(0, 0), previewed, 1e-6);
        drainEvents();
        EXPECT_NEAR(panel.viewportPositionAtCoordinate(0, 0), previewed, 1e-6);
        panel.fitClips();
        drainEvents();
    }
}

TEST_P(TimelineDomainTest, FollowingExitTracksContentUntilItIsMovedByHand)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.setEditCursorVisible(false);
    panel.show();
    const int64_t unit = harken::studio::TimelineSemantics::coordinateUnitFor(panel.effectiveTimeSpec(0));
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), 0, unit * 4, true));
    ASSERT_TRUE(panel.setExitFollowsContent(true));
    drainEvents();
    undo.clear();
    auto* canvas = panel.findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    const int exit = panel.markerKind(0) == harken::studio::MarkerKind::Exit ? 0 : 1;
    ASSERT_TRUE(panel.markerFollowsContent(exit));

    const QPoint edge(panel.viewportPixelAtCoordinate(0, unit * 4) - 1, panel.laneRect(0).center().y());
    const QPoint wider = edge + QPoint(canvas->width() / 6, 0);
    sendMouse(canvas, QEvent::MouseButtonPress, edge, Qt::LeftButton, Qt::LeftButton);
    EXPECT_FALSE(panel.isMarkerDragActive());
    sendMouse(canvas, QEvent::MouseMove, wider, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    const int64_t previewed = canvas->previewDuration();
    EXPECT_GT(previewed, unit * 4);
    EXPECT_EQ(panel.markerDisplayPosition(exit), previewed);
    EXPECT_EQ(panel.markerPosition(exit), unit * 4);
    sendMouse(canvas, QEvent::MouseButtonRelease, wider, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    EXPECT_EQ(panel.clipDuration(0, 0), previewed);
    EXPECT_EQ(panel.markerPosition(exit), previewed);
    EXPECT_EQ(undo.undoStack()->count(), 1);

    const auto toggle = [&] {
        std::unique_ptr<QMenu> menu(panel.createMarkerContextMenu(panel.markerGuid(exit)));
        auto* action = menu->findChild<QAction*>("timelineExitFollowContent");
        ASSERT_NE(action, nullptr);
        EXPECT_EQ(action->isChecked(), panel.exitFollowsContent());
        action->trigger();
    };
    panel.beginMarkerDrag(panel.markerGuid(exit), panel.viewportPixelAtCoordinate(0, previewed), true);
    panel.updateMarkerDrag(panel.viewportPixelAtCoordinate(0, unit * 2), true);
    EXPECT_FALSE(panel.markerFollowsContent(exit));
    panel.endMarkerDrag();
    EXPECT_FALSE(panel.exitFollowsContent());
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), 0, unit * 5, true));
    EXPECT_LT(panel.markerPosition(exit), unit * 3);
    toggle();
    EXPECT_TRUE(panel.exitFollowsContent());
    EXPECT_EQ(panel.markerPosition(exit), unit * 5);
    EXPECT_EQ(undo.undoStack()->count(), 4);
    drainEvents();
}

TEST_F(TimelineEditorPanelTest, AxesCoverNegativeTimeAndSurviveClockChanges)
{
    using Mode = harken::studio::TimelineEditorPanel::AxisMode;
    harken::studio::TimelineEditorPanel panel;
    panel.resize(1100, 360);
    panel.bindItem(track_);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, -5000, true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), -5000, 40000, true));
    for (const auto& settings : {harken::studio::TimeSettings{500000, 4, 4}, harken::studio::TimeSettings{487805, 7, 8},
                                 harken::studio::TimeSettings{659341, 3, 4}, harken::studio::TimeSettings{250000, 5, 4}}) {
        ASSERT_TRUE(panel.setTime(settings));
        drainEvents();
        const auto spec = panel.effectiveTimeSpec(0);
        const int64_t bar = harken::studio::timelineCoordinateUnit(spec) * settings.numerator;
        for (const auto mode : {Mode::Seconds, Mode::MeasureBeats,
                                Mode::SecondsWithMeasureBeats, Mode::MeasureBeatsWithSeconds}) {
            SCOPED_TRACE(::testing::Message() << settings.tempo() << ' ' << settings.numerator << '/'
                << settings.denominator << " mode " << static_cast<int>(mode));
            panel.setAxisMode(mode);
            const bool barsArePrimary = panel.hasMeasureBeatsPrimaryAxis();
            const auto primary = panel.timeTicks();
            const auto secondary = panel.secondaryTicks();
            const auto& bars = barsArePrimary ? primary : secondary;
            const auto& times = barsArePrimary ? secondary : primary;
            for (const auto* ticks : {&bars, &times}) {
                if (ticks->ticks.isEmpty()) continue;
                bool before = false;
                bool after = false;
                bool zero = false;
                QSet<QString> labels;
                for (const auto& tick : ticks->ticks) {
                    before = before || tick.coordinate < 0;
                    after = after || tick.coordinate > 0;
                    zero = zero || (tick.coordinate == 0 && tick.major);
                    EXPECT_NEAR(tick.pixel, panel.viewportPositionAtCoordinate(0, tick.coordinate), 0.51);
                    if (tick.label.isEmpty()) continue;
                    EXPECT_FALSE(labels.contains(tick.label)) << tick.label.toStdString();
                    EXPECT_EQ(tick.label.startsWith(QLatin1Char('-')), tick.coordinate < 0) << tick.label.toStdString();
                    labels.insert(tick.label);
                }
                EXPECT_TRUE(before && after && zero);
            }
            for (const auto& tick : bars.ticks) {
                EXPECT_EQ(tick.major, tick.coordinate % bar == 0);
                if (!tick.label.isEmpty())
                    EXPECT_EQ(tick.label.toLongLong(), tick.coordinate < 0 ? tick.coordinate / bar : tick.coordinate / bar + 1);
            }
            EXPECT_EQ(bars.ticks.isEmpty(), mode == Mode::Seconds);
            EXPECT_EQ(times.ticks.isEmpty(), mode == Mode::MeasureBeats);
            for (const auto& tick : primary.ticks)
                EXPECT_EQ(panel.snapCoordinate(0, tick.coordinate, false), tick.coordinate);
        }
    }
}

class TimelinePartsTest : public TimelineEditorPanelTest
{
protected:
    using Type = harken::studio::ProjectItem::Type;

    void SetUp() override
    {
        TimelineEditorPanelTest::SetUp();
        if (HasFatalFailure()) return;
        auto& manager = harken::studio::ProjectManager::instance();
        harken::studio::registerContainerActions(harken::studio::ActionManager::instance(), &manager);
        host_ = track_->parent;
        group_ = manager.createItem(host_, QStringLiteral("Lead"), Type::Container);
        low_ = manager.createItem(group_, QStringLiteral("Low"), Type::Track);
        high_ = manager.createItem(group_, QStringLiteral("High"), Type::Track);
        last_ = manager.createItem(host_, QStringLiteral("Last"), Type::Track);
        ASSERT_NE(last_, nullptr);
        harken::studio::UndoRedoManager::instance().clear();
        panel_ = std::make_unique<harken::studio::TimelineEditorPanel>();
        panel_->resize(900, 640);
        panel_->bindItem(host_);
        panel_->show();
        drainEvents();
    }

    void TearDown() override
    {
        panel_.reset();
        TimelineEditorPanelTest::TearDown();
    }

    std::vector<harken::studio::ProjectItem*> rows() const
    {
        std::vector<harken::studio::ProjectItem*> items;
        for (int index = 0; index < panel_->laneCount(); ++index) items.push_back(panel_->lane(index)->item);
        return items;
    }

    static std::vector<harken::studio::ProjectItem*> childrenOf(const harken::studio::ProjectItem* parent)
    {
        std::vector<harken::studio::ProjectItem*> items;
        for (const auto& child : parent->children) items.push_back(child.get());
        return items;
    }

    void expectReversible(const std::vector<harken::studio::ProjectItem*>& before)
    {
        auto& undo = harken::studio::UndoRedoManager::instance();
        drainEvents();
        const auto after = rows();
        ASSERT_EQ(undo.undoStack()->count(), 1);
        ASSERT_TRUE(undo.undo());
        drainEvents();
        EXPECT_EQ(rows(), before);
        ASSERT_TRUE(undo.redo());
        drainEvents();
        EXPECT_EQ(rows(), after);
        undo.clear();
    }

    harken::studio::ProjectItem* host_ = nullptr;
    harken::studio::ProjectItem* group_ = nullptr;
    harken::studio::ProjectItem* low_ = nullptr;
    harken::studio::ProjectItem* high_ = nullptr;
    harken::studio::ProjectItem* last_ = nullptr;
    std::unique_ptr<harken::studio::TimelineEditorPanel> panel_;
};

TEST_F(TimelinePartsTest, LanesFollowTheTreeAndCollapsedGroupsOpenForTheirParts)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    EXPECT_EQ(rows(), (Items{track_, group_, low_, high_, last_}));
    EXPECT_EQ(panel_->lane(3)->number, QStringLiteral("2.2"));
    EXPECT_EQ(panel_->lane(4)->number, QStringLiteral("3"));

    panel_->setGroupCollapsed(group_->guid, true);
    EXPECT_EQ(rows(), (Items{track_, group_, last_}));
    const auto collapsed = panel_->snapshotState();
    panel_->bindItem(high_);
    EXPECT_EQ(panel_->boundItem(), host_);
    EXPECT_EQ(rows(), (Items{track_, group_, low_, high_, last_}));
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{high_->guid});
    panel_->restoreState(collapsed);
    drainEvents();
    EXPECT_EQ(rows(), (Items{track_, group_, last_}));

    panel_->bindItem(segment_);
    EXPECT_EQ(panel_->laneCount(), 0);
    panel_->bindItem(group_);
    EXPECT_EQ(panel_->boundItem(), host_);
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{group_->guid});
    EXPECT_EQ(harken::studio::UndoRedoManager::instance().undoStack()->count(), 0);
}

TEST_F(TimelinePartsTest, LanesReorderOnlyAmongSiblings)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    const auto before = rows();
    EXPECT_FALSE(panel_->canReorderLane(0, 2));
    EXPECT_FALSE(panel_->canReorderLane(2, 0));
    EXPECT_FALSE(panel_->canReorderLane(3, 4));
    EXPECT_FALSE(panel_->canReorderLane(1, 3));
    EXPECT_FALSE(panel_->canReorderLane(0, 1));
    ASSERT_TRUE(panel_->canReorderLane(0, 3));
    ASSERT_TRUE(panel_->reorderLane(0, 3));
    EXPECT_EQ(childrenOf(host_), (Items{group_, track_, last_}));
    expectReversible(before);

    ASSERT_TRUE(harken::studio::UndoRedoManager::instance().undoStack()->count() == 0);
    panel_->selectLane(high_->guid);
    ASSERT_TRUE(panel_->stepLane(-1));
    EXPECT_FALSE(panel_->stepLane(-1));
    EXPECT_EQ(childrenOf(group_), (Items{high_, low_}));
    panel_->selectLane(group_->guid);
    ASSERT_TRUE(panel_->stepLane(1));
    EXPECT_EQ(childrenOf(host_), (Items{track_, group_, last_}));
    drainEvents();

    auto* rows = panel_->findChild<harken::studio::TimelineHeaderColumn*>()->findChild<harken::studio::TableWidget*>();
    ASSERT_NE(rows, nullptr);
    EXPECT_FALSE(rows->canMoveRow(4, 3));
    EXPECT_FALSE(rows->canMoveRow(4, 2));
    ASSERT_TRUE(rows->canMoveRow(4, 1));
    rows->moveRow(4, 1);
    drainEvents();
    EXPECT_EQ(childrenOf(host_), (Items{track_, last_, group_}));
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{last_->guid});
}

TEST_F(TimelinePartsTest, TrackHeightsResizeBelowGroupsToo)
{
    const int lane = panel_->laneIndex(last_->guid);
    const int height = panel_->laneRect(lane).height();
    const auto bars = panel_->findChildren<QFrame*>(QStringLiteral("timelineLaneResizeBar"));
    const auto bar = std::find_if(bars.begin(), bars.end(),
        [lane](const QFrame* candidate) { return candidate->property("laneIndex").toInt() == lane; });
    ASSERT_NE(bar, bars.end());
    sendMouse(*bar, QEvent::MouseButtonPress, {5, 1}, Qt::LeftButton, Qt::LeftButton);
    sendMouse(*bar, QEvent::MouseMove, {5, 41}, Qt::NoButton, Qt::LeftButton);
    sendMouse(*bar, QEvent::MouseButtonRelease, {5, 1}, Qt::LeftButton, Qt::NoButton);
    EXPECT_NE(panel_->laneRect(lane).height(), height);
}

TEST_F(TimelinePartsTest, SelectionsAcrossGroupsActOnTheOutermostParts)
{
    panel_->selectLane(track_->guid);
    panel_->extendLaneSelection(last_->guid);
    EXPECT_EQ(panel_->selectedLanes().size(), 5);
    EXPECT_EQ(panel_->lanesForMenu(0), (QList<harken::studio::ProjectItem*>{track_, group_, last_}));
}

TEST_F(TimelinePartsTest, ObjectsFromElsewhereLandWhereTheyAreDropped)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto& undo = harken::studio::UndoRedoManager::instance();
    auto* loose = manager.createItem(nullptr, QStringLiteral("Loose"), Type::Sound);
    drainEvents();
    const int lane = panel_->laneIndex(low_->guid);
    for (harken::studio::ProjectItem* item : {loose, sound_}) {
        SCOPED_TRACE(item->name.toStdString());
        undo.clear();
        auto* before = item->parent;
        ASSERT_TRUE(panel_->arrivesInTrack(item, lane));
        QString error;
        ASSERT_TRUE(panel_->validateTrackArrival(item, lane, &error)) << error.toStdString();
        panel_->moveIntoTrack(item, lane, 1920);
        drainEvents();
        EXPECT_EQ(item->parent, low_);
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().targetGuid, item->guid);
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().start, 1920);
        EXPECT_EQ(undo.undoStack()->count(), 1);
        ASSERT_TRUE(undo.undo());
        drainEvents();
        EXPECT_EQ(item->parent, before);
        EXPECT_TRUE(low_->comp<harken::studio::VTrack>()->clips.empty());
    }
    EXPECT_FALSE(panel_->arrivesInTrack(sound_, 0));
    QString error;
    EXPECT_FALSE(panel_->validateTrackArrival(host_, lane, &error));
    EXPECT_FALSE(error.isEmpty());
}

TEST_F(TimelinePartsTest, GroupingSelectedPartsIsOneReversibleStep)
{
    for (const auto mode : {harken::studio::SelectionMode::Random, harken::studio::SelectionMode::Sequence,
                            harken::studio::SelectionMode::Match, harken::studio::SelectionMode::Blend}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const auto before = rows();
        const auto siblings = childrenOf(host_);
        panel_->selectLane(siblings[0]->guid);
        panel_->toggleLaneSelection(siblings[1]->guid);
        const QList<harken::studio::ProjectItem*> parts = panel_->lanesForMenu(0);
        ASSERT_EQ(parts, (QList<harken::studio::ProjectItem*>{siblings[0], siblings[1]}));
        ASSERT_TRUE(panel_->groupLanes(parts, mode));
        drainEvents();
        auto* container = childrenOf(host_).front();
        EXPECT_EQ(childrenOf(container), (std::vector<harken::studio::ProjectItem*>{siblings[0], siblings[1]}));
        EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{container->guid});
        const auto& selection = *container->comp<harken::studio::VSelection>();
        EXPECT_EQ(selection.mode, mode);
        EXPECT_EQ(selection.activeRows().size(), 2u);
        if (mode == harken::studio::SelectionMode::Match)
            EXPECT_EQ(selection.variableResponse(), harken::studio::VariableResponse::Live);
        for (int index = 1; index < panel_->laneCount() && panel_->lane(index)->item->parent == container; ++index)
            EXPECT_TRUE(panel_->lane(index)->used);
        expectReversible(before);
        ASSERT_TRUE(harken::studio::ProjectManager::instance().moveItems(parts, host_));
        ASSERT_TRUE(harken::studio::ProjectManager::instance().deleteItem(container));
        drainEvents();
        harken::studio::UndoRedoManager::instance().clear();
    }
}

TEST_F(TimelinePartsTest, ArrivalPreviewShowsExactlyTheRowsThatAppear)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto& undo = harken::studio::UndoRedoManager::instance();
    auto* queue = manager.createItem(nullptr, QStringLiteral("Stings"), Type::Container);
    manager.createItem(queue, QStringLiteral("StingA"), Type::Sound);
    auto* mixed = manager.createItem(nullptr, QStringLiteral("Mixed"), Type::Container);
    manager.createItem(mixed, QStringLiteral("Bare"), Type::Sound);
    manager.createItem(mixed, QStringLiteral("Ready"), Type::Track);
    auto* loose = manager.createItem(nullptr, track_->name, Type::Sound);
    queue->comp<harken::studio::VSelection>()->playType = harken::studio::SelectionPlayType::Queue;
    auto* preview = panel_->findChild<harken::studio::TimelineArrivalPreview*>();
    ASSERT_NE(preview, nullptr);
    drainEvents();

    for (const auto& [item, destination] : {std::pair{queue, host_}, std::pair{mixed, group_}, std::pair{loose, host_}}) {
        SCOPED_TRACE(item->name.toStdString());
        undo.clear();
        const auto before = rows();
        const int lane = destination == host_ ? -1 : panel_->laneIndex(destination->guid);
        QMimeData mime;
        harken::studio::ProjectItemMime::writeObjectIDs(&mime, {item->objectID});
        QString message;
        ASSERT_TRUE(panel_->acceptArrival(&mime, lane, false, &message)) << message.toStdString();
        ASSERT_TRUE(preview->isVisible());
        QStringList expected;
        for (const auto& part : preview->parts()) expected.append(part.number + QLatin1Char(' ') + part.name);
        EXPECT_EQ(rows(), before);
        EXPECT_EQ(undo.undoStack()->count(), 0);

        ASSERT_TRUE(panel_->acceptArrival(&mime, lane, true, &message));
        drainEvents();
        EXPECT_FALSE(preview->isVisible());
        QStringList arrived;
        for (int index = 0; index < panel_->laneCount(); ++index)
            if (std::find(before.begin(), before.end(), panel_->lane(index)->item) == before.end())
                arrived.append(panel_->lane(index)->number + QLatin1Char(' ') + panel_->lane(index)->name);
        EXPECT_EQ(arrived, expected);
        expectReversible(before);
    }
    QMimeData own;
    harken::studio::ProjectItemMime::writeObjectIDs(&own, {host_->objectID});
    QString message;
    EXPECT_FALSE(panel_->acceptArrival(&own, panel_->laneIndex(group_->guid), false, &message));
    EXPECT_FALSE(message.isEmpty());
}

TEST_F(TimelinePartsTest, ConditionsReportPartsThatNoRowPlays)
{
    auto* selection = group_->comp<harken::studio::VSelection>();
    selection->mode = harken::studio::SelectionMode::Match;
    auto grid = selection->selections.matchGrid();
    grid.addRow(low_->guid);
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    const auto refresh = [&] {
        emit harken::studio::ProjectManager::instance().itemPropertyChanged(group_, QStringLiteral("selections"));
        drainEvents();
    };
    refresh();
    const auto used = [&](const harken::studio::ProjectItem* item) {
        return panel_->lane(panel_->laneIndex(item->guid))->used;
    };
    EXPECT_TRUE(used(low_));
    EXPECT_FALSE(used(high_));
    const QString audible = panel_->lane(panel_->laneIndex(group_->guid))->summary;

    auto* variable = harken::studio::ProjectManager::instance().createItem(
        nullptr, QStringLiteral("Mood"), Type::Variable);
    ASSERT_NE(variable, nullptr);
    ASSERT_TRUE(grid.addAxis(variable->guid));
    grid.setCell(0, 0, harken::studio::DiscreteGridCell(1));
    grid.addRow(high_->guid);
    grid.setCell(1, 0, harken::studio::DiscreteGridCell(2));
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    refresh();
    EXPECT_TRUE(used(high_));
    const QString withoutNone = panel_->lane(panel_->laneIndex(group_->guid))->summary;
    EXPECT_NE(withoutNone, audible);
    EXPECT_TRUE(withoutNone.contains(variable->name));
    EXPECT_NE(panel_->lane(panel_->laneIndex(low_->guid))->condition,
              panel_->lane(panel_->laneIndex(high_->guid))->condition);
    grid.rows[1].target = QUuid();
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    refresh();
    EXPECT_FALSE(used(high_));
    EXPECT_NE(panel_->lane(panel_->laneIndex(group_->guid))->summary, withoutNone);
}

TEST_F(TimelinePartsTest, ClipDragsLandOnTracksAndSkipGroupRows)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    panel_->setEditCursorVisible(false);
    drainEvents();
    undo.clear();
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    const QUuid clip = panel_->clipGuid(0, 0);
    const int x = panel_->viewportPixelAtCoordinate(0, panel_->clipDuration(0, 0) / 2);
    const QPoint from(x, panel_->laneRect(0).center().y());
    const QPoint onGroup(x, panel_->laneRect(panel_->laneIndex(group_->guid)).center().y());
    sendMouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, onGroup, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    EXPECT_EQ(canvas->previewLane(), panel_->laneIndex(low_->guid));
    sendMouse(canvas, QEvent::MouseButtonRelease, onGroup, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    drainEvents();
    EXPECT_EQ(panel_->findLaneOfClip(clip), panel_->laneIndex(low_->guid));
    EXPECT_EQ(undo.undoStack()->count(), 1);

    const int lane = panel_->laneIndex(low_->guid);
    const QPoint grab(panel_->viewportPixelAtCoordinate(lane, panel_->clipDuration(lane, 0) / 2),
                      panel_->laneRect(lane).center().y());
    const int64_t start = panel_->clipStart(lane, 0);
    auto markers = panel_->bounds()->markers;
    std::find_if(markers.items.begin(), markers.items.end(), [](const auto& marker) {
        return marker.kind == harken::studio::MarkerKind::Entry; })->position = -960;
    sendMouse(canvas, QEvent::MouseButtonPress, grab, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, grab + QPoint(60, 0), Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    ASSERT_TRUE(canvas->isGestureActive());
    const auto moved = harken::studio::TimelineEditing::replaceMarkers(
        &harken::studio::ProjectManager::instance(), host_, markers);
    ASSERT_TRUE(moved.success);
    EXPECT_FALSE(canvas->isGestureActive());
    sendMouse(canvas, QEvent::MouseButtonRelease, grab + QPoint(60, 0), Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    drainEvents();
    EXPECT_EQ(panel_->clipStart(lane, 0), start + 960);
}

TEST_F(TimelineEditorPanelTest, InheritedTimeIsReadOnlyAndNamesItsSource)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto* music = manager.createItem(nullptr, QStringLiteral("Music"), harken::studio::ProjectItem::Type::Container);
    auto* inner = manager.createItem(music, QStringLiteral("Inner"), harken::studio::ProjectItem::Type::Container);
    auto* loop = manager.createItem(inner, QStringLiteral("Loop"), harken::studio::ProjectItem::Type::Segment);
    ASSERT_NE(loop, nullptr);
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(loop);
    panel.show();
    drainEvents();
    auto* bar = panel.findChild<QWidget*>("timelineSegmentControls");
    auto* tempo = panel.findChild<QDoubleSpinBox*>("timelineTempo");
    ASSERT_NE(bar, nullptr);
    ASSERT_NE(tempo, nullptr);
    EXPECT_FALSE(tempo->isVisible());
    EXPECT_TRUE(bar->toolTip().contains(music->name));
    EXPECT_FALSE(panel.setTime({400000, 3, 4}));
    ASSERT_TRUE(harken::studio::TimelineEditing::setTimeInherited(&manager, loop, false).success);
    drainEvents();
    EXPECT_TRUE(tempo->isVisible());
    EXPECT_TRUE(bar->toolTip().isEmpty());
    tempo->setValue(150.0);
    drainEvents();
    EXPECT_EQ(panel.effectiveTimeSpec(0).tempoMap.front().microsecondsPerQuarter, 400000);
}

TEST_F(TimelineEditorPanelTest, ClipsReportThePickupTheyLeaveOut)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto* verse = manager.createItem(track_, QStringLiteral("Verse"), harken::studio::ProjectItem::Type::Segment);
    auto* melody = manager.createItem(verse, QStringLiteral("Melody"), harken::studio::ProjectItem::Type::Track);
    auto* note = manager.createItem(melody, QStringLiteral("Note"), harken::studio::ProjectItem::Type::Sound);
    ASSERT_NE(note, nullptr);
    const auto pickup = [&](const harken::studio::ProjectItem* item) {
        return harken::studio::unplayedPickupOf(*item, std::nullopt);
    };
    EXPECT_EQ(pickup(verse).longest, 0);
    const QUuid clip = melody->comp<harken::studio::VTrack>()->clips.items.front().clipGuid;
    ASSERT_TRUE(harken::studio::TimelineEditing::moveClip(&manager, melody, clip, -960).success);
    EXPECT_EQ(pickup(verse).longest, 500000000);
    EXPECT_EQ(pickup(verse).shortest, 500000000);

    auto* choice = manager.createItem(track_, QStringLiteral("Choice"), harken::studio::ProjectItem::Type::Container);
    manager.createItem(choice, QStringLiteral("Plain"), harken::studio::ProjectItem::Type::Sound);
    ASSERT_TRUE(manager.moveItem(verse, choice));
    EXPECT_EQ(pickup(choice).longest, 500000000);
    EXPECT_EQ(pickup(choice).shortest, 0);
}
