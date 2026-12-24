#pragma once

#include "BlueprintCanvasView.h"
#include "RouteFieldArea.h"
#include "RouteView.h"
#include "SignalPathEditing.h"
#include "Core/ContextInfo.h"

#include <QBasicTimer>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QUuid>

#include <map>
#include <optional>
#include <vector>

class QGraphicsProxyWidget;
class QMargins;

namespace harken::studio {

class ConnectHint;
class ToastPresenter;

// Route Mode: lists the objects by what they are inside of and draws only the lines that lead to Buses.
class RouteCanvasWidget final : public BlueprintCanvasView, public IContextInfoSource
{
    Q_OBJECT

public:
    explicit RouteCanvasWidget(QWidget* parent = nullptr);
    ~RouteCanvasWidget() override;

    const RouteView& view() const { return view_; }
    ContextTopic contextTopicAt(const QPoint& position) const override;

    bool focusItem(ProjectItem* item);
    // Keeps the zoom. An object that is folded away is where the one shown for it is.
    void centerOnItem(const ProjectItem& item);
    void setNavigationViewportMargins(const QMargins& margins);

    // The selected object whose fields are shown.
    ProjectItem* leadItem() const;
    QList<ProjectItem*> selectedProjectItems() const;
    void setSelectedProjectItems(const QList<ProjectItem*>& items);
    void setAuditionTarget(const QUuid& guid, bool locked);

    void setNodeContentFields(NodeContentFields fields);
    void setSoundsFiltered(bool filtered);
    bool soundsFiltered() const { return soundsFiltered_; }

    void resetLayout();
    void zoomToFit();

signals:
    void nodeSelected(const QUuid& object);
    void nodeDoubleClicked(const QUuid& object);
    void selectionCleared();
    void auditionTargetLockRequested(const QUuid& target);
    void soundsFilteredChanged(bool filtered);

protected:
    bool viewportEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void timerEvent(QTimerEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void drawForeground(QPainter* painter, const QRectF& rect) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void populateContextMenu(QMenu& menu, QContextMenuEvent* event) override;

private:
    // What is out of date, each including the ones before it.
    enum class Refresh : uint8_t { None, Marks, Layout, Model };

    // A route, no matter how often the model is rebuilt.
    struct Line
    {
        QUuid source;
        RouteKind kind = RouteKind::Output;
        QUuid target;
        bool operator==(const Line&) const = default;
    };

    struct Selection
    {
        std::vector<QUuid> objects; // in the order they were added, listed or not
        std::vector<Line> lines;
        std::vector<QUuid> references; // selected in the Explorer, but never on the canvas
        QUuid lead; // the one that was added last
        bool operator==(const Selection&) const = default;
    };

    struct Press
    {
        RouteSpot spot;
        QPoint position;
        bool narrows = false; // releasing selects only this object
    };

    struct Drop
    {
        QList<QUuid> objects;
        QStringList files;
    };

    // What releasing the mouse on an entry, or on the empty canvas, does with a pulled line or a drop.
    struct Landing
    {
        std::optional<size_t> entry;
        std::optional<RouteSpot> mark;
        SignalPathConnectPlan plan;
        std::optional<QString> folder; // to move into, empty for the first level
        QString result;
        bool fits = false;
    };

    void openProject();
    void closeProject();
    void saveState() const;

    void schedule(Refresh level);
    void refresh();
    bool gesturing() const { return press_ || pulling() || drop_; }
    void rebuildModel();
    void setModel(RouteModel model);
    void relayout();
    void relayoutAround(size_t entry); // keeps it where it is on the screen
    void refreshMarks();
    void refreshTitles();
    void refreshPlayback();
    void refreshSelection();
    void refreshFields(const ProjectItem* item);
    void reveal(const std::vector<QUuid>& objects);

    RouteFieldArea* addFields(const QUuid& object, RouteFieldArea::Place place);
    std::vector<RouteFieldArea*> openFields() const;
    void syncPanel();
    void placePanel();
    void placeName();

    QPointF layoutPoint(const QPoint& position) const;
    QRect viewportRect(const QRectF& area) const;
    QRectF entryRect(size_t entry) const;
    std::optional<RouteSpot> spotAt(const QPoint& position) const;
    std::vector<size_t> linesAt(const QPoint& position) const;
    std::optional<SignalPathEndpoint> endpoint(size_t entry) const;
    Line lineOf(size_t route) const;
    QString toolTipAt(const QPoint& position, QRect& area) const;
    void updateHover();

    void select(Selection selection);
    void publishSelection();
    void clickObject(const QUuid& object, Qt::KeyboardModifiers modifiers);
    void clickLines(const std::vector<size_t>& routes, Qt::KeyboardModifiers modifiers);
    void selectBand(const QRectF& band);
    std::vector<QUuid> range(const QUuid& from, const QUuid& to) const;
    std::vector<size_t> selectedEdges(bool deletableOnly) const;

    void toggleFold(size_t entry, bool recursive);
    void toggleBus(size_t entry, bool recursive);
    void toggleFields(size_t entry);

    bool isEditing() const;
    void finishEditing(bool committed);
    void beginRename(const QUuid& object);
    void showCreated(ProjectItem* item);
    void deleteSelectedLines();

    bool pulling() const { return !view_.pulled.empty(); }
    bool pullsFromInput() const { return view_.pulled.front().part == RoutePart::Input; }
    void beginPull(const RouteSpot& port, bool addsSend);
    void finishPull();
    void cancelPull();
    void dragSelection();
    void endDrop();
    Landing pullOnto(std::optional<size_t> entry) const;
    Landing dropOnto(std::optional<size_t> entry) const;
    void updateLanding();
    void endLanding();
    QPoint edgePush() const;

    RouteView view_;
    std::vector<std::optional<size_t>> nodes_; // by entry, in the graph
    RouteFolds folds_;
    QSet<QString> openedBuses_;
    NodeContentFields fields_ = kAllNodeContentFields;
    bool soundsFiltered_ = false;
    Refresh pending_ = Refresh::None;
    bool scheduled_ = false;

    Selection selection_;
    std::optional<Selection> beforeBand_;
    QUuid rangeStart_;
    QUuid auditionTarget_;

    RouteFieldArea* panel_ = nullptr;
    std::map<QUuid, RouteFieldArea*> busFields_;
    QPointer<QGraphicsProxyWidget> name_; // while it is edited
    QUuid renamed_;

    std::optional<QPoint> pointer_;
    std::optional<Press> press_;
    std::optional<Drop> drop_;
    std::optional<size_t> aimed_; // the entry that `landing_` was worked out for
    std::optional<Landing> landing_;
    bool addsSend_ = false;
    QBasicTimer edgeTimer_;

    ToastPresenter* toast_ = nullptr;
    ConnectHint* hint_ = nullptr;
};

}
