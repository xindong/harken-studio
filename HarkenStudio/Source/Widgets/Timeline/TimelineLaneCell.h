#pragma once

#include "TimelineLanes.h"

#include <QFlags>
#include <QIcon>
#include <QUuid>
#include <QWidget>

class QPainter;

namespace harken::studio {

struct TimelineLaneLayout
{
    QRect handle;
    QRect icon;
    QRect name;
    QRect condition;
};

TimelineLaneLayout layoutTimelineLane(const QRect& area, const QRect& shown, bool conditioned = false);
void paintTimelineLane(QPainter& painter, const QRect& area, const TimelineLaneLayout& layout,
                       const QIcon& icon, const QString& name, bool divided);

class TimelineLaneCell final : public QWidget
{
    Q_OBJECT

public:
    enum class State { Lifted = 1, DropTarget = 2, Selected = 4 };
    Q_DECLARE_FLAGS(States, State)

    explicit TimelineLaneCell(const QUuid& guid, QWidget* parent = nullptr);

    QUuid guid() const { return guid_; }
    void display(const TimelineLane& lane, bool divided);
    void place(const QRect& area);
    void setState(State state, bool on);
    QRect nameRect() const { return layout_.name; }
    bool isOnHandle(const QPoint& point) const;

signals:
    void focused();

protected:
    void paintEvent(QPaintEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    QUuid guid_;
    QIcon icon_;
    QString name_;
    QString condition_;
    bool used_ = true;
    bool divided_ = false;
    bool framed_ = false;
    States states_;
    TimelineLaneLayout layout_;
    QWidget* handle_ = nullptr;
};

}
