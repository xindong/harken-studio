#include "QtAdsThemeAdapter.h"

#include "ThemeAssetCatalog.h"
#include "FontManager.h"
#include "ThemeAssetResolver.h"

#include <DockManager.h>
#include <IconProvider.h>
#include <QtGlobal>

#include <utility>

namespace harken::studio {

namespace {

QString colorValue(const QColor& color)
{
    return color.name(QColor::HexArgb).toUpper();
}

QString rgba(const QColor& color, qreal opacity)
{
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(QString::number(color.alphaF() * opacity, 'g', 6));
}

}

QtAdsThemeAdapter::QtAdsThemeAdapter(ThemeSnapshotPtr snapshot)
    : snapshot_(std::move(snapshot))
{
}

QString QtAdsThemeAdapter::styleSheetMarker()
{
    return QStringLiteral("/* @harken-qtads-theme@ */");
}

QString QtAdsThemeAdapter::styleSheet() const
{
    const auto& colors = snapshot_->ui.colors;
    const auto& style = snapshot_->thirdParty.qtAds;
    const auto& metrics = snapshot_->ui.metrics;

    QString result = QStringLiteral(R"(
/* ==========================================================================
   Qt Advanced Docking System (QtADS) — Dark Theme
   Single styling authority: this QSS replaces CDockManager's built-in
   focus_highlighting.css.
   ========================================================================== */

/* --- Container & Dock Widget -------------------------------------------- */

ads--CDockContainerWidget,
ads--CDockSplitter {
    background-color: @CHROME_BACKGROUND@;
}

ads--CDockWidget {
    background-color: @PANEL_BACKGROUND@;
    border: none;
}

QScrollArea#dockWidgetScrollArea {
    padding: 0px;
    border: none;
}

/* --- Dock Area ---------------------------------------------------------- */

ads--CDockAreaWidget {
    background-color: @PANEL_BACKGROUND@;
    border: @BORDER_WIDTH@px solid @BORDER_PANEL@;
}

/* --- Title Bar ---------------------------------------------------------- */

ads--CDockAreaTitleBar {
    background-color: @DOCK_HEADER_BACKGROUND@;
    border-bottom: @BORDER_WIDTH@px solid @BORDER_PANEL@;
    min-height: @TITLE_BAR_HEIGHT@px;
    padding: 0 0 -@BORDER_WIDTH@px 0;
}

ads--CTitleBarButton,
#tabCloseButton {
    border: none;
    padding: 0;
    min-width: @CONTROL_HEIGHT@px;
    max-width: @CONTROL_HEIGHT@px;
    min-height: @CONTROL_HEIGHT@px;
    max-height: @CONTROL_HEIGHT@px;
    qproperty-iconSize: @ICON_EXTENT@px @ICON_EXTENT@px;
}

#startupLoadingCloseButton {
    border: none;
    padding: @BORDER_WIDTH@px;
    max-width: @CLOSE_BUTTON_EXTENT@px;
    max-height: @CLOSE_BUTTON_EXTENT@px;
}

#tabsMenuButton::menu-indicator {
    image: none;
}

/* --- Dock Widget Tabs --------------------------------------------------- */

ads--CDockAreaTabBar,
#tabsContainerWidget {
    background-color: @DOCK_HEADER_BACKGROUND@;
    border: none;
}

ads--CDockWidgetTab {
    background-color: @DOCK_HEADER_BACKGROUND@;
    border: none;
    border-top: @ACCENT_BORDER_WIDTH@px solid transparent;
    border-right: @BORDER_WIDTH@px solid @BORDER_PANEL@;
    border-bottom: @BORDER_WIDTH@px solid @BORDER_PANEL@;
    padding: 0 @SPACING_XSMALL@px @TAB_BOTTOM_PADDING@px @SPACING_XSMALL@px;
    qproperty-iconSize: @ICON_EXTENT@px @ICON_EXTENT@px;
}

ads--CDockWidgetTab[activeTab="false"]:hover {
    background-overlay: @HOVER_OVERLAY@;
}

ads--CDockWidgetTab[activeTab="true"] {
    background-color: @PANEL_BACKGROUND@;
    border-top-color: @ACTIVE_TAB_ACCENT@;
    border-bottom-color: transparent;
}

ads--CDockWidgetTab[activeTab="true"][focused="true"] {
    border-top-color: @ACTIVATED@;
}

/* --- Tab Label (CElidingLabel) — explicit color per state --------------- */

ads--CDockWidgetTab QLabel {
    @TAB_FONT@
    color: @TEXT_PRIMARY@;
    background-color: transparent;
}

ads--CDockWidgetTab[activeTab="true"][focused="true"] QLabel {
    color: @ACTIVATED@;
}

#dockWidgetTabLabel,
#autoHideTitleLabel {
    min-height: 1em;
    padding-bottom: @SPACING_COMPACT@px;
}

/* --- Tab Close Button --------------------------------------------------- */

#dockAreaCloseButton:hover:enabled,
#startupLoadingCloseButton:hover:enabled,
#tabCloseButton:hover:enabled {
    background-color: @CLOSE_BUTTON_HOVER@;
}

#dockAreaCloseButton:pressed:enabled,
#startupLoadingCloseButton:pressed:enabled,
#tabCloseButton:pressed:enabled {
    background-color: @CLOSE_BUTTON_PRESSED@;
}

/* --- Floating Container ------------------------------------------------- */

ads--CFloatingDockContainer {
    background-color: @CHROME_BACKGROUND@;
    border: @BORDER_WIDTH@px solid @BORDER_PANEL@;
}

/* --- Drop Overlay ------------------------------------------------------- */

ads--CDockOverlay {
    background-color: @DROP_OVERLAY@;
    border: @ACCENT_BORDER_WIDTH@px solid @ACTIVATED@;
}

/* --- Splitter ----------------------------------------------------------- */

ads--CDockSplitter::handle {
    background-color: @CHROME_BACKGROUND@;
    height: @SPLITTER_EXTENT@px;
    width: @SPLITTER_EXTENT@px;
}

ads--CDockSplitter::handle:horizontal:hover {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, @HIGHLIGHT_STOPS@);
    margin: 0 @SPLITTER_LINE_INSET@px;
}

ads--CDockSplitter::handle:vertical:hover {
    background: qlineargradient(x1:0, y1:0, x2:1, y2:0, @HIGHLIGHT_STOPS@);
    margin: @SPLITTER_LINE_INSET@px 0;
}

/* --- Auto-Hide Tabs ----------------------------------------------------- */

ads--CAutoHideTab {
    qproperty-iconSize: @SMALL_ICON_EXTENT@px @SMALL_ICON_EXTENT@px;
    background: none;
    border: none;
    padding-left: @SPACING_COMPACT@px;
    padding-right: 0px;
    text-align: center;
    min-height: @COMPACT_HEIGHT@px;
    color: @INACTIVE_TAB_TEXT@;
}

ads--CAutoHideTab:hover {
    color: @ACTIVATED@;
}

ads--CAutoHideSideBar {
    background-color: @DOCK_HEADER_BACKGROUND@;
    border: none;
    qproperty-spacing: @SPACING_MEDIUM@;
}

#sideTabsContainerWidget {
    background: transparent;
}

ads--CAutoHideDockContainer {
    background-color: @PANEL_BACKGROUND@;
}

ads--CAutoHideDockContainer ads--CDockAreaTitleBar {
    background-color: @DOCK_HEADER_BACKGROUND@;
    border-bottom: @ACCENT_BORDER_WIDTH@px solid @ACTIVATED@;
    min-height: @AUTO_HIDE_TAB_ROW_CONTENT_HEIGHT@px;
    padding: @ACCENT_BORDER_WIDTH@px 0 0 0;
}

#autoHideTitleLabel {
    padding-left: @SPACING_XSMALL@px;
    color: @ACTIVATED@;
}

/* --- Resize Handle ------------------------------------------------------ */

ads--CResizeHandle {
    background-color: @CHROME_BACKGROUND@;
}
)");

    result.replace(QStringLiteral("@CHROME_BACKGROUND@"), colorValue(style.chromeBackground));
    result.replace(QStringLiteral("@PANEL_BACKGROUND@"), colorValue(colors.panelBackground));
    result.replace(QStringLiteral("@DOCK_HEADER_BACKGROUND@"), colorValue(colors.dockHeaderBackground));
    result.replace(QStringLiteral("@BORDER_PANEL@"), colorValue(colors.borderPanel));
    result.replace(QStringLiteral("@HOVER_OVERLAY@"), colorValue(colors.hoverOverlay));
    result.replace(QStringLiteral("@ACTIVE_TAB_ACCENT@"), colorValue(style.activeTabAccent));
    result.replace(QStringLiteral("@ACTIVATED@"), colorValue(colors.activated));
    result.replace(QStringLiteral("@INACTIVE_TAB_TEXT@"), colorValue(colors.textSecondary));
    result.replace(QStringLiteral("@TEXT_PRIMARY@"), colorValue(colors.textPrimary));
    result.replace(QStringLiteral("@CLOSE_BUTTON_HOVER@"), colorValue(colors.shellCloseHover));
    result.replace(QStringLiteral("@CLOSE_BUTTON_PRESSED@"), colorValue(colors.shellClosePressed));
    result.replace(QStringLiteral("@DROP_OVERLAY@"), rgba(colors.activated, style.dropOverlayOpacity));
    result.replace(QStringLiteral("@HIGHLIGHT_STOPS@"),
        QStringLiteral("stop:0 %1, stop:0.14 %2, stop:0.86 %3, stop:1 %4")
            .arg(rgba(colors.highlightFirst, 0.0), colorValue(colors.highlightFirst),
                 colorValue(colors.highlightSecond), rgba(colors.highlightSecond, 0.0)));

    const auto number = [&result](const char* token, int value) {
        result.replace(QLatin1String(token), QString::number(value));
    };
    number("@BORDER_WIDTH@", metrics.borderWidth);
    number("@ACCENT_BORDER_WIDTH@", metrics.accentBorderWidth);
    number("@SPACING_COMPACT@", metrics.spacingCompact);
    number("@SPACING_XSMALL@", metrics.spacingXSmall);
    number("@SPACING_MEDIUM@", metrics.spacingMedium);
    number("@CONTROL_HEIGHT@", metrics.controlHeight);
    number("@COMPACT_HEIGHT@", metrics.control.compactHeight);
    number("@TITLE_BAR_HEIGHT@", metrics.chrome.titleBarHeight);
    number("@TAB_BOTTOM_PADDING@", metrics.accentBorderWidth - metrics.borderWidth);
    number("@AUTO_HIDE_TAB_ROW_CONTENT_HEIGHT@", qMax(0, metrics.chrome.titleBarHeight - 2 * metrics.accentBorderWidth));
    number("@ICON_EXTENT@", metrics.iconExtent);
    number("@SMALL_ICON_EXTENT@", metrics.control.smallIconExtent);
    number("@CLOSE_BUTTON_EXTENT@", metrics.iconExtent + metrics.spacingCompact);
    number("@SPLITTER_EXTENT@", metrics.control.splitterExtent);
    number("@SPLITTER_LINE_INSET@", (metrics.control.splitterExtent - metrics.borderWidth) / 2);
    result.replace(QStringLiteral("@TAB_FONT@"), FontManager::instance().styleSheet(snapshot_, FontRole::Body));
    return result;
}

QString QtAdsThemeAdapter::composeApplicationStyleSheet(QString applicationStyleSheet) const
{
    const QString marker = styleSheetMarker();
    Q_ASSERT_X(applicationStyleSheet.count(marker) == 1,
               "QtAdsThemeAdapter::composeApplicationStyleSheet",
               "Application stylesheet must contain exactly one QtADS theme marker");
    applicationStyleSheet.replace(marker, styleSheet());
    return applicationStyleSheet;
}

void QtAdsThemeAdapter::applyIcons(ThemeAssetResolver& resolver,
                                   const ThemeSnapshotPtr& snapshot)
{
    auto& iconProvider = ads::CDockManager::iconProvider();
    iconProvider.registerCustomIcon(
        ads::DockAreaCloseIcon,
        resolver.resolveIcon(
            snapshot, QString::fromLatin1(ThemeAssetIds::DockClose)).icon);
    iconProvider.registerCustomIcon(
        ads::TabCloseIcon,
        resolver.resolveIcon(
            snapshot, QString::fromLatin1(ThemeAssetIds::DockClose)).icon);
    iconProvider.registerCustomIcon(
        ads::DockAreaMenuIcon,
        resolver.resolveIcon(
            snapshot, QString::fromLatin1(ThemeAssetIds::NavigationChevronDown)).icon);
}

ads::CDockManager* QtAdsThemeAdapter::createDockManager(QWidget* parent) const
{
    auto* dockManager = new ads::CDockManager(parent);
    dockManager->setStyleSheet(QStringLiteral(""));
    return dockManager;
}

}
