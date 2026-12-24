#pragma once

#include "TimelineLanes.h"

#include <QPoint>
#include <QPointer>
#include <QWidget>

#include <optional>
#include <vector>

class QMenu;
class QTimer;
class QUuid;

namespace harken::studio {

class InlineRenameEdit;
class TimelineEditorPanel;
class TimelineLaneCell;
class TimelineLaneReorder;

class TimelineHeaderColumn final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineHeaderColumn(TimelineEditorPanel* panel, QWidget* parent = nullptr);

    TimelineHeaderGrid grid(int levels = 1) const;
    void rebuildCells();
    void arrangeCells();
    void refreshTexts();
    int laneAt(const QPoint& point) const;
    int laneOffset(int lane) const;
    bool isLifted(int lane) const;
    void cancelReorder();
    void renameLane(const QUuid& guid);
    void dropRename();
    QMenu* createLaneMenu(int laneIndex);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    struct Grab
    {
        int lane;
        int offset;
        QPoint pressed;
        QPoint pointer;
        bool moved = false;
    };

    TimelineLaneCell* createCell(const QUuid& guid);
    void placeEditor();
    void lift(int lane);
    void followPointer();
    int focusedLane() const;
    void acceptDrag(QDropEvent* event, bool commit);
    void setDropTarget(int lane);
    void paintAmplitudeRuler(QPainter& painter) const;

    TimelineEditorPanel* panel_ = nullptr;
    TimelineLaneReorder* reorder_ = nullptr;
    QTimer* edgeScroll_ = nullptr;
    std::vector<TimelineLaneCell*> cells_;
    std::vector<int> siblings_;
    std::optional<Grab> grab_;
    QPointer<InlineRenameEdit> editor_;
    QPointer<TimelineLaneCell> edited_;
    QPointer<QWidget> focusBeforeRename_;
};

}
