
#pragma once

#include <QList>
#include <QUuid>
#include <QWidget>
#include <QVariantMap>

class QToolButton;
class QMenu;
class QAction;

namespace harken::studio {

class BlueprintCanvasView;
class BlueprintCanvasWidget;
class BlueprintVisibilityMenu;
class MeterPanel;
class RouteCanvasWidget;
class SegmentedControl;
struct ProjectItem;

// The Blueprint in one of its modes. Both share the selection, the filter and the shown fields.
class BlueprintPanel : public QWidget
{
    Q_OBJECT

public:
    enum class Mode { Route, SignalChain };

    explicit BlueprintPanel(QWidget* parent = nullptr);

    // Up to date in both modes.
    BlueprintCanvasWidget* canvas() const;
    RouteCanvasWidget* routeCanvas() const { return routeCanvas_; }

    Mode mode() const { return mode_; }
    void setMode(Mode mode);

    bool focusItem(ProjectItem* item);
    QList<ProjectItem*> selectedProjectItems() const;
    void setSelectedProjectItems(const QList<ProjectItem*>& items);
    void setAuditionTarget(const QUuid& guid, bool locked);

signals:
    void nodeSelected(const QUuid& object);
    void nodeDoubleClicked(const QUuid& object);
    void selectionCleared();
    void auditionTargetLockRequested(const QUuid& target);
    void meterDetachRequested(const QVariantMap& state);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    BlueprintCanvasView* activeCanvas_() const;
    void showMode_();
    void updateZoomText_();
    void refreshIcons_();
    void syncVisibility_();
    void syncFilter_();
    void openMenu_(QMenu* menu, QToolButton* button);
    void updateHeaderHeight_();
    void positionMeterHandle_();

    BlueprintCanvasWidget* canvas_      = nullptr; // Signal Chain Mode
    RouteCanvasWidget* routeCanvas_ = nullptr;
    Mode mode_ = Mode::SignalChain;
    SegmentedControl* modeControl_ = nullptr;
    QWidget* toolbar_ = nullptr;
    MeterPanel* meter_ = nullptr;
    QWidget* meterResizeHandle_ = nullptr;
    bool resizingMeter_ = false;
    int meterPressX_ = 0;
    int meterPressWidth_ = 0;
    QToolButton* selectButton_ = nullptr;
    QToolButton* panButton_ = nullptr;
    QWidget* snapSeparator_ = nullptr;
    QToolButton* snapButton_ = nullptr;
    QToolButton* filterButton_ = nullptr;
    QToolButton* visibilityButton_ = nullptr;
    QMenu* filterMenu_ = nullptr;
    QAction* filterSoundsAction_ = nullptr;
    BlueprintVisibilityMenu* visibilityMenu_ = nullptr;
    QToolButton*           resetButton_ = nullptr;
    QToolButton*           zoomButton_  = nullptr;
};

}
