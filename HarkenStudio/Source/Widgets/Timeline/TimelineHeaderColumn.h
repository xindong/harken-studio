#pragma once

#include <QWidget>

class QMenu;
class QMimeData;
class QVBoxLayout;
class QUuid;

namespace harken::studio {

class TimelineEditorPanel;
class TableWidget;

class TimelineHeaderColumn final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineHeaderColumn(TimelineEditorPanel* panel, QWidget* parent = nullptr);

    QVBoxLayout* laneLayout() const { return laneLayout_; }
    QMenu* createLaneMenu(int laneIndex);
    void rebuildRows();
    void refreshRows();
    void refreshTexts();
    int laneIndexOf(const QWidget* widget) const;
    int numberWidth() const;
    QRect laneRect(int index) const;
    void renameLane(const QUuid& guid);

protected:
    void paintEvent(QPaintEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void createRow(int laneIndex);
    int layoutRow(QWidget* row) const;
    void selectFrom(int laneIndex, Qt::KeyboardModifiers modifiers);
    void acceptDrag(QDropEvent* event, bool commit);

    TimelineEditorPanel* panel_ = nullptr;
    TableWidget* table_ = nullptr;
    QVBoxLayout* laneLayout_ = nullptr;
};

}
