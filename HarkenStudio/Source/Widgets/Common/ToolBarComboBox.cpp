#include "ToolBarComboBox.h"

#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"

#include <QAbstractItemView>
#include <QScrollBar>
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

// What QComboBox reserves in front of the name.
int iconSpace(const QStyleOptionComboBox& option)
{
    return option.currentIcon.isNull() ? 0 : option.iconSize.width() + 4;
}

}

ToolBarComboBox::ToolBarComboBox(QWidget* parent)
    : QComboBox(parent)
{
    configureToolBarCombo(this);
}

QSize ToolBarComboBox::sizeHint() const
{
    const QSize hint = QComboBox::sizeHint();
    return sizeAdjustPolicy() == AdjustToContents ? hint.expandedTo({listWidth(), 0}) : hint;
}

QSize ToolBarComboBox::minimumSizeHint() const
{
    QStyleOptionComboBox option;
    initStyleOption(&option);
    const QSize contents(iconSpace(option) + option.fontMetrics.horizontalAdvance(QChar(0x2026)),
                         option.fontMetrics.height());
    return style()->sizeFromContents(QStyle::CT_ComboBox, &option, contents, this);
}

void ToolBarComboBox::showPopup()
{
    view()->window()->setMinimumWidth(listWidth());
    QComboBox::showPopup();
}

void ToolBarComboBox::initStyleOption(QStyleOptionComboBox* option) const
{
    QComboBox::initStyleOption(option);
    const QRect field = style()->subControlRect(QStyle::CC_ComboBox, option, QStyle::SC_ComboBoxEditField, this);
    const int room = field.width() - iconSpace(*option) - 2; // QComboBox keeps 1 px on either side of the name
    option->currentText = option->fontMetrics.elidedText(option->currentText, Qt::ElideRight, room);
}

int ToolBarComboBox::listWidth() const
{
    const int scrollBar = count() > maxVisibleItems() ? view()->verticalScrollBar()->sizeHint().width() : 0;
    return view()->sizeHintForColumn(modelColumn()) + scrollBar
        + 2 * ThemeManager::instance().metrics().borderWidth;
}

ToolBarMenuComboBox::ToolBarMenuComboBox(QWidget* parent)
    : MenuComboBox(parent)
{
    configureToolBarCombo(this);
}

}
