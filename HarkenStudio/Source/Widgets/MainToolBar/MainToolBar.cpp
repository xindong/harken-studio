#include "MainToolBar.h"
#include "Core/ThemeLayout.h"

#include "../../Core/LanguageContextService.h"
#include "../../Core/PlatformContextService.h"
#include "../../Core/PreviewMediaModeService.h"
#include "../../Core/ProjectManager.h"
#include "../../Core/QtControlSkin.h"
#include "Common/ToolBarComboBox.h"

#include <QAction>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QSignalBlocker>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QToolButton>
#include <QWidget>

namespace harken::studio {

namespace {

class ToolBarButton final : public QToolButton
{
public:
    explicit ToolBarButton(QWidget* parent)
        : QToolButton(parent)
    {
        setProperty("shellRole", QStringLiteral("toolBarAction"));
        setProperty("flatIconButton", true);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QStyleOptionToolButton option;
        initStyleOption(&option);
        QStylePainter painter(this);
        option.icon = QtControlSkin::current().toolBarIcon(option, painter.device()->devicePixelRatioF());
        painter.drawComplexControl(QStyle::CC_ToolButton, option);
    }
};

}

MainToolBar::MainToolBar(QWidget* parent)
    : MainToolBar(PlatformContextService::instance(), parent)
{
}

MainToolBar::MainToolBar(PlatformContextService& service, QWidget* parent)
    : QToolBar(parent)
    , service_(&service)
{
    setObjectName(QStringLiteral("mainToolBar"));
    setMovable(false);
    setFloatable(false);
    setContextMenuPolicy(Qt::PreventContextMenu);
    ensurePolished();

    host_ = new QWidget(this);
    host_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* layout = new QGridLayout(host_);
    ThemeManager::instance().bindMetrics(layout, [this, layout](const ThemeMetrics& metrics) {
        setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
        setMinimumHeight(metrics.chrome.mainWindowToolBarHeight);
        const auto border = ThemeManager::instance().widgetAppearance().visual(this, QStyle::State_Enabled).borders;
        const QMargins padding(metrics.layout.panelPadding, metrics.layout.tightGap,
                               metrics.layout.panelPadding, metrics.layout.tightGap);
        layout->setContentsMargins(border + padding);
    });
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section);
    layout->setColumnStretch(0, 1);
    layout->setColumnStretch(2, 1);
    auto* leading = new QWidget(host_);
    auto* leadingLayout = new QHBoxLayout(leading);
    leadingLayout->setContentsMargins(0, 0, 0, 0);
    leadingLayout->setSpacing(layout->spacing());
    layout->addWidget(leading, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);

    leading_ = new QWidget(leading);
    auto* actionsLayout = new QHBoxLayout(leading_);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->setSpacing(layout->spacing());
    leading_->hide();
    leadingLayout->addWidget(leading_);

    platformCombo_ = new ToolBarComboBox(leading);
    platformCombo_->setObjectName(QStringLiteral("platformSelector"));
    platformCombo_->setAccessibleName(tr("Edit and Audition Platform"));
    platformCombo_->setToolTip(tr("Current audition and work platform"));
    leadingLayout->addWidget(platformCombo_);

    languageCombo_ = new ToolBarComboBox(leading);
    languageCombo_->setObjectName(QStringLiteral("languageSelector"));
    languageCombo_->setAccessibleName(tr("Edit and Audition Language"));
    languageCombo_->setToolTip(tr("Edit and Audition Language"));
    leadingLayout->addWidget(languageCombo_);

    previewModeCombo_ = new ToolBarComboBox(leading);
    previewModeCombo_->setObjectName(QStringLiteral("previewModeSelector"));
    previewModeCombo_->setAccessibleName(tr("Preview Media"));
    previewModeCombo_->setToolTip(tr("Current playback source"));
    previewModeCombo_->addItem(tr("Original"), static_cast<int>(PreviewMediaMode::Original));
    previewModeCombo_->addItem(tr("Converted"), static_cast<int>(PreviewMediaMode::Converted));
    leadingLayout->addWidget(previewModeCombo_);
    connect(previewModeCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (!updating_ && index >= 0)
            PreviewMediaModeService::instance().setMode(
                static_cast<PreviewMediaMode>(previewModeCombo_->itemData(index).toInt()));
    });
    connect(&PreviewMediaModeService::instance(), &PreviewMediaModeService::modeChanged,
            this, [this](PreviewMediaMode mode) {
        const QSignalBlocker blocker(previewModeCombo_);
        previewModeCombo_->setCurrentIndex(previewModeCombo_->findData(static_cast<int>(mode)));
    });

    trailing_ = new QWidget(host_);
    auto* trailingLayout = new QHBoxLayout(trailing_);
    trailingLayout->setContentsMargins(0, 0, 0, 0);
    trailingLayout->setSpacing(layout->spacing());
    trailing_->hide();
    layout->addWidget(trailing_, 0, 2, Qt::AlignRight | Qt::AlignVCenter);

    addWidget(host_);

    connect(platformCombo_, &QComboBox::currentIndexChanged, this, &MainToolBar::onPlatformChanged);
    connect(languageCombo_, &QComboBox::currentIndexChanged, this, &MainToolBar::onLanguageChanged);

    auto& pm = ProjectManager::instance();
    connect(&pm, &ProjectManager::projectOpened, this,
            [this](ProjectData*) { rebuild(); });
    connect(&pm, &ProjectManager::projectClosed, this, &MainToolBar::rebuild);
    connect(&pm, &ProjectManager::targetPlatformsChanged, this,
            [this](QStringList) { rebuild(); });
    connect(&pm, &ProjectManager::projectLanguagesChanged, this,
            [this](QStringList) { rebuildLanguages(); });
    connect(service_, &PlatformContextService::contextChanged, this,
            [this](const PlatformContext& context) { applyContext(context); });
    connect(&LanguageContextService::instance(), &LanguageContextService::languageChanged, this,
            [this](const QString& language) { applyLanguage(language); });

    rebuild();
}

void MainToolBar::paintEvent(QPaintEvent* event)
{
    QToolBar::paintEvent(event);
    const auto& theme = ThemeManager::instance();
    const auto& colors = theme.colors().toolbarUnderline;
    if (!colors)
        return;

    QLinearGradient underline(0, 0, width(), 0);
    underline.setColorAt(0, Qt::transparent);
    underline.setColorAt(0.14, colors->at(0));
    underline.setColorAt(0.38, colors->at(1));
    underline.setColorAt(0.62, colors->at(2));
    underline.setColorAt(0.86, colors->at(3));
    underline.setColorAt(1, Qt::transparent);
    const int lineHeight = qMax(1, theme.metrics().borderWidth);
    QPainter painter(this);
    painter.fillRect(0, height() - lineHeight, width(), lineHeight, underline);
}

QToolButton* MainToolBar::addLeadingAction(QAction* action, const QString& objectName)
{
    auto* button = new ToolBarButton(leading_);
    button->setObjectName(objectName);
    button->setDefaultAction(action);
    button->setAccessibleName(action->text());
    button->setAutoRaise(true);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setCursor(Qt::PointingHandCursor);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    leading_->layout()->addWidget(button);
    leading_->show();
    setVisible(true);
    return button;
}

void MainToolBar::addCenterWidget(QWidget* widget)
{
    center_ = widget;
    auto* layout = qobject_cast<QGridLayout*>(host_->layout());
    layout->addWidget(widget, 0, 1, Qt::AlignCenter);
    setVisible(true);
}

void MainToolBar::addTrailingWidget(QWidget* widget)
{
    trailing_->layout()->addWidget(widget);
    trailing_->show();
    setVisible(true);
}

void MainToolBar::rebuild()
{
    updating_ = true;

    platformCombo_->clear();
    if (const auto* project = ProjectManager::instance().currentProject()) {
        for (const auto& platform : project->platforms) {
            platformCombo_->addItem(platform.name, platform.id);
            platformCombo_->setItemData(platformCombo_->count() - 1,
                QStringLiteral("%1 (%2)").arg(platform.name,
                    ProjectPlatformSemantics::basePlatformName(platform.basePlatform)), Qt::ToolTipRole);
        }
    }

    updating_ = false;
    applyContext(service_->context());
    rebuildLanguages();
    {
        const QSignalBlocker blocker(previewModeCombo_);
        previewModeCombo_->setCurrentIndex(previewModeCombo_->findData(
            static_cast<int>(PreviewMediaModeService::instance().mode())));
        previewModeCombo_->setVisible(ProjectManager::instance().isProjectOpen());
    }
    setVisible(ProjectManager::instance().isProjectOpen() || center_
               || leading_->layout()->count() != 0 || trailing_->layout()->count() != 0);
}

void MainToolBar::rebuildLanguages()
{
    updating_ = true;
    languageCombo_->clear();
    if (ProjectManager::instance().isProjectOpen()) {
        for (const QString& name : LanguageContextService::instance().availableLanguages())
            languageCombo_->addItem(name, name);
    }
    updating_ = false;
    applyLanguage(LanguageContextService::instance().language());
    languageCombo_->setVisible(languageCombo_->count() > 0);
}

void MainToolBar::applyLanguage(const QString& language)
{
    updating_ = true;
    languageCombo_->setCurrentIndex(languageCombo_->findData(language));
    updating_ = false;
}

void MainToolBar::applyContext(const PlatformContext& context)
{
    updating_ = true;
    platformCombo_->setVisible(platformCombo_->count() > 0);
    platformCombo_->setCurrentIndex(platformCombo_->findData(context.primary));
    updating_ = false;
}

void MainToolBar::onPlatformChanged(int index)
{
    if (updating_ || index < 0)
        return;

    service_->setPrimary(platformCombo_->itemData(index).toUuid());
}

void MainToolBar::onLanguageChanged(int index)
{
    if (updating_ || index < 0)
        return;
    LanguageContextService::instance().setLanguage(languageCombo_->itemData(index).toString());
}

}
