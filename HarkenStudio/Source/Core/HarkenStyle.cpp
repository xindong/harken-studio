#include "HarkenStyle.h"

#include "QtControlSkin.h"
#include "ThemeAssetCatalog.h"
#include "ThemeManager.h"
#include "WidgetAppearance.h"

#include <QAbstractSpinBox>
#include <QAbstractItemView>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDynamicPropertyChangeEvent>
#include <QFrame>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QMainWindow>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QStyleOptionRubberBand>
#include <QStyleOptionSlider>
#include <QTabWidget>
#include <QToolBar>
#include <QTreeView>
#include <QTimer>
#include <algorithm>
#include <utility>
#include <QComboBox>
#include <QEvent>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QStyleOption>
#include <QTabBar>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>
#include <QWidget>

namespace harken::studio {

namespace {

QStringList appearanceStates(const QStyleOption* option)
{
    QStringList states;
    if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option))
        states.append(slider->orientation == Qt::Horizontal ? QStringLiteral("horizontal") : QStringLiteral("vertical"));
    if (const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option)) {
        states.append(header->orientation == Qt::Horizontal ? QStringLiteral("horizontal") : QStringLiteral("vertical"));
        if (header->position == QStyleOptionHeader::Beginning) states.append(QStringLiteral("first"));
        if (header->position == QStyleOptionHeader::End) states.append(QStringLiteral("last"));
        if (header->position == QStyleOptionHeader::OnlyOneSection) states.append(QStringLiteral("only-one"));
    }
    if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option)) {
        switch (tab->shape) {
        case QTabBar::RoundedNorth:
        case QTabBar::TriangularNorth:
            states.append(QStringLiteral("top"));
            break;
        case QTabBar::RoundedSouth:
        case QTabBar::TriangularSouth:
            states.append(QStringLiteral("bottom"));
            break;
        case QTabBar::RoundedWest:
        case QTabBar::TriangularWest:
            states.append(QStringLiteral("left"));
            break;
        case QTabBar::RoundedEast:
        case QTabBar::TriangularEast:
            states.append(QStringLiteral("right"));
            break;
        }
    }
    if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option))
        if (item->features & QStyleOptionViewItem::Alternate) states.append(QStringLiteral("alternate"));
    return states;
}

QStyle::State widgetState(const QWidget* widget)
{
    QStyleOption option;
    option.initFrom(widget);
    if (const auto* button = qobject_cast<const QAbstractButton*>(widget)) {
        if (button->isDown()) option.state |= QStyle::State_Sunken;
        if (button->isChecked()) option.state |= QStyle::State_On;
    }
    return option.state;
}

std::array<QSizeF, 4> normalizedRadii(const QRectF& rect, std::array<QSizeF, 4> radii)
{
    for (auto& radius : radii) radius = radius.expandedTo(QSizeF(0, 0));
    if (radii[0].width() + radii[1].width() > rect.width()) radii[0] = radii[1] = QSizeF(0, 0);
    if (radii[3].width() + radii[2].width() > rect.width()) radii[3] = radii[2] = QSizeF(0, 0);
    if (radii[0].height() + radii[3].height() > rect.height()) radii[0] = radii[3] = QSizeF(0, 0);
    if (radii[1].height() + radii[2].height() > rect.height()) radii[1] = radii[2] = QSizeF(0, 0);
    return radii;
}

QPainterPath roundedPath(const QRectF& outer, const std::array<QSizeF, 4>& input,
                        const QMarginsF& inset = {})
{
    const QRectF rect = outer.marginsRemoved(inset);
    const auto normalized = normalizedRadii(outer, input);
    const std::array<QPointF, 4> offsets = {QPointF(inset.left(), inset.top()),
        QPointF(inset.right(), inset.top()), QPointF(inset.right(), inset.bottom()),
        QPointF(inset.left(), inset.bottom())};
    std::array<QSizeF, 4> radius;
    for (size_t index = 0; index < radius.size(); ++index) {
        const auto value = normalized[index];
        radius[index] = QSizeF(std::max(qreal(0), value.width() - offsets[index].x()),
                              std::max(qreal(0), value.height() - offsets[index].y()));
    }
    QPainterPath path;
    path.moveTo(rect.left() + radius[0].width(), rect.top());
    path.lineTo(rect.right() - radius[1].width(), rect.top());
    if (!radius[1].isEmpty()) path.arcTo(QRectF(QPointF(rect.right() - 2 * radius[1].width(), rect.top()), 2 * radius[1]), 90, -90);
    else path.lineTo(rect.topRight());
    path.lineTo(rect.right(), rect.bottom() - radius[2].height());
    if (!radius[2].isEmpty()) path.arcTo(QRectF(QPointF(rect.right() - 2 * radius[2].width(), rect.bottom() - 2 * radius[2].height()), 2 * radius[2]), 0, -90);
    else path.lineTo(rect.bottomRight());
    path.lineTo(rect.left() + radius[3].width(), rect.bottom());
    if (!radius[3].isEmpty()) path.arcTo(QRectF(QPointF(rect.left(), rect.bottom() - 2 * radius[3].height()), 2 * radius[3]), 270, -90);
    else path.lineTo(rect.bottomLeft());
    path.lineTo(rect.left(), rect.top() + radius[0].height());
    if (!radius[0].isEmpty()) path.arcTo(QRectF(rect.topLeft(), 2 * radius[0]), 180, -90);
    else path.lineTo(rect.topLeft());
    path.closeSubpath();
    return path;
}

void paintVisual(QPainter* painter, const QRectF& rect, const ControlVisual& visual,
                 bool margins = false)
{
    const QRectF bounds = margins ? rect.marginsRemoved(QMarginsF(visual.margin)) : rect;
    if (bounds.isEmpty()) return;
    painter->save();
    const auto radii = normalizedRadii(bounds, visual.radii);
    const bool rounded = std::any_of(radii.begin(), radii.end(), [](const QSizeF& radius) { return !radius.isNull(); });
    painter->setRenderHint(QPainter::Antialiasing, rounded);
    const QPainterPath outer = roundedPath(bounds, radii);
    if (visual.background.isValid() || visual.backgroundOverlay.isValid()) {
        const QMarginsF inset(visual.borders.left() / 2.0, visual.borders.top() / 2.0,
                              visual.borders.right() / 2.0, visual.borders.bottom() / 2.0);
        const auto fill = rounded ? roundedPath(bounds, radii, inset) : outer;
        if (visual.background.isValid())
            painter->fillPath(fill, visual.backgroundGradient ? QBrush(*visual.backgroundGradient) : QBrush(visual.background));
        if (visual.backgroundOverlay.isValid())
            painter->fillPath(fill, visual.backgroundOverlayGradient ? QBrush(*visual.backgroundOverlayGradient)
                                                                     : QBrush(visual.backgroundOverlay));
    }
    if (!visual.borders.isNull()) {
        painter->setRenderHint(QPainter::Antialiasing);
        const std::array<int, 4> widths = {visual.borders.left(), visual.borders.top(),
                                          visual.borders.right(), visual.borders.bottom()};
        const std::array<std::array<int, 2>, 4> corners = {{{0, 3}, {0, 1}, {1, 2}, {3, 2}}};
        const std::array<std::array<int, 2>, 4> starts = {{{135, 180}, {135, 45}, {45, 315}, {-90, -90}}};
        const std::array<std::array<int, 2>, 4> spans = {{{45, 45}, {-45, 45}, {-45, 45}, {-45, 45}}};
        for (const auto side : {3, 2, 0, 1}) {
            const qreal width = widths[side];
            const auto color = visual.borderColors[side];
            if (width <= 0 || !color.isValid()) continue;
            const bool vertical = side == 0 || side == 2;
            const auto firstRadius = radii[corners[side][0]];
            const auto secondRadius = radii[corners[side][1]];
            QRectF strip = bounds;
            if (vertical) {
                strip.setTop(bounds.top() + firstRadius.height());
                strip.setBottom(bounds.bottom() - secondRadius.height());
                if (side == 0) strip.setRight(bounds.left() + width);
                else strip.setLeft(bounds.right() - width);
            } else {
                strip.setLeft(bounds.left() + firstRadius.width());
                strip.setRight(bounds.right() - secondRadius.width());
                if (side == 1) strip.setBottom(bounds.top() + width);
                else strip.setTop(bounds.bottom() - width);
            }
            const auto joinInset = [&](int neighbor, qreal radius) -> qreal {
                const auto adjacent = visual.borderColors[neighbor];
                if (radius > 0 || !adjacent.isValid() || adjacent == QColor(Qt::transparent)
                    || (adjacent == color && color.alpha() == 255)) return 0;
                return widths[neighbor];
            };
            const qreal first = joinInset(vertical ? 1 : 0,
                                           vertical ? firstRadius.height() : firstRadius.width());
            const qreal second = joinInset(vertical ? 3 : 2,
                                            vertical ? secondRadius.height() : secondRadius.width());
            painter->setPen(Qt::NoPen);
            painter->setBrush(color);
            if (width == 1 || (first == 0 && second == 0)) {
                painter->drawRect(strip);
            } else {
                QPolygonF polygon{strip.topLeft(), strip.topRight(), strip.bottomRight(), strip.bottomLeft()};
                if (side == 0) {
                    polygon[1].ry() += first;
                    polygon[2].ry() -= second;
                } else if (side == 1) {
                    polygon[3].rx() += first;
                    polygon[2].rx() -= second;
                } else if (side == 2) {
                    polygon[0].ry() += first;
                    polygon[3].ry() -= second;
                } else {
                    polygon[0].rx() += first;
                    polygon[1].rx() -= second;
                }
                painter->drawConvexPolygon(polygon);
            }
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(color, width, Qt::SolidLine, Qt::SquareCap));
            for (int end = 0; end < 2; ++end) {
                const int corner = corners[side][end];
                const auto radius = radii[corner];
                if (radius.isEmpty()) continue;
                const qreal x = (corner == 0 || corner == 3)
                    ? bounds.left() : bounds.right() - 2 * radius.width();
                const qreal y = corner < 2 ? bounds.top() : bounds.bottom() - 2 * radius.height();
                painter->drawArc(QRectF(x + width / 2, y + width / 2,
                                        2 * radius.width() - width, 2 * radius.height() - width),
                                 starts[side][end] * 16, spans[side][end] * 16);
            }
        }
    }
    painter->restore();
    if (!visual.image.isEmpty()) {
        const QPixmap pixmap(visual.image);
        if (!pixmap.isNull()) {
            QSize size = pixmap.deviceIndependentSize().toSize();
            const QRect target = bounds.toRect();
            size.scale(size.boundedTo(target.size()), Qt::KeepAspectRatio);
            painter->drawPixmap(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size, target), pixmap);
        }
    }
}

void configurePalette(QPalette& palette, const ControlVisual& visual)
{
    if (visual.foreground.isValid()) {
        for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
            palette.setColor(role, visual.foreground);
    }
    if (visual.alternateBackground.isValid()) palette.setColor(QPalette::AlternateBase, visual.alternateBackground);
    if (visual.selectionBackground.isValid()) palette.setColor(QPalette::Highlight, visual.selectionBackground);
    if (visual.selectionForeground.isValid()) palette.setColor(QPalette::HighlightedText, visual.selectionForeground);
}

bool paintsControlSurface(const QWidget* widget)
{
    if (const auto* toolbar = qobject_cast<const QToolBar*>(widget->parentWidget()))
        for (auto* action : toolbar->actions())
            if (action->isSeparator() && toolbar->widgetForAction(action) == widget) return true;
    return qobject_cast<const QAbstractButton*>(widget) || qobject_cast<const QLineEdit*>(widget)
        || qobject_cast<const QComboBox*>(widget) || qobject_cast<const QAbstractSpinBox*>(widget)
        || qobject_cast<const QAbstractSlider*>(widget) || qobject_cast<const QAbstractScrollArea*>(widget)
        || qobject_cast<const QProgressBar*>(widget) || qobject_cast<const QGroupBox*>(widget)
        || qobject_cast<const QMenu*>(widget) || qobject_cast<const QTabWidget*>(widget);
}

bool hitsMenuHeading(const QObject* watched, const QMouseEvent& event)
{
    const auto* menu = qobject_cast<const QMenu*>(watched);
    const QAction* action = menu ? menu->actionAt(event.position().toPoint()) : nullptr;
    return action && action->isSeparator() && !action->text().isEmpty();
}

void refreshPalette(QWidget* widget, ThemeManager& manager, QStyle::State state)
{
    QWidget* editor = nullptr;
    if (auto* spin = qobject_cast<QAbstractSpinBox*>(widget))
        editor = spin->findChild<QLineEdit*>(QString(), Qt::FindDirectChildrenOnly);
    else if (auto* combo = qobject_cast<QComboBox*>(widget))
        editor = combo->lineEdit();
    else if (auto* area = qobject_cast<QAbstractScrollArea*>(widget))
        editor = area->viewport();
    if (editor && editor->font() != widget->font())
        editor->setFont(widget->font());
    const QWidget* owner = widget;
    if (const auto* scrollArea = qobject_cast<const QAbstractScrollArea*>(widget->parentWidget()))
        if (scrollArea->viewport() == widget) owner = scrollArea;
    QPalette palette = QtControlSkin(manager.snapshot()).applicationPalette();
    const auto visual = manager.widgetAppearance().visual(owner, state);
    if (qobject_cast<QComboBox*>(widget))
        manager.widgetAppearance().updateWidgetGeometry(widget,
            manager.widgetAppearance().visual(widget, QStyle::State_Enabled));
    configurePalette(palette, visual);
    if (auto* progress = qobject_cast<QProgressBar*>(widget))
        if (visual.textAlignment != Qt::Alignment() && progress->alignment() != visual.textAlignment)
            progress->setAlignment(visual.textAlignment);
    if (qobject_cast<const QHeaderView*>(owner)) {
        const auto section = manager.widgetAppearance().visual(owner, state, u"section");
        configurePalette(palette, section);
        const QFont font = section.font.resolve(widget->font());
        if (font != widget->font()) widget->setFont(font);
    }
    if (qobject_cast<const QGroupBox*>(owner)) {
        const auto title = manager.widgetAppearance().visual(owner, state, u"title");
        if (title.foreground.isValid()) palette.setColor(QPalette::WindowText, title.foreground);
    }
    if (visual.background.isValid()) {
        palette.setColor(QPalette::Window, visual.background);
        palette.setColor(QPalette::Base, visual.background);
        palette.setColor(QPalette::Button, visual.background);
    }
    const auto disabled = manager.widgetAppearance().visual(owner, state & ~QStyle::State_Enabled);
    if (disabled.foreground.isValid())
        for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
            palette.setColor(QPalette::Disabled, role, disabled.foreground);
    if (qobject_cast<const QGroupBox*>(owner)) {
        const auto title = manager.widgetAppearance().visual(owner, state & ~QStyle::State_Enabled, u"title");
        if (title.foreground.isValid()) palette.setColor(QPalette::Disabled, QPalette::WindowText, title.foreground);
    }
    if (disabled.background.isValid()) {
        palette.setColor(QPalette::Disabled, QPalette::Base, disabled.background);
        palette.setColor(QPalette::Disabled, QPalette::Window, disabled.background);
        palette.setColor(QPalette::Disabled, QPalette::Button, disabled.background);
    }
    if (const auto* combo = qobject_cast<const QComboBox*>(widget);
        combo && !combo->isEditable() && combo->currentIndex() < 0) {
        const auto& colors = manager.snapshot()->qtPalette;
        palette.setColor(QPalette::Text, colors.placeholderText);
        palette.setColor(QPalette::Disabled, QPalette::Text, manager.colors().disabled(colors.placeholderText));
    }
    if (palette != widget->palette()) widget->setPalette(palette);
}

void showTextStart(QLineEdit* edit)
{
    if (!edit->hasFocus() && !edit->hasSelectedText()
        && !qobject_cast<QAbstractSpinBox*>(edit->parentWidget()))
        edit->setCursorPosition(0);
}

class InputValidation : public QObject
{
public:
    explicit InputValidation(QLineEdit* editor) : QObject(editor), editor_(editor)
    {
        setObjectName(QStringLiteral("_vnInputValidation"));
        connect(editor, &QLineEdit::textChanged, this, [this] { refresh(); });
        connect(editor, &QLineEdit::inputRejected, this, [this] { refresh(true); });
        connect(editor, &QLineEdit::editingFinished, this, [this] { refresh(); });
        editor->installEventFilter(this);
        refresh();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Show || event->type() == QEvent::FocusIn)
            refresh();
        return QObject::eventFilter(watched, event);
    }

private:
    void refresh(bool rejected = false)
    {
        QWidget* field = editor_;
        bool acceptable = editor_->hasAcceptableInput();
        if (auto* spin = qobject_cast<QAbstractSpinBox*>(editor_->parentWidget())) {
            field = spin;
            acceptable = spin->hasAcceptableInput();
        } else {
            if (!editor_->validator() && editor_->inputMask().isEmpty()) return;
            if (auto* combo = qobject_cast<QComboBox*>(editor_->parentWidget()))
                field = combo;
        }
        QtControlSkin::setSemanticProperty(field, "inputInvalid", rejected || !acceptable);
    }

    QLineEdit* editor_;
};

}

void HarkenStyle::paintFlatIconButtonBackground(QPainter& painter, const QRectF& rect,
                                                const ThemeSnapshot& theme, const QColor& background,
                                                bool hovered)
{
    if (!background.isValid() && !hovered) return;
    const qreal radius = theme.ui.metrics.radiusCompact;
    ControlVisual visual;
    visual.background = background;
    if (hovered) visual.backgroundOverlay = theme.ui.colors.hoverOverlay;
    visual.radii.fill(QSizeF(radius, radius));
    paintVisual(&painter, rect, visual);
}

HarkenStyle::HarkenStyle(QStyle* baseStyle, ThemeManager* themeManager)
    : QProxyStyle(baseStyle), themeManager_(themeManager)
{
}

ThemeManager& HarkenStyle::theme() const
{
    return themeManager_ ? *themeManager_ : ThemeManager::instance();
}

void HarkenStyle::refreshWidgetAppearance(QWidget* widget, ThemeManager& manager)
{
    refreshPalette(widget, manager, widgetState(widget));
}

void HarkenStyle::scheduleAppearanceRefresh(QWidget* widget)
{
    const bool scheduled = !pendingRefreshes_.isEmpty();
    pendingRefreshes_.insert(widget, widget);
    if (scheduled) return;
    QTimer::singleShot(0, this, [this] {
        const auto pending = std::exchange(pendingRefreshes_, {});
        for (const auto& root : pending) {
            if (!root) continue;
            bool covered = false;
            for (auto* parent = root->parentWidget(); parent; parent = parent->parentWidget())
                if (pending.value(parent) == parent) {
                    covered = true;
                    break;
                }
            if (covered) continue;
            auto widgets = root->findChildren<QWidget*>();
            widgets.prepend(root);
            for (auto* widget : widgets)
                if (widget->testAttribute(Qt::WA_WState_Polished)) {
                    refreshWidgetAppearance(widget, theme());
                    widget->update();
                }
        }
    });
}

void HarkenStyle::polish(QWidget* widget)
{
    if (qobject_cast<QAbstractButton*>(widget)
        && (widget->inherits("ads::CTitleBarButton")
            || (widget->objectName() == QLatin1String("tabCloseButton")
                && widget->parentWidget()
                && widget->parentWidget()->inherits("ads::CDockWidgetTab"))
            || widget->objectName() == QLatin1String("qt_toolbar_ext_button")
            || (qobject_cast<QTabBar*>(widget->parentWidget())
                && (widget->inherits("CloseButton")
                    || widget->objectName() == QLatin1String("ScrollLeftButton")
                    || widget->objectName() == QLatin1String("ScrollRightButton")))
            || widget->inherits("QLineEditIconButton")))
        widget->setProperty("flatIconButton", true);
    QProxyStyle::polish(widget);
    if (widget->metaObject() == &QWidget::staticMetaObject
        || qobject_cast<QHeaderView*>(widget) || qobject_cast<QTabBar*>(widget)
        || qobject_cast<QFrame*>(widget) || qobject_cast<QMainWindow*>(widget)
        || qobject_cast<QMdiSubWindow*>(widget) || qobject_cast<QMenuBar*>(widget)
        || qobject_cast<QDialog*>(widget) || qobject_cast<QToolBar*>(widget))
        widget->setAttribute(Qt::WA_StyledBackground);
    widget->setAttribute(Qt::WA_Hover);
    widget->installEventFilter(this);
    if (theme().widgetAppearance().synchronize(widget))
        scheduleAppearanceRefresh(widget);
    if (!observedWidgets_.contains(widget)) {
        observedWidgets_.insert(widget);
        connect(widget, &QObject::objectNameChanged, this, [this, widget] {
            scheduleAppearanceRefresh(widget);
        });
        connect(widget, &QObject::destroyed, this, [this, widget] { observedWidgets_.remove(widget); });
        if (auto* button = qobject_cast<QAbstractButton*>(widget))
            connect(button, &QAbstractButton::toggled, this, [this, widget] {
                refreshWidgetAppearance(widget, theme());
                widget->update();
            });
        if (auto* combo = qobject_cast<QComboBox*>(widget))
            connect(combo, &QComboBox::currentIndexChanged, this, [this, widget] {
                refreshWidgetAppearance(widget, theme());
            });
        if (auto* edit = qobject_cast<QLineEdit*>(widget)) {
            connect(edit, &QLineEdit::textChanged, this, [edit] {
                if (!edit->isModified()) showTextStart(edit);
            });
            showTextStart(edit);
        }
        if (auto* tree = qobject_cast<QTreeView*>(widget))
            connect(tree, &QTreeView::collapsed, this, [tree] {
                QAccessibleTableModelChangeEvent event(tree, QAccessibleTableModelChangeEvent::ModelReset);
                QAccessible::updateAccessibility(&event);
            });
    }
    refreshWidgetAppearance(widget, theme());
    if (auto* view = qobject_cast<QAbstractItemView*>(widget))
        QTimer::singleShot(0, view, &QAbstractItemView::doItemsLayout);
    auto* comboBox = qobject_cast<QComboBox*>(widget);
    if (comboBox)
        QtControlSkin::applyPopupStyle(comboBox);
    const auto* plainText = qobject_cast<QPlainTextEdit*>(widget);
    const auto* richText = qobject_cast<QTextEdit*>(widget);
    if (plainText)
        plainText->document()->setDocumentMargin(0);
    if (richText)
        richText->document()->setDocumentMargin(0);
    if (widget->contextMenuPolicy() == Qt::DefaultContextMenu
        && (qobject_cast<QLineEdit*>(widget)
            || qobject_cast<QAbstractSpinBox*>(widget)
            || (comboBox && comboBox->isEditable())
            || (plainText && !plainText->isReadOnly())
            || (richText && !richText->isReadOnly())))
        widget->setContextMenuPolicy(Qt::PreventContextMenu);
    auto* editor = qobject_cast<QLineEdit*>(widget);
    if (auto* spin = qobject_cast<QAbstractSpinBox*>(widget)) {
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        editor = spin->findChild<QLineEdit*>();
    } else if (auto* combo = qobject_cast<QComboBox*>(widget)) {
        editor = combo->lineEdit();
    }
    if (editor && !editor->findChild<QObject*>(QStringLiteral("_vnInputValidation"),
                                              Qt::FindDirectChildrenOnly))
        new InputValidation(editor);
}

void HarkenStyle::unpolish(QWidget* widget)
{
    widget->removeEventFilter(this);
    QProxyStyle::unpolish(widget);
}

bool HarkenStyle::eventFilter(QObject* watched, QEvent* event)
{
    // QMenu closes when a separator is clicked; a heading reads as text, so a stray click leaves the menu open.
    if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
        && hitsMenuHeading(watched, *static_cast<QMouseEvent*>(event)))
        return true;
    auto* widget = qobject_cast<QWidget*>(watched);
    if (widget) {
        bool refresh = false;
        QStyle::State state = widgetState(widget);
        switch (event->type()) {
        case QEvent::DynamicPropertyChange:
            if (const auto name = static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName();
                !theme().widgetAppearance().usesProperty(widget, name)) break;
            [[fallthrough]];
        case QEvent::ParentChange:
            scheduleAppearanceRefresh(widget);
            break;
        case QEvent::StyleChange:
            if (theme().widgetAppearance().takeDependencyChanges(widget))
                scheduleAppearanceRefresh(widget);
            refresh = true;
            break;
        case QEvent::Enter:
        case QEvent::HoverEnter:
            state |= State_MouseOver;
            refresh = true;
            break;
        case QEvent::Leave:
        case QEvent::HoverLeave:
            state &= ~State_MouseOver;
            refresh = true;
            break;
        case QEvent::FocusIn:
            state |= State_HasFocus;
            refresh = true;
            break;
        case QEvent::FocusOut:
            if (auto* edit = qobject_cast<QLineEdit*>(widget)) {
                const auto reason = static_cast<QFocusEvent*>(event)->reason();
                if (reason != Qt::ActiveWindowFocusReason && reason != Qt::PopupFocusReason)
                    QTimer::singleShot(0, edit, [edit] { showTextStart(edit); });
            }
            state &= ~State_HasFocus;
            refresh = true;
            break;
        case QEvent::MouseButtonPress:
            if (qobject_cast<QAbstractButton*>(widget)) { state |= State_Sunken; refresh = true; }
            break;
        case QEvent::MouseButtonRelease:
            if (qobject_cast<QAbstractButton*>(widget)) { state &= ~State_Sunken; refresh = true; }
            break;
        case QEvent::EnabledChange:
        case QEvent::Show:
            refresh = true;
            break;
        case QEvent::FontChange:
            refresh = qobject_cast<QAbstractSpinBox*>(widget) || qobject_cast<QComboBox*>(widget)
                || qobject_cast<QAbstractScrollArea*>(widget);
            break;
        default:
            break;
        }
        if (refresh) {
            refreshPalette(widget, theme(), state);
            widget->update();
        }
    }
    if (event->type() == QEvent::Paint) {
        auto* button = qobject_cast<QAbstractButton*>(watched);
        if (button && button->property("flatIconButton").toBool()) {
            if (!button->icon().isNull()
                && button->property("_vnIconButtonCacheKey").toLongLong() != button->icon().cacheKey()) {
                const QIcon icon = QtControlSkin::iconButtonIcon(button->icon());
                button->setProperty("_vnIconButtonCacheKey", QVariant::fromValue(icon.cacheKey()));
                button->setIcon(icon);
            }
            const bool tabClose = button->inherits("CloseButton")
                && qobject_cast<QTabBar*>(button->parentWidget());
            if (!tabClose && !button->inherits("QLineEditIconButton"))
                return QProxyStyle::eventFilter(watched, event);
            QStyleOptionToolButton option;
            option.initFrom(button);
            if (button->isDown()) option.state |= State_Sunken;
            QPainter painter(button);
            button->style()->drawPrimitive(PE_PanelButtonTool, &option, &painter, button);
            if (tabClose) {
                const QRect rect = alignedRect(option.direction, Qt::AlignCenter,
                                               QSize(theme().metrics().iconExtent, theme().metrics().iconExtent), option.rect);
                theme().resolveIcon(QString::fromLatin1(ThemeAssetIds::DockClose)).icon.paint(
                    &painter, rect, Qt::AlignCenter,
                    button->isEnabled() ? QIcon::Normal : QIcon::Disabled);
                return true;
            }
        }
    }
    return QProxyStyle::eventFilter(watched, event);
}

// A heading divides its group from the rows above it, so a menu only has to call QMenu::addSection().
QRect HarkenStyle::menuDividerRect(const QStyleOptionMenuItem& separator, const QWidget* widget) const
{
    QRect divider = separator.rect;
    const auto line = theme().widgetAppearance().visual(widget, separator.state, u"separator");
    divider.setHeight(line.size.height() + line.margin.top() + line.margin.bottom());
    if (separator.text.isEmpty() || !widget) return divider;
    const QAction* above = nullptr;
    for (const QAction* action : widget->actions()) {
        if (!action->isVisible()) continue;
        if (action->isSeparator() && action->text() == separator.text) break;
        above = action;
    }
    if (!above || (above->isSeparator() && above->text().isEmpty())) divider.setHeight(0);
    return divider;
}

int HarkenStyle::styleHint(StyleHint hint, const QStyleOption* option,
                          const QWidget* widget,
                          QStyleHintReturn* returnData) const
{
    if (hint == SH_Table_GridLineColor && widget) {
        const auto visual = theme().widgetAppearance().visual(widget, option ? option->state : widgetState(widget));
        if (visual.gridline.isValid()) return static_cast<int>(visual.gridline.rgba());
    }
    if (hint == SH_UnderlineShortcut || hint == SH_ComboBox_Popup)
        return 0;
    if (hint == SH_Menu_SupportsSections)
        return 1;
    if (hint == SH_RubberBand_Mask) {
        const auto* rubber = qstyleoption_cast<const QStyleOptionRubberBand*>(option);
        if (rubber && rubber->shape == QRubberBand::Rectangle)
            return 0;
    }
    return QProxyStyle::styleHint(hint, option, widget, returnData);
}

int HarkenStyle::pixelMetric(PixelMetric metric, const QStyleOption* option,
                            const QWidget* widget) const
{
    if ((metric == PM_IndicatorWidth || metric == PM_IndicatorHeight) && qobject_cast<const QAbstractItemView*>(widget)) {
        const auto indicator = theme().widgetAppearance().visual(widget, option ? option->state : widgetState(widget), u"indicator");
        if (indicator.size.isValid()) {
            const QSize size = indicator.size.grownBy(indicator.margin + indicator.borders + indicator.padding);
            return metric == PM_IndicatorWidth ? size.width() : size.height();
        }
    }
    if (metric == PM_DefaultFrameWidth && widget) {
        const auto visual = theme().widgetAppearance().visual(widget, option ? option->state : widgetState(widget));
        if (visual.borderSpecified) return 0;
    }
    if (metric == PM_ButtonDefaultIndicator || metric == PM_ButtonShiftHorizontal || metric == PM_ButtonShiftVertical)
        return 0;
    if (metric == PM_LayoutLeftMargin || metric == PM_LayoutTopMargin
        || metric == PM_LayoutRightMargin || metric == PM_LayoutBottomMargin)
        return theme().metrics().layout.panelPadding;
    if (metric == PM_LayoutHorizontalSpacing || metric == PM_LayoutVerticalSpacing)
        return theme().metrics().layout.controlGap;
    if (metric == PM_ToolBarItemMargin || metric == PM_ToolBarFrameWidth)
        return 0;
    if (metric == PM_ToolBarIconSize || metric == PM_ButtonIconSize)
        return theme().metrics().iconExtent;
    if (metric == PM_SplitterWidth)
        return theme().metrics().control.splitterExtent;
    if (metric == PM_ScrollBarExtent)
        return theme().metrics().control.scrollbarExtent;
    if (metric == PM_TabBarTabHSpace || metric == PM_TabBarTabVSpace
        || metric == PM_TabBarTabShiftHorizontal || metric == PM_TabBarTabShiftVertical)
        return 0;
    if (metric == PM_LineEditIconSize || metric == PM_SmallIconSize)
        return theme().metrics().iconExtent;
    if (metric == PM_MenuButtonIndicator || metric == PM_HeaderMarkSize
        || metric == PM_TreeViewIndentation || metric == PM_TabBarScrollButtonWidth)
        return theme().metrics().iconExtent;
    return QProxyStyle::pixelMetric(metric, option, widget);
}

QSize HarkenStyle::sizeFromContents(ContentsType type, const QStyleOption* option,
                                  const QSize& contentsSize, const QWidget* widget) const
{
    if (type == CT_ComboBox && widget) {
        if (const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option)) {
            const auto visual = theme().widgetAppearance().visual(widget, option->state);
            QSize size = contentsSize;
            if (visual.size.width() >= 0) size.setWidth(visual.size.width());
            if (visual.size.height() >= 0) size.setHeight(visual.size.height());
            if (visual.maximum.width() >= 0) size.setWidth(std::min(size.width(), visual.maximum.width()));
            if (visual.maximum.height() >= 0) size.setHeight(std::min(size.height(), visual.maximum.height()));
            size = size.expandedTo(visual.minimum);
            const auto insets = visual.margin + visual.borders + visual.padding;
            return size + QSize(insets.left() + insets.right()
                                  + subControlRect(CC_ComboBox, combo, SC_ComboBoxArrow, widget).width() + 2,
                                insets.top() + insets.bottom());
        }
    }
    if (type == CT_HeaderSection && widget) {
        if (const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option)) {
            QStyleOptionHeader copy = *header;
            const auto section = theme().widgetAppearance().visual(widget, option->state, u"section", appearanceStates(option));
            copy.fontMetrics = QFontMetrics(section.font.resolve(widget->font()));
            return QProxyStyle::sizeFromContents(type, &copy, contentsSize, widget);
        }
    }
    if (type == CT_TabBarTab && widget) {
        const auto visual = theme().widgetAppearance().visual(widget, option->state, u"tab");
        const auto margins = visual.padding + visual.borders + visual.margin;
        QSize size = contentsSize + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
        return size.expandedTo(visual.minimum);
    }
    if (type == CT_MenuItem) {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (item && item->menuItemType != QStyleOptionMenuItem::Separator)
            return QtControlSkin(theme().snapshot()).popupItemSize(*item, contentsSize, widget);
        if (item) {
            const int divider = menuDividerRect(*item, widget).height();
            if (item->text.isEmpty()) return {contentsSize.width(), divider};
            const auto section = theme().widgetAppearance().visual(widget, option->state, u"section");
            const QSize title = QFontMetrics(section.font.resolve(item->font))
                .size(Qt::TextSingleLine | Qt::TextShowMnemonic, item->text).grownBy(section.padding);
            return {title.width(), divider + title.height()};
        }
    }
    return QProxyStyle::sizeFromContents(type, option, contentsSize, widget);
}

QRect HarkenStyle::subElementRect(SubElement element, const QStyleOption* option,
                                  const QWidget* widget) const
{
    if (element == SE_ProgressBarContents && widget) {
        const auto visual = theme().widgetAppearance().visual(widget, option->state);
        const auto chunk = theme().widgetAppearance().visual(widget, option->state, u"chunk");
        if (visual.borderSpecified || chunk.background.isValid())
            return option->rect.marginsRemoved(visual.margin + visual.borders + visual.padding);
    }
    if (widget && (element == SE_LineEditContents || element == SE_FrameContents || element == SE_ShapedFrameContents)) {
        const auto visual = theme().widgetAppearance().visual(widget, option ? option->state : widgetState(widget));
        if (visual.borderSpecified)
            return visualRect(option->direction, option->rect, option->rect.marginsRemoved(visual.borders + visual.padding));
    }
    if (element == SE_TabBarTabText && widget) {
        const auto visual = theme().widgetAppearance().visual(widget, option->state, u"tab");
        if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option)) {
            QStyleOptionTab copy = *tab;
            const auto insets = visual.padding + visual.borders + visual.margin;
            copy.rect = option->rect.marginsRemoved(insets);
            QRect text = QProxyStyle::subElementRect(element, &copy, widget);
            if (tab->shape == QTabBar::RoundedEast || tab->shape == QTabBar::TriangularEast)
                text.translate(insets.top(), insets.right());
            if (tab->shape == QTabBar::RoundedWest || tab->shape == QTabBar::TriangularWest)
                text.translate(insets.bottom(), insets.left());
            return text;
        }
    }
    if (widget && (element == SE_ItemViewItemText || element == SE_ItemViewItemDecoration
        || element == SE_ItemViewItemCheckIndicator || element == SE_ItemViewItemFocusRect)) {
        if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option)) {
            const auto visual = theme().widgetAppearance().visual(widget, option->state, u"item", appearanceStates(option));
            QStyleOptionViewItem copy = *item;
            copy.rect = option->rect.marginsRemoved(visual.padding + visual.borders);
            return QProxyStyle::subElementRect(element, &copy, widget);
        }
    }
    if (element == SE_HeaderArrow || element == SE_HeaderLabel) {
        const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option);
        if (header && header->sortIndicator != QStyleOptionHeader::None) {
            const int extent = theme().metrics().iconExtent;
            const int margin = pixelMetric(PM_HeaderMargin, option, widget);
            QRect rect = header->rect.adjusted(margin, margin, -margin, -margin);
            if (element == SE_HeaderArrow) {
                const auto alignment = header->orientation == Qt::Horizontal
                    ? Qt::AlignRight | Qt::AlignVCenter : Qt::AlignHCenter | Qt::AlignBottom;
                rect = alignedRect(Qt::LeftToRight, alignment,
                                   QSize(extent, extent), rect);
            } else if (header->orientation == Qt::Horizontal) {
                rect.adjust(0, 0, -extent - margin, 0);
            } else {
                rect.adjust(0, 0, 0, -extent - margin);
            }
            return visualRect(header->direction, header->rect, rect);
        }
    }
    return QProxyStyle::subElementRect(element, option, widget);
}

QRect HarkenStyle::subControlRect(ComplexControl control,
                                  const QStyleOptionComplex* option,
                                  SubControl subControl, const QWidget* widget) const
{
    if (control == CC_Slider && widget) {
        if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
            const auto states = appearanceStates(option);
            const auto groove = theme().widgetAppearance().visual(widget, option->state, u"groove", states);
            const auto handle = theme().widgetAppearance().visual(widget, option->state, u"handle", states);
            if (groove.size.width() >= 0 || groove.size.height() >= 0) {
                const bool horizontal = slider->orientation == Qt::Horizontal;
                const QRect area = option->rect;
                const QSize grooveSize(groove.size.width() >= 0 ? groove.size.width() : area.width(),
                                       groove.size.height() >= 0 ? groove.size.height() : area.height());
                const QRect grooveRect = alignedRect(option->direction, Qt::AlignCenter, grooveSize, area);
                if (subControl == SC_SliderGroove) return grooveRect;
                if (subControl == SC_SliderHandle) {
                    const QSize handleSize(handle.size.width() >= 0 ? handle.size.width() : grooveRect.width(),
                                           handle.size.height() >= 0 ? handle.size.height() : grooveRect.height());
                    const int length = horizontal ? handleSize.width() : handleSize.height();
                    const int available = (horizontal ? area.width() : area.height()) - length;
                    const int position = sliderPositionFromValue(slider->minimum, slider->maximum, slider->sliderPosition,
                                                                 std::max(0, available), slider->upsideDown);
                    return horizontal
                        ? QRect(area.left() + position, grooveRect.center().y() - handleSize.height() / 2 + 1,
                                handleSize.width(), handleSize.height())
                        : QRect(grooveRect.center().x() - handleSize.width() / 2 + 1, area.top() + position,
                                handleSize.width(), handleSize.height());
                }
            }
        }
    }
    if (control == CC_ComboBox) {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo && widget) {
            const auto visual = theme().widgetAppearance().visual(widget, option->state);
            if (subControl == SC_ComboBoxFrame)
                return combo->rect.marginsRemoved(visual.margin);
            if (subControl == SC_ComboBoxArrow || subControl == SC_ComboBoxEditField) {
                const auto dropdown = theme().widgetAppearance().visual(widget, option->state, u"drop-down");
                const QRect inner = combo->rect.marginsRemoved(visual.margin + visual.borders);
                const auto insets = dropdown.margin + dropdown.borders + dropdown.padding;
                const QSize size = QSize(dropdown.size.width() >= 0
                                           ? dropdown.size.width() + insets.left() + insets.right() : 16,
                                         dropdown.size.height() >= 0
                                           ? dropdown.size.height() + insets.top() + insets.bottom() : inner.height())
                    .expandedTo(dropdown.minimum);
                if (subControl == SC_ComboBoxArrow)
                    return alignedRect(combo->direction, Qt::AlignRight | Qt::AlignTop, size, inner);
                const QRect contents = inner.marginsRemoved(visual.padding);
                return visualRect(combo->direction, contents, contents.adjusted(0, 0, -size.width(), 0));
            }
        }
        if (combo && (subControl == SC_ComboBoxArrow || subControl == SC_ComboBoxEditField)) {
            const int extent = theme().metrics().iconExtent;
            const int margin = combo->frame ? pixelMetric(PM_DefaultFrameWidth, option, widget) : 0;
            const QRect inner = combo->rect.adjusted(margin, margin, -margin, -margin);
            QRect rect(inner.right() - extent + 1, inner.top(), extent, inner.height());
            if (subControl == SC_ComboBoxEditField) {
                rect = visualRect(combo->direction, combo->rect,
                                  QProxyStyle::subControlRect(control, option, subControl, widget));
                rect.setRight(inner.right() - extent);
            }
            return visualRect(combo->direction, combo->rect, rect);
        }
    }
    return QProxyStyle::subControlRect(control, option, subControl, widget);
}

QStyle::SubControl HarkenStyle::hitTestComplexControl(ComplexControl control,
                                                     const QStyleOptionComplex* option,
                                                     const QPoint& point, const QWidget* widget) const
{
    if (control == CC_ComboBox && widget) {
        if (qstyleoption_cast<const QStyleOptionComboBox*>(option)) {
            for (const auto part : {SC_ComboBoxArrow, SC_ComboBoxEditField, SC_ComboBoxFrame})
                if (subControlRect(control, option, part, widget).contains(point)) return part;
            return SC_None;
        }
    }
    return QProxyStyle::hitTestComplexControl(control, option, point, widget);
}

void HarkenStyle::drawPrimitive(PrimitiveElement element,
                                const QStyleOption* option, QPainter* painter,
                                const QWidget* widget) const
{
    if (element == PE_IndicatorMenuCheckMark) {
        const auto group = option->state & State_Enabled ? QPalette::Active : QPalette::Disabled;
        const auto role = option->state & State_Selected ? QPalette::HighlightedText : QPalette::Text;
        const QColor tint = option->palette.color(group, role);
        const int extent = qMin(theme().metrics().control.checkboxMarkExtent,
            qMin(option->rect.width(), option->rect.height()));
        theme().resolveIcon(QString::fromLatin1(ThemeAssetIds::CheckboxChecked),
            ThemeAssetVariant{QSize(), 1.0, 0, tint}).icon.paint(painter,
                alignedRect(option->direction, Qt::AlignCenter, QSize(extent, extent), option->rect));
        return;
    }
    if (widget) {
        QStringView part;
        bool surface = false;
        bool margins = false;
        switch (element) {
        case PE_Widget:
            if (const auto* scroll = qobject_cast<const QAbstractScrollArea*>(widget->parentWidget());
                scroll && scroll->viewport() == widget) {
                if (widget->autoFillBackground()) return;
                auto visual = theme().widgetAppearance().visual(scroll, option->state);
                visual.borders = {};
                visual.radii.fill(QSizeF(0, 0));
                paintVisual(painter, option->rect, visual);
                return;
            }
            if (paintsControlSurface(widget)) return;
            surface = true;
            margins = true;
            break;
        case PE_PanelButtonCommand:
        case PE_PanelButtonTool:
        case PE_PanelLineEdit:
        case PE_FrameLineEdit:
        case PE_FrameGroupBox:
        case PE_PanelMenu:
        case PE_FrameWindow:
            surface = true;
            break;
        case PE_PanelMenuBar:
            if (widget->testAttribute(Qt::WA_StyledBackground)) return;
            surface = true;
            break;
        case PE_Frame:
        case PE_FrameDockWidget:
            if (!theme().widgetAppearance().visual(widget, option->state).borderSpecified) break;
            if (widget->testAttribute(Qt::WA_StyledBackground) && !paintsControlSurface(widget)) return;
            surface = true;
            break;
        case PE_IndicatorDockWidgetResizeHandle:
            part = u"separator";
            surface = true;
            break;
        case PE_FrameTabWidget:
            paintVisual(painter, widget->rect(), theme().widgetAppearance().visual(widget, option->state));
            part = u"pane";
            surface = true;
            break;
        case PE_FrameFocusRect:
        case PE_FrameDefaultButton:
        case PE_FrameTabBarBase:
        case PE_FrameStatusBarItem:
            return;
        case PE_FrameMenu:
            if (qobject_cast<const QToolBar*>(widget)) {
                auto visual = theme().widgetAppearance().visual(widget, option->state);
                visual.background = QColor();
                paintVisual(painter, option->rect, visual);
            }
            return;
        case PE_IndicatorCheckBox:
        case PE_IndicatorItemViewItemCheck:
            part = u"indicator";
            surface = true;
            break;
        case PE_PanelItemViewItem:
        case PE_PanelItemViewRow: {
            auto visual = theme().widgetAppearance().visual(widget, option->state, u"item", appearanceStates(option));
            if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option)) {
                if (element == PE_PanelItemViewRow && visual.backgroundOverlay.isValid()) {
                    const auto* tree = qobject_cast<const QTreeView*>(widget);
                    if (!tree || tree->visualRect(tree->indexAt(item->rect.center())).intersects(item->rect))
                        visual.backgroundOverlay = QColor();
                }
                if (!visual.background.isValid()) {
                    if (item->state & State_Selected) painter->fillRect(item->rect, item->palette.brush(QPalette::Highlight));
                    else if (item->backgroundBrush.style() != Qt::NoBrush) painter->fillRect(item->rect, item->backgroundBrush);
                    else if (item->features & QStyleOptionViewItem::Alternate) painter->fillRect(item->rect, item->palette.brush(QPalette::AlternateBase));
                }
            }
            if (visual.background.isValid() || visual.backgroundOverlay.isValid()) paintVisual(painter, option->rect, visual);
            return;
        }
        default:
            break;
        }
        if (surface) {
            const auto visual = theme().widgetAppearance().visual(widget, option->state, part, appearanceStates(option));
            paintVisual(painter, option->rect, visual, margins);
            return;
        }
    }
    const char* asset = ThemeAssetIds::NavigationChevronDown;
    bool reverse = false;
    switch (element) {
    case PE_IndicatorArrowDown:
        break;
    case PE_IndicatorArrowUp:
        reverse = true;
        break;
    case PE_IndicatorArrowLeft:
        reverse = true;
        [[fallthrough]];
    case PE_IndicatorArrowRight:
        asset = ThemeAssetIds::NavigationChevronRight;
        break;
    case PE_IndicatorBranch:
        if (!(option->state & State_Children))
            return;
        if (!(option->state & State_Open)) {
            asset = ThemeAssetIds::NavigationChevronRight;
            reverse = option->direction == Qt::RightToLeft;
        }
        break;
    case PE_IndicatorHeaderArrow: {
        const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option);
        if (!header || header->sortIndicator == QStyleOptionHeader::None)
            return;
        reverse = header->sortIndicator == QStyleOptionHeader::SortDown;
#ifdef Q_OS_LINUX
        reverse = !reverse;
#endif
        break;
    }
    default:
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        return;
    }

    if (option->rect.isEmpty())
        return;
    const int extent = theme().metrics().iconExtent;
    const auto& colors = theme().colors();
    const QColor normal = (option->state & State_Selected)
            ? option->palette.color(QPalette::HighlightedText) : colors.textPrimary;
    const QColor tint = option->state & State_Enabled ? normal : colors.disabled(normal);
    const QIcon icon = theme().resolveIcon(
        QString::fromLatin1(asset), ThemeAssetVariant{QSize(), 1.0, 0, tint}).icon;
    const QRect rect = alignedRect(option->direction, Qt::AlignCenter,
                                   QSize(extent, extent), option->rect);
    painter->save();
    if (reverse) {
        const QPointF center = QRectF(rect).center();
        painter->translate(center);
        painter->rotate(180);
        painter->translate(-center);
    }
    icon.paint(painter, rect);
    painter->restore();
}

void HarkenStyle::drawControl(ControlElement element, const QStyleOption* option,
                             QPainter* painter, const QWidget* widget) const
{
    if (element == CE_RubberBand) {
        const auto* rubber = qstyleoption_cast<const QStyleOptionRubberBand*>(option);
        if (!rubber || rubber->shape == QRubberBand::Rectangle) {
            paintThemeLasso(*painter, QRectF(option->rect), theme().snapshot()->ui.colors.lasso);
            return;
        }
    }
    if (!widget) {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    const auto visual = theme().widgetAppearance().visual(widget, option->state, {}, appearanceStates(option));
    switch (element) {
    case CE_CheckBox:
    case CE_RadioButton:
        paintVisual(painter, option->rect, visual);
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    case CE_ShapedFrame:
        if (!visual.borderSpecified) {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }
        if (const auto* scroll = qobject_cast<const QAbstractScrollArea*>(widget)) {
            painter->save();
            painter->setClipRegion(QRegion(option->rect).subtracted(QRegion(scroll->viewport()->geometry())), Qt::IntersectClip);
            auto frame = visual;
            if (widget->property("tableBody").toBool() || widget->property("tableRole") == QLatin1String("data"))
                frame.background = QColor();
            paintVisual(painter, option->rect, frame);
            painter->restore();
        }
        else if (!widget->testAttribute(Qt::WA_StyledBackground)) paintVisual(painter, option->rect, visual);
        return;
    case CE_PushButtonBevel:
        paintVisual(painter, option->rect, visual);
        if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option)) {
            if (button->features & QStyleOptionButton::HasMenu) {
                QStyleOption arrow = *option;
                const int extent = theme().metrics().iconExtent;
                arrow.rect = QRect(option->rect.right() - extent, option->rect.center().y() - extent / 2, extent, extent);
                drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widget);
            }
        }
        return;
    case CE_PushButtonLabel:
    case CE_CheckBoxLabel:
    case CE_RadioButtonLabel:
        if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option)) {
            QStyleOptionButton copy = *button;
            configurePalette(copy.palette, visual);
            if (element == CE_PushButtonLabel && visual.textAlignment != Qt::Alignment()) {
                QRect textRect = copy.rect;
                if (!copy.icon.isNull()) {
                    const QRect iconRect = alignedRect(copy.direction, Qt::AlignLeft | Qt::AlignVCenter,
                                                        copy.iconSize, textRect);
                    copy.icon.paint(painter, iconRect, Qt::AlignCenter,
                                    copy.state & State_Enabled ? QIcon::Normal : QIcon::Disabled,
                                    copy.state & State_On ? QIcon::On : QIcon::Off);
                    textRect.adjust(copy.iconSize.width() + 4, 0, 0, 0);
                }
                drawItemText(painter, textRect, visual.textAlignment | Qt::AlignVCenter | Qt::TextHideMnemonic,
                             copy.palette, copy.state & State_Enabled, copy.text, QPalette::ButtonText);
            } else {
                QProxyStyle::drawControl(element, &copy, painter, widget);
            }
            return;
        }
        break;
    case CE_ToolButtonLabel:
        if (const auto* button = qstyleoption_cast<const QStyleOptionToolButton*>(option)) {
            QStyleOptionToolButton copy = *button;
            configurePalette(copy.palette, visual);
            if (visual.textAlignment != Qt::Alignment() && copy.toolButtonStyle == Qt::ToolButtonTextOnly) {
                drawItemText(painter, copy.rect, visual.textAlignment | Qt::AlignVCenter | Qt::TextHideMnemonic,
                             copy.palette, copy.state & State_Enabled, copy.text, QPalette::ButtonText);
            } else {
                QProxyStyle::drawControl(element, &copy, painter, widget);
            }
            return;
        }
        break;
    case CE_HeaderSection: {
        const auto section = theme().widgetAppearance().visual(widget, option->state, u"section", appearanceStates(option));
        if (section.background.isValid() || section.borderSpecified) paintVisual(painter, option->rect, section);
        else QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    case CE_HeaderLabel:
        if (const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option)) {
            QStyleOptionHeader copy = *header;
            const auto section = theme().widgetAppearance().visual(widget, option->state, u"section", appearanceStates(option));
            configurePalette(copy.palette, section);
            QFont font = section.font.resolve(painter->font());
            font.setResolveMask(font.resolveMask() | section.font.resolveMask());
            copy.fontMetrics = QFontMetrics(font);
            painter->save();
            painter->setFont(font);
            QProxyStyle::drawControl(element, &copy, painter, widget);
            painter->restore();
            return;
        }
        break;
    case CE_HeaderEmptyArea:
        paintVisual(painter, option->rect, theme().widgetAppearance().visual(widget, option->state, u"section", {QStringLiteral("last")}));
        return;
    case CE_ItemViewItem:
        if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option)) {
            QStyleOptionViewItem copy = *item;
            const auto itemVisual = theme().widgetAppearance().visual(widget, option->state, u"item", appearanceStates(option));
            if (itemVisual.foreground.isValid())
                copy.palette.setColor(copy.state & State_Selected ? QPalette::HighlightedText : QPalette::Text,
                                      itemVisual.foreground);
            QProxyStyle::drawControl(element, &copy, painter, widget);
            return;
        }
        break;
    case CE_TabBarTab:
        drawControl(CE_TabBarTabShape, option, painter, widget);
        drawControl(CE_TabBarTabLabel, option, painter, widget);
        return;
    case CE_TabBarTabShape:
        paintVisual(painter, option->rect, theme().widgetAppearance().visual(widget, option->state, u"tab", appearanceStates(option)), true);
        return;
    case CE_TabBarTabLabel:
        if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option)) {
            QStyleOptionTab copy = *tab;
            configurePalette(copy.palette, theme().widgetAppearance().visual(widget, option->state, u"tab"));
            QProxyStyle::drawControl(element, &copy, painter, widget);
            return;
        }
        break;
    case CE_MenuItem:
        if (const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option)) {
            const bool separator = item->menuItemType == QStyleOptionMenuItem::Separator;
            const auto itemVisual = theme().widgetAppearance().visual(widget, option->state,
                                                                       separator ? u"separator" : u"item");
            if (separator) {
                const QRect divider = menuDividerRect(*item, widget);
                paintVisual(painter, divider, itemVisual, true);
                if (item->text.isEmpty()) return;
                const QRect title = option->rect.adjusted(0, divider.height(), 0, 0);
                const auto section = theme().widgetAppearance().visual(widget, option->state, u"section");
                painter->save();
                painter->setFont(section.font.resolve(item->font));
                painter->setPen(section.foreground);
                painter->drawText(visualRect(option->direction, option->rect, title.marginsRemoved(section.padding)),
                    visualAlignment(option->direction, Qt::AlignLeft) | Qt::AlignVCenter
                        | Qt::TextSingleLine | Qt::TextHideMnemonic, item->text);
                painter->restore();
            } else {
                QStyleOptionMenuItem copy = *item;
                configurePalette(copy.palette, itemVisual);
                if ((copy.state & State_Selected) && itemVisual.background.isValid())
                    copy.palette.setColor(QPalette::Highlight, itemVisual.background);
                if ((copy.state & State_Selected) && itemVisual.foreground.isValid())
                    copy.palette.setColor(QPalette::HighlightedText, itemVisual.foreground);
                QtControlSkin(theme().snapshot()).paintPopupItem(*painter, copy, widget);
            }
            return;
        }
        break;
    case CE_MenuBarItem:
        if (const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option)) {
            const auto itemVisual = theme().widgetAppearance().visual(widget, option->state, u"item");
            paintVisual(painter, option->rect.marginsAdded(itemVisual.padding + itemVisual.borders), itemVisual);
            QStyleOptionMenuItem copy = *item;
            configurePalette(copy.palette, itemVisual);
            QCommonStyle::drawControl(element, &copy, painter, widget);
            return;
        }
        break;
    case CE_ToolBar:
        if (!widget->testAttribute(Qt::WA_StyledBackground)) paintVisual(painter, option->rect, visual);
        return;
    case CE_MenuBarEmptyArea:
    case CE_MenuEmptyArea:
        return;
    case CE_SizeGrip:
        if (visual.background.isValid() || visual.borderSpecified || !visual.image.isNull()) {
            paintVisual(painter, option->rect, visual);
            return;
        }
        break;
    case CE_Splitter: {
        const QWidget* owner = qobject_cast<const QSplitterHandle*>(widget) ? widget->parentWidget() : widget;
        paintVisual(painter, option->rect, theme().widgetAppearance().visual(owner, option->state, u"handle"), true);
        return;
    }
    case CE_ProgressBarGroove:
        if (widget->property("shellRole") == QLatin1String("statusProgress")) paintVisual(painter, option->rect, visual);
        else QProxyStyle::drawControl(element, option, painter, widget);
        return;
    case CE_ProgressBarContents:
        if (const auto* progress = qstyleoption_cast<const QStyleOptionProgressBar*>(option)) {
            const auto chunk = theme().widgetAppearance().visual(widget, option->state, u"chunk");
            if (!chunk.background.isValid() || (progress->minimum == 0 && progress->maximum == 0)) {
                QStyleOptionProgressBar copy = *progress;
                if (chunk.background.isValid()) copy.palette.setColor(QPalette::Highlight, chunk.background);
                QProxyStyle::drawControl(element, &copy, painter, widget);
                return;
            }
            QRect rect = progress->rect;
            const qint64 range = qint64(progress->maximum) - progress->minimum;
            const qreal fraction = range > 0
                ? std::clamp(qreal(qint64(progress->progress) - progress->minimum) / range, qreal(0), qreal(1)) : 0.5;
            const bool horizontal = progress->state & State_Horizontal;
            if (horizontal) {
                const int extent = static_cast<int>(rect.width() * fraction);
                const bool reverse = progress->invertedAppearance != (progress->direction == Qt::RightToLeft);
                if (reverse) rect.setLeft(rect.right() - extent + 1); else rect.setWidth(extent);
            } else {
                const int extent = static_cast<int>(rect.height() * fraction);
                if (progress->invertedAppearance) rect.setHeight(extent); else rect.setTop(rect.bottom() - extent + 1);
            }
            paintVisual(painter, rect, chunk);
            return;
        }
        break;
    case CE_ProgressBarLabel:
        if (const auto* progress = qstyleoption_cast<const QStyleOptionProgressBar*>(option)) {
            QStyleOptionProgressBar copy = *progress;
            configurePalette(copy.palette, visual);
            if (visual.textAlignment != Qt::Alignment())
                drawItemText(painter, copy.rect, visual.textAlignment | Qt::TextSingleLine, copy.palette,
                             copy.state & State_Enabled, copy.text, QPalette::Text);
            else QProxyStyle::drawControl(element, &copy, painter, widget);
            return;
        }
        break;
    case CE_ScrollBarSlider:
    case CE_ScrollBarAddPage:
    case CE_ScrollBarSubPage:
    case CE_ScrollBarAddLine:
    case CE_ScrollBarSubLine: {
        const QStringView part = element == CE_ScrollBarSlider ? u"handle" : element == CE_ScrollBarAddPage ? u"add-page"
            : element == CE_ScrollBarSubPage ? u"sub-page" : element == CE_ScrollBarAddLine ? u"add-line" : u"sub-line";
        paintVisual(painter, option->rect, theme().widgetAppearance().visual(widget, option->state, part, appearanceStates(option)), true);
        return;
    }
    default:
        break;
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

void HarkenStyle::drawComplexControl(ComplexControl control,
                                     const QStyleOptionComplex* option,
                                     QPainter* painter, const QWidget* widget) const
{
    if (!widget) {
        QProxyStyle::drawComplexControl(control, option, painter, widget);
        return;
    }
    const auto visual = theme().widgetAppearance().visual(widget, option->state, {}, appearanceStates(option));
    if (control == CC_ComboBox) {
        if (const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option)) {
            paintVisual(painter, combo->rect, visual, true);
            if (combo->subControls & SC_ComboBoxArrow) {
                QStyleOption arrow = *combo;
                arrow.rect = subControlRect(control, combo, SC_ComboBoxArrow, widget);
                const auto image = theme().widgetAppearance().visual(widget, option->state, u"down-arrow");
                if (!image.image.isEmpty()) paintVisual(painter, arrow.rect, image);
                else drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widget);
            }
            return;
        }
    }
    if (control == CC_ToolButton) {
        if (const auto* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option)) {
            paintVisual(painter, tool->rect, visual);
            QStyleOptionToolButton label = *tool;
            label.rect = tool->rect.marginsRemoved(visual.padding + visual.borders);
            label.features &= ~(QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup);
            drawControl(CE_ToolButtonLabel, &label, painter, widget);
            if (!(tool->features & QStyleOptionToolButton::MenuButtonPopup)
                && (tool->features & QStyleOptionToolButton::HasMenu)) {
                const auto indicator = theme().widgetAppearance().visual(widget, option->state, u"menu-indicator");
                if (indicator.image.isNull() || !indicator.image.isEmpty()) {
                    QStyleOption arrow = *tool;
                    const QSize size(indicator.size.width() >= 0 ? indicator.size.width() : 13,
                                     indicator.size.height() >= 0 ? indicator.size.height() : 13);
                    arrow.rect = alignedRect(tool->direction, Qt::AlignRight | Qt::AlignBottom,
                                             size, tool->rect.marginsRemoved(visual.borders));
                    if (!indicator.image.isEmpty()) paintVisual(painter, arrow.rect, indicator);
                    else drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widget);
                }
            }
            return;
        }
    }
    if (control == CC_SpinBox) {
        paintVisual(painter, option->rect, visual);
        return;
    }
    if (control == CC_Slider) {
        if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
            const auto states = appearanceStates(option);
            const auto grooveVisual = theme().widgetAppearance().visual(widget, option->state, u"groove", states);
            if (grooveVisual.size.width() < 0 && grooveVisual.size.height() < 0) {
                paintVisual(painter, option->rect, visual);
                QProxyStyle::drawComplexControl(control, option, painter, widget);
                return;
            }
            paintVisual(painter, option->rect, visual);
            const QRect groove = widget->style()->subControlRect(control, option, SC_SliderGroove, widget);
            const QRect handle = widget->style()->subControlRect(control, option, SC_SliderHandle, widget);
            if (slider->subControls & SC_SliderGroove) {
                paintVisual(painter, groove, grooveVisual);
                QRect before = groove;
                QRect after = groove;
                if (slider->orientation == Qt::Horizontal) {
                    before.setRight(handle.x() + handle.width() / 2);
                    after.setLeft(handle.x() + handle.width() / 2 + 1);
                } else {
                    before.setBottom(handle.y() + handle.height() / 2);
                    after.setTop(handle.y() + handle.height() / 2 + 1);
                }
                paintVisual(painter, before, theme().widgetAppearance().visual(widget, option->state, u"sub-page", states));
                paintVisual(painter, after, theme().widgetAppearance().visual(widget, option->state, u"add-page", states));
            }
            if (slider->subControls & SC_SliderHandle) {
                auto state = option->state;
                if (!(slider->activeSubControls & SC_SliderHandle)) state &= ~(State_MouseOver | State_Sunken);
                paintVisual(painter, handle, theme().widgetAppearance().visual(widget, state, u"handle", states));
            }
            return;
        }
    }
    if (control == CC_ScrollBar) {
        if (const auto* scroll = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
            paintVisual(painter, option->rect, visual);
            const std::array<std::pair<SubControl, QStringView>, 5> parts = {{
                {SC_ScrollBarSubPage, u"sub-page"}, {SC_ScrollBarAddPage, u"add-page"},
                {SC_ScrollBarSubLine, u"sub-line"}, {SC_ScrollBarAddLine, u"add-line"},
                {SC_ScrollBarSlider, u"handle"}}};
            for (const auto& [subControl, part] : parts) {
                if (!(scroll->subControls & subControl)) continue;
                auto state = scroll->state;
                if (!(scroll->activeSubControls & subControl)) state &= ~(State_MouseOver | State_Sunken);
                const auto partVisual = theme().widgetAppearance().visual(widget, state, part, appearanceStates(option));
                const QRect rect = widget->style()->subControlRect(control, option, subControl, widget);
                paintVisual(painter, rect, partVisual, true);
            }
            return;
        }
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

}
