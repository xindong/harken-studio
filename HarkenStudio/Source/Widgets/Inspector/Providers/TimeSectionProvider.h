#pragma once

#include "Widgets/Inspector/InspectorCustomizationRegistry.h"

namespace harken::studio {

class TimeSectionProvider final : public ISectionProvider
{
public:
    QWidget* build(QWidget* parent) override;
    QWidget* buildHeader(QWidget* widget, QWidget* parent) override;
    void bind(QWidget* widget, ProjectItem* item) override;
    bool refresh(QWidget* widget, ProjectItem* item, const QString& field) override;
};

void registerTimeSectionProvider();

}
