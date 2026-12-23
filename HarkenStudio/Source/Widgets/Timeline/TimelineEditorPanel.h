#pragma once

#include "TimelineLanes.h"
#include "TimelineTicks.h"

#include "Core/ActionManager.h"
#include "Core/PlacementContext.h"
#include "Core/ProjectTypes.h"
#include "Core/ThemeSnapshot.h"
#include "Core/SelectionData.h"
#include "Core/Timeline/TimeSettings.h"
#include "Core/Timeline/TimelineSemantics.h"

#include <QSet>
#include <QHash>
#include <QFontMetrics>
#include <QPointer>
#include <QUuid>
#include <QVariantMap>
#include <QWidget>

#include <vector>
#include <cstdint>
#include <optional>
#include <memory>

class QEvent;
class QFocusEvent;
class QObject;
class QResizeEvent;
class QLabel;
class QDialog;
class QFrame;
class QGridLayout;
class QHBoxLayout;
class QScrollArea;
class QScrollBar;
class QStackedWidget;
class QToolButton;
class QTimer;
class QMenu;
class QMimeData;
class QWheelEvent;

namespace harken::studio {

struct ProjectItem;
class HighlightLineOverlay;
class ThemeManager;
class TimelineArrivalPreview;
class TimelineCanvas;
class TimelineHeaderColumn;
class TimelineRuler;
class TimelineTimeBar;
namespace TimelineEditing { struct ClipMove; }

class TimelineEditorPanel final : public QWidget
{
    Q_OBJECT

public:
    enum class ViewKind { Empty, Track, Segment, Unsupported };
    enum class AxisMode { Seconds, MeasureBeats, SecondsWithMeasureBeats, MeasureBeatsWithSeconds };
    Q_ENUM(AxisMode)

    explicit TimelineEditorPanel(QWidget* parent = nullptr,
                                 ThemeManager* themeManager = nullptr);
    ~TimelineEditorPanel() override;

    static bool acceptsItem(const ProjectItem* item);
    static ProjectItem* timelineOwner(ProjectItem* item);

    const TimelineLane* lane(int index) const;
    bool isTrackLane(int index) const;
    bool isRow(int index) const;
    bool isLaneLifted(int index) const;
    int laneLevels() const { return timelineLevels(lanes_); }
    std::vector<int> siblingLanes(int index) const;
    int laneIndex(const QUuid& guid) const;
    bool selectLane(const QUuid& guid, bool publish = false);
    void toggleLaneSelection(const QUuid& guid);
    void extendLaneSelection(const QUuid& guid);
    const QSet<QUuid>& selectedLanes() const { return selectedLanes_; }
    QList<ProjectItem*> lanesForMenu(int index);
    bool moveLane(int index, int position);
    bool stepLane(int direction);
    void addTrack(ProjectItem* parent);
    void addContainer(ProjectItem* parent, SelectionMode mode);
    bool groupLanes(const QList<ProjectItem*>& parts, SelectionMode mode);
    QMenu* createLaneMenu(int index);
    void addPartActions(QMenu& menu, ProjectItem* parent);
    ProjectItem* arrivalParent(int index) const;
    bool acceptArrival(const QMimeData* mime, int index, bool commit, QString* message);
    bool acceptAudioArrival(const QMimeData* mime, int index, bool commit, QString* message);
    void clearArrival();

    int panelId() const { return panelId_; }
    void setPanelId(int id) { panelId_ = id; }
    bool isPinned() const { return pinned_; }
    void setPinned(bool pinned);

    QUuid currentItemGuid() const { return boundGuid_; }
    ProjectItem* boundItem() const { return boundItem_; }
    ViewKind viewKind() const { return viewKind_; }
    bool hasTimeline() const { return viewKind_ == ViewKind::Track || viewKind_ == ViewKind::Segment; }
    QString stateText() const;
    int laneCount() const { return static_cast<int>(lanes_.size()); }
    QUuid laneGuid(int index) const;
    QString laneName(int index) const;
    int clipCount(int laneIndex) const;
    QUuid clipGuid(int laneIndex, int clipIndex) const;
    QUuid clipTargetGuid(int laneIndex, int clipIndex) const;
    ProjectItem* clipTarget(int laneIndex, int clipIndex) const;
    int64_t clipStart(int laneIndex, int clipIndex) const;
    int64_t clipDuration(int laneIndex, int clipIndex) const;
    std::optional<int64_t> clipSourceDuration(int laneIndex, int clipIndex) const;
    std::optional<int64_t> sourceDuration(const ProjectItem* target, int laneIndex) const;
    QSet<QUuid> selectedClipGuids() const;
    QUuid selectedClipAnchor() const;
    int findLaneOfClip(const QUuid& guid) const;
    int findClipIndex(int laneIndex, const QUuid& guid) const;
    double zoomPercent() const;
    double pixelsPerUnit() const;
    int pixelOrigin() const;
    int timelineViewportWidth() const;
    double horizontalScroll() const;
    void panHorizontally(double pixels);
    int edgeScrollStep(int viewportX) const;
    int verticalEdgeScrollStep(const QPoint& pointer) const;
    void scrollTracks(QWheelEvent* event);
    QRect trackWaveformRect() const;
    double verticalZoom() const { return segmentVerticalZoom_; }
    int verticalScroll() const;
    void setVerticalScroll(int value);
    void zoomVertically(int canvasY, double factor);
    double amplitudeExponent() const { return amplitudeExponent_; }
    void setAmplitudeExponent(double exponent);
    TimeAxisTicks timeTicks() const;
    TimeAxisTicks secondaryTicks() const;
    AxisMode axisMode() const;
    void setAxisMode(AxisMode mode);
    bool hasMeasureBeatsPrimaryAxis() const;
    bool hasSecondaryAxis() const;
    int64_t viewOriginCoordinate() const;
    TimelineSpan contentExtent() const;
    std::optional<TimelineSpan> clipExtent() const;
    int64_t editCursor() const { return editCursor_; }
    bool isEditCursorVisible() const { return editCursorVisible_ && hasTimeline(); }
    void setEditCursorVisible(bool visible);
    bool isCursorDragActive() const { return cursorDrag_.has_value(); }
    bool hitsEditCursor(int viewportX) const;
    bool isCursorHovered() const { return cursorHovered_; }
    void setCursorHovered(bool hovered);
    QString cursorTooltip() const;
    void beginCursorDrag(int canvasX, bool disableSnap, bool locate);
    void updateCursorDrag(int canvasX, bool disableSnap);
    void endCursorDrag(bool cancel = false);
    void editCursorValue();
    void showCursorContextMenu(const QPoint& position);
    std::optional<int64_t> playheadCoordinate() const { return playhead_; }
    QVariantMap snapshotState() const;
    QString lastInteractionError() const { return lastInteractionError_; }
    bool canDrillBack() const { return !drillPath_.empty(); }
    int drillDepth() const { return static_cast<int>(drillPath_.size()); }
    QString formatCoordinate(int laneIndex, int64_t coordinate) const;
    int64_t coordinateAtPixel(int laneIndex, double pixel) const;
    double pixelAtCoordinate(int laneIndex, int64_t coordinate) const;
    int64_t coordinateAtViewportPixel(int laneIndex, double pixel) const;
    double viewportPositionAtCoordinate(int laneIndex, int64_t coordinate) const;
    int viewportPixelAtCoordinate(int laneIndex, int64_t coordinate) const;
    std::optional<int64_t> emergenceCoordinate(int laneIndex, int clipIndex) const;
    SegmentTimeSpec effectiveTimeSpec(int laneIndex) const;
    TimelineDomain timelineDomain() const;
    const TimelineBounds* bounds() const;
    bool exitFollowsContent() const;
    bool setExitFollowsContent(bool follows);
    int markerCount() const;
    QUuid markerGuid(int index) const;
    MarkerKind markerKind(int index) const;
    QString markerName(int index) const;
    int64_t markerPosition(int index) const;
    int64_t markerDisplayPosition(int index) const;
    bool markerFollowsContent(int index) const;
    QUuid hoveredMarkerGuid() const;
    QUuid markerAtViewportPixel(int x) const;
    void setHoveredMarker(const QUuid& guid);
    bool isMarkerDragActive() const { return markerDrag_.has_value(); }
    bool isMarkerDragging() const { return markerDrag_ && markerDrag_->moved; }
    QUuid draggingMarkerGuid() const;
    int64_t markerDragPreviewPosition() const;
    void beginMarkerDrag(const QUuid& guid, int viewportX, bool disableSnap);
    void updateMarkerDrag(int viewportX, bool disableSnap);
    void endMarkerDrag(bool cancel = false);
    QString markerReadout(const QUuid& guid) const;
    QString markerTooltip(const QUuid& guid) const;
    void editMarkerValue(const QUuid& guid);
    QMenu* createMarkerContextMenu(const QUuid& guid, QWidget* parent = nullptr);
    void showMarkerContextMenu(const QUuid& guid, const QPoint& globalPos);
    void cancelMarkerInteraction();
    QUuid selectedMarkerGuid() const { return selectedMarkerGuid_; }
    void setSelectedMarker(const QUuid& guid);
    bool hasMarkerKind(MarkerKind kind) const;
    TimelineSemanticsResult timelineSemantics() const;
    QString nominalSummary() const;
    std::vector<TimelineSpan> overlapRegions(int laneIndex) const;
    const ThemeMetrics::Timeline& timelineMetrics() const;
    int laneHeaderWidth() const;
    int laneHeaderDividerWidth() const;
    QRect laneRect(int index) const;
    int laneHeight(int index) const;
    int minimumLaneHeight() const;
    int minimumLaneHeaderWidth() const;
    void setLaneHeight(int index, int height);
    int headerSelectedLane() const;
    void setLaneHeaderWidth(int width);
    void resetLaneHeaderWidth();
    void fitClips();

    bool placeItem(ProjectItem* target, int laneIndex, int64_t start,
                   bool disableSnap = false);
    bool validateClipTarget(ProjectItem* target, int laneIndex, QString* error = nullptr) const;
    bool arrivesInTrack(const ProjectItem* target, int laneIndex) const;
    bool validateTrackArrival(const ProjectItem* target, int laneIndex, QString* error) const;
    void moveIntoTrack(const ProjectItem* target, int laneIndex, int64_t start);
    bool moveClip(int sourceLaneIndex, const QUuid& clipGuid,
                  int destinationLaneIndex, int64_t start,
                  bool disableSnap = false);
    bool resizeClip(int laneIndex, const QUuid& clipGuid,
                    int64_t start, int64_t duration,
                    bool disableSnap = false);
    bool deleteClip(int laneIndex, const QUuid& clipGuid);
    bool setTime(const TimeSettings& settings);
    bool addMarker(MarkerKind kind, int64_t position, const QString& name = {});
    bool moveMarker(const QUuid& markerGuid, int64_t position, bool disableSnap = false);
    bool renameMarker(const QUuid& markerGuid, const QString& name);
    bool deleteMarker(const QUuid& markerGuid);
    bool drillIntoClip(int laneIndex, const QUuid& clipGuid);
    bool drillBack();
    PlacementContext placementContextForClip(int laneIndex,
                                             const QUuid& clipGuid) const;
    PlacementContext placementContextForLane(int laneIndex) const;
    bool requestBlueprintForClip(int laneIndex, const QUuid& clipGuid);
    bool requestBlueprintForLane(int laneIndex);
    bool inspectClip(int laneIndex, const QUuid& clipGuid);
    bool revealClip(const QUuid& clipGuid);
    bool revealMarker(const QUuid& markerGuid);
    bool inspectItem(ProjectItem* item, const PlacementContext& context);
    int64_t snapCoordinate(int laneIndex, int64_t coordinate,
                           bool disableSnap, bool* ok = nullptr,
                           const QSet<QUuid>& excludedClips = {}) const;
    bool deleteSelectedClips();
    bool importAudioParts(const QStringList& files, int laneIndex);
    bool importAudioFiles(const QStringList& files, int laneIndex, int64_t start,
                          bool disableSnap = false);
    void zoomAroundPixel(int canvasX, double factor);
    void refreshStatusBar();
    void rejectInteraction(const QString& error);
    bool commitTimelineActions(std::vector<ActionResult> results, const QString& undoText);
    bool commitClipMoves(const std::vector<TimelineEditing::ClipMove>& moves);
    void setStatusMessage(const QString& text, bool error = false);
    void publishClipSelection();
    static int minimumZoomPercent();

public slots:
    void bindItem(ProjectItem* item);
    void bindGuid(const QUuid& guid);
    void clearEditor();
    void setZoomPercent(double percent);
    void setHorizontalScroll(double value);
    void setEditCursor(int64_t coordinate, bool disableSnap = false);
    void setPlayhead(std::optional<int64_t> coordinate);
    void restoreState(const QVariantMap& state);
    void refreshHorizontalRange();
    void refreshTimelinePaint();

signals:
    void markerDragFinished();
    void cursorDragFinished();
    void panelFocused(int panelId);
    void pinToggled(bool pinned);
    void laneSelectionRequested(ProjectItem* track,
                                const PlacementContext& context);
    void clipSelectionRequested(ProjectItem* target, const PlacementContext& context);
    void blueprintRequested(ProjectItem* subject, const PlacementContext& context);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    struct DrillFrame {
        QUuid timelineGuid;
        QUuid ownerTrackGuid;
        QUuid clipGuid;
        QUuid targetGuid;
        QVariantMap viewport;
    };

    struct AxesCache {
        NanosecondPosition start;
        double span;
        int width;
        QFontMetrics font;
        SegmentTimeSpec time;
        int labelSpacing;
        int tickSpacing;
        TimelineAxes axes;
    };

    struct CursorDrag {
        int pointerX = 0;
        int grabOffset = 0;
        bool disableSnap = false;
        bool moved = false;
        int64_t originalCoordinate = 0;
    };

    struct HeaderResizeDrag {
        int pointerX;
        int width;
    };

    struct MarkerDrag {
        QUuid guid;
        int pressX = 0;
        int pointerX = 0;
        int grabOffset = 0;
        bool disableSnap = false;
        bool moved = false;
        int64_t originalPosition = 0;
        int64_t previewPosition = 0;
    };

    struct LaneResizeDrag {
        int lane;
        int pointerY;
        std::vector<TimelineLaneSpan> spans;
        QHash<QUuid, double> heights;
    };

    void bindOwner(ProjectItem* owner, const QUuid& part);
    void restoreViewport(const QVariantMap& state);
    const TimelineAxes& axes() const;
    int64_t previewedOrigin() const;
    std::optional<int64_t> previewedExit() const;
    void followOrigin();
    std::vector<TimelineLane> currentLanes() const;
    void setLanes(std::vector<TimelineLane> lanes);
    void applyLaneSelection(QSet<QUuid> lanes, QUuid current);
    bool ensureLane(const QUuid& guid);
    void revealLane(int index);
    void renameNewLane(const ProjectItem* item);
    int markerIndex(const QUuid& guid) const;
    QString markerCaption(const QUuid& guid) const;
    int64_t clampMarkerPosition(const QUuid& guid, int64_t position) const;
    void applyMarkerDrag();
    void scrollMarkerDrag();
    void showMarkerValue();
    void applyCursorDrag();
    void scrollCursorDrag();
    void rebuild();
    void rebuildTimelinePage();
    void refreshTimeBar();
    void refreshLaneChrome();
    void syncLaneGeometry();
    void updateLaneResizeBars();
    void resizeLane(int index, const std::vector<TimelineLaneSpan>& spans, int height);
    void finishLaneResize(bool cancel);
    void cancelLaneGestures();
    void refreshVerticalRange();
    double minimumVerticalZoom() const;
    int64_t contentEndCoordinate() const;
    const TimelineSpan& viewRange() const;
    void invalidateModelCache();
    void showState(ViewKind kind, const QString& text);
    ProjectItem* laneItem(int index) const;
    bool commitTimelineAction(ActionResult result);
    void applyThemeMetrics();
    void refreshThemeIcons();
    void applyLaneHeaderWidth();
    void setLaneHeaderResizeHighlighted(bool highlighted);
    void refreshLaneSelectionChrome();
    void bindDrillItem(ProjectItem* item);
    PlacementContext drillPlacementContext() const;
    bool drillToDepth(int depth);
    void refreshBreadcrumbs();
    void resetView();
    void applyPresentation();
    double maximumZoomPercent() const;
    double horizontalScrollMaximum() const;
    double minimumSpan() const;
    double shownSpan() const;
    double viewSpan() const;
    void releaseHeldView();
    NanosecondPosition positionAtPixel(double pixel) const;
    double horizontalRatio() const;
    void setHorizontalRatio(double ratio);
    void setViewStart(NanosecondPosition position);

    int panelId_ = 0;
    bool pinned_ = false;
    QUuid boundGuid_;
    ProjectItem* boundItem_ = nullptr;
    ViewKind viewKind_ = ViewKind::Empty;
    std::vector<TimelineLane> lanes_;
    std::vector<TimelineLaneSpan> laneSpans_;
    QSet<QUuid> selectedLanes_;
    QUuid laneAnchor_;
    mutable TimelineSpan viewRange_;
    mutable bool viewRangeValid_ = false;
    std::optional<TimelineSpan> heldView_;
    mutable std::optional<double> heldSpan_;
    int64_t followedOrigin_ = 0;
    mutable QHash<QUuid, ProjectItem*> clipTargets_;
    mutable std::optional<AxesCache> axesCache_;
    AxisMode axisMode_ = AxisMode::SecondsWithMeasureBeats;
    std::vector<DrillFrame> drillPath_;
    QString lastInteractionError_;
    QString statusMessage_;
    bool suppressSelectionPush_ = false;
    double zoomPercent_ = 100.0;
    double segmentVerticalZoom_ = 1.0;
    double amplitudeExponent_ = 1.0;
    NanosecondPosition viewStart_;
    std::optional<double> pendingHorizontalRatio_;
    qreal laneHeaderWidth_ = 0;
    QHash<QUuid, double> laneHeights_;
    std::optional<LaneResizeDrag> laneResizeDrag_;
    std::optional<HeaderResizeDrag> headerResizeDrag_;
    int64_t editCursor_ = 0;
    bool editCursorVisible_ = true;
    bool cursorHovered_ = false;
    std::optional<CursorDrag> cursorDrag_;
    QPointer<QDialog> cursorValueEditor_;
    QTimer* cursorEdgeScroll_ = nullptr;
    std::optional<int64_t> playhead_;
    ThemeManager* themeManager_ = nullptr;

    QWidget* breadcrumbBar_ = nullptr;
    QHBoxLayout* breadcrumbLayout_ = nullptr;
    QLabel* titleLabel_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QLabel* stateLabel_ = nullptr;
    QFrame* timelinePage_ = nullptr;
    QFrame* laneHeaderResizeBar_ = nullptr;
    QFrame* laneHeaderGapEdges_ = nullptr;
    QFrame* laneHeaderRulerResizeBar_ = nullptr;
    HighlightLineOverlay* laneHeaderResizeLine_ = nullptr;
    bool forwardingRulerPress_ = false;
    QWidget* toolbar_ = nullptr;
    TimelineTimeBar* timeBar_ = nullptr;
    QToolButton* addTrackButton_ = nullptr;
    QToolButton* zoomOutButton_ = nullptr;
    QToolButton* zoomInButton_ = nullptr;
    QFrame* verticalTools_ = nullptr;
    QToolButton* verticalZoomInButton_ = nullptr;
    QToolButton* verticalZoomOutButton_ = nullptr;
    QScrollBar* verticalScrollBar_ = nullptr;
    QUuid selectedMarkerGuid_;
    QUuid hoveredMarkerGuid_;
    std::optional<MarkerDrag> markerDrag_;
    QTimer* markerEdgeScroll_ = nullptr;
    QLabel* markerValue_ = nullptr;
    QPointer<QDialog> markerValueEditor_;
    QUuid selectedLaneGuid_;
    QVariantMap pendingRestoreState_;
    TimelineRuler* ruler_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    QWidget* laneHost_ = nullptr;
    std::vector<QFrame*> laneResizeBars_;
    TimelineHeaderColumn* headerColumn_ = nullptr;
    TimelineCanvas* canvas_ = nullptr;
    TimelineArrivalPreview* arrivalPreview_ = nullptr;
    QScrollBar* horizontalScrollBar_ = nullptr;
    QGridLayout* scrollRow_ = nullptr;
    QWidget* horizontalSpacer_ = nullptr;
    QFrame* scrollCorner_ = nullptr;
};

}
