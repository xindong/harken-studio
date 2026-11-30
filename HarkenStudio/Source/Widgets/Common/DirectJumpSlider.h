#pragma once

#include <QSlider>

class QMouseEvent;

namespace harken::studio {

class DirectJumpSlider final : public QSlider
{
public:
    explicit DirectJumpSlider(Qt::Orientation orientation,
                              QWidget* parent = nullptr);
    QRect handleRect() const;
    void setFill(int origin, bool modified);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    int positionFromPoint(const QPointF& point) const;

    int fillOrigin_ = 0;
    bool fillModified_ = false;
    bool directDrag_ = false;
    int dragOffset_ = 0;
};

}
