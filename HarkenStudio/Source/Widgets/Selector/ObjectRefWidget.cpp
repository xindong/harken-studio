
#include "ObjectRefWidget.h"
#include "ObjectRefNavigation.h"
#include "Widgets/Common/ElidedLabel.h"

#include "RefDomainAdapter.h"
#include "SelectorWindow.h"
#include "Core/ThemeManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeAssetCatalog.h"
#include "Widgets/Shared/RefIdMime.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPixmap>
#include <QPointer>
#include <QStyle>
#include <QToolButton>

#include <utility>
#include <algorithm>

namespace harken::studio {

ObjectRefWidget::ObjectRefWidget(QWidget* parent)
    : QWidget(parent)
{
    refreshTimer_.setSingleShot(true);
    connect(&refreshTimer_, &QTimer::timeout, this, &ObjectRefWidget::refreshDisplay);
    auto& theme = ThemeManager::instance();
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAcceptDrops(true);
    setAttribute(Qt::WA_StyledBackground, true);

    auto* h = new QHBoxLayout(this);
    h->setSizeConstraint(QLayout::SetNoConstraint);

    iconLabel_ = new QLabel(this);
    iconLabel_->setAlignment(Qt::AlignCenter);
    iconLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
    h->addWidget(iconLabel_);

    nameLabel_ = new ElidedLabel(this);
    nameLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    nameLabel_->setObjectName(QStringLiteral("refName"));
    nameLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
    h->addWidget(nameLabel_, 1);

    pickButton_ = new QToolButton(this);
    pickButton_->setObjectName(QStringLiteral("refPick"));
    pickButton_->setIcon(theme.resolveIcon(
        QString::fromLatin1(ThemeAssetIds::SelectorTarget)).icon);
    ThemeManager::instance().bindMetrics(pickButton_, [this](const ThemeMetrics& metrics) {
        pickButton_->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
    });
    pickButton_->setAutoRaise(true);
    ThemeManager::instance().bindMetrics(pickButton_, [this](const ThemeMetrics& metrics) {
        pickButton_->setFixedSize(metrics.control.compactHeight, metrics.control.compactHeight);
    });
    pickButton_->setProperty("flatIconButton", true);
    pickButton_->setCursor(Qt::PointingHandCursor);
    h->addWidget(pickButton_);

    connect(pickButton_, &QToolButton::clicked, this, [this] { openSelector(); });
    connect(&theme, &ThemeManager::themeChanged, this,
            [this]() { refreshMetrics(); });
    connect(&theme, &ThemeManager::appearanceChanged, this, [this]() {
        pickButton_->setIcon(ThemeManager::instance().resolveIcon(
            QString::fromLatin1(ThemeAssetIds::SelectorTarget)).icon);
        refreshIcon();
        update();
    });
    bindChanged();

    refreshDisplay();
}

ObjectRefWidget::~ObjectRefWidget()
{
    cancelPendingSelection();
}

void ObjectRefWidget::bindChanged()
{
    refreshTimer_.stop();
    changeSubscription_.reset();
    if (ref_.isNull())
        return;
    changeSubscription_ = refDomainAdapter(domain_).connectChanged(this, [this] {
        if (!refreshTimer_.isActive())
            refreshTimer_.start(0);
    }, ref_);
}

void ObjectRefWidget::setRefDomain(RefDomain domain)
{
    if (domain_ == domain)
        return;
    cancelPendingSelection();
    domain_ = domain;
    ref_ = RefId{domain_, {}, 0};
    indeterminate_ = false;
    unresolvedReference_.clear();
    validationError_.clear();
    bindChanged();
    refreshDisplay();
}

void ObjectRefWidget::setSelectorEnabled(bool enabled)
{
    if (!enabled)
        cancelPendingSelection();
    selectorEnabled_ = enabled;
    updatePickVisibility();
    refreshDisplay();
}

void ObjectRefWidget::setReadOnly(bool readOnly)
{
    if (readOnly)
        cancelPendingSelection();
    readOnly_ = readOnly;
    updatePickVisibility();
    refreshDisplay();
}

void ObjectRefWidget::setLocked(bool locked)
{
    if (locked)
        cancelPendingSelection();
    locked_ = locked;
    updatePickVisibility();
    refreshDisplay();
}

void ObjectRefWidget::setRequired(bool required)
{
    if (required_ == required)
        return;
    required_ = required;
    refreshDisplay();
}

void ObjectRefWidget::setValidationError(const QString& error)
{
    if (validationError_ == error)
        return;
    validationError_ = error;
    refreshDisplay();
}

void ObjectRefWidget::setSupplementalToolTip(const QString& text)
{
    if (supplementalToolTip_ == text)
        return;
    supplementalToolTip_ = text;
    refreshToolTip();
}

void ObjectRefWidget::setFilterType(ProjectItem::Type type)
{
    if (filterType_ == type)
        return;
    cancelPendingSelection();
    filterType_ = type;
    refreshDisplay();
}

void ObjectRefWidget::setFilterTypes(std::vector<ProjectItem::Type> types)
{
    if (filterTypes_ == types)
        return;
    cancelPendingSelection();
    filterTypes_ = std::move(types);
    refreshDisplay();
}

void ObjectRefWidget::setDirectChildParentGuid(const QUuid& guid)
{
    if (directChildParentGuid_ == guid)
        return;
    cancelPendingSelection();
    directChildParentGuid_ = guid;
}

void ObjectRefWidget::setIsSelectable(std::function<bool(const RefId&)> predicate)
{
    cancelPendingSelection();
    isSelectable_ = std::move(predicate);
}

void ObjectRefWidget::setEditGuard(std::function<bool()> guard)
{
    cancelPendingSelection();
    editGuard_ = std::move(guard);
}

void ObjectRefWidget::setSelectionError(std::function<QString(const RefId&)> error)
{
    cancelPendingSelection();
    selectionError_ = std::move(error);
}

void ObjectRefWidget::cancelPendingSelection()
{
    ++selectionGeneration_;
    SelectorWindow::dismiss(this);
    setDropActive(false);
}

bool ObjectRefWidget::canEdit() const
{
    return isEnabled() && !readOnly_ && !locked_ && selectorEnabled_ && (!editGuard_ || editGuard_());
}

void ObjectRefWidget::setCompact(bool compact)
{
    compact_ = compact;
    updatePickVisibility();
    refreshDisplay();
}

void ObjectRefWidget::setCompactPickable(bool v)
{
    compactPickable_ = v;
    updatePickVisibility();
    refreshDisplay();
}

void ObjectRefWidget::updatePickVisibility()
{
    pickButton_->setVisible((!compact_ || compactPickable_) && !readOnly_ && !locked_ && selectorEnabled_);
}

bool ObjectRefWidget::event(QEvent* e)
{
    const bool handled = QWidget::event(e);
    if (iconLabel_ && nameLabel_ && pickButton_) {
        if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange)
            refreshMetrics();
        else if (e->type() == QEvent::DevicePixelRatioChange)
            refreshIcon();
        else if (e->type() == QEvent::EnabledChange && isDimmed()) {
            refreshIcon();
            refreshStyle();
        } else if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest)
            refreshLayout();
        else if (e->type() == QEvent::ToolTipChange)
            nameLabel_->setToolTip(toolTip());
    }
    return handled;
}

void ObjectRefWidget::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && hasItem_ && !ref_.isNull())
        ObjectRefNavigation::locate(this, ref_);
    QWidget::mousePressEvent(e);
}

void ObjectRefWidget::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && hasItem_ && !ref_.isNull()) {
        const RefId id = ref_;
        QMetaObject::invokeMethod(this, [this, id] {
            if (domain_ == id.domain && ref_ == id && refDomainAdapter(id.domain).exists(id))
                ObjectRefNavigation::navigate(this, id);
        }, Qt::QueuedConnection);
    }
    QWidget::mouseDoubleClickEvent(e);
}

void ObjectRefWidget::enterEvent(QEnterEvent* e)
{
    setHovered(true);
    QWidget::enterEvent(e);
}

void ObjectRefWidget::leaveEvent(QEvent* e)
{
    setHovered(false);
    QWidget::leaveEvent(e);
}

void ObjectRefWidget::setHovered(bool hovered)
{
    QtControlSkin::setSemanticProperty(this, "hovered", hovered);
}

void ObjectRefWidget::assign(const RefId& ref, const QString& unresolved, bool indeterminate)
{
    if (ref_ != ref || unresolvedReference_ != unresolved || indeterminate_ != indeterminate)
        cancelPendingSelection();
    unresolvedReference_ = unresolved;
    indeterminate_ = indeterminate;
    validationError_.clear();
    if (ref_ != ref) {
        ref_ = ref;
        bindChanged();
    }
    refreshDisplay();
}

void ObjectRefWidget::setCurrentRef(const RefId& ref)
{
    assign(ref.domain == domain_ ? ref : RefId{domain_, {}, 0}, {}, false);
}

void ObjectRefWidget::setCurrentGuid(const QUuid& guid)
{
    setCurrentRef(RefId::projectObject(guid));
}

void ObjectRefWidget::setCurrentSourceId(uint32_t sourceId)
{
    setCurrentRef(RefId::audioAsset(sourceId));
}

void ObjectRefWidget::setUnresolvedReference(const QString& stableId)
{
    assign(RefId{domain_, {}, 0}, stableId, false);
}

void ObjectRefWidget::setIndeterminate()
{
    assign(RefId{domain_, {}, 0}, {}, true);
}

void ObjectRefWidget::setInherited(bool inherited, const QString& tooltip)
{
    inheritedTooltip_ = tooltip;
    if (inherited_ == inherited) {
        if (inherited_) refreshDisplay();
        return;
    }
    cancelPendingSelection();
    inherited_ = inherited;
    refreshDisplay();
}

void ObjectRefWidget::refreshDisplay()
{
    const IRefDomainAdapter& adapter = refDomainAdapter(domain_);
    hasItem_ = adapter.exists(ref_);
    refreshMetrics();
    if (hasItem_)
        nameLabel_->setText(adapter.displayName(ref_));
    else if (!unresolvedReference_.isEmpty() || !ref_.isNull())
        nameLabel_->setText(tr("Missing"));
    else
        nameLabel_->setText(indeterminate_ ? QString() : noneLabel(adapter.typeName({filterType_, filterTypes_})));
    refreshToolTip();
    pickButton_->setIcon(ThemeManager::instance().resolveIcon(
        QString::fromLatin1(ThemeAssetIds::SelectorTarget)).icon);
    refreshIcon();

    setCursor(hasItem_ ? Qt::PointingHandCursor : Qt::ArrowCursor);
    refreshStyle();
}

void ObjectRefWidget::refreshToolTip()
{
    QString tip;
    if (hasItem_) {
        const QString target = refDomainAdapter(domain_).tooltip(ref_);
        tip = target;
        if (inherited_)
            tip = inheritedTooltip_.isEmpty()
                ? tr("Inherited routing: %1\nSelect a bus to override.").arg(target)
                : inheritedTooltip_.arg(target);
    } else if (!unresolvedReference_.isEmpty() || !ref_.isNull()) {
        const QString missing = !unresolvedReference_.isEmpty() ? unresolvedReference_
            : ref_.domain == RefDomain::ProjectObject ? ref_.guid.toString(QUuid::WithoutBraces)
                                                       : QString();
        tip = missing.isEmpty()
            ? tr("The referenced object no longer exists.")
            : tr("Missing: %1").arg(missing);
    } else if (required_ && !inherited_ && !indeterminate_) {
        tip = tr("No object selected.");
    }
    if (!validationError_.isEmpty())
        tip = validationError_;
    if (!supplementalToolTip_.isEmpty())
        tip += (tip.isEmpty() ? QString() : QStringLiteral("\n")) + supplementalToolTip_;
    setToolTip(tip);
}

void ObjectRefWidget::refreshMetrics()
{
    const int extent = ThemeManager::instance().metrics().iconExtent;
    iconLabel_->setFixedSize(extent, extent);
    refreshLayout();
}

QSize ObjectRefWidget::minimumSizeHint() const
{
    return QSize(0, QWidget::minimumSizeHint().height());
}

void ObjectRefWidget::refreshLayout()
{
    auto* h = static_cast<QHBoxLayout*>(layout());
    const auto& metrics = ThemeManager::instance().metrics();
    h->setSpacing(metrics.layout.controlGap);
    const int left = compact_ ? metrics.spacingXSmall : metrics.spacingSmall;
    const int right = compact_ ? metrics.spacingSmall : metrics.spacingXSmall;
    const int buttonWidth = pickButton_->isHidden() ? 0 : pickButton_->width();
    const int kept = buttonWidth > 0 ? buttonWidth : iconLabel_->width();
    const int padding = std::clamp(contentsRect().width() - kept, 0, left + right);
    const int leftPadding = std::min(left, padding);
    h->setContentsMargins(leftPadding, 0, padding - leftPadding, 0);
    const int available = contentsRect().width() - padding;
    iconLabel_->setVisible(hasItem_ && available >= iconLabel_->width()
        + (buttonWidth > 0 ? buttonWidth + 2 * h->spacing() : 0));
    nameLabel_->setVisible(available >= (buttonWidth > 0 ? buttonWidth + h->spacing() : 0));
}

void ObjectRefWidget::refreshIcon()
{
    if (!hasItem_) {
        iconLabel_->clear();
        return;
    }
    const auto& adapter = refDomainAdapter(domain_);
    const QIcon icon = adapter.icon(ref_, adapter.isAvailable(ref_)
        ? QColor() : ThemeManager::instance().colors().error);
    iconLabel_->setPixmap(icon.pixmap(iconLabel_->size(), devicePixelRatioF(),
                                     isDimmed() ? QIcon::Disabled : QIcon::Normal));
}

void ObjectRefWidget::refreshStyle()
{
    const bool dim = isDimmed();
    nameLabel_->setEnabled(!dim);
    const bool invalid = !validationError_.isEmpty()
        || (hasItem_ && !refDomainAdapter(domain_).isAvailable(ref_))
        || (!hasItem_ && (!ref_.isNull() || !unresolvedReference_.isEmpty()
                         || (required_ && !inherited_ && !indeterminate_)));
    QtControlSkin::setSemanticProperty(this, "inputInvalid", invalid);
    QtControlSkin::setSemanticProperty(this, "dimmed", dim);
    QtControlSkin::setSemanticProperty(nameLabel_, "inherited", inherited_);
    QtControlSkin::setSemanticProperty(nameLabel_, "inputInvalid", invalid);
}

void ObjectRefWidget::openSelector(QWidget* anchor)
{
    if (!canEdit())
        return;
    cancelPendingSelection();
    SelectorRequest req;
    req.title = selectorTitle_;
    req.domain = domain_;
    req.filterType = filterType_;
    req.filterTypes = filterTypes_;
    req.directChildParentGuid = directChildParentGuid_;
    if (!inherited_ && !indeterminate_ && unresolvedReference_.isEmpty())
        req.currentRef = ref_;
    req.noneError = [this] { return noneError(); };
    req.isSelectable = isSelectable_;
    req.selectionError = selectionError_;
    QPointer<ObjectRefWidget> self(this);
    req.onSelected = [self, generation = selectionGeneration_](const RefId& id) {
        if (self && self->selectionGeneration_ == generation)
            self->applySelection(id);
    };
    SelectorWindow::open(req, this, anchor
        ? std::optional(QRect(anchor->mapToGlobal(QPoint()), anchor->size())) : std::nullopt);
}

void ObjectRefWidget::applySelection(const RefId& ref)
{
    if (!canAcceptRef(ref))
        return;
    inherited_ = false;
    setCurrentRef(ref);
    emit refChanged(ref);
}

QString ObjectRefWidget::noneError() const
{
    if (required_)
        return tr("This reference cannot be empty.");
    return selectionError_ ? selectionError_(RefId{domain_, {}, 0}) : QString();
}

bool ObjectRefWidget::canAcceptRef(const RefId& ref) const
{
    if (!canEdit() || ref.domain != domain_)
        return false;
    if (ref.isNull())
        return noneError().isEmpty();
    const IRefDomainAdapter& adapter = refDomainAdapter(domain_);
    return adapter.exists(ref)
        && adapter.matchesFilter(ref, {filterType_, filterTypes_, directChildParentGuid_})
        && (!isSelectable_ || isSelectable_(ref))
        && (!selectionError_ || selectionError_(ref).isEmpty());
}

bool ObjectRefWidget::canAcceptMime(const QMimeData* mime) const
{
    const RefId ref = RefIdMime::readSingle(mime, domain_);
    return !ref.isNull() && canAcceptRef(ref);
}

void ObjectRefWidget::dragEnterEvent(QDragEnterEvent* e)
{
    if (!canAcceptMime(e->mimeData())) {
        e->ignore();
        return;
    }
    e->setDropAction(Qt::CopyAction);
    e->accept();
    setDropActive(true);
}

void ObjectRefWidget::dragMoveEvent(QDragMoveEvent* e)
{
    if (!canAcceptMime(e->mimeData())) {
        e->ignore();
        return;
    }
    e->setDropAction(Qt::CopyAction);
    e->accept();
}

void ObjectRefWidget::dragLeaveEvent(QDragLeaveEvent* e)
{
    setDropActive(false);
    QWidget::dragLeaveEvent(e);
}

void ObjectRefWidget::dropEvent(QDropEvent* e)
{
    setDropActive(false);
    if (!canAcceptMime(e->mimeData())) {
        e->ignore();
        return;
    }
    const RefId id = RefIdMime::readSingle(e->mimeData(), domain_);
    e->setDropAction(Qt::CopyAction);
    e->accept();
    if (inherited_ || id != ref_)
        applySelection(id);
}

void ObjectRefWidget::setDropActive(bool active)
{
    if (dropActive_ == active)
        return;
    dropActive_ = active;
    setProperty("dropActive", active);
    style()->unpolish(this);
    style()->polish(this);
}

void ObjectRefWidget::contextMenuEvent(QContextMenuEvent* e)
{
    const bool canReset = inheritSupport_ && !inherited_;
    const bool canClear = !inherited_ && !isNone() && noneError().isEmpty();
    if (!canEdit() || (!canReset && !canClear)) {
        QWidget::contextMenuEvent(e);
        return;
    }
    QPointer<ObjectRefWidget> self(this);
    QMenu menu;
    QAction* reset = canReset ? menu.addAction(tr("Reset to Inherited")) : nullptr;
    QAction* clear = canClear ? menu.addAction(tr("Clear Reference")) : nullptr;
    const uint64_t generation = selectionGeneration_;
    QAction* chosen = menu.exec(e->globalPos());
    if (!self || !chosen || self->selectionGeneration_ != generation || !self->canEdit())
        return;
    const RefId none{self->domain_, {}, 0};
    if (chosen == clear)
        self->applySelection(none);
    else if (chosen == reset)
        emit self->refChanged(none);
}

}
