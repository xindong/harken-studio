#pragma once

#include "TransitionRuleEditing.h"

#include <QWidget>

#include <array>

class QPainter;

namespace harken::studio {

struct ThemeSnapshot;

class TransitionLateField final : public QWidget
{
    Q_OBJECT

public:
    explicit TransitionLateField(QWidget* parent = nullptr);

    void setPreview(const TransitionPreview& preview);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void picked(TransitionLateStart late);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    static constexpr std::array kOptions{TransitionLateStart::Postpone, TransitionLateStart::OnTime};

    QRect cardRect(int index) const;
    int cardAt(const QPoint& position) const;
    void paintCard(QPainter& painter, const ThemeSnapshot& theme, int index) const;

    TransitionPreview preview_;
    int hovered_ = -1;
};

}
