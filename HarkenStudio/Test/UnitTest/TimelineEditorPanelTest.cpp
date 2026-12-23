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
#include "Core/ThemeManager.h"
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
#include <QScopeGuard>
#include <QTemporaryDir>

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

TEST_F(TimelineEditorPanelTest, DeletingBoundItemClearsBinding)
{
    auto& manager = harken::studio::ProjectManager::instance();
    harken::studio::TimelineEditorPanel panel;
    panel.bindItem(segment_);
    ASSERT_EQ(panel.boundItem(), segment_);

    ASSERT_TRUE(manager.deleteItem(segment_));
    EXPECT_EQ(panel.boundItem(), nullptr);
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
        panel_->setAxisMode(Mode::SecondsWithMeasureBeats);
        const QStringList seconds = labels(panel_->timeTicks());
        const QStringList measures = labels(panel_->secondaryTicks());
        EXPECT_FALSE(seconds.isEmpty());
        EXPECT_FALSE(measures.isEmpty());
        panel_->setAxisMode(Mode::MeasureBeatsWithSeconds);
        EXPECT_EQ(labels(panel_->secondaryTicks()), seconds);
        EXPECT_EQ(labels(panel_->timeTicks()), measures);
    }
}

TEST_F(TimelinePartsTest, EveryRowShowsTheGridTheMarkersAndTheCursor)
{
    auto* canvas = panel_->findChild<harken::studio::TimelineCanvas*>("timelineLaneViewport");
    ASSERT_NE(canvas, nullptr);
    panel_->setEditCursor(1920 * 2, true);
    panel_->setEditCursorVisible(true);
    const auto theme = harken::studio::ThemeManager::instance().snapshot();
    for (const bool collapsed : {false, true}) {
        SCOPED_TRACE(collapsed);
        panel_->setGroupCollapsed(group_->guid(), collapsed);
        drainEvents();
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
            EXPECT_EQ(image.pixelColor(panel_->viewportPixelAtCoordinate(0, 1920 * 2), y), theme->domains.music.cursor);
            EXPECT_NE(image.pixelColor(tick->pixel, y), image.pixelColor(tick->pixel + 2, y));
        }
    }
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

TEST_F(TimelinePartsTest, LanesFollowTheTreeAndCollapsedGroupsOpenForTheirParts)
{
    using Items = std::vector<harken::studio::ProjectItem*>;
    EXPECT_EQ(rows(), (Items{track_, group_, low_, high_, last_}));
    EXPECT_EQ(panel_->lane(3)->number, QStringLiteral("2.2"));
    EXPECT_EQ(panel_->lane(4)->number, QStringLiteral("3"));

    panel_->setGroupCollapsed(group_->guid(), true);
    EXPECT_EQ(rows(), (Items{track_, group_, last_}));
    const auto collapsed = panel_->snapshotState();
    panel_->bindItem(high_);
    EXPECT_EQ(panel_->boundItem(), host_);
    EXPECT_EQ(rows(), (Items{track_, group_, low_, high_, last_}));
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{high_->guid()});
    panel_->restoreState(collapsed);
    drainEvents();
    EXPECT_EQ(rows(), (Items{track_, group_, last_}));

    panel_->bindItem(segment_);
    EXPECT_EQ(panel_->laneCount(), 0);
    panel_->bindItem(group_);
    EXPECT_EQ(panel_->boundItem(), host_);
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{group_->guid()});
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
    panel_->selectLane(high_->guid());
    ASSERT_TRUE(panel_->stepLane(-1));
    EXPECT_FALSE(panel_->stepLane(-1));
    EXPECT_EQ(childrenOf(group_), (Items{high_, low_}));
    panel_->selectLane(group_->guid());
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
    EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{last_->guid()});
}

TEST_F(TimelinePartsTest, TrackHeightsResizeBelowGroupsToo)
{
    const int lane = panel_->laneIndex(last_->guid());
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
    panel_->selectLane(track_->guid());
    panel_->extendLaneSelection(last_->guid());
    EXPECT_EQ(panel_->selectedLanes().size(), 5);
    EXPECT_EQ(panel_->lanesForMenu(0), (QList<harken::studio::ProjectItem*>{track_, group_, last_}));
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
        panel_->moveIntoTrack(item, lane, 1920);
        drainEvents();
        EXPECT_EQ(item->parent(), low_);
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().targetGuid, item->guid());
        EXPECT_EQ(low_->comp<harken::studio::VTrack>()->clips.items.back().start, 1920);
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

TEST_F(TimelinePartsTest, GroupingSelectedPartsIsOneReversibleStep)
{
    for (const auto mode : {harken::studio::SelectionMode::Random, harken::studio::SelectionMode::Sequence,
                            harken::studio::SelectionMode::Match, harken::studio::SelectionMode::Blend}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const auto before = rows();
        const auto siblings = childrenOf(host_);
        panel_->selectLane(siblings[0]->guid());
        panel_->toggleLaneSelection(siblings[1]->guid());
        const QList<harken::studio::ProjectItem*> parts = panel_->lanesForMenu(0);
        ASSERT_EQ(parts, (QList<harken::studio::ProjectItem*>{siblings[0], siblings[1]}));
        ASSERT_TRUE(panel_->groupLanes(parts, mode));
        drainEvents();
        auto* container = childrenOf(host_).front();
        EXPECT_EQ(childrenOf(container), (std::vector<harken::studio::ProjectItem*>{siblings[0], siblings[1]}));
        EXPECT_EQ(panel_->selectedLanes(), QSet<QUuid>{container->guid()});
        const auto& selection = *container->comp<harken::studio::VSelection>();
        EXPECT_EQ(selection.mode, mode);
        EXPECT_EQ(selection.activeRows().size(), 2u);
        if (mode == harken::studio::SelectionMode::Match)
            EXPECT_EQ(selection.variableResponse(), harken::studio::VariableResponse::Live);
        for (int index = 1; index < panel_->laneCount() && panel_->lane(index)->item->parent() == container; ++index)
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
    harken::studio::ProjectItemMime::writeGuids(&own, {host_->guid()});
    QString message;
    EXPECT_FALSE(panel_->acceptArrival(&own, panel_->laneIndex(group_->guid()), false, &message));
    EXPECT_FALSE(message.isEmpty());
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
    const QString audible = panel_->lane(panel_->laneIndex(group_->guid()))->summary;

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
    const QString withoutNone = panel_->lane(panel_->laneIndex(group_->guid()))->summary;
    EXPECT_NE(withoutNone, audible);
    EXPECT_TRUE(withoutNone.contains(variable->name()));
    EXPECT_NE(panel_->lane(panel_->laneIndex(low_->guid()))->condition,
              panel_->lane(panel_->laneIndex(high_->guid()))->condition);
    grid.rows[1].target = QUuid();
    ASSERT_TRUE(selection->selections.setMatchGrid(grid));
    refresh();
    EXPECT_FALSE(used(high_));
    EXPECT_NE(panel_->lane(panel_->laneIndex(group_->guid()))->summary, withoutNone);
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
    const QPoint onGroup(x, panel_->laneRect(panel_->laneIndex(group_->guid())).center().y());
    sendMouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, onGroup, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
    EXPECT_EQ(canvas->previewLane(), panel_->laneIndex(low_->guid()));
    sendMouse(canvas, QEvent::MouseButtonRelease, onGroup, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
    drainEvents();
    EXPECT_EQ(panel_->findLaneOfClip(clip), panel_->laneIndex(low_->guid()));
    EXPECT_EQ(undo.undoStack()->count(), 1);

    const int lane = panel_->laneIndex(low_->guid());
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

TEST_F(TimelineEditorPanelTest, TempoIsAlwaysEditableOnASegment)
{
    auto& manager = harken::studio::ProjectManager::instance();
    auto* music = manager.createItem(nullptr, QStringLiteral("Music"), harken::studio::ProjectItem::Type::Container);
    auto* loop = manager.createItem(music, QStringLiteral("Loop"), harken::studio::ProjectItem::Type::Segment);
    ASSERT_NE(loop, nullptr);
    harken::studio::TimelineEditorPanel panel;
    panel.resize(900, 360);
    panel.bindItem(loop);
    panel.show();
    drainEvents();
    auto* tempo = panel.findChild<QDoubleSpinBox*>("timelineTempo");
    ASSERT_NE(tempo, nullptr);
    EXPECT_TRUE(tempo->isVisible());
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
