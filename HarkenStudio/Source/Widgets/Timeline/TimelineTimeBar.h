#pragma once

#include "Core/Timeline/TimeSettings.h"

#include <QWidget>

class QComboBox;
class QDoubleSpinBox;
class QSpinBox;

namespace harken::studio {

struct ProjectItem;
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
    QSpinBox* numerator_ = nullptr;
    QComboBox* denominator_ = nullptr;
};

}
