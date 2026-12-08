#pragma once

#include "../../Core/PlatformContext.h"

#include <QToolBar>

class QToolButton;
class QAction;
class QComboBox;
class QWidget;

namespace harken::studio {

class PlatformContextService;

class MainToolBar : public QToolBar
{
    Q_OBJECT

public:
    explicit MainToolBar(QWidget* parent = nullptr);
    explicit MainToolBar(PlatformContextService& service, QWidget* parent = nullptr);
    QToolButton* addLeadingAction(QAction* action, const QString& objectName = {});
    void addCenterWidget(QWidget* widget);
    void addTrailingWidget(QWidget* widget);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void rebuild();
    void rebuildLanguages();
    void applyContext(const PlatformContext& context);
    void applyLanguage(const QString& language);
    void onPlatformChanged(int index);
    void onLanguageChanged(int index);

    PlatformContextService* service_ = nullptr;
    QWidget* host_ = nullptr;
    QWidget* leading_ = nullptr;
    QWidget* center_ = nullptr;
    QWidget* trailing_ = nullptr;
    QComboBox* platformCombo_ = nullptr;
    QComboBox* languageCombo_ = nullptr;
    QComboBox* previewModeCombo_ = nullptr;
    bool updating_ = false;
};

}
