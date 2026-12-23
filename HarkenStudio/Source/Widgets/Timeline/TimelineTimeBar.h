#pragma once

#include "Core/Timeline/TimeSettings.h"

#include <QWidget>

class QComboBox;
class QDoubleSpinBox;

namespace harken::studio {

struct ProjectItem;
class CountSpinBox;
class ThemeManager;

class TimelineTimeBar final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineTimeBar(ThemeManager& theme, QWidget* parent = nullptr);

    void display(const ProjectItem& segment);

signals:
    void edited(const harken::studio::TimeSettings& settings);

private:
    TimeSettings settings_;
    QDoubleSpinBox* tempo_ = nullptr;
    CountSpinBox* numerator_ = nullptr;
    QComboBox* denominator_ = nullptr;
};

}
