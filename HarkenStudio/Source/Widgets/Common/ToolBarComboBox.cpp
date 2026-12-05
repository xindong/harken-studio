#include "ToolBarComboBox.h"

#include "Core/QtControlSkin.h"

#include <QStyleOptionComboBox>

namespace harken::studio {

namespace {

void configureToolBarCombo(QComboBox* combo)
{
    QtControlSkin::setSemanticProperty(combo, "fieldRole", QStringLiteral("toolBar"));
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(12);
    combo->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
}

}

ToolBarComboBox::ToolBarComboBox(QWidget* parent)
    : QComboBox(parent)
{
    configureToolBarCombo(this);
}

QSize ToolBarComboBox::minimumSizeHint() const
{
    QStyleOptionComboBox option;
    initStyleOption(&option);
    const QSize textSize(option.fontMetrics.horizontalAdvance(QChar(0x2026)), option.fontMetrics.height());
    return style()->sizeFromContents(QStyle::CT_ComboBox, &option, textSize, this);
}

ToolBarMenuComboBox::ToolBarMenuComboBox(QWidget* parent)
    : MenuComboBox(parent)
{
    configureToolBarCombo(this);
}

}
