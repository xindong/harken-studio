#pragma once

#include "MenuComboBox.h"

namespace harken::studio {

// A name that does not fit ends with an ellipsis; the open list shows every name in full.
class ToolBarComboBox : public QComboBox
{
    Q_OBJECT

public:
    explicit ToolBarComboBox(QWidget* parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    void showPopup() override;

protected:
    void initStyleOption(QStyleOptionComboBox* option) const override;

private:
    int listWidth() const;
};

class ToolBarMenuComboBox final : public MenuComboBox
{
    Q_OBJECT

public:
    explicit ToolBarMenuComboBox(QWidget* parent = nullptr);
};

}
