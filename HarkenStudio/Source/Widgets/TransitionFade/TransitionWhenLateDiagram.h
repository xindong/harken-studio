#pragma once

#include "Core/TransitionSemantics.h"

#include <QWidget>

#include <optional>

namespace harken::studio {

class TransitionWhenLateDiagram final : public QWidget
{
    Q_OBJECT

public:
    explicit TransitionWhenLateDiagram(QWidget* parent = nullptr);
    void setValue(TransitionWhenLate value);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void picked(harken::studio::TransitionWhenLate value);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QRect panelRect(TransitionWhenLate value) const;
    std::optional<TransitionWhenLate> panelAt(const QPoint& position) const;
    void paintPanel(QPainter& painter, TransitionWhenLate value) const;

    TransitionWhenLate value_ = TransitionWhenLate::Postpone;
    std::optional<TransitionWhenLate> hovered_;
};

}
