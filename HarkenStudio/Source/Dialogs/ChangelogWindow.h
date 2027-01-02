#pragma once

#include "Core/BaseDialog.h"

class QLabel;
class QTextBrowser;

namespace harken::studio {

class ChangelogWindow final : public BaseDialog
{
    Q_OBJECT

public:
    static void open(QWidget* parent);

private:
    explicit ChangelogWindow(QWidget* parent);
    void render();

    QTextBrowser* view_ = nullptr;
    QWidget* footer_ = nullptr;
    QLabel* link_ = nullptr;
};

}
