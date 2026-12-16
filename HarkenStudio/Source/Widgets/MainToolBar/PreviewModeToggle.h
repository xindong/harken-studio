#pragma once

#include "../../Core/PreviewMediaModeService.h"

#include <QWidget>

namespace harken::studio {

class PreviewModeToggle final : public QWidget
{
    Q_OBJECT

public:
    explicit PreviewModeToggle(QWidget* parent = nullptr);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct Row
    {
        PreviewMediaMode mode;
        QString label;
    };

    QFont labelFont() const;
    QRectF rowRect(int index) const;
    int rowAt(const QPointF& position) const;
    void refresh();

    QList<Row> rows_;
    int hoveredRow_ = -1;
};

}
