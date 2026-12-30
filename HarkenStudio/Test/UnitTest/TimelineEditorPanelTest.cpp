#include "Widgets/Timeline/TimelineEditorPanel.h"
#include "Widgets/Timeline/TimelineCanvas.h"
#include "Widgets/Timeline/TimelineRuler.h"
#include "Widgets/Timeline/TimelineClipCanvas.h"
#include "Widgets/Timeline/TimelineArrivalPreview.h"
#include "Widgets/Timeline/TimelineClipContent.h"
#include "Widgets/Timeline/TimelineTicks.h"
#include "Widgets/Timeline/TimelineHeaderColumn.h"
#include "Widgets/Timeline/TimelineLaneCell.h"
#include "Widgets/Selector/ObjectRefNavigation.h"
#include "Widgets/Common/CountSpinBox.h"
#include "Widgets/Shared/InlineRenameEdit.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include "ActionManager.h"
#include "Components/VTrack.h"
#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Core/ThemeManager.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "LanguageContextService.h"
#include "UndoCommands.h"
#include "Core/MemorySettingsStorage.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QScopeGuard>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>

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

void settleAnimations()
{
    QEventLoop loop;
    QTimer::singleShot(200, &loop, &QEventLoop::quit);
    loop.exec();
    drainEvents();
}

int64_t seconds(double value)
{
    return harken::studio::TimelineCoordinates::fromSeconds(value, {}).value;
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

TEST_F(TimelineEditorPanelTest, DeletingBoundItemClearsBinding)
{
    auto& manager = harken::studio::ProjectManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(segment_);
    ASSERT_EQ(panel.boundItem(), segment_);

    ASSERT_TRUE(manager.deleteItem(segment_));
    EXPECT_EQ(panel.boundItem(), nullptr);
}

TEST_F(TimelineEditorPanelTest, TheCursorPointsAtAPlaceOnTheContent)
{
    auto& clips = track_->comp<harken::studio::VTrack>()->clips.items;
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(track_);
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    clips.front().start = -seconds(1);
    clips.front().duration = seconds(30);
    panel.bindItem(segment_);
    panel.bindItem(track_);
    EXPECT_EQ(panel.editCursor(), -seconds(1));
    for (const int64_t position : {-seconds(1), -seconds(0.5), int64_t{0}, seconds(28.5)}) {
        panel.setEditCursor(position, true);
        EXPECT_EQ(panel.cursorOnContent(), position);
    }
    panel.setEditCursor(-seconds(1.1), true);
    ASSERT_LT(panel.editCursor(), -seconds(1));
    EXPECT_EQ(panel.cursorOnContent(), -seconds(1));
    for (const int64_t position : {seconds(29), seconds(29.2)}) {
        panel.setEditCursor(position, true);
        EXPECT_EQ(panel.cursorOnContent(), std::nullopt) << position;
    }
}

TEST_F(TimelineEditorPanelTest, OnlyTheUserPlacesTheCursor)
{
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 300);
    panel.show();
    QApplication::processEvents();
    panel.bindItem(track_);
    ASSERT_TRUE(panel.placeItem(sound_, 0, 0, true));
    int placed = 0;
    QObject::connect(&panel, &harken::studio::TimelineEditorPanel::editCursorPlaced, &panel, [&placed] { ++placed; });
    panel.setEditCursor(seconds(2), true);
    EXPECT_EQ(placed, 1);
    const int x = panel.viewportPixelAtCoordinate(0, panel.editCursor());
    panel.beginCursorDrag(x + 20, true, true);
    panel.updateCursorDrag(x + 60, true);
    EXPECT_EQ(placed, 1);
    panel.endCursorDrag();
    EXPECT_EQ(placed, 2);
    const int64_t left = panel.editCursor();
    EXPECT_GT(left, seconds(2));

    panel.beginCursorDrag(x, true, true);
    panel.endCursorDrag(true);
    EXPECT_EQ(panel.editCursor(), left);
    panel.restoreState(panel.snapshotState());
    ASSERT_TRUE(panel.moveMarker(panel.markerGuid(0), seconds(0.5), true));
    QApplication::processEvents();
    EXPECT_EQ(panel.editCursor(), left - seconds(0.5));
    EXPECT_EQ(placed, 2);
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

enum class Clock { None, Absolute, Musical };

class TimelineClockTest : public TimelineEditorPanelTest,
                          public ::testing::WithParamInterface<Clock>
{
protected:
    void SetUp() override
    {
        TimelineEditorPanelTest::SetUp();
        if (HasFatalFailure() || GetParam() == Clock::Absolute) return;
        auto& manager = harken::studio::ProjectManager::instance();
        if (GetParam() == Clock::Musical) {
            harken::studio::TimeSettings settings;
            settings.base = harken::studio::TimeBase::Musical;
            ASSERT_TRUE(harken::studio::TimelineEditing::setTime(&manager, track_->parent(), settings).success);
            return;
        }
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

INSTANTIATE_TEST_SUITE_P(Clocks, TimelineClockTest, ::testing::Values(Clock::None, Clock::Absolute, Clock::Musical),
    [](const ::testing::TestParamInfo<Clock>& info) {
        return info.param == Clock::None ? "None" : info.param == Clock::Absolute ? "Absolute" : "Musical";
    });

TEST_P(TimelineClockTest, EntryDragKeepsContentOnScreenAndPreviewsTheCommittedAxis)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = seconds(0.5);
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
            const int64_t start = panel.clipStart(0, 0);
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
                EXPECT_NEAR(double(panel.clipStart(0, 0)), double(start - previewed), 1.0);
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

TEST_P(TimelineClockTest, ContentWithoutEntryStaysWhereItIsDropped)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.show();
    const int64_t unit = seconds(0.5);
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

TEST_P(TimelineClockTest, FollowingExitTracksContentUntilItIsMovedByHand)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 480);
    panel.bindItem(track_);
    panel.setEditCursorVisible(false);
    panel.show();
    const int64_t unit = seconds(0.5);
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
    // A musical Exit sits on the tick grid, so it can be up to one tick from a free drag.
    const double tick = GetParam() == Clock::Musical ? seconds(0.5) / 960.0 : 0.0;
    EXPECT_NEAR(static_cast<double>(panel.markerPosition(exit)), static_cast<double>(previewed), tick);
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
    ASSERT_TRUE(panel.placeItem(sound_, 0, seconds(-2.6), true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), seconds(-2.6), seconds(20.8), true));
    for (const auto& settings : {harken::studio::TimeSettings{500000, 4, 4}, harken::studio::TimeSettings{487805, 7, 8},
                                 harken::studio::TimeSettings{659341, 3, 4}, harken::studio::TimeSettings{250000, 5, 4}}) {
        ASSERT_TRUE(panel.setTime(settings));
        drainEvents();
        const auto clock = settings.clock();
        const int64_t bar = harken::studio::TimelineSemantics::ticksPerBeat(clock) * settings.numerator;
        for (const auto mode : {Mode::Seconds, Mode::BarsBeats,
                                Mode::SecondsWithBarsBeats, Mode::BarsBeatsWithSeconds}) {
            SCOPED_TRACE(::testing::Message() << settings.tempo() << ' ' << settings.numerator << '/'
                << settings.denominator << " mode " << static_cast<int>(mode));
            panel.setAxisMode(mode);
            const bool barsArePrimary = panel.hasBarsBeatsPrimaryAxis();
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
                const int64_t beats = harken::studio::TimelineCoordinates::nanosecondsToTicks(tick.coordinate, clock).value;
                EXPECT_EQ(tick.major, beats % bar == 0);
                if (!tick.label.isEmpty())
                    EXPECT_EQ(tick.label.toLongLong(), beats < 0 ? beats / bar : beats / bar + 1);
            }
            EXPECT_EQ(bars.ticks.isEmpty(), mode == Mode::Seconds);
            EXPECT_EQ(times.ticks.isEmpty(), mode == Mode::BarsBeats);
            for (const auto& tick : primary.ticks)
                EXPECT_EQ(panel.snapCoordinate(0, tick.coordinate, false), tick.coordinate);
        }
    }
}

TEST_F(TimelineEditorPanelTest, ATempoChangeLeavesInPlaceOnScreenWhatTheTimeBaseKeeps)
{
    using harken::studio::TimeBase;
    harken::studio::TimelineEditorPanel panel;
    panel.resize(1000, 360);
    panel.bindItem(track_);
    panel.show();
    ASSERT_TRUE(panel.placeItem(sound_, 0, seconds(4.0), true));
    ASSERT_TRUE(panel.resizeClip(0, panel.clipGuid(0, 0), seconds(4.0), seconds(2.0), true));
    for (const TimeBase base : {TimeBase::Absolute, TimeBase::Musical}) {
        SCOPED_TRACE(harken::studio::timeBaseName(base).toStdString());
        ASSERT_TRUE(panel.setTime({500000, 4, 4, base}));
        panel.fitClips();
        drainEvents();
        panel.setZoomPercent(300.0);
        panel.panHorizontally(panel.viewportPositionAtCoordinate(0, seconds(3.0)));
        panel.setEditCursor(seconds(5.0), true);
        drainEvents();
        const auto pixels = [&](int64_t coordinate) { return panel.viewportPositionAtCoordinate(0, coordinate); };
        const auto bars = [&] {
            std::vector<int> positions;
            for (const auto& tick : panel.secondaryTicks().ticks) if (tick.major) positions.push_back(tick.pixel);
            return positions;
        };
        const double start = pixels(panel.clipStart(0, 0));
        const double cursor = pixels(panel.editCursor());
        const double length = pixels(panel.clipDuration(0, 0)) - pixels(0);
        const auto lines = bars();
        ASSERT_FALSE(lines.empty());
        for (const auto& settings : {harken::studio::TimeSettings{618557, 4, 4, base}, harken::studio::TimeSettings{400000, 4, 4, base}}) {
            SCOPED_TRACE(settings.tempo());
            ASSERT_TRUE(panel.setTime(settings));
            drainEvents();
            const double scale = base == TimeBase::Musical ? 500000.0 / settings.microsecondsPerQuarter : 1.0;
            EXPECT_NEAR(pixels(panel.clipStart(0, 0)), start, 0.05);
            EXPECT_NEAR(pixels(panel.editCursor()), cursor, 0.05);
            EXPECT_NEAR(pixels(panel.clipDuration(0, 0)) - pixels(0), length * scale, 0.05);
            EXPECT_EQ(bars() == lines, base == TimeBase::Musical);
        }
    }
}

TEST_F(TimelineEditorPanelTest, TheRulerMenuKeepsTheScaleApartFromTheTimeBase)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(segment_);
    panel.show();
    drainEvents();
    auto* menu = panel.findChild<QMenu*>("timelineAxisModeMenu");
    ASSERT_NE(menu, nullptr);
    const auto choice = [menu](const char* name) { return menu->findChild<QAction*>(QLatin1String(name)); };
    const auto groups = [menu] {
        QList<QStringList> groups;
        for (const QAction* action : menu->actions()) {
            if (!action->isVisible()) continue;
            if (action->isSeparator()) groups.append(QStringList{action->text()});
            else if (!groups.isEmpty()) groups.last().append(action->objectName());
        }
        return groups;
    };
    ASSERT_EQ(groups().size(), 2);
    EXPECT_FALSE(groups()[0].front().isEmpty() || groups()[1].front().isEmpty());
    EXPECT_EQ(groups()[0].size(), 5);
    EXPECT_EQ(groups()[1].mid(1), QStringList({QStringLiteral("timelineTimeBaseAbsolute"), QStringLiteral("timelineTimeBaseMusical")}));

    const auto base = [this] { return segment_->comp<harken::studio::VSegment>()->time.base; };
    const auto mode = panel.axisMode();
    undo.clear();
    EXPECT_TRUE(choice("timelineTimeBaseAbsolute")->isChecked());
    choice("timelineTimeBaseMusical")->trigger();
    drainEvents();
    EXPECT_EQ(base(), harken::studio::TimeBase::Musical);
    EXPECT_EQ(panel.axisMode(), mode);
    EXPECT_EQ(undo.undoStack()->count(), 1);
    choice("timelineAxisBarsBeats")->trigger();
    EXPECT_EQ(base(), harken::studio::TimeBase::Musical);
    EXPECT_NE(panel.axisMode(), mode);
    EXPECT_EQ(undo.undoStack()->count(), 1);
    panel.findChild<QDoubleSpinBox*>("timelineTempo")->setValue(97.0);
    drainEvents();
    panel.findChild<QSpinBox*>("timelineTimeSignatureNumerator")->setValue(3);
    drainEvents();
    auto* denominator = panel.findChild<QComboBox*>("timelineTimeSignatureDenominator");
    emit denominator->activated(denominator->findData(8));
    drainEvents();
    EXPECT_EQ(segment_->comp<harken::studio::VSegment>()->time, (harken::studio::TimeSettings{618557, 3, 8, base()}));
    EXPECT_EQ(base(), harken::studio::TimeBase::Musical);
    while (undo.undo()) {}
    drainEvents();
    EXPECT_TRUE(choice("timelineTimeBaseAbsolute")->isChecked());

    auto* standalone = harken::studio::ProjectManager::instance().createItem(
        nullptr, QStringLiteral("Standalone"), harken::studio::ProjectItem::Type::Track);
    panel.bindItem(standalone);
    drainEvents();
    EXPECT_EQ(groups().size(), 1);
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
        host_ = track_->parent();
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
        for (const auto& child : parent->children()) items.push_back(child.get());
        return items;
    }

    QRect rectOf(const harken::studio::ProjectItem* item) const
    {
        return panel_->laneRect(panel_->laneIndex(item->guid()));
    }

    harken::studio::TimelineLaneCell* cellOf(const harken::studio::ProjectItem* item) const
    {
        const auto cells = panel_->findChildren<harken::studio::TimelineLaneCell*>();
        const auto cell = std::find_if(cells.begin(), cells.end(),
            [item](const auto* candidate) { return candidate->guid() == item->guid(); });
        return cell == cells.end() ? nullptr : *cell;
    }

    QFrame* resizeBarOf(const harken::studio::ProjectItem* item) const
    {
        const int lane = panel_->laneIndex(item->guid());
        for (auto* bar : panel_->findChildren<QFrame*>(QStringLiteral("timelineLaneResizeBar")))
            if (bar->property("laneIndex").toInt() == lane) return bar;
        return nullptr;
    }

    void grabHandle(const harken::studio::ProjectItem* item)
    {
        auto* header = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
        grip_ = cellOf(item)->pos() + QPoint(5, 5);
        grabbed_ = header->childAt(grip_);
        sendMouse(grabbed_, QEvent::MouseButtonPress, grabbed_->mapFrom(header, grip_), Qt::LeftButton, Qt::LeftButton);
    }

    void dragHandleBy(int distance)
    {
        auto* header = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
        sendMouse(grabbed_, QEvent::MouseMove, grabbed_->mapFrom(header, grip_ + QPoint(0, distance)),
                  Qt::NoButton, Qt::LeftButton);
        settleAnimations();
    }

    void releaseHandle()
    {
        sendMouse(grabbed_, QEvent::MouseButtonRelease, {5, 5}, Qt::LeftButton, Qt::NoButton);
        settleAnimations();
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
    QWidget* grabbed_ = nullptr;
    QPoint grip_;
};

TEST_F(TimelinePartsTest, ScalesReadTheSameWhicheverOneIsPrimary)
{
    using Mode = harken::studio::TimelineEditorPanel::AxisMode;
    const auto labels = [](const harken::studio::TimeAxisTicks& axis) {
        QStringList texts;
        for (const auto& tick : axis.ticks)
            if (!tick.label.isEmpty()) texts.append(QStringLiteral("%1 %2").arg(tick.pixel).arg(tick.label));
        return texts;
    };
    for (const double zoom : {100.0, 700.0, 4000.0}) {
        SCOPED_TRACE(zoom);
        panel_->setZoomPercent(zoom);
        panel_->setAxisMode(Mode::SecondsWithBarsBeats);
        const QStringList seconds = labels(panel_->timeTicks());
        const QStringList bars = labels(panel_->secondaryTicks());
        EXPECT_FALSE(seconds.isEmpty());
        EXPECT_FALSE(bars.isEmpty());
        panel_->setAxisMode(Mode::BarsBeatsWithSeconds);
        EXPECT_EQ(labels(panel_->secondaryTicks()), seconds);
        EXPECT_EQ(labels(panel_->timeTicks()), bars);
    }
}

TEST_F(TimelinePartsTest, EveryRowShowsTheGridTheMarkersAndTheCursor)
{
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    panel_->setEditCursor(seconds(2.0), true);
    panel_->setEditCursorVisible(true);
    const auto theme = harken::studio::ThemeManager::instance().snapshot();
    const QImage image = canvas->grab().toImage();
    const auto ticks = panel_->timeTicks().ticks;
    const auto tick = std::find_if(ticks.rbegin(), ticks.rend(),
        [&](const auto& candidate) { return candidate.major && candidate.pixel < image.width() - 2; });
    ASSERT_NE(tick, ticks.rend());
    for (int lane = 0; lane < panel_->laneCount(); ++lane) {
        SCOPED_TRACE(lane);
        const int y = panel_->laneRect(lane).center().y();
        if (y >= image.height()) break;
        EXPECT_EQ(image.pixelColor(panel_->viewportPixelAtCoordinate(0, 0), y), theme->domains.timeline.entry);
        EXPECT_EQ(image.pixelColor(panel_->viewportPixelAtCoordinate(0, seconds(2.0)), y), theme->domains.music.cursor);
        EXPECT_NE(image.pixelColor(tick->pixel, y), image.pixelColor(tick->pixel + 2, y));
    }
}

TEST_F(TimelinePartsTest, CursorHandleNarrowsSymmetricallyOntoTheCursorLine)
{
    auto* ruler = panel_->findChild<harken::studio::TimelineRuler*>();
    ASSERT_NE(ruler, nullptr);
    panel_->setEditCursorVisible(true);
    const QColor color = harken::studio::ThemeManager::instance().snapshot()->domains.music.cursor;
    for (const int64_t position : {seconds(0.5), seconds(1.0), seconds(1.05)}) {
        SCOPED_TRACE(position);
        panel_->setEditCursor(position, true);
        const QImage image = ruler->grab().toImage();
        const int line = panel_->laneHeaderWidth() + panel_->viewportPixelAtCoordinate(0, panel_->editCursor());
        const QRect handle = ruler->cursorHandleRect();
        int widest = 0;
        for (int y = handle.top(); y <= handle.bottom(); ++y) {
            const auto reach = [&](int side) {
                int distance = 0;
                while (image.pixelColor(line + (distance + 1) * side, y) == color) ++distance;
                return distance;
            };
            EXPECT_EQ(reach(-1), reach(1)) << "row " << y;
            widest = std::max(widest, reach(1));
        }
        EXPECT_GT(widest, 0);
        EXPECT_EQ(image.pixelColor(line, handle.bottom() + 1), color);
    }
}

TEST_F(TimelinePartsTest, NothingSticksOutAboveAMarkerHandleInAnyState)
{
    auto& themes = harken::studio::ThemeManager::instance();
    const auto restore = qScopeGuard([&] { themes.cancelAppearancePreview(); });
    const QColor color(255, 0, 255);
    const QColor hover(0, 255, 0);
    auto look = themes.appearance();
    auto& colors = look.colors[look.themeId][look.paletteId];
    colors.insert(QStringLiteral("local.timeline.marker.entry"), color);
    colors.insert(QStringLiteral("global.overlay.hover"), hover);
    ASSERT_TRUE(themes.previewAppearance(look).ok());
    panel_->setEditCursorVisible(false);
    drainEvents();

    auto* ruler = panel_->findChild<harken::studio::TimelineRuler*>();
    ASSERT_NE(ruler, nullptr);
    const int width = themes.metrics().timeAxis.handleWidth;
    const int entry = panel_->markerKind(0) == harken::studio::MarkerKind::Entry ? 0 : 1;
    const QUuid guid = panel_->markerGuid(entry);
    const int line = panel_->laneHeaderWidth()
        + panel_->viewportPixelAtCoordinate(0, panel_->markerDisplayPosition(entry));
    const auto expectFlatTop = [&](const QColor& shown) {
        const QImage image = ruler->grab().toImage();
        const auto painted = [&](int y) {
            int count = 0;
            for (int x = line - width; x <= line + width; ++x)
                count += image.valid(x, y) && image.pixelColor(x, y) == shown;
            return count;
        };
        int top = 0;
        while (top < image.height() - 1 && painted(top) == 0) ++top;
        EXPECT_EQ(painted(top), width);
        EXPECT_EQ(image.pixelColor(line, top - 1), themes.snapshot()->domains.timeline.rulerMajorBackground);
    };
    expectFlatTop(color);
    panel_->setHoveredMarker(guid);
    expectFlatTop(hover);
    panel_->setSelectedMarker(guid);
    expectFlatTop(hover);
    panel_->setHoveredMarker({});
    expectFlatTop(color);
}

TEST_F(TimelinePartsTest, RulerTicksKeepTheExactGridColor)
{
    auto& themes = harken::studio::ThemeManager::instance();
    const auto restore = qScopeGuard([&] { themes.cancelAppearancePreview(); });
    const QColor color(255, 0, 255);
    auto look = themes.appearance();
    look.colors[look.themeId][look.paletteId].insert(QStringLiteral("global.component.grid"), color);
    ASSERT_TRUE(themes.previewAppearance(look).ok());
    drainEvents();
    auto* ruler = panel_->findChild<harken::studio::TimelineRuler*>();
    ASSERT_NE(ruler, nullptr);
    const QImage image = ruler->grab().toImage();
    int exact = 0;
    for (const auto& tick : panel_->timeTicks().ticks) {
        const int x = panel_->laneHeaderWidth() + tick.pixel;
        if (!tick.major || x >= image.width()) continue;
        for (int y = 0; y < image.height(); ++y) exact += image.pixelColor(x, y) == color;
    }
    EXPECT_GT(exact, 0);
}

TEST_F(TimelinePartsTest, LanesFollowTheTreeAndAContainerSpansItsParts)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    auto& manager = harken::studio::ProjectManager::instance();
    auto* nested = manager.createItem(group_, QStringLiteral("Nested"), Type::Container);
    auto* deep = manager.createItem(nested, QStringLiteral("Deep"), Type::Track);
    auto* empty = manager.createItem(host_, QStringLiteral("Empty"), Type::Container);
    drainEvents();
    EXPECT_EQ(rows(), (Items{track_, group_, low_, high_, nested, deep, last_, empty}));
    EXPECT_EQ(rectOf(group_), rectOf(low_) | rectOf(high_) | rectOf(deep));
    EXPECT_EQ(rectOf(nested), rectOf(deep));
    int bottom = 0;
    for (const auto* row : {track_, low_, high_, deep, last_, empty}) {
        EXPECT_EQ(rectOf(row).top(), bottom);
        bottom = rectOf(row).bottom() + 1;
    }
    for (const auto* item : rows()) {
        SCOPED_TRACE(item->name().toStdString());
        EXPECT_EQ(cellOf(item)->y(), rectOf(item).top());
        EXPECT_EQ(cellOf(item)->height(), rectOf(item).height());
        EXPECT_EQ(cellOf(item)->x(), item->parent() == host_ ? 0
            : cellOf(item->parent())->geometry().right() + 1);
    }

    panel_->bindItem(deep);
    EXPECT_EQ(panel_->boundItem(), host_);
    panel_->bindItem(segment_);
    EXPECT_EQ(panel_->laneCount(), 0);
    panel_->bindItem(group_);
    EXPECT_EQ(panel_->boundItem(), host_);
}

TEST_F(TimelinePartsTest, OpeningAPartLeavesItsOpenSegmentAsItIs)
{
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport")->setSelectedClip(panel_->clipGuid(0, 0));
    const auto clips = panel_->selectedClipGuids();
    ASSERT_EQ(clips.size(), 1);
    panel_->zoomVertically(0, 8);
    drainEvents();
    panel_->setVerticalScroll(30);
    for (auto* part : {last_, group_, low_}) {
        SCOPED_TRACE(part->name().toStdString());
        panel_->bindItem(part);
        EXPECT_EQ(panel_->boundItem(), host_);
        EXPECT_EQ(panel_->verticalScroll(), 30);
        EXPECT_EQ(panel_->selectedClipGuids(), clips);
    }
}

TEST_F(TimelinePartsTest, AContainerColorMarksItsRowsUntilATrackHasItsOwn)
{
    group_->color = qRgb(10, 20, 30);
    high_->color = qRgb(40, 50, 60);
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    canvas->grab();
    const auto& lanes = canvas->lastRenderData().laneRects;
    ASSERT_EQ(lanes.size(), 4);
    EXPECT_FALSE(lanes[0].accent.isValid());
    EXPECT_EQ(lanes[1].accent, QColor(10, 20, 30));
    EXPECT_EQ(lanes[2].accent, QColor(40, 50, 60));
    EXPECT_FALSE(lanes[3].accent.isValid());
}

TEST_F(TimelinePartsTest, AContainerIsAtLeastAsTallAsItsTracksTogether)
{
    panel_->zoomVertically(0, 0.0001);
    const int row = rectOf(track_).height();
    EXPECT_EQ(rectOf(low_).height(), row);
    EXPECT_EQ(rectOf(high_).height(), row);
    EXPECT_EQ(rectOf(group_).height(), row * 2);
}

TEST_F(TimelinePartsTest, LanesReorderOnlyAmongSiblings)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    const auto before = rows();
    const int low = panel_->laneIndex(low_->guid());
    for (const int position : {-1, 0, 2}) EXPECT_FALSE(panel_->moveLane(low, position));
    ASSERT_TRUE(panel_->moveLane(0, 1));
    EXPECT_EQ(childrenOf(host_), (Items{group_, track_, last_}));
    expectReversible(before);

    const auto step = [&](const harken::studio::ProjectItem* item, int direction) {
        return panel_->stepLane(panel_->laneIndex(item->guid()), direction);
    };
    ASSERT_TRUE(step(high_, -1));
    EXPECT_FALSE(step(high_, -1));
    EXPECT_EQ(childrenOf(group_), (Items{high_, low_}));
    ASSERT_TRUE(step(group_, 1));
    EXPECT_EQ(childrenOf(host_), (Items{track_, group_, last_}));
    EXPECT_FALSE(panel_->stepLane(-1, 1));
}

TEST_F(TimelinePartsTest, DraggingAHandleMovesWholeRowsLiveWithinTheirLevel)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    auto& undo = harken::studio::UndoRedoManager::instance();
    const auto before = rows();
    const int height = rectOf(track_).height();
    const QRect group = rectOf(group_);
    const QRect low = rectOf(low_);
    const QRect high = rectOf(high_);

    grabHandle(track_);
    dragHandleBy(group.height());
    EXPECT_EQ(rectOf(track_).top(), group.height());
    EXPECT_EQ(rectOf(group_), group.translated(0, -height));
    EXPECT_EQ(rectOf(low_), low.translated(0, -height));
    EXPECT_EQ(cellOf(low_)->y(), rectOf(low_).top());
    EXPECT_EQ(rows(), before);
    EXPECT_EQ(undo.undoStack()->count(), 0);
    releaseHandle();
    EXPECT_EQ(childrenOf(host_), (Items{group_, track_, last_}));
    expectReversible(before);
    ASSERT_TRUE(panel_->moveLane(panel_->laneIndex(track_->guid()), 0));
    drainEvents();
    undo.clear();

    grabHandle(low_);
    dragHandleBy(height * 10);
    EXPECT_EQ(rectOf(low_).bottom(), group.bottom());
    EXPECT_EQ(rectOf(high_).top(), group.top());
    releaseHandle();
    EXPECT_EQ(childrenOf(group_), (Items{high_, low_}));
    EXPECT_EQ(childrenOf(host_), (Items{track_, group_, last_}));
    ASSERT_TRUE(undo.undo());
    drainEvents();
    undo.clear();

    grabHandle(high_);
    dragHandleBy(-height);
    EXPECT_NE(rectOf(low_), low);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(panel_.get(), &escape);
    EXPECT_EQ(rectOf(low_), low);
    EXPECT_EQ(rectOf(high_), high);
    releaseHandle();
    EXPECT_EQ(rows(), before);
    EXPECT_EQ(undo.undoStack()->count(), 0);

    grabHandle(high_);
    dragHandleBy(-height);
    ASSERT_TRUE(harken::studio::ProjectManager::instance().deleteItem(low_));
    EXPECT_EQ(rectOf(high_), low);
    dragHandleBy(-height * 2);
    releaseHandle();
    EXPECT_EQ(rows(), (Items{track_, group_, high_, last_}));
}

TEST_F(TimelinePartsTest, DoubleClickingAHeaderAnywhereButItsHandleOpensThePart)
{
    harken::studio::ObjectRefNavigation navigation(panel_.get());
    QList<QUuid> opened;
    QObject::connect(&navigation, &harken::studio::ObjectRefNavigation::navigateRequested, &navigation,
        [&](const harken::studio::RefId& ref) { opened.append(ref.guid); });
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport")->setSelectedClip(panel_->clipGuid(0, 0));
    const auto clips = panel_->selectedClipGuids();
    const auto click = [](QWidget* widget, QEvent::Type press, const QPoint& point) {
        sendMouse(widget, press, point, Qt::LeftButton, Qt::LeftButton);
        sendMouse(widget, QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton);
        drainEvents();
    };
    for (const auto* item : {track_, group_, low_}) {
        SCOPED_TRACE(item->name().toStdString());
        opened.clear();
        auto* cell = cellOf(item);
        const QPoint name = cell->nameRect().center();
        const QPoint blank(cell->width() - 2, cell->height() - 2);
        for (const QPoint& point : {name, blank}) click(cell, QEvent::MouseButtonPress, point);
        EXPECT_TRUE(opened.isEmpty());
        EXPECT_EQ(panel_->selectedClipGuids(), clips);
        for (const QPoint& point : {name, blank}) click(cell, QEvent::MouseButtonDblClick, point);
        EXPECT_EQ(opened, (QList<QUuid>{item->guid(), item->guid()}));
        click(cell->childAt(5, 5), QEvent::MouseButtonDblClick, {5, 5});
        EXPECT_EQ(opened.size(), 2);
    }
}

TEST_F(TimelinePartsTest, TheAddButtonOffersEveryPartASegmentCanHold)
{
    const auto openMenu = [&] {
        panel_->findChild<QToolButton*>("timelineAddPartButton")->click();
        return panel_->findChild<QMenu*>("timelineAddPartMenu");
    };
    const auto entriesOf = [](const QMenu* menu) {
        QList<QAction*> entries;
        for (QAction* action : menu->actions()) entries += action->menu() ? action->menu()->actions() : QList{action};
        return entries;
    };
    auto& manager = harken::studio::ProjectManager::instance();
    int tracks = 0;
    QList<harken::studio::SelectionMode> modes;
    for (int index = 0;; ++index) {
        auto* menu = openMenu();
        const auto entries = entriesOf(menu);
        if (index == entries.size()) {
            menu->close();
            break;
        }
        SCOPED_TRACE(entries[index]->text().toStdString());
        const auto before = rows();
        entries[index]->trigger();
        menu->close();
        drainEvents();
        auto* part = childrenOf(host_).back();
        ASSERT_EQ(std::count(before.begin(), before.end(), part), 0);
        if (part->type == Type::Track) ++tracks;
        else modes.append(part->comp<harken::studio::VSelection>()->mode);
        expectReversible(before);
        ASSERT_TRUE(manager.deleteItem(childrenOf(host_).back()));
        drainEvents();
        harken::studio::UndoRedoManager::instance().clear();
    }
    EXPECT_EQ(tracks, 1);
    EXPECT_EQ(modes, (QList{harken::studio::SelectionMode::Random, harken::studio::SelectionMode::Sequence,
                            harken::studio::SelectionMode::Match, harken::studio::SelectionMode::Blend}));
}

TEST_F(TimelinePartsTest, SteppedLanesKeepTheKeyboardFocus)
{
    panel_->activateWindow();
    drainEvents();
    cellOf(last_)->setFocus();
    ASSERT_EQ(QApplication::focusWidget(), cellOf(last_));
    for (const int position : {1, 0}) {
        ASSERT_TRUE(panel_->stepLane(panel_->laneIndex(last_->guid()), -1));
        drainEvents();
        EXPECT_EQ(childrenOf(host_)[position], last_);
        EXPECT_EQ(QApplication::focusWidget(), cellOf(last_));
    }
}

class TimelineTrackSelectionTest : public TimelinePartsTest
{
protected:
    using Items = std::vector<harken::studio::ProjectItem*>;

    void SetUp() override
    {
        TimelinePartsTest::SetUp();
        if (HasFatalFailure()) return;
        auto& themes = harken::studio::ThemeManager::instance();
        auto look = themes.appearance();
        look.colors[look.themeId][look.paletteId].insert(QStringLiteral("local.timeline.track.selected"), color_);
        ASSERT_TRUE(themes.previewAppearance(look).ok());
        canvas_ = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
        header_ = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
        ASSERT_TRUE(canvas_ && header_);
        panel_->activateWindow();
        drainEvents();
    }

    void TearDown() override
    {
        harken::studio::ThemeManager::instance().cancelAppearancePreview();
        TimelinePartsTest::TearDown();
    }

    // The tracks drawn as selected. Header and body have to agree.
    Items shown() const
    {
        const auto filled = [this](QWidget* widget, const QRect& area) {
            const QImage image = widget->grab().toImage();
            int count = 0;
            for (int x = area.left(); x <= area.right(); ++x)
                count += image.valid(x, area.top() + 1) && image.pixelColor(x, area.top() + 1) == color_;
            return count > area.width() / 2;
        };
        Items items;
        for (int lane = 0; lane < panel_->laneCount(); ++lane) {
            auto* item = panel_->lane(lane)->item;
            const bool header = filled(header_, cellOf(item)->geometry());
            if (panel_->isRow(lane)) {
                const QRect row = panel_->laneRect(lane);
                EXPECT_EQ(filled(canvas_, {canvas_->width() - 20, row.top(), 20, row.height()}), header)
                    << item->name().toStdString();
            }
            if (header) items.push_back(item);
        }
        return items;
    }

    void click(QWidget* widget, const QPoint& point, Qt::MouseButton button = Qt::LeftButton)
    {
        QWidget* target = widget->childAt(point) ? widget->childAt(point) : widget;
        const QPoint local = target->mapFrom(widget, point);
        sendMouse(target, QEvent::MouseButtonPress, local, button, button);
        sendMouse(target, QEvent::MouseButtonRelease, local, button, Qt::NoButton);
        drainEvents();
    }

    void clickHeader(const harken::studio::ProjectItem* item, Qt::MouseButton button = Qt::LeftButton)
    {
        const QRect cell = cellOf(item)->geometry();
        click(header_, {cell.right() - 3, cell.top() + 3}, button);
    }

    void clickBlank(const harken::studio::ProjectItem* item)
    {
        click(canvas_, {canvas_->width() - 3, rectOf(item).center().y()});
    }

    QPoint clipOn(const harken::studio::ProjectItem* item) const
    {
        const int lane = panel_->laneIndex(item->guid());
        return {panel_->viewportPixelAtCoordinate(lane, panel_->clipDuration(lane, 0) / 2), rectOf(item).center().y()};
    }

    void clickClip(const harken::studio::ProjectItem* item) { click(canvas_, clipOn(item)); }

    void pressKey(QWidget* widget, Qt::Key key)
    {
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(widget, &event);
        drainEvents();
    }

    void step(QWidget* scope, Qt::Key key)
    {
        for (auto* shortcut : scope->findChildren<QShortcut*>(Qt::FindDirectChildrenOnly))
            if (shortcut->key() == QKeySequence(Qt::ALT | key)) emit shortcut->activated();
        drainEvents();
    }

    const QColor color_{255, 0, 255};
    harken::studio::TimelineCanvas* canvas_ = nullptr;
    harken::studio::TimelineHeaderColumn* header_ = nullptr;
};

TEST_F(TimelineTrackSelectionTest, AClickSelectsTheTrackAndNothingOutsideTheTimeline)
{
    ASSERT_TRUE(panel_->placeItem(sound_, panel_->laneIndex(track_->guid()), 0, true));
    drainEvents();
    int left = 0;
    QObject::connect(panel_.get(), &harken::studio::TimelineEditorPanel::inspectionRequested, [&] { ++left; });
    QObject::connect(panel_.get(), &harken::studio::TimelineEditorPanel::auditionTargetRequested, [&] { ++left; });
    QObject::connect(panel_.get(), &harken::studio::TimelineEditorPanel::blueprintRequested, [&] { ++left; });

    EXPECT_EQ(shown(), Items{});
    clickHeader(last_);
    EXPECT_EQ(shown(), Items{last_});
    clickBlank(low_);
    EXPECT_EQ(shown(), Items{low_});
    clickClip(track_);
    EXPECT_EQ(shown(), Items{track_});
    EXPECT_EQ(panel_->selectedClipGuids().size(), 1);
    clickHeader(group_);
    EXPECT_EQ(shown(), (Items{group_, low_, high_}));
    EXPECT_EQ(panel_->selectedClipGuids().size(), 1);
    clickHeader(high_, Qt::RightButton);
    EXPECT_EQ(shown(), Items{high_});
    click(canvas_, {canvas_->width() / 2, rectOf(last_).bottom() + 10});
    EXPECT_EQ(shown(), Items{});

    clickHeader(track_);
    const QVariantMap view = panel_->snapshotState();
    auto* other = harken::studio::ProjectManager::instance().createItem(nullptr, QStringLiteral("Other"), Type::Segment);
    drainEvents();
    panel_->bindItem(other);
    panel_->bindItem(host_);
    drainEvents();
    EXPECT_EQ(shown(), Items{});
    panel_->restoreState(view);
    drainEvents();
    EXPECT_EQ(shown(), Items{track_});
    EXPECT_EQ(left, 0);
}

TEST_F(TimelineTrackSelectionTest, KeysActOnTheSelectedTrackHoweverItWasSelected)
{
    const auto editor = [&] { return panel_->findChild<harken::studio::InlineRenameEdit*>(); };
    const auto renames = [&](const harken::studio::ProjectItem* item) {
        pressKey(QApplication::focusWidget(), Qt::Key_F2);
        if (!editor()) return false;
        const bool right = editor()->text() == item->name();
        pressKey(editor(), Qt::Key_Escape);
        return right;
    };
    cellOf(high_)->setFocus(Qt::TabFocusReason);
    EXPECT_EQ(shown(), Items{high_});
    EXPECT_TRUE(renames(high_));
    clickBlank(track_);
    EXPECT_EQ(shown(), Items{track_});
    EXPECT_TRUE(renames(track_));
    clickHeader(last_);
    EXPECT_TRUE(renames(last_));

    step(header_, Qt::Key_Up);
    EXPECT_EQ(childrenOf(host_), (Items{track_, last_, group_}));
    EXPECT_EQ(shown(), Items{last_});
    clickBlank(low_);
    step(canvas_, Qt::Key_Down);
    EXPECT_EQ(childrenOf(group_), (Items{high_, low_}));
    EXPECT_EQ(shown(), Items{low_});

    const auto before = rows();
    for (QAction* action : canvas_->actions()) action->trigger();
    drainEvents();
    EXPECT_EQ(rows(), before) << "Delete is for clips and markers";
}

TEST_F(TimelineTrackSelectionTest, TheSelectionGoesWithAClipThatIsDraggedToAnotherTrack)
{
    ASSERT_TRUE(panel_->placeItem(sound_, panel_->laneIndex(track_->guid()), 0, true));
    drainEvents();
    const QPoint from = clipOn(track_);
    const QPoint to(from.x(), rectOf(last_).center().y());
    sendMouse(canvas_, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    EXPECT_EQ(shown(), Items{track_});
    sendMouse(canvas_, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    sendMouse(canvas_, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
    drainEvents();
    EXPECT_EQ(panel_->clipCount(panel_->laneIndex(last_->guid())), 1);
    EXPECT_EQ(shown(), Items{last_});
}

TEST_F(TimelinePartsTest, RevealingAClipInATrackTallerThanTheViewKeepsTheView)
{
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    const QUuid clip = panel_->clipGuid(0, 0);
    panel_->zoomVertically(0, 8);
    drainEvents();
    ASSERT_GT(rectOf(track_).height(), panel_->height());
    panel_->setVerticalScroll(20);
    EXPECT_TRUE(panel_->revealClip(clip));
    EXPECT_EQ(panel_->verticalScroll(), 20);
    panel_->setVerticalScroll(rectOf(last_).top());
    EXPECT_TRUE(panel_->revealClip(clip));
    EXPECT_EQ(panel_->verticalScroll(), rectOf(track_).top());
}

TEST_F(TimelinePartsTest, TheBottomEdgeOfAContainerScalesItsTracksTogether)
{
    const auto drag = [](QFrame* bar, int distance) {
        sendMouse(bar, QEvent::MouseButtonPress, {5, 1}, Qt::LeftButton, Qt::LeftButton);
        const QPoint to = bar->mapToGlobal(QPoint(5, 1 + distance));
        QMouseEvent move(QEvent::MouseMove, bar->mapFromGlobal(to), to, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar, &move);
    };
    const auto reset = [](QFrame* bar) {
        QMouseEvent event(QEvent::MouseButtonDblClick, {5, 1}, bar->mapToGlobal(QPoint(5, 1)),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar, &event);
    };
    const int standard = rectOf(track_).height();
    panel_->setLaneHeight(panel_->laneIndex(low_->guid()), 120);
    panel_->setLaneHeight(panel_->laneIndex(high_->guid()), 60);
    EXPECT_EQ(rectOf(group_).height(), 180);

    drag(resizeBarOf(group_), 90);
    EXPECT_EQ(rectOf(low_).height(), 180);
    EXPECT_EQ(rectOf(high_).height(), 90);
    EXPECT_EQ(rectOf(track_).height(), standard);
    EXPECT_EQ(rectOf(last_).height(), standard);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(resizeBarOf(group_), &escape);
    EXPECT_EQ(rectOf(low_).height(), 120);
    EXPECT_EQ(rectOf(high_).height(), 60);

    drag(resizeBarOf(high_), 30);
    EXPECT_EQ(rectOf(low_).height(), 120);
    EXPECT_EQ(rectOf(high_).height(), 90);
    reset(resizeBarOf(group_));
    EXPECT_EQ(rectOf(low_).height(), standard);
    EXPECT_EQ(rectOf(high_).height(), standard);
}

TEST_F(TimelinePartsTest, LevelsShareAHeaderWidthThatOnlyGrowsWhenNothingFits)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto* header = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
    const int narrowest = harken::studio::ThemeManager::instance().metrics().table.compactColumnWidth * 2;
    const auto addLevel = [&](harken::studio::ProjectItem* parent) {
        auto* nested = manager.createItem(parent, QStringLiteral("Nested"), Type::Container);
        manager.createItem(nested, QStringLiteral("Deep"), Type::Track);
        drainEvents();
        return nested;
    };
    const auto iconOf = [&](const harken::studio::ProjectItem* item) {
        auto* cell = cellOf(item);
        return cell->grab(harken::studio::layoutTimelineLane(cell->rect(), cell->rect()).icon).toImage();
    };
    panel_->setLaneHeaderWidth(300);
    drainEvents();
    const QImage groupIcon = iconOf(group_);
    const QImage trackIcon = iconOf(low_);
    const int width = header->width();
    EXPECT_EQ(cellOf(group_)->width(), width / 2);
    EXPECT_EQ(cellOf(low_)->width(), width - width / 2);
    auto* nested = addLevel(group_);
    EXPECT_EQ(header->width(), width);
    EXPECT_EQ(cellOf(group_)->width(), width / 3);
    EXPECT_EQ(cellOf(nested)->width(), width / 3);
    EXPECT_EQ(cellOf(track_)->width(), width);
    ASSERT_TRUE(manager.deleteItem(nested));
    drainEvents();
    EXPECT_EQ(header->width(), width);

    panel_->setLaneHeaderWidth(1);
    drainEvents();
    const int least = header->width();
    EXPECT_GE(least, narrowest * 2);
    nested = addLevel(group_);
    auto* innermost = nested;
    for (int levels = 3; levels <= 6; ++levels) {
        SCOPED_TRACE(levels);
        EXPECT_EQ(header->width(), std::max(least, narrowest * levels));
        EXPECT_GE(cellOf(innermost)->width(), narrowest);
        EXPECT_EQ(iconOf(group_), groupIcon);
        EXPECT_EQ(iconOf(innermost), groupIcon);
        EXPECT_EQ(iconOf(low_), trackIcon);
        innermost = addLevel(innermost);
    }
    ASSERT_TRUE(manager.deleteItem(nested));
    drainEvents();
    EXPECT_EQ(header->width(), least);
}

TEST_F(TimelinePartsTest, RowsKeepTheirColorUnlessTheyAcceptADrop)
{
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    panel_->setEditCursorVisible(false);
    drainEvents();
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    const auto colors = harken::studio::ThemeManager::instance().snapshot()->domains.timeline;
    const QColor background = colors.trackBackground;
    const QColor selected = colors.trackSelected;
    int blank = 0;
    const QImage still = canvas->grab().toImage();
    while (still.pixelColor(blank, rectOf(low_).center().y()) != background) ++blank;
    const auto colorOf = [&](const harken::studio::ProjectItem* row) {
        return canvas->grab().toImage().pixelColor(blank, rectOf(row).center().y());
    };
    const QPoint clip(panel_->viewportPixelAtCoordinate(0, panel_->clipDuration(0, 0) / 2), rectOf(track_).center().y());
    const QPoint low(clip.x(), rectOf(low_).center().y());
    sendMouse(canvas, QEvent::MouseButtonPress, clip, Qt::LeftButton, Qt::LeftButton);
    EXPECT_EQ(colorOf(track_), selected);
    sendMouse(canvas, QEvent::MouseMove, low, Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(colorOf(low_), background);
    sendMouse(canvas, QEvent::MouseMove, clip, Qt::NoButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, clip, Qt::LeftButton, Qt::NoButton);

    grabHandle(track_);
    dragHandleBy(40);
    EXPECT_EQ(colorOf(track_), selected);
    dragHandleBy(0);
    releaseHandle();

    QMimeData mime;
    harken::studio::ProjectItemMime::writeGuids(&mime, {sound_->guid()});
    QDragEnterEvent enter(low, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &enter);
    EXPECT_NE(colorOf(low_), background);
    EXPECT_EQ(colorOf(high_), background);
    QDragLeaveEvent leave;
    QApplication::sendEvent(canvas, &leave);
    EXPECT_EQ(colorOf(low_), background);
}

TEST_F(TimelinePartsTest, RenamingFitsTheNameAndGivesTheFocusBack)
{
    panel_->setLaneHeaderWidth(1);
    panel_->activateWindow();
    drainEvents();
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    const auto press = [](QWidget* widget, Qt::Key key) {
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(widget, &event);
        drainEvents();
    };
    const auto editor = [&] { return panel_->findChild<harken::studio::InlineRenameEdit*>(); };
    canvas->setFocus();
    panel_->findChild<harken::studio::TimelineHeaderColumn*>()->renameLane(low_->guid());
    ASSERT_NE(editor(), nullptr);
    ASSERT_EQ(QApplication::focusWidget(), editor());
    const QString name = QStringLiteral("A_name_much_wider_than_the_header");
    editor()->setText(name);
    EXPECT_GT(editor()->width(), editor()->fontMetrics().horizontalAdvance(name));
    press(editor(), Qt::Key_Return);
    EXPECT_EQ(low_->name(), name);
    EXPECT_EQ(QApplication::focusWidget(), canvas);
    EXPECT_EQ(editor(), nullptr);

    cellOf(high_)->setFocus(Qt::TabFocusReason);
    press(cellOf(high_), Qt::Key_F2);
    ASSERT_EQ(QApplication::focusWidget(), editor());
    press(editor(), Qt::Key_Escape);
    EXPECT_EQ(QApplication::focusWidget(), cellOf(high_));
}

TEST_F(TimelinePartsTest, TheRenameBoxLiesOverTheDividerAndUnderTheRuler)
{
    panel_->resize(900, 300);
    panel_->setLaneHeaderWidth(1);
    panel_->setLaneHeight(panel_->laneIndex(low_->guid()), panel_->minimumLaneHeight());
    panel_->activateWindow();
    drainEvents();
    auto* header = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
    header->renameLane(low_->guid());
    auto* editor = panel_->findChild<harken::studio::InlineRenameEdit*>();
    editor->setText(QStringLiteral("A_name_much_wider_than_the_header"));
    panel_->setVerticalScroll(rectOf(low_).top());
    drainEvents();
    const auto areaOf = [&](const QWidget* widget) {
        return QRect(widget->mapTo(panel_.get(), QPoint()), widget->size());
    };
    const QRect box = areaOf(editor);
    ASSERT_GT(box.right(), panel_->laneViewportRect().left() + panel_->laneHeaderWidth());
    for (int x = box.left(); x <= box.right(); ++x) EXPECT_EQ(panel_->childAt(x, box.center().y()), editor) << x;

    const auto* ruler = panel_->findChild<harken::studio::TimelineRuler*>();
    const QImage still = panel_->grab(areaOf(ruler)).toImage();
    panel_->setVerticalScroll(rectOf(low_).bottom() + 1);
    ASSERT_TRUE(areaOf(editor).intersects(areaOf(ruler)));
    EXPECT_EQ(panel_->grab(areaOf(ruler)).toImage(), still);

    panel_.reset();
    EXPECT_EQ(low_->name(), QStringLiteral("Low"));
}

TEST_F(TimelinePartsTest, ObjectsFromElsewhereLandWhereTheyAreDropped)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto& undo = harken::studio::UndoRedoManager::instance();
    auto* loose = manager.createItem(nullptr, QStringLiteral("Loose"), Type::Sound);
    drainEvents();
    const int lane = panel_->laneIndex(low_->guid());
    for (harken::studio::ProjectItem* item : {loose, sound_}) {
        SCOPED_TRACE(item->name().toStdString());
        undo.clear();
        auto* before = item->parent();
        ASSERT_TRUE(panel_->arrivesInTrack(item, lane));
        QString error;
        ASSERT_TRUE(panel_->validateTrackArrival(item, lane, &error)) << error.toStdString();
        panel_->moveIntoTrack(item, lane, seconds(1.0));
        drainEvents();
        EXPECT_EQ(item->parent(), low_);
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().targetGuid, item->guid());
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().start, seconds(1.0));
        EXPECT_EQ(undo.undoStack()->count(), 1);
        ASSERT_TRUE(undo.undo());
        drainEvents();
        EXPECT_EQ(item->parent(), before);
        EXPECT_TRUE(low_->comp<harken::studio::VTrack>()->clips.empty());
    }
    EXPECT_FALSE(panel_->arrivesInTrack(sound_, 0));
    QString error;
    EXPECT_FALSE(panel_->validateTrackArrival(host_, lane, &error));
    EXPECT_FALSE(error.isEmpty());
}

TEST_F(TimelinePartsTest, WrappingAPartInAContainerIsOneReversibleStep)
{
    auto& manager = harken::studio::ProjectManager::instance();
    for (const auto mode : {harken::studio::SelectionMode::Random, harken::studio::SelectionMode::Sequence,
                            harken::studio::SelectionMode::Match, harken::studio::SelectionMode::Blend}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const auto before = rows();
        ASSERT_TRUE(panel_->wrapLane(panel_->laneIndex(track_->guid()), mode));
        drainEvents();
        auto* container = childrenOf(host_).front();
        EXPECT_EQ(childrenOf(container), std::vector<harken::studio::ProjectItem*>{track_});
        const auto& selection = *container->comp<harken::studio::VSelection>();
        EXPECT_EQ(selection.mode, mode);
        EXPECT_EQ(selection.activeRows().size(), 1u);
        if (mode == harken::studio::SelectionMode::Match)
            EXPECT_EQ(selection.variableResponse(), harken::studio::VariableResponse::Live);
        EXPECT_TRUE(panel_->lane(panel_->laneIndex(track_->guid()))->used);
        expectReversible(before);
        ASSERT_TRUE(manager.moveItems({track_}, host_));
        ASSERT_TRUE(manager.deleteItem(container));
        drainEvents();
        ASSERT_TRUE(panel_->moveLane(panel_->laneIndex(track_->guid()), 0));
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
    auto* loose = manager.createItem(nullptr, track_->name(), Type::Sound);
    queue->comp<harken::studio::VSelection>()->playType = harken::studio::SelectionPlayType::Queue;
    auto* preview = panel_->findChild<harken::studio::TimelineArrivalPreview*>();
    ASSERT_NE(preview, nullptr);
    drainEvents();

    for (const auto& [item, destination] : {std::pair{queue, host_}, std::pair{mixed, group_}, std::pair{loose, host_}}) {
        SCOPED_TRACE(item->name().toStdString());
        undo.clear();
        const auto before = rows();
        const int lane = destination == host_ ? -1 : panel_->laneIndex(destination->guid());
        QMimeData mime;
        harken::studio::ProjectItemMime::writeGuids(&mime, {item->guid()});
        QString message;
        ASSERT_TRUE(panel_->acceptArrival(&mime, lane, false, &message)) << message.toStdString();
        ASSERT_TRUE(preview->isVisible());
        QStringList expected;
        for (const auto& part : preview->parts()) expected.append(QString::number(part.depth) + QLatin1Char(' ') + part.name);
        EXPECT_EQ(rows(), before);
        EXPECT_EQ(undo.undoStack()->count(), 0);

        ASSERT_TRUE(panel_->acceptArrival(&mime, lane, true, &message));
        drainEvents();
        EXPECT_FALSE(preview->isVisible());
        QStringList arrived;
        for (int index = 0; index < panel_->laneCount(); ++index)
            if (std::find(before.begin(), before.end(), panel_->lane(index)->item) == before.end())
                arrived.append(QString::number(panel_->lane(index)->depth) + QLatin1Char(' ') + panel_->lane(index)->name);
        EXPECT_EQ(arrived, expected);
        expectReversible(before);
    }
    QMimeData own;
    harken::studio::ProjectItemMime::writeGuids(&own, {host_->guid()});
    QString message;
    EXPECT_FALSE(panel_->acceptArrival(&own, panel_->laneIndex(group_->guid()), false, &message));
    EXPECT_FALSE(message.isEmpty());
}

TEST_F(TimelinePartsTest, PartsDroppedOnAContainerNameJoinIt)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto* header = panel_->findChild<harken::studio::TimelineHeaderColumn*>();
    for (const auto& [target, parent] : {std::pair{group_, group_}, std::pair{low_, segment_}}) {
        SCOPED_TRACE(target->name().toStdString());
        auto* part = manager.createItem(segment_, QStringLiteral("Part"), Type::Track);
        QMimeData mime;
        harken::studio::ProjectItemMime::writeGuids(&mime, {part->guid()});
        auto* cell = cellOf(target);
        const QPoint point = cell->mapTo(header, cell->nameRect().center());
        QDragEnterEvent enter(cell->nameRect().center(), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(cell, &enter);
        EXPECT_EQ(enter.isAccepted(), true);
        QDropEvent drop(point, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(header, &drop);
        drainEvents();
        EXPECT_EQ(part->parent(), parent);
    }
}

TEST_F(TimelinePartsTest, ConditionsReportPartsThatNoRowPlays)
{
    auto* selection = group_->comp<harken::studio::VSelection>();
    selection->mode = harken::studio::SelectionMode::Match;
    auto grid = selection->selections.matchGrid();
    grid.addRow(low_->guid());
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    const auto refresh = [&] {
        emit harken::studio::ProjectManager::instance().itemPropertyChanged(group_, QStringLiteral("selections"));
        drainEvents();
    };
    refresh();
    const auto used = [&](const harken::studio::ProjectItem* item) {
        return panel_->lane(panel_->laneIndex(item->guid()))->used;
    };
    EXPECT_TRUE(used(low_));
    EXPECT_FALSE(used(high_));

    auto* variable = harken::studio::ProjectManager::instance().createItem(
        nullptr, QStringLiteral("Mood"), Type::Variable);
    ASSERT_NE(variable, nullptr);
    ASSERT_TRUE(grid.addAxis(variable->guid()));
    grid.setCell(0, 0, harken::studio::DiscreteGridCell(1));
    grid.addRow(high_->guid());
    grid.setCell(1, 0, harken::studio::DiscreteGridCell(2));
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    refresh();
    EXPECT_TRUE(used(high_));
    EXPECT_NE(panel_->lane(panel_->laneIndex(low_->guid()))->condition,
              panel_->lane(panel_->laneIndex(high_->guid()))->condition);
    grid.rows[1].target = QUuid();
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    refresh();
    EXPECT_FALSE(used(high_));
}

TEST_F(TimelinePartsTest, ClipDragsLandOnTracksAndSkipEmptyContainers)
{
    auto& undo = harken::studio::UndoRedoManager::instance();
    auto* empty = harken::studio::ProjectManager::instance().createItem(host_, QStringLiteral("Empty"), Type::Container);
    ASSERT_TRUE(panel_->moveLane(panel_->laneIndex(empty->guid()), 1));
    ASSERT_TRUE(panel_->placeItem(sound_, 0, 0, true));
    panel_->setEditCursorVisible(false);
    drainEvents();
    undo.clear();
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    const QUuid clip = panel_->clipGuid(0, 0);
    const int x = panel_->viewportPixelAtCoordinate(0, panel_->clipDuration(0, 0) / 2);
    const QPoint from(x, panel_->laneRect(0).center().y());
    const QPoint onEmpty(x, rectOf(empty).center().y());
    sendMouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, onEmpty, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    EXPECT_EQ(canvas->previewLane(), panel_->laneIndex(low_->guid()));
    sendMouse(canvas, QEvent::MouseButtonRelease, onEmpty, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    drainEvents();
    EXPECT_EQ(panel_->findLaneOfClip(clip), panel_->laneIndex(low_->guid()));
    EXPECT_EQ(undo.undoStack()->count(), 1);

    const int lane = panel_->laneIndex(low_->guid());
    const QPoint grab(panel_->viewportPixelAtCoordinate(lane, panel_->clipDuration(lane, 0) / 2),
                      panel_->laneRect(lane).center().y());
    const int64_t start = panel_->clipStart(lane, 0);
    auto markers = panel_->bounds()->markers;
    std::find_if(markers.items.begin(), markers.items.end(), [](const auto& marker) {
        return marker.kind == harken::studio::MarkerKind::Entry; })->position = seconds(-0.5);
    sendMouse(canvas, QEvent::MouseButtonPress, grab, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, grab + QPoint(60, 0), Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    ASSERT_TRUE(canvas->isGestureActive());
    const auto moved = harken::studio::TimelineEditing::replaceMarkers(
        &harken::studio::ProjectManager::instance(), host_, markers);
    ASSERT_TRUE(moved.success);
    EXPECT_FALSE(canvas->isGestureActive());
    sendMouse(canvas, QEvent::MouseButtonRelease, grab + QPoint(60, 0), Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    drainEvents();
    EXPECT_EQ(panel_->clipStart(lane, 0), start + seconds(0.5));
}

TEST_F(TimelineEditorPanelTest, TempoAndTimeSignatureStayInTheCornerAtAnyHeaderWidth)
{
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(segment_);
    panel.show();
    auto* tempo = panel.findChild<QDoubleSpinBox*>("timelineTempo");
    auto* signature = panel.findChild<QToolButton*>("timelineTimeSignature");
    auto* beats = panel.findChild<harken::studio::CountSpinBox*>("timelineTimeSignatureNumerator");
    const auto& time = segment_->comp<harken::studio::VSegment>()->time;
    const auto expectFitted = [&] {
        drainEvents();
        int left = 0;
        for (const QWidget* control : std::initializer_list<QWidget*>{
                 panel.findChild<QToolButton*>("timelineAddPartButton"), tempo, signature,
                 panel.findChild<QToolButton*>("timelineAxisMode")}) {
            SCOPED_TRACE(control->objectName().toStdString());
            EXPECT_TRUE(control->isVisible());
            const QRect area(control->mapTo(&panel, QPoint()), control->size());
            EXPECT_GT(area.left(), left);
            left = area.right();
        }
        EXPECT_LT(left - panel.laneViewportRect().left(), panel.laneHeaderWidth() - panel.laneHeaderDividerWidth());
        for (const QWidget* field : std::initializer_list<QWidget*>{tempo, signature})
            EXPECT_GE(field->width(), field->minimumSizeHint().width()) << field->objectName().toStdString();
    };
    for (const int width : {400, 1}) {
        SCOPED_TRACE(width);
        panel.setLaneHeaderWidth(width);
        expectFitted();
        const int fitted = panel.laneHeaderWidth();
        const double bpm = time.tempo() + 10.0;
        tempo->setValue(bpm);
        EXPECT_NEAR(time.tempo(), bpm, 0.001);
        for (const int count : {12, 4}) {
            beats->setValue(count);
            EXPECT_EQ(time.numerator, count);
            EXPECT_EQ(signature->text(), time.timeSignature());
            expectFitted();
        }
        EXPECT_EQ(panel.laneHeaderWidth(), fitted);
    }
    EXPECT_LT(panel.laneHeaderWidth(), 400);
}

TEST_F(TimelineEditorPanelTest, ATypedTimeSignatureAppliesOnlyWhenEntered)
{
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(segment_);
    panel.show();
    drainEvents();
    auto* editor = panel.findChild<QDialog*>("timelineTimeSignatureEditor");
    auto* beats = editor->findChild<harken::studio::CountSpinBox*>();
    const auto& time = segment_->comp<harken::studio::VSegment>()->time;
    const auto typeSeven = [&] {
        panel.findChild<QToolButton*>("timelineTimeSignature")->click();
        beats->findChild<QLineEdit*>()->setText(QStringLiteral("7"));
    };
    const auto press = [&](Qt::Key key) {
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(beats, &event);
        drainEvents();
    };
    typeSeven();
    editor->close();
    EXPECT_FALSE(editor->isVisible());
    EXPECT_EQ(time.numerator, 4);
    typeSeven();
    press(Qt::Key_Escape);
    press(Qt::Key_Escape);
    EXPECT_FALSE(editor->isVisible());
    EXPECT_EQ(time.numerator, 4);
    typeSeven();
    press(Qt::Key_Return);
    EXPECT_FALSE(editor->isVisible());
    EXPECT_EQ(time.numerator, 7);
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
    ASSERT_TRUE(harken::studio::TimelineEditing::moveClip(&manager, melody, clip, seconds(-0.5)).success);
    EXPECT_EQ(pickup(verse).longest, 500000000);
    EXPECT_EQ(pickup(verse).shortest, 500000000);

    auto* choice = manager.createItem(track_, QStringLiteral("Choice"), harken::studio::ProjectItem::Type::Container);
    manager.createItem(choice, QStringLiteral("Plain"), harken::studio::ProjectItem::Type::Sound);
    ASSERT_TRUE(manager.moveItem(verse, choice));
    EXPECT_EQ(pickup(choice).longest, 500000000);
    EXPECT_EQ(pickup(choice).shortest, 0);
}
