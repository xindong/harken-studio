#pragma once

#include "TimelineLanes.h"

#include <QFlags>
#include <QUuid>
#include <QWidget>

class QPainter;

namespace harken::studio {

class ObjectRefWidget;

struct TimelineLaneLayout
{
    QRect handle;
    QRect reference;
    QRect icon;
    QRect name;
    QRect condition;
};

TimelineLaneLayout layoutTimelineLane(const QRect& area, const QRect& shown, bool conditioned = false);
void paintTimelineLaneFrame(QPainter& painter, const QRect& area, const QRect& handle, bool divided);

class TimelineLaneCell final : public QWidget
{
    Q_OBJECT

public:
    enum class State { Lifted = 1, DropTarget = 2 };
    Q_DECLARE_FLAGS(States, State)

    explicit TimelineLaneCell(const QUuid& guid, QWidget* parent = nullptr);

    QUuid guid() const { return guid_; }
    void display(const TimelineLane& lane, bool divided);
    void place(const QRect& area);
    void setState(State state, bool on);
    QRect nameRect() const { return layout_.name; }
    bool isOnHandle(const QPoint& point) const;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QUuid guid_;
    QString condition_;
    bool used_ = true;
    bool divided_ = false;
    States states_;
    TimelineLaneLayout layout_;
    QWidget* handle_ = nullptr;
    ObjectRefWidget* reference_ = nullptr;
};

}
