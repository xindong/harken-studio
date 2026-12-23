#pragma once

#include <QByteArray>
#include <QWidget>

#include <optional>

namespace harken::studio {

class HighlightLineOverlay final : public QWidget
{
public:
    HighlightLineOverlay(QWidget* parent, Qt::Orientation orientation);

    void followEdge(Qt::Edge edge);
    void bindProperty(const char* name);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void sync();

    Qt::Orientation orientation_;
    std::optional<Qt::Edge> edge_;
    QByteArray property_;
};

}
