#pragma once

#include "ThemeSnapshot.h"

#include <QPalette>
#include <QIcon>
#include <QMargins>
#include <QRect>
#include <QString>
#include <QVariant>

class QWidget;
class QPainter;
class QComboBox;
class QFontMetrics;
class QStyleOptionMenuItem;
class QStyleOptionToolButton;
class QStyleOptionViewItem;

namespace harken::studio {

class ThemeAssetResolver;
struct ControlVisual;

enum class PopupIconColumn { Reserved, Automatic };

class QtControlSkin
{
public:
    static constexpr int LineEditTextMargin = 2;

    struct TableHandleLayout {
        QRect handle;
        QRect content;
    };

    explicit QtControlSkin(ThemeSnapshotPtr snapshot,
                           ThemeAssetResolver* assetResolver = nullptr);
    static QtControlSkin current();

    QPalette applicationPalette() const;
    QString applicationStyleSheet() const;
    int fieldHeight() const;
    int toolBarControlHeight() const;
    QMargins fieldTextMargins() const;
    QIcon toolBarIcon(const QStyleOptionToolButton& option, qreal devicePixelRatio) const;
    static QIcon iconButtonIcon(const QIcon& icon);
    static void setPopupIconColumn(QWidget* widget, PopupIconColumn mode);
    static void setPopupCurrentItemChecked(QComboBox* combo, bool checked);
    static void applyPopupStyle(QComboBox* combo);
    int popupRowHeight(const QFontMetrics& fontMetrics) const;
    QSize popupItemSize(const QStyleOptionMenuItem& item, const QSize& contentsSize,
                        const QWidget* widget) const;
    void paintPopupItem(QPainter& painter, const QStyleOptionMenuItem& item,
                        const QWidget* widget, Qt::Alignment alignment = Qt::AlignLeft) const;
    static void setSemanticProperty(QWidget* widget, const char* name,
                                    const QVariant& value);
    static void paintFieldFrame(QPainter& painter, const QWidget* widget);
    int tableResizeGripWidth(const QWidget* widget) const;
    TableHandleLayout tableHandleLayout(const QRect& rect, const QWidget* widget,
                                       bool hasHandle = true) const;
    void paintDragHandle(QPainter& painter, const QRect& rect, bool enabled = true) const;
    void paintTableCellSelection(QPainter& painter, const QRect& rect) const;

    static QString colorSwatchStyle(const QColor& color);
    QColor customValueTextColor(const QStyleOptionViewItem& item, const ControlVisual& visual) const;
    QString collapsibleIndicatorStyle(const QColor& color, int alpha,
                                      bool rail) const;
    QString collapsibleHeaderStyle(const QColor& indicator, bool custom, int level,
                                   bool topSeparator, QColor background, const QColor& backgroundTint) const;
    static QString rgba(const QColor& color, int alpha);

private:
    const ThemeColors& colors() const { return snapshot_->ui.colors; }
    const ThemeMetrics& metrics() const { return snapshot_->ui.metrics; }

    QString accent() const { return colors().activated.name(QColor::HexArgb); }
    QString workspaceBackground() const { return colors().workspaceBackground.name(QColor::HexArgb); }
    QString componentBackground() const { return colors().componentBackground.name(QColor::HexArgb); }
    QString popupBackground() const { return colors().popupBackground.name(QColor::HexArgb); }
    QString borderLayout() const { return colors().borderLayout.name(QColor::HexArgb); }
    QString componentBorder() const { return colors().componentBorder.name(QColor::HexArgb); }
    QString textPrimary() const { return colors().textPrimary.name(QColor::HexArgb); }
    QString textSecondary() const { return colors().textSecondary.name(QColor::HexArgb); }
    QString textDisabled() const { return colors().textDisabled.name(QColor::HexArgb); }

    ThemeSnapshotPtr snapshot_;
    ThemeAssetResolver* assetResolver_ = nullptr;
};

}
