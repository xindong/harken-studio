#pragma once

#include "Core/Timeline/TimeSettings.h"

#include <QWidget>

class QComboBox;
class QDialog;
class QDoubleSpinBox;
class QToolButton;

namespace harken::studio {

struct ProjectItem;
class CountSpinBox;
class ThemeManager;

QString timeBaseEffect(TimeBase base);

class TimelineTimeBar final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineTimeBar(ThemeManager& theme, QWidget* parent = nullptr);

    void display(const ProjectItem& segment);
    void closeEditor();

signals:
    void edited(const harken::studio::TimeSettings& settings);

private:
    void openEditor();

    TimeSettings settings_;
    QDoubleSpinBox* tempo_ = nullptr;
    QToolButton* signature_ = nullptr;
    QDialog* editor_ = nullptr;
    CountSpinBox* numerator_ = nullptr;
    QComboBox* denominator_ = nullptr;
};

}
