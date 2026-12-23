#pragma once

#include "TimelineLanes.h"

#include <QFlags>
#include <QIcon>
#include <QUuid>
#include <QWidget>

class QPainter;

namespace harken::studio {

struct TimelineLaneFace
{
    QIcon icon;
    QString name;
    QString condition;
    bool used = true;
    bool divided = false;
    bool compact = false;
};

void paintTimelineLaneFace(QPainter& painter, const QRect& area, const QRect& shown,
                           const TimelineLaneFace& face, bool named = true);

class TimelineLaneCell final : public QWidget
{
    Q_OBJECT

public:
    enum class State { Selected = 1, Lifted = 2, DropTarget = 4, Renaming = 8 };
    Q_DECLARE_FLAGS(States, State)

    explicit TimelineLaneCell(const QUuid& guid, QWidget* parent = nullptr);

    QUuid guid() const { return guid_; }
    void display(const TimelineLane& lane, bool divided);
    void place(const QRect& area, bool compact);
    void setState(State state, bool on);
    QRect nameRect() const;
    bool isOnHandle(const QPoint& point) const;
    bool isOnName(const QPoint& point) const;

signals:
    void tabbedInto();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;

private:
    QRect shownRect() const;

    QUuid guid_;
    TimelineLaneFace face_;
    States states_;
    QWidget* handle_ = nullptr;
};

}
