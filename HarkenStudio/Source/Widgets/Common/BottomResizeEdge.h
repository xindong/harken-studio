#pragma once

#include <QWidget>
#include <optional>

namespace harken::studio {

class ThemeManager;

class BottomResizeEdge final : public QWidget
{
    Q_OBJECT

public:
    BottomResizeEdge(QWidget* target, ThemeManager& theme, bool highlightOnHover = false);
    void setHeights(std::optional<int> initialHeight, int minimumHeight);

signals:
    void heightRequested(int height);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool event(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void positionEdge();
    void finishDragging();

    ThemeManager& theme_;
    bool highlightOnHover_;
    bool dragging_ = false;
    int minimumTargetHeight_ = 0;
    int startHeight_ = 0;
    qreal startGlobalY_ = 0.0;
    qreal requestedBaseHeight_ = 0.0;
};

}
