#pragma once

#include <QWidget>

class QPainter;

namespace harken::studio {

class AmbientLightLayer final : public QWidget
{
public:
    static void install(QWidget* window);
    static void exclude(QWidget* widget);
    static void excludeArea(const QPainter& painter, const QRect& area, const QRect& scope);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    explicit AmbientLightLayer(QWidget* window);
};

}
