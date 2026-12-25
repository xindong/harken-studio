
#include "BlueprintPanel.h"
#include "Core/ThemeLayout.h"
#include "Core/ContextInfo.h"

#include "BlueprintCanvasWidget.h"
#include "BlueprintVisibilityMenu.h"
#include "RouteCanvasWidget.h"
#include "Core/FontManager.h"
#include "Core/PropertyEditSession.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/ToolBarComboBox.h"
#include "Widgets/Meter/MeterPanel.h"

#include <QAction>
#include <QButtonGroup>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QToolButton>

#include <algorithm>

namespace harken::studio {

BlueprintPanel::BlueprintPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("BlueprintPanel"));
    setAttribute(Qt::WA_StyledBackground);
    canvas_ = new BlueprintCanvasWidget(this);
    routeCanvas_ = new RouteCanvasWidget(this);
    if (QSettings().value(QStringLiteral("Blueprint/Mode")) == QLatin1String("Route")) mode_ = Mode::Route;

    auto* toolbar = new QFrame(this);
    toolbar_ = toolbar;
    toolbar->setObjectName(QStringLiteral("BlueprintToolBar"));

    auto* modes = new QButtonGroup(toolbar);
    modes->setExclusive(true);
    selectButton_ = new QToolButton(toolbar);
    panButton_ = new QToolButton(toolbar);
    modes->addButton(selectButton_, 0);
    modes->addButton(panButton_, 1);
    selectButton_->setObjectName(QStringLiteral("BlueprintSelectButton"));
    panButton_->setObjectName(QStringLiteral("BlueprintPanButton"));
    selectButton_->setText(tr("Select"));
    panButton_->setText(tr("Pan"));
    for (auto* button : {selectButton_, panButton_}) {
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        ThemeManager::instance().bindMetrics(button, [button](const ThemeMetrics& metrics) {
            button->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
        });
        ThemeManager::instance().bindMetrics(button, [button](const ThemeMetrics& metrics) {
            button->setFixedSize(metrics.controlHeight, metrics.controlHeight);
        });
        button->setProperty("flatIconButton", true);
        button->setAutoRaise(true);
        button->setCheckable(true);
        button->setToolTip(button->text());
    }
    const auto syncMode = [this](BlueprintCanvasView::InteractionMode mode) {
        selectButton_->setChecked(mode == BlueprintCanvasView::InteractionMode::Select);
        panButton_->setChecked(mode == BlueprintCanvasView::InteractionMode::Pan);
    };
    syncMode(canvas_->interactionMode());
    connect(modes, &QButtonGroup::idClicked, canvas_, [this](int index) {
        canvas_->setInteractionMode(index == 0 ? BlueprintCanvasView::InteractionMode::Select
                                             : BlueprintCanvasView::InteractionMode::Pan);
        routeCanvas_->setInteractionMode(canvas_->interactionMode());
    });
    connect(canvas_, &BlueprintCanvasView::interactionModeChanged, this, syncMode);

    snapButton_ = new QToolButton(toolbar);
    snapButton_->setObjectName(QStringLiteral("BlueprintSnapButton"));
    snapButton_->setText(tr("Snap to Grid"));
    snapButton_->setToolTip(tr("Snap to Grid"));
    ThemeManager::instance().bindMetrics(snapButton_, [this](const ThemeMetrics& metrics) {
        snapButton_->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
    });
    ThemeManager::instance().bindMetrics(snapButton_, [this](const ThemeMetrics& metrics) {
        snapButton_->setFixedSize(metrics.controlHeight, metrics.controlHeight);
    });
    snapButton_->setProperty("flatIconButton", true);
    snapButton_->setAutoRaise(true);
    snapButton_->setCheckable(true);
    snapButton_->setChecked(canvas_->gridSnapEnabled());
    connect(snapButton_, &QToolButton::toggled, canvas_, &BlueprintCanvasWidget::setGridSnapEnabled);
    connect(canvas_, &BlueprintCanvasWidget::gridSnapEnabledChanged, snapButton_, &QToolButton::setChecked);

    modeSelector_ = new ToolBarComboBox(toolbar);
    modeSelector_->setObjectName(QStringLiteral("BlueprintModeSelector"));
    modeSelector_->setAccessibleName(tr("Blueprint Mode"));
    modeSelector_->setToolTip(tr("Blueprint Mode"));
    modeSelector_->setFocusPolicy(Qt::TabFocus); // like the tool buttons, a click does not take the keyboard
    modeSelector_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    QtControlSkin::setPopupIconColumn(modeSelector_, PopupIconColumn::Reserved);
    modeSelector_->addItem(tr("Route Mode"), static_cast<int>(Mode::Route));
    modeSelector_->addItem(tr("Signal Chain Mode"), static_cast<int>(Mode::SignalChain));
    connect(modeSelector_, &QComboBox::currentIndexChanged, this,
            [this](int index) { setMode(static_cast<Mode>(modeSelector_->itemData(index).toInt())); });

    filterMenu_ = new QMenu(tr("Viewport Filter"), this);
    filterMenu_->setObjectName(QStringLiteral("BlueprintViewportFilterMenu"));
    filterMenu_->installEventFilter(this);
    filterSoundsAction_ = filterMenu_->addAction(tr("Filter Out All Sounds"));
    filterSoundsAction_->setObjectName(QStringLiteral("BlueprintFilterSoundsAction"));
    filterSoundsAction_->setCheckable(true);
    const auto filterSounds = [this](bool filtered) { canvas()->setSoundsFiltered(filtered); };
    connect(filterSoundsAction_, &QAction::toggled, this, filterSounds);
    filterButton_ = new QToolButton(toolbar);
    filterButton_->setObjectName(QStringLiteral("BlueprintViewportFilterButton"));
    filterButton_->setText(tr("Viewport Filter"));
    connect(filterButton_, &QToolButton::clicked, this, [this]() {
        openMenu_(filterMenu_, filterButton_);
    });
    connect(filterMenu_, &QMenu::aboutToShow, this, [this]() { filterButton_->setChecked(true); });
    connect(filterMenu_, &QMenu::aboutToHide, this, [this]() {
        filterButton_->setChecked(canvas_->soundsFiltered());
    });
    connect(canvas_, &BlueprintCanvasWidget::viewportFilterChanged, this, &BlueprintPanel::syncFilter_);
    connect(routeCanvas_, &RouteCanvasWidget::soundsFilteredChanged, this, filterSounds);

    visibilityMenu_ = new BlueprintVisibilityMenu(this);
    visibilityMenu_->installEventFilter(this);
    visibilityButton_ = new QToolButton(toolbar);
    visibilityButton_->setObjectName(QStringLiteral("BlueprintViewportVisibilityButton"));
    visibilityButton_->setText(tr("Viewport Visibility"));
    connect(visibilityButton_, &QToolButton::clicked, this, [this]() {
        openMenu_(visibilityMenu_, visibilityButton_);
    });
    connect(visibilityMenu_, &QMenu::aboutToShow, this, [this]() { visibilityButton_->setChecked(true); });
    connect(visibilityMenu_, &QMenu::aboutToHide, this, [this]() {
        visibilityButton_->setChecked(canvas_->nodeContentFields() != kAllNodeContentFields);
    });
    connect(visibilityMenu_, &BlueprintVisibilityMenu::fieldsToggled, this,
            [this](NodeContentFields fields) {
        const auto current = canvas_->nodeContentFields();
        canvas()->setNodeContentFields((current & fields) == fields
            ? current & ~fields : current | fields);
    });
    for (auto* button : {filterButton_, visibilityButton_}) {
        button->setAccessibleName(button->text());
        button->setToolTip(button->text());
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        ThemeManager::instance().bindMetrics(button, [button](const ThemeMetrics& metrics) {
            button->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
        });
        ThemeManager::instance().bindMetrics(button, [button](const ThemeMetrics& metrics) {
            button->setFixedSize(metrics.controlHeight, metrics.controlHeight);
        });
        button->setProperty("flatIconButton", true);
        button->setAutoRaise(true);
        button->setCheckable(true);
    }
    syncFilter_();
    syncVisibility_();
    connect(canvas_, &BlueprintCanvasWidget::nodeContentFieldsChanged, this, &BlueprintPanel::syncVisibility_);
    auto* toolLayout = new QHBoxLayout(toolbar);
    ThemeLayout::margins(toolLayout, ThemeLayout::Space::Panel, ThemeLayout::Space::Tight, ThemeLayout::Space::Panel, ThemeLayout::Space::Tight);
    ThemeLayout::spacing(toolLayout, ThemeLayout::Space::Tight);
    const auto addSeparator = [toolbar, toolLayout] {
        auto* separator = new QFrame(toolbar);
        separator->setObjectName(QStringLiteral("BlueprintToolSeparator"));
        ThemeManager::instance().bindMetrics(separator, [separator](const ThemeMetrics& metrics) {
            separator->setFixedSize(metrics.borderWidth, metrics.control.smallIconExtent);
        });
        ThemeLayout::addSpacing(toolLayout, ThemeLayout::Space::Control);
        toolLayout->addWidget(separator);
        ThemeLayout::addSpacing(toolLayout, ThemeLayout::Space::Control);
    };
    toolLayout->addWidget(selectButton_);
    toolLayout->addWidget(panButton_);
    addSeparator();
    toolLayout->addWidget(snapButton_);
    toolLayout->addStretch();
    toolLayout->addWidget(modeSelector_);
    addSeparator();
    toolLayout->addWidget(filterButton_);
    toolLayout->addWidget(visibilityButton_);
    for (auto* button : {selectButton_, panButton_, snapButton_, filterButton_, visibilityButton_})
        connect(button, &QToolButton::toggled, this, &BlueprintPanel::refreshIcons_);
    refreshIcons_();
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, &BlueprintPanel::refreshIcons_);

    auto* statusBar = new QFrame(this);
    statusBar->setObjectName(QStringLiteral("BlueprintStatusBar"));
    ThemeManager::instance().bindMetrics(statusBar, [statusBar](const ThemeMetrics& metrics) {
        statusBar->setFixedHeight(metrics.control.compactHeight);
    });
    statusBar->setFont(FontManager::instance().getFont(FontRole::Caption));
    connect(&FontManager::instance(), &FontManager::fontChanged, statusBar, [statusBar] {
        statusBar->setFont(FontManager::instance().getFont(FontRole::Caption));
    });

    resetButton_ = new QToolButton(statusBar);
    resetButton_->setText(tr("Reset Layout"));
    resetButton_->setCursor(Qt::PointingHandCursor);
    connect(resetButton_, &QToolButton::clicked, this, [this] {
        if (mode_ == Mode::Route) routeCanvas_->resetLayout();
        else canvas_->resetNodeLayout();
    });

    zoomButton_ = new QToolButton(statusBar);
    zoomButton_->setObjectName(QStringLiteral("BlueprintZoomButton"));
    zoomButton_->setText(QStringLiteral("100%"));

    harken::studio::ContextInfo::tag(selectButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.select")));
    harken::studio::ContextInfo::tag(panButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.pan")));
    harken::studio::ContextInfo::tag(snapButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.snap")));
    harken::studio::ContextInfo::tag(filterButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.viewportFilter")));
    harken::studio::ContextInfo::tag(visibilityButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.viewportVisibility")));
    harken::studio::ContextInfo::tag(resetButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.resetLayout")));
    harken::studio::ContextInfo::tag(zoomButton_, harken::studio::ContextTopic::forPanel(QStringLiteral("blueprint.zoom")));
    zoomButton_->setCursor(Qt::PointingHandCursor);
    zoomButton_->setPopupMode(QToolButton::InstantPopup);

    auto* zoomMenu = new QMenu(zoomButton_);
    QAction* fitAct = zoomMenu->addAction(tr("Zoom to Fit"));
    connect(fitAct, &QAction::triggered, this, [this] {
        if (mode_ == Mode::Route) routeCanvas_->zoomToFit();
        else canvas_->zoomToFit();
    });
    zoomMenu->addSeparator();
    for (int pct : {10, 20, 25, 40, 50, 75, 100, 125, 150, 200, 400}) {
        QAction* act = zoomMenu->addAction(QStringLiteral("%1%").arg(pct));
        connect(act, &QAction::triggered, this, [this, pct]() {
            activeCanvas_()->setZoomFactor(pct / 100.0);
        });
    }
    zoomButton_->setMenu(zoomMenu);
    zoomButton_->setText(QStringLiteral("400%"));
    zoomButton_->ensurePolished();
    zoomButton_->setFixedWidth(zoomButton_->sizeHint().width());

    auto* barLayout = new QHBoxLayout(statusBar);
    barLayout->setContentsMargins(0, 0, 0, 0);
    ThemeLayout::spacing(barLayout, ThemeLayout::Space::Section);
    barLayout->addWidget(resetButton_);
    barLayout->addStretch(1);
    barLayout->addWidget(zoomButton_);

    meter_ = new MeterPanel(this, MeterPanel::Presentation::Embedded);
    meter_->setObjectName(QStringLiteral("BlueprintPeakMeter"));
    connect(meter_, &MeterPanel::detachRequested, this, &BlueprintPanel::meterDetachRequested);

    auto* layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(meter_, 0, 0, 2, 1);
    layout->addWidget(toolbar, 0, 1);
    layout->addWidget(canvas_, 1, 1);
    layout->addWidget(routeCanvas_, 1, 1);
    layout->addWidget(statusBar, 2, 0, 1, 2);
    layout->setRowStretch(1, 1);
    layout->setColumnStretch(1, 1);
    meterResizeHandle_ = new QWidget(this);
    meterResizeHandle_->setObjectName(QStringLiteral("BlueprintMeterResizeHandle"));
    meterResizeHandle_->setCursor(Qt::SplitHCursor);
    meterResizeHandle_->hide();
    meterResizeHandle_->installEventFilter(this);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged,
            meterResizeHandle_, qOverload<>(&QWidget::update));
    meter_->installEventFilter(this);
    connect(meter_, &MeterPanel::expandedChanged, this, [this](bool expanded) {
        resizingMeter_ = false;
        meterResizeHandle_->setVisible(expanded);
        positionMeterHandle_();
    });
    updateHeaderHeight_();
    connect(meter_, &MeterPanel::embeddedHeaderHeightChanged, this, &BlueprintPanel::updateHeaderHeight_);
    positionMeterHandle_();

    connect(canvas_, &BlueprintCanvasView::zoomChanged, this, &BlueprintPanel::updateZoomText_);
    connect(routeCanvas_, &BlueprintCanvasView::zoomChanged, this, &BlueprintPanel::updateZoomText_);
    connect(canvas_, &BlueprintCanvasWidget::nodeSelected, this, [this](const QUuid& object) {
        routeCanvas_->setSelectedProjectItems(canvas_->selectedProjectItems());
        emit nodeSelected(object);
    });
    connect(routeCanvas_, &RouteCanvasWidget::nodeSelected, this, [this](const QUuid& object) {
        canvas_->setSelectedProjectItems(routeCanvas_->selectedProjectItems());
        emit nodeSelected(object);
    });
    connect(canvas_, &BlueprintCanvasWidget::selectionCleared, this, [this] {
        routeCanvas_->setSelectedProjectItems({});
        emit selectionCleared();
    });
    connect(routeCanvas_, &RouteCanvasWidget::selectionCleared, this, [this] {
        canvas_->setSelectedProjectItems({});
        emit selectionCleared();
    });
    connect(canvas_, &BlueprintCanvasWidget::nodeDoubleClicked, this, &BlueprintPanel::nodeDoubleClicked);
    connect(routeCanvas_, &RouteCanvasWidget::nodeDoubleClicked, this, &BlueprintPanel::nodeDoubleClicked);
    connect(canvas_, &BlueprintCanvasWidget::auditionTargetLockRequested,
            this, &BlueprintPanel::auditionTargetLockRequested);
    connect(routeCanvas_, &RouteCanvasWidget::auditionTargetLockRequested,
            this, &BlueprintPanel::auditionTargetLockRequested);
    showMode_();
}

BlueprintCanvasWidget* BlueprintPanel::canvas() const
{
    canvas_->catchUp();
    return canvas_;
}

BlueprintCanvasView* BlueprintPanel::activeCanvas_() const
{
    return mode_ == Mode::Route ? static_cast<BlueprintCanvasView*>(routeCanvas_) : canvas_;
}

void BlueprintPanel::showMode_()
{
    const bool route = mode_ == Mode::Route;
    modeSelector_->setCurrentIndex(modeSelector_->findData(static_cast<int>(mode_)));
    ContextInfo::tag(modeSelector_, ContextTopic::forPanel(route ? QStringLiteral("blueprint.routeMode")
                                                                : QStringLiteral("blueprint.signalChainMode")));
    canvas_->setRefreshSuspended(route);
    canvas_->setVisible(!route);
    routeCanvas_->setVisible(route);
    snapButton_->setEnabled(!route); // Route Mode places everything itself
    resetButton_->setToolTip(route ? tr("Collapse all objects, expand all Buses and close their fields")
                                   : tr("Reset node positions to auto layout"));
    updateZoomText_();
}

void BlueprintPanel::setMode(Mode mode)
{
    if (mode_ == mode) return;
    PropertyEditSession::finishAllActive(true);
    const bool focused = activeCanvas_()->hasFocus();
    mode_ = mode;
    QSettings().setValue(QStringLiteral("Blueprint/Mode"),
        mode == Mode::Route ? QStringLiteral("Route") : QStringLiteral("SignalChain"));
    showMode_();
    if (focused) activeCanvas_()->setFocus(Qt::OtherFocusReason);
    const auto* item = routeCanvas_->leadItem();
    if (!item) return;
    if (mode == Mode::Route) routeCanvas_->centerOnItem(*item);
    else canvas_->centerOnItem(*item);
}

bool BlueprintPanel::focusItem(ProjectItem* item)
{
    if (mode_ == Mode::Route) {
        if (!routeCanvas_->focusItem(item)) return false;
        canvas_->setSelectedProjectItems({item});
    } else {
        if (!canvas_->focusItem(item)) return false;
        routeCanvas_->setSelectedProjectItems({item});
    }
    return true;
}

QList<ProjectItem*> BlueprintPanel::selectedProjectItems() const
{
    return mode_ == Mode::Route ? routeCanvas_->selectedProjectItems() : canvas_->selectedProjectItems();
}

void BlueprintPanel::setSelectedProjectItems(const QList<ProjectItem*>& items)
{
    canvas_->setSelectedProjectItems(items);
    routeCanvas_->setSelectedProjectItems(items);
}

void BlueprintPanel::setAuditionTarget(const QUuid& guid, bool locked)
{
    canvas_->setAuditionTarget(guid, locked);
    routeCanvas_->setAuditionTarget(guid, locked);
}

void BlueprintPanel::refreshIcons_()
{
    auto& theme = ThemeManager::instance();
    const auto refreshMode = [&](Mode mode, const char* asset) {
        const ThemeAssetVariant variant{modeSelector_->iconSize(), modeSelector_->devicePixelRatioF(), 0, QColor()};
        modeSelector_->setItemIcon(modeSelector_->findData(static_cast<int>(mode)),
                                   theme.resolveIcon(QString::fromLatin1(asset), variant).icon);
    };
    refreshMode(Mode::Route, ThemeAssetIds::BlueprintRouteMode);
    refreshMode(Mode::SignalChain, ThemeAssetIds::BlueprintSignalChainMode);
    const auto refresh = [&theme](QToolButton* button, const char* asset) {
        const ThemeAssetVariant variant{button->iconSize(), button->devicePixelRatioF(), 0,
            button->isChecked() ? theme.colors().activated : QColor()};
        button->setIcon(theme.resolveIcon(QString::fromLatin1(asset), variant).icon);
    };
    refresh(selectButton_, ThemeAssetIds::BlueprintSelect);
    refresh(panButton_, ThemeAssetIds::BlueprintPan);
    refresh(snapButton_, ThemeAssetIds::BlueprintGridSnap);
    refresh(filterButton_, ThemeAssetIds::BlueprintChainFilter);
    refresh(visibilityButton_, ThemeAssetIds::BlueprintDisplayVisibility);
}

void BlueprintPanel::syncVisibility_()
{
    const auto fields = canvas_->nodeContentFields();
    routeCanvas_->setNodeContentFields(fields);
    visibilityMenu_->setFields(fields);
    visibilityButton_->setChecked(fields != kAllNodeContentFields || visibilityMenu_->isVisible());
}

void BlueprintPanel::syncFilter_()
{
    routeCanvas_->setSoundsFiltered(canvas_->soundsFiltered());
    filterSoundsAction_->setChecked(canvas_->soundsFiltered());
    filterButton_->setChecked(canvas_->soundsFiltered() || filterMenu_->isVisible());
}

void BlueprintPanel::openMenu_(QMenu* menu, QToolButton* button)
{
    if (menu->isVisible()) {
        menu->close();
        return;
    }
    if (menu != filterMenu_) filterMenu_->close();
    if (menu != visibilityMenu_) visibilityMenu_->close();
    const QSize size = menu->sizeHint();
    menu->popup(button->mapToGlobal(QPoint(button->width() - size.width(), button->height())));
}

void BlueprintPanel::updateHeaderHeight_()
{
    toolbar_->setFixedHeight(meter_->embeddedHeaderHeight());
}

void BlueprintPanel::positionMeterHandle_()
{
    const QRect meter = meter_->geometry();
    meterResizeHandle_->setGeometry(meter.right() + 1 - 3, meter.top(), 6, meter.height());
    meterResizeHandle_->raise();
    const QMargins margins(meterResizeHandle_->isHidden() ? 0 : 3, 0, 0, 0);
    canvas_->setNavigationViewportMargins(margins);
    routeCanvas_->setNavigationViewportMargins(margins);
}

bool BlueprintPanel::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == visibilityMenu_ || watched == filterMenu_) && event->type() == QEvent::MouseButtonPress) {
        const QPoint position = static_cast<QMouseEvent*>(event)->globalPosition().toPoint();
        auto* button = watched == visibilityMenu_ ? visibilityButton_ : filterButton_;
        if (button->rect().contains(button->mapFromGlobal(position)))
            static_cast<QMenu*>(watched)->setAttribute(Qt::WA_NoMouseReplay);
    }
    if (watched == meter_ && (event->type() == QEvent::Resize || event->type() == QEvent::Move
        || event->type() == QEvent::Show))
        positionMeterHandle_();
    if (watched == meterResizeHandle_) {
        if (event->type() == QEvent::Paint) {
            if (meterResizeHandle_->isEnabled() && meterResizeHandle_->underMouse()) {
                QPainter painter(meterResizeHandle_);
                const int borderWidth = ThemeManager::instance().metrics().borderWidth;
                const int x = meter_->geometry().right() - meterResizeHandle_->x() - borderWidth + 1;
                painter.fillRect(QRect(x, 0, borderWidth, meterResizeHandle_->height()),
                                 ThemeManager::instance().colors().activated);
            }
            return true;
        } else if (event->type() == QEvent::Enter || event->type() == QEvent::Leave) {
            meterResizeHandle_->update();
        } else if (event->type() == QEvent::MouseButtonPress) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                resizingMeter_ = true;
                meterPressX_ = mouse->globalPosition().toPoint().x();
                meterPressWidth_ = meter_->width();
                return true;
            }
        } else if (event->type() == QEvent::MouseMove && resizingMeter_) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const int delta = mouse->globalPosition().toPoint().x() - meterPressX_;
            const int meterWidth = std::clamp(meterPressWidth_ + delta, meter_->minimumWidth(),
                std::max(meter_->minimumWidth(), contentsRect().width() - toolbar_->minimumSizeHint().width()));
            meter_->setEmbeddedPreferredWidth(meterWidth);
            return true;
        } else if (event->type() == QEvent::MouseButtonRelease
                   && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            resizingMeter_ = false;
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void BlueprintPanel::updateZoomText_()
{
    zoomButton_->setText(QStringLiteral("%1%").arg(qRound(activeCanvas_()->zoomFactor() * 100.0)));
}

}
