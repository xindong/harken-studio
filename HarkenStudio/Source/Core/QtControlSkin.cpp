
#include "QtControlSkin.h"

#include "FontManager.h"
#include "HighlightLine.h"
#include "ThemeManager.h"
#include "ThemeAssetCatalog.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QBuffer>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFontMetrics>
#include <QIconEngine>
#include <QMenu>
#include <QPainter>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QStyleOptionMenuItem>
#include <QStyleOptionToolButton>
#include <QTemporaryDir>
#include <QWidget>
#include <QtGlobal>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <typeinfo>
#include <utility>

namespace {

int popupTextMargin(const QStyleOptionMenuItem& item, const QWidget* widget,
                    const harken::studio::ThemeMetrics& metrics)
{
    QVariant mode;
    for (auto* owner = widget; owner && !mode.isValid(); owner = owner->parentWidget())
        mode = owner->property("popupIconColumn");
    const bool reserved = mode.isValid()
        ? mode.toInt() == static_cast<int>(harken::studio::PopupIconColumn::Reserved)
        : qobject_cast<const QMenu*>(widget) != nullptr;
    return reserved || item.menuHasCheckableItems
        ? qMax(metrics.popup.iconColumnWidth, item.maxIconWidth) : metrics.control.textPaddingX;
}

int popupCheckColumnWidth(const QStyleOptionMenuItem& item, const QWidget* widget,
                          const harken::studio::ThemeMetrics& metrics)
{
    return qobject_cast<const QMenu*>(widget) && item.menuHasCheckableItems && item.maxIconWidth > 0
        ? metrics.popup.iconColumnWidth : 0;
}

class PopupItemDelegate final : public QStyledItemDelegate
{
public:
    explicit PopupItemDelegate(QComboBox* combo) : QStyledItemDelegate(combo), combo_(combo) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        const QVariant alignment = index.data(Qt::TextAlignmentRole);
        harken::studio::QtControlSkin::current().paintPopupItem(*painter, menuOption(option, index), combo_,
            alignment.isValid() ? Qt::Alignment(alignment.toInt()) : Qt::AlignLeft);
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const auto menu = menuOption(option, index);
        const QSize contents = menu.fontMetrics.size(Qt::TextSingleLine | Qt::TextShowMnemonic,
                                                     menu.text);
        return harken::studio::QtControlSkin::current().popupItemSize(menu, contents, combo_);
    }

private:
    QStyleOptionMenuItem menuOption(const QStyleOptionViewItem& option,
                                   const QModelIndex& index) const
    {
        QStyleOptionViewItem item = option;
        initStyleOption(&item, index);
        QStyleOptionMenuItem menu;
        menu.rect = item.rect;
        menu.state = item.state;
        menu.direction = item.direction;
        menu.palette = item.palette;
        menu.font = item.font;
        menu.fontMetrics = item.fontMetrics;
        menu.menuItemType = QStyleOptionMenuItem::Normal;
        menu.icon = item.icon;
        menu.maxIconWidth = item.icon.isNull() ? 0 : combo_->iconSize().width();
        const bool checkCurrent = combo_->property("popupCurrentItemChecked").toBool();
        const bool checkable = item.features.testFlag(QStyleOptionViewItem::HasCheckIndicator);
        menu.menuHasCheckableItems = checkCurrent
            || combo_->property("popupHasCheckableItems").toBool();
        menu.checkType = checkable ? QStyleOptionMenuItem::NonExclusive
            : checkCurrent ? QStyleOptionMenuItem::Exclusive : QStyleOptionMenuItem::NotCheckable;
        menu.checked = checkable ? item.checkState == Qt::Checked
            : checkCurrent && index == combo_->model()->index(
                combo_->currentIndex(), combo_->modelColumn(), combo_->rootModelIndex());
        menu.text = item.text.replace(QLatin1Char('&'), QStringLiteral("&&"));
        return menu;
    }

    QComboBox* combo_;
};

class IconButtonEngine final : public QIconEngine
{
public:
    explicit IconButtonEngine(QIcon icon) : icon_(std::move(icon)) {}
    QIconEngine* clone() const override { return new IconButtonEngine(icon_); }
    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        icon_.paint(painter, rect, Qt::AlignCenter, neutralMode(mode), state);
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return icon_.pixmap(size, neutralMode(mode), state);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        return icon_.pixmap(size, scale, neutralMode(mode), state);
    }
    QSize actualSize(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return icon_.actualSize(size, neutralMode(mode), state);
    }

private:
    static QIcon::Mode neutralMode(QIcon::Mode mode)
    {
        return mode == QIcon::Active ? QIcon::Normal : mode;
    }
    QIcon icon_;
};

qreal relativeLuminance(const QColor& color)
{
    const auto linear = [](qreal channel) {
        return channel <= 0.04045
            ? channel / 12.92
            : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

QColor contrastTextColor(const QColor& background)
{
    return relativeLuminance(background) > 0.179 ? Qt::black : Qt::white;
}

QColor blendRgb(const QColor& base, const QColor& tint, qreal amount)
{
    return QColor(qRound(std::lerp(base.red(), tint.red(), amount)),
                  qRound(std::lerp(base.green(), tint.green(), amount)),
                  qRound(std::lerp(base.blue(), tint.blue(), amount)));
}

QString styleSheetImagePath(const harken::studio::ThemeImageResource& resource)
{
    static QTemporaryDir directory(
        QDir::tempPath() + QStringLiteral("/harken-theme-icons-XXXXXX"));
    if (!directory.isValid())
        return {};
    QByteArray bytes = resource.svgData;
    const bool svg = !bytes.isEmpty();
    if (!svg) {
        QBuffer buffer(&bytes);
        if (!buffer.open(QIODevice::WriteOnly)
            || !resource.image.save(&buffer, "PNG"))
            return {};
    }
    const QString name = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    const QString path = directory.filePath(
        name + (svg ? QStringLiteral(".svg") : QStringLiteral("@2x.png")));
    if (!QFile::exists(path)) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            return {};
    }
    return path;
}

}

namespace harken::studio {

QtControlSkin::QtControlSkin(ThemeSnapshotPtr snapshot,
                             ThemeAssetResolver* assetResolver)
    : snapshot_(std::move(snapshot))
    , assetResolver_(assetResolver)
{
}

QtControlSkin QtControlSkin::current()
{
    auto& manager = ThemeManager::instance();
    return QtControlSkin(manager.snapshot(), &manager.assetResolver());
}

QIcon QtControlSkin::iconButtonIcon(const QIcon& icon)
{
    return icon.isNull() ? icon : QIcon(new IconButtonEngine(icon));
}

void QtControlSkin::setPopupIconColumn(QWidget* widget, PopupIconColumn mode)
{
    setSemanticProperty(widget, "popupIconColumn", static_cast<int>(mode));
    widget->updateGeometry();
}

void QtControlSkin::setPopupCurrentItemChecked(QComboBox* combo, bool checked)
{
    setSemanticProperty(combo, "popupCurrentItemChecked", checked);
    combo->view()->doItemsLayout();
}

void QtControlSkin::applyPopupStyle(QComboBox* combo)
{
    const QByteArray name = combo->itemDelegate()->metaObject()->className();
    if (name == "QComboBoxDelegate" || name == "QComboMenuDelegate"
        || typeid(*combo->itemDelegate()) == typeid(QStyledItemDelegate))
        combo->setItemDelegate(new PopupItemDelegate(combo));
}

int QtControlSkin::popupRowHeight(const QFontMetrics& fontMetrics) const
{
    return std::max({fontMetrics.height(), metrics().iconExtent, metrics().iconExtent})
        + 2 * metrics().popup.rowPadding;
}

QSize QtControlSkin::popupItemSize(const QStyleOptionMenuItem& item,
                                 const QSize& contentsSize, const QWidget* widget) const
{
    const int spacing = item.text.contains(QLatin1Char('\t')) ? metrics().popup.shortcutSpacing : 0;
    const int margin = popupTextMargin(item, widget, metrics());
    const int trailingMargin = item.menuItemType == QStyleOptionMenuItem::SubMenu
        ? qMax(margin, metrics().iconExtent + metrics().spacingXSmall) : margin;
    const int contentWidth = qobject_cast<const QMenu*>(widget)
        ? qMax(metrics().popup.minimumWidth, contentsSize.width() + spacing) : contentsSize.width() + spacing;
    return QSize(contentWidth + margin + popupCheckColumnWidth(item, widget, metrics()) + trailingMargin,
                 popupRowHeight(item.fontMetrics));
}

void QtControlSkin::paintPopupItem(QPainter& painter, const QStyleOptionMenuItem& item,
                                  const QWidget* widget, Qt::Alignment alignment) const
{
    const QStyle* style = widget ? widget->style() : QApplication::style();
    painter.save();
    const bool enabled = item.state & QStyle::State_Enabled;
    const bool selected = enabled && (item.state & QStyle::State_Selected);
    if (selected)
        painter.fillRect(item.rect, item.palette.brush(QPalette::Highlight));
    const QColor textColor = item.palette.color(
        enabled ? QPalette::Active : QPalette::Disabled,
        selected ? QPalette::HighlightedText : QPalette::ButtonText);
    painter.setFont(item.font);
    painter.setPen(textColor);

    const int margin = popupTextMargin(item, widget, metrics());
    const int checkColumnWidth = popupCheckColumnWidth(item, widget, metrics());
    const int trailingMargin = item.menuItemType == QStyleOptionMenuItem::SubMenu
        ? qMax(margin, metrics().iconExtent + metrics().spacingXSmall) : margin;
    QRect textRect = item.rect.adjusted(margin + checkColumnWidth, 0, -trailingMargin, 0);
    const QStringView text(item.text);
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    const int textFlags = Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic;
    if (tab >= 0) {
        const QString shortcut = text.mid(tab + 1).toString();
        const int shortcutWidth = qMax(item.reservedShortcutWidth,
                                       painter.fontMetrics().horizontalAdvance(shortcut));
        QRect shortcutRect = textRect;
        shortcutRect.setLeft(shortcutRect.right() - shortcutWidth + 1);
        painter.drawText(QStyle::visualRect(item.direction, item.rect, shortcutRect),
                         textFlags | QStyle::visualAlignment(item.direction, Qt::AlignRight),
                         shortcut);
        textRect.setRight(shortcutRect.left() - metrics().popup.shortcutSpacing - 1);
    }
    painter.drawText(QStyle::visualRect(item.direction, item.rect, textRect),
                     textFlags | QStyle::visualAlignment(item.direction, alignment),
                     text.left(tab >= 0 ? tab : text.size()).toString());

    if (margin >= metrics().popup.iconColumnWidth && !item.icon.isNull()) {
        const int extent = qMin(metrics().iconExtent, item.rect.height());
        const QRect iconRect(item.rect.left() + checkColumnWidth, item.rect.top(), margin, item.rect.height());
        const auto state = item.checked ? QIcon::On : QIcon::Off;
        QPixmap glyph = item.icon.pixmap(QSize(extent, extent),
            painter.device()->devicePixelRatioF(), QIcon::Normal, state);
        if (!glyph.isNull()) {
            if (!widget || !widget->property("colorSwatchMenu").toBool()) {
                QPainter tint(&glyph);
                tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
                tint.fillRect(glyph.rect(), textColor);
            }
            painter.drawPixmap(QStyle::visualRect(item.direction, item.rect,
                QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter,
                                    glyph.deviceIndependentSize().toSize(), iconRect)), glyph);
        }
    }
    if (margin >= metrics().popup.iconColumnWidth && (checkColumnWidth > 0 || item.icon.isNull())
        && item.checkType != QStyleOptionMenuItem::NotCheckable && item.checked) {
        QStyleOptionMenuItem check = item;
        check.rect = QStyle::visualRect(item.direction, item.rect,
            QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, QSize(metrics().control.smallIconExtent, metrics().control.smallIconExtent),
                                QRect(item.rect.topLeft(), QSize(checkColumnWidth > 0 ? checkColumnWidth : margin,
                                                               item.rect.height()))));
        check.state |= QStyle::State_On;
        check.palette.setColor(QPalette::Text, textColor);
        check.palette.setColor(QPalette::HighlightedText, textColor);
        style->drawPrimitive(QStyle::PE_IndicatorMenuCheckMark, &check, &painter, widget);
    }

    if (item.menuItemType == QStyleOptionMenuItem::SubMenu) {
        const int extent = metrics().iconExtent;
        QStyleOptionMenuItem arrow = item;
        arrow.rect = QStyle::visualRect(item.direction, item.rect,
            QStyle::alignedRect(Qt::LeftToRight, Qt::AlignRight | Qt::AlignVCenter,
                                QSize(extent, extent), item.rect));
        style->drawPrimitive(item.direction == Qt::RightToLeft
            ? QStyle::PE_IndicatorArrowLeft : QStyle::PE_IndicatorArrowRight,
            &arrow, &painter, widget);
    }
    painter.restore();
}

int QtControlSkin::fieldHeight() const
{
    const QFont font = FontManager::instance().getFont(snapshot_, FontRole::Body);
    return std::max({metrics().layout.fieldHeight,
                     metrics().control.smallIconExtent + metrics().borderWidth * 2,
                     QFontMetrics(font).height() + metrics().borderWidth * 2});
}

int QtControlSkin::toolBarControlHeight() const
{
    const auto& layout = metrics().layout;
    return std::max({layout.fieldHeight + layout.controlGap, fieldHeight(), metrics().iconExtent});
}

QMargins QtControlSkin::fieldTextMargins() const
{
    const QFont font = FontManager::instance().getFont(snapshot_, FontRole::Body);
    const int vertical = std::max(0, (fieldHeight() - QFontMetrics(font).height()) / 2 - metrics().borderWidth);
    return QMargins(metrics().control.textPaddingX, vertical, metrics().control.textPaddingX, vertical);
}

QIcon QtControlSkin::toolBarIcon(const QStyleOptionToolButton& option, qreal devicePixelRatio) const
{
    const auto state = option.state & QStyle::State_On ? QIcon::On : QIcon::Off;
    QPixmap glyph = option.icon.pixmap(option.iconSize, devicePixelRatio, QIcon::Normal, state);
    if (glyph.isNull())
        return {};
    const QColor normal = (option.state & QStyle::State_On) ? colors().activatedText : colors().textPrimary;
    const QColor color = option.state & QStyle::State_Enabled ? normal : colors().disabled(normal);
    QPainter painter(&glyph);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(glyph.rect(), color);
    painter.end();
    QIcon icon;
    for (const auto mode : {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled})
        icon.addPixmap(glyph, mode, state);
    return icon;
}

QPalette QtControlSkin::applicationPalette() const
{
    const auto& p = snapshot_->qtPalette;
    QPalette palette;
    const std::pair<QPalette::ColorRole, QColor> roles[] = {
        {QPalette::Window, p.window}, {QPalette::WindowText, p.windowText},
        {QPalette::Base, p.base}, {QPalette::AlternateBase, p.alternateBase},
        {QPalette::ToolTipBase, p.toolTipBase}, {QPalette::ToolTipText, p.toolTipText},
        {QPalette::Text, p.text}, {QPalette::PlaceholderText, p.placeholderText},
        {QPalette::Button, p.button}, {QPalette::ButtonText, p.buttonText},
        {QPalette::BrightText, p.brightText}, {QPalette::Link, p.link},
        {QPalette::Accent, p.accent}, {QPalette::Highlight, p.highlight},
        {QPalette::HighlightedText, p.highlightedText}, {QPalette::Light, p.light},
        {QPalette::Dark, p.dark}, {QPalette::Mid, p.mid},
    };
    for (const auto& [role, color] : roles) {
        palette.setColor(role, color);
        palette.setColor(QPalette::Disabled, role, colors().disabled(color));
    }
    return palette;
}

bool QtControlSkin::isUnavailable(const QWidget* widget)
{
    return !widget->isEnabled() || widget->property("dimmed").toBool();
}

void QtControlSkin::setSemanticProperty(QWidget* widget, const char* name,
                                        const QVariant& value)
{
    if (!widget || widget->property(name) == value)
        return;
    widget->setProperty(name, value);
    if (widget->style())
    {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
    }
    widget->update();
}

int QtControlSkin::tableResizeGripWidth(const QWidget* widget) const
{
    return std::max(metrics().table.resizeHandleRadius,
        widget->style()->pixelMetric(QStyle::PM_HeaderGripMargin, nullptr, widget));
}

QtControlSkin::TableHandleLayout QtControlSkin::tableHandleLayout(
    const QRect& rect, const QWidget* widget, bool hasHandle) const
{
    const auto& table = metrics().table;
    const int grip = tableResizeGripWidth(widget);
    const int handle = hasHandle
        ? std::min(table.compactColumnWidth, std::max(0, rect.width() - grip * 2)) : 0;
    const int padding = std::max(table.cellPaddingX, grip);
    return {
        QRect(rect.x() + grip, rect.y(), handle, rect.height()),
        QRect(rect.x() + padding + handle, rect.y() + table.cellPaddingY,
              std::max(0, rect.width() - padding * 2 - handle),
              std::max(0, rect.height() - table.cellPaddingY * 2))};
}

void QtControlSkin::paintDragHandle(QPainter& painter, const QRect& rect, bool enabled) const
{
    if (rect.width() < 6) return;
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(enabled ? colors().textPrimary : colors().disabled(colors().textPrimary));
    const auto center = rect.center();
    for (int x : {-2, 2})
        for (int y : {-4, 0, 4})
            painter.drawEllipse(QPointF(center.x() + x, center.y() + y), 1, 1);
    painter.restore();
}

void QtControlSkin::paintTableCellSelection(QPainter& painter, const QRect& rect) const
{
    painter.fillRect(rect, colors().selectedBackground);
}

void QtControlSkin::paintFieldFrame(QPainter& painter, const QWidget* widget)
{
    QStyleOption option;
    option.initFrom(widget);
    widget->style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, widget);
}

QString QtControlSkin::applicationStyleSheet() const
{
    QFile file(QStringLiteral(":/Resources/styles/dark_theme.qss"));
    if (!file.open(QFile::ReadOnly | QFile::Text))
        return {};

    QTextStream stream(&file);
    QString styleSheet = stream.readAll();
    ThemeAssetResolver builtinAssets;
    if (!assetResolver_)
        builtinAssets.registerSnapshot(snapshot_, {}, {});
    auto& assets = assetResolver_ ? *assetResolver_ : builtinAssets;
    const auto imagePath = [&](const char* logicalId, int extent, const QColor& tint) {
        const auto image = assets.resolveImage(
            snapshot_, QString::fromLatin1(logicalId),
            ThemeAssetVariant{QSize(extent, extent), 2.0, 0, tint});
        return image.ok() ? styleSheetImagePath(*image.resource) : QString();
    };
    const auto& palette = snapshot_->qtPalette;
    const auto replace = [&styleSheet](const QString& token, const QString& value) {
        if (!value.isEmpty())
            styleSheet.replace(token, value);
    };
    replace(QStringLiteral("@chevronDown@"),
            imagePath(ThemeAssetIds::NavigationChevronDown,
                      metrics().control.smallIconExtent, colors().textPrimary));
    replace(QStringLiteral("@chevronDownDisabled@"),
            imagePath(ThemeAssetIds::NavigationChevronDown,
                      metrics().control.smallIconExtent, colors().disabled(colors().textPrimary)));
    replace(QStringLiteral("@checkboxChecked@"),
            imagePath(ThemeAssetIds::CheckboxChecked, metrics().control.checkboxMarkExtent, colors().textPrimary));
    replace(QStringLiteral("@checkboxCheckedDisabled@"),
            imagePath(ThemeAssetIds::CheckboxChecked, metrics().control.checkboxMarkExtent, colors().disabled(colors().textPrimary)));
    replace(QStringLiteral("@checkboxIndeterminate@"),
            imagePath(ThemeAssetIds::CheckboxIndeterminate, metrics().control.smallIconExtent, colors().textPrimary));
    replace(QStringLiteral("@checkboxIndeterminateDisabled@"),
            imagePath(ThemeAssetIds::CheckboxIndeterminate, metrics().control.smallIconExtent, colors().disabled(colors().textPrimary)));
    const auto color = [](const QColor& value) {
        return value.name(QColor::HexArgb);
    };
    const auto colorToken = [&](const QString& name, const QColor& value) {
        replace(QStringLiteral("@disabled:") + name + QLatin1Char('@'), color(colors().disabled(value)));
        replace(QLatin1Char('@') + name + QLatin1Char('@'), color(value));
    };

    const auto soft = [](const QColor& value) { return rgba(value, ThemeSoftTintAlpha); };

    colorToken(QStringLiteral("activated"), colors().activated);
    colorToken(QStringLiteral("activatedText"), colors().activatedText);
    colorToken(QStringLiteral("workspaceBackground"), colors().workspaceBackground);
    colorToken(QStringLiteral("inputBackground"), colors().inputBackground);
    colorToken(QStringLiteral("popupBackground"), colors().popupBackground);
    colorToken(QStringLiteral("hoverOverlay"), colors().hoverOverlay);
    colorToken(QStringLiteral("selectedBackground"), colors().selectedBackground);
    colorToken(QStringLiteral("dropTargetOverlay"), colors().dropTargetOverlay);
    colorToken(QStringLiteral("panelBackground"), colors().panelBackground);
    colorToken(QStringLiteral("toolbarBackground"), colors().toolbarBackground);
    colorToken(QStringLiteral("contentBackground"), colors().contentBackground);
    colorToken(QStringLiteral("fieldsBackground"), colors().fieldsBackground);
    colorToken(QStringLiteral("timelineBorder"), snapshot_->domains.timeline.border);
    colorToken(QStringLiteral("timelineShellBackground"), snapshot_->domains.timeline.rulerBackground);
    colorToken(QStringLiteral("shellHeaderBackground"), colors().shellHeaderBackground);
    colorToken(QStringLiteral("shellFooterBackground"), colors().shellFooterBackground);
    colorToken(QStringLiteral("primaryHeaderBackground"), colors().primaryHeaderBackground);
    colorToken(QStringLiteral("secondaryHeaderBackground"), colors().secondaryHeaderBackground);
    colorToken(QStringLiteral("tableShellBackground"), colors().tableShellBackground);
    colorToken(QStringLiteral("tableContentBackground"), colors().tableContentBackground);
    colorToken(QStringLiteral("tableBorder"), colors().tableBorder);
    colorToken(QStringLiteral("borderPanel"), colors().borderPanel);
    colorToken(QStringLiteral("borderZone"), colors().borderZone);
    colorToken(QStringLiteral("inputBorder"), colors().inputBorder);
    colorToken(QStringLiteral("textPrimary"), colors().textPrimary);
    colorToken(QStringLiteral("textSecondary"), colors().textSecondary);
    colorToken(QStringLiteral("textTitle"), colors().textTitle);
    colorToken(QStringLiteral("sliderTrack"), colors().sliderTrack);
    colorToken(QStringLiteral("scrollbarThumb"), colors().scrollbarThumb);
    colorToken(QStringLiteral("scrollbarTrack"), colors().scrollbarTrack);
    colorToken(QStringLiteral("sliderFillStart"), colors().sliderFillStart);
    colorToken(QStringLiteral("sliderFill"), colors().sliderFill);
    colorToken(QStringLiteral("sliderThumb"), colors().sliderThumb);
    colorToken(QStringLiteral("buttonBackground"), colors().buttonBackground);
    colorToken(QStringLiteral("buttonBorder"), colors().buttonBorder);
    colorToken(QStringLiteral("toolbarControlBackground"), colors().toolbarControlBackground);
    colorToken(QStringLiteral("toolbarControlBorder"), colors().toolbarControlBorder);
    colorToken(QStringLiteral("dropdownBackground"), colors().dropdownBackground);
    colorToken(QStringLiteral("dropdownBorder"), colors().dropdownBorder);
    const bool hasLegacySwitchColor = colors().switchTargetBackground.isValid();
    colorToken(QStringLiteral("switchTargetBackground"), hasLegacySwitchColor
                   ? colors().switchTargetBackground : colors().selectedBackground);
    colorToken(QStringLiteral("switchTargetText"), hasLegacySwitchColor
                   ? colors().activatedText : colors().textPrimary);
    colorToken(QStringLiteral("success"), colors().success);
    replace(QStringLiteral("@toolPlaySoft@"), soft(colors().toolPlay));
    colorToken(QStringLiteral("warning"), colors().warning);
    colorToken(QStringLiteral("toolRemote"), colors().toolRemote);
    replace(QStringLiteral("@warningSoft@"), soft(colors().warning));
    colorToken(QStringLiteral("error"), colors().error);
    colorToken(QStringLiteral("stop"), colors().stop);
    colorToken(QStringLiteral("toolCapture"), colors().toolCapture);
    colorToken(QStringLiteral("errorText"), contrastTextColor(colors().error));
    colorToken(QStringLiteral("shellCloseHover"), colors().shellCloseHover);
    colorToken(QStringLiteral("shellClosePressed"), colors().shellClosePressed);
    replace(QStringLiteral("@shellCloseText@"),
            color(contrastTextColor(colors().shellClosePressed)));
    colorToken(QStringLiteral("alternateBase"), palette.alternateBase);
    colorToken(QStringLiteral("nodeContentLabel"), snapshot_->domains.nodeGraphNode.contentLabel);
    colorToken(QStringLiteral("nodeContentValue"), snapshot_->domains.nodeGraphNode.contentValue);
    colorToken(QStringLiteral("logDebug"), snapshot_->domains.log.debug);
    colorToken(QStringLiteral("logInfo"), snapshot_->domains.log.info);
    colorToken(QStringLiteral("logWarning"), snapshot_->domains.log.warning);
    colorToken(QStringLiteral("logError"), snapshot_->domains.log.error);
    colorToken(QStringLiteral("logCritical"), snapshot_->domains.log.critical);
    colorToken(QStringLiteral("aiBrandAccent"), snapshot_->domains.ai.brandAccent);
    replace(QStringLiteral("@aiBrandAccentSoft@"), soft(snapshot_->domains.ai.brandAccent));
    replace(QStringLiteral("@borderWidth@"), QString::number(metrics().borderWidth));
    replace(QStringLiteral("@accentBorderWidth@"), QString::number(metrics().accentBorderWidth));
    replace(QStringLiteral("@radiusCompact@"), QString::number(metrics().radiusCompact));
    replace(QStringLiteral("@controlHeight@"), QString::number(metrics().controlHeight));
    replace(QStringLiteral("@smallIconExtent@"), QString::number(metrics().control.smallIconExtent));
    replace(QStringLiteral("@iconExtent@"), QString::number(metrics().iconExtent));
    replace(QStringLiteral("@scrollbarExtent@"), QString::number(metrics().control.scrollbarExtent));
    replace(QStringLiteral("@canvasScrollbarExtent@"), QString::number(metrics().control.canvasScrollbarExtent));
    replace(QStringLiteral("@sliderHandleExtent@"), QString::number(metrics().control.sliderHandleExtent));
    replace(QStringLiteral("@sliderGrooveThickness@"), QString::number(metrics().control.sliderGrooveThickness));
    replace(QStringLiteral("@sliderHandleOverhang@"), QString::number((metrics().control.sliderHandleExtent - metrics().control.sliderGrooveThickness) / 2));
    replace(QStringLiteral("@startupProgressHeight@"), QString::number(metrics().startup.progressHeight));
    replace(QStringLiteral("@scrollbarMinimumLength@"), QString::number(metrics().control.scrollbarMinimumLength));
    replace(QStringLiteral("@splitterExtent@"), QString::number(metrics().control.splitterExtent));
    replace(QStringLiteral("@splitterLineInset@"),
            QString::number((metrics().control.splitterExtent - metrics().borderWidth) / 2));
    replace(QStringLiteral("@highlightLineStops@"),
            highlightLineStyleStops(colors().highlightFirst, colors().highlightSecond));
    replace(QStringLiteral("@compactSliderHeight@"), QString::number(metrics().parameter.compactSliderHeight));
    replace(QStringLiteral("@compactSliderHandleWidth@"), QString::number(metrics().parameter.compactSliderHandleWidth));
    replace(QStringLiteral("@buttonMinimumWidth@"), QString::number(metrics().control.buttonMinimumWidth));
    replace(QStringLiteral("@cardMinimumWidth@"), QString::number(metrics().card.minimumWidth));
    replace(QStringLiteral("@cardMinimumHeight@"), QString::number(metrics().card.minimumHeight));
    replace(QStringLiteral("@radiusSmall@"), QString::number(metrics().radiusSmall));
    replace(QStringLiteral("@radiusMedium@"), QString::number(metrics().radiusMedium));
    replace(QStringLiteral("@radiusLarge@"), QString::number(metrics().radiusLarge));
    replace(QStringLiteral("@popupPaddingY@"), QString::number(metrics().popup.rowPadding));
    replace(QStringLiteral("@fieldHeight@"), QString::number(fieldHeight()));
    replace(QStringLiteral("@toolBarControlHeight@"), QString::number(toolBarControlHeight()));
    const auto& layout = metrics().layout;
    replace(QStringLiteral("@panelPadding@"), QString::number(layout.panelPadding));
    replace(QStringLiteral("@sectionGap@"), QString::number(layout.sectionGap));
    replace(QStringLiteral("@tightGap@"), QString::number(layout.tightGap));
    replace(QStringLiteral("@sectionHeaderHeight@"), QString::number(layout.sectionHeaderHeight));
    replace(QStringLiteral("@textPadding@"), QString::number(metrics().control.textPaddingX));
    replace(QStringLiteral("@rowInset@"), QString::number(metrics().layout.rowInset));
    replace(QStringLiteral("@controlGap@"), QString::number(metrics().layout.controlGap));
    replace(QStringLiteral("@fieldContentHeight@"), QString::number(fieldHeight() - metrics().borderWidth * 2));
    replace(QStringLiteral("@singleLineContentHeight@"), QString::number(std::max(0, fieldHeight() - metrics().borderWidth * 3)));
    const QMargins fieldMargins = fieldTextMargins();
    replace(QStringLiteral("@fieldTextPaddingX@"), QString::number(fieldMargins.left()));
    replace(QStringLiteral("@fieldTextPaddingY@"), QString::number(fieldMargins.top()));
    replace(QStringLiteral("@lineEditPaddingX@"),
            QString::number(std::max(0, fieldMargins.left() - harken::studio::QtControlSkin::LineEditTextMargin)));
    replace(QStringLiteral("@tableCellPaddingX@"), QString::number(metrics().table.cellPaddingX));
    replace(QStringLiteral("@tableCellPaddingY@"), QString::number(metrics().table.cellPaddingY));
    const auto& parameterMetrics = metrics().parameter;
    replace(QStringLiteral("@parameterSliderHandleThickness@"),
            QString::number(parameterMetrics.sliderHandleThickness));
    replace(QStringLiteral("@parameterSliderHandleLength@"),
            QString::number(parameterMetrics.sliderHandleLength));
    replace(QStringLiteral("@parameterSliderHandleOverhang@"),
            QString::number((parameterMetrics.sliderHandleLength
                             - metrics().control.sliderGrooveThickness) / 2));
    const auto& fonts = FontManager::instance();
    replace(QStringLiteral("@bodyFont@"), fonts.styleSheet(snapshot_, FontRole::Body));
    replace(QStringLiteral("@captionFont@"), fonts.styleSheet(snapshot_, FontRole::Caption));
    replace(QStringLiteral("@titleFont@"), fonts.styleSheet(snapshot_, FontRole::Title));
    replace(QStringLiteral("@regularWeight@"), QString::number(fonts.getFont(snapshot_, FontRole::Body).weight()));
    replace(QStringLiteral("@emphasisWeight@"), QString::number(fonts.getFont(snapshot_, FontRole::Body, FontEmphasis::Strong).weight()));
    return styleSheet;
}

QString QtControlSkin::colorSwatchStyle(const QColor& color)
{
    const QColor foreground = contrastTextColor(color);
    return QStringLiteral("QPushButton { background-color: %1; color: %2; }")
        .arg(color.name(QColor::HexArgb), foreground.name(QColor::HexArgb));
}

QColor QtControlSkin::customValueTextColor(const QStyleOptionViewItem& item, const ControlVisual& visual) const
{
    const auto shown = [&](const QColor& color) {
        return item.state & QStyle::State_Enabled ? color : colors().disabled(color);
    };
    QColor background = item.palette.color(QPalette::Base);
    QColor surface = visual.background;
    if (!surface.isValid()) {
        if (item.state & QStyle::State_Selected) surface = item.palette.color(QPalette::Highlight);
        else if (item.backgroundBrush.style() != Qt::NoBrush) surface = item.backgroundBrush.color();
        else if (item.features & QStyleOptionViewItem::Alternate) surface = item.palette.color(QPalette::AlternateBase);
    }
    if (surface.isValid()) background = blendRgb(background, surface, surface.alphaF());
    if (visual.backgroundOverlay.isValid())
        background = blendRgb(background, visual.backgroundOverlay, visual.backgroundOverlay.alphaF());
    const qreal backgroundLevel = relativeLuminance(background) + 0.05;
    const auto readable = [backgroundLevel](const QColor& color) {
        const qreal level = relativeLuminance(color) + 0.05;
        return std::max(level, backgroundLevel) >= 4.5 * std::min(level, backgroundLevel);
    };
    const QColor preferred = colors().marked;
    const QColor visible = blendRgb(background, preferred, preferred.alphaF());
    if (readable(visible)) return shown(preferred);
    const QColor target = contrastTextColor(background);
    for (int step = 1; step < 8; ++step) {
        const QColor adjusted = blendRgb(visible, target, step / 8.0);
        if (readable(adjusted)) return shown(adjusted);
    }
    return shown(target);
}

QString QtControlSkin::collapsibleIndicatorStyle(const QColor& color, int alpha,
                                                  bool rail) const
{
    return QStringLiteral("background-color: %1;%2")
        .arg(rgba(color, alpha), rail ? QStringLiteral(" border: none;")
                                      : QString());
}

QString QtControlSkin::collapsibleHeaderStyle(const QColor& indicator, bool custom, int level,
                                             bool topSeparator, QColor background, const QColor& backgroundTint) const
{
    const QString indicatorColor = indicator.isValid() ? indicator.name(QColor::HexArgb) : accent();

    const QString titleColor = colors().textTitle.name(QColor::HexArgb);
    const QString font = FontManager::instance().styleSheet(snapshot_, FontRole::Body, FontEmphasis::Strong);
    QString border;
    int verticalBorder = 0;
    if (level <= 0)
    {
        border   = QString("border: none; border-bottom: %1px solid %2;")
            .arg(metrics().borderWidth).arg(borderZone());
        verticalBorder = metrics().borderWidth;
        if (custom)
            border += QString(" border-left: %1px solid %2;").arg(metrics().accentBorderWidth).arg(indicatorColor);
        if (topSeparator) {
            border += QStringLiteral(" border-top: %1px solid %2;").arg(metrics().borderWidth).arg(borderZone());
            verticalBorder += metrics().borderWidth;
        }
    }
    else if (level == 1)
    {
        border   = QString("border: none; border-bottom: %1px solid %2;")
            .arg(metrics().borderWidth).arg(borderZone());
        verticalBorder = metrics().borderWidth;
        if (custom)
            border += QString(" border-left: %1px solid %2;").arg(metrics().accentBorderWidth).arg(indicatorColor);
    }
    else
    {
        border   = custom ? QString("border: none; border-left: %1px solid %2;").arg(metrics().accentBorderWidth).arg(indicatorColor)
                          : QStringLiteral("border: none;");
    }
    const QString pad = QString("padding: 0px %1px 0px 0px;").arg(metrics().layout.panelPadding);
    const int contentHeight = std::max(0, metrics().layout.sectionHeaderHeight - verticalBorder);

    const QColor tint = backgroundTint.isValid() ? backgroundTint : level > 0 && custom ? indicator : QColor();
    if (tint.isValid()) {
        const int alpha = background.alpha();
        background = blendRgb(background, tint, (level >= 2 ? 16 : 20) / 255.0);
        background.setAlpha(alpha);
    }

    return QString(R"(
        QToolButton {
            background-color: %1;
            %2
            border-radius: 0px;
            %3
            color: %4;
            text-align: left;
            min-height: %5px;
            max-height: %5px;
        }
        QToolButton:hover {
            background-overlay: %6;
        }
        QToolButton:disabled {
            color: %7;
        }
    )")
        .arg(background.name(QColor::HexArgb))
        .arg(border)
        .arg(font + pad)
        .arg(titleColor)
        .arg(contentHeight)
        .arg(colors().hoverOverlay.name(QColor::HexArgb))
        .arg(colors().disabled(colors().textTitle).name(QColor::HexArgb));
}

QString QtControlSkin::rgba(const QColor& color, int alpha)
{
    const int clampedAlpha = qBound(0, alpha, 255);
    return QString("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(qRound(color.alphaF() * clampedAlpha));
}

}
