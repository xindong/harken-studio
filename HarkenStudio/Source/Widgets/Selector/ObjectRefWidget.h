
#pragma once

#include "Core/ProjectTypes.h"
#include "Widgets/Shared/RefDomain.h"

#include <QTimer>
#include <QWidget>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class QLabel;
class QMimeData;
class QToolButton;

namespace harken::studio {

class ObjectRefWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ObjectRefWidget(QWidget* parent = nullptr);
    ~ObjectRefWidget() override;

    void setRefDomain(RefDomain domain);
    RefDomain refDomain() const noexcept { return domain_; }

    void setFilterType(ProjectItem::Type t);
    ProjectItem::Type filterType() const noexcept { return filterType_; }
    void setFilterTypes(std::vector<ProjectItem::Type> types);
    void setDirectChildParentGuid(const QUuid& guid);

    void setSelectorTitle(const QString& title) { selectorTitle_ = title; }
    void setSelectorEnabled(bool enabled);
    void setReadOnly(bool readOnly);
    void setLocked(bool locked);
    void setRequired(bool required);
    void setValidationError(const QString& error);
    void setSupplementalToolTip(const QString& text);
    enum class EmptyRole { Placeholder, Value };
    void setEmptyText(const QString& text, EmptyRole role = EmptyRole::Placeholder);
    bool isLocked() const noexcept { return locked_; }
    QSize minimumSizeHint() const override;
    void setCompact(bool compact);
    void setCompactPickable(bool v);
    void setIsSelectable(std::function<bool(const RefId&)> pred);
    void setSelectionError(std::function<QString(const RefId&)> error);
    void setEditGuard(std::function<bool()> guard);
    void cancelPendingSelection();
    void openSelector(QWidget* anchor = nullptr);

    void setCurrentRef(const RefId& ref);
    void setCurrentGuid(const QUuid& guid);
    void setCurrentSourceId(uint32_t sourceId);
    void setUnresolvedReference(QString stableId);
    RefId currentRef() const noexcept { return ref_; }
    QUuid currentGuid() const noexcept { return ref_.domain == RefDomain::ProjectObject ? ref_.guid : QUuid(); }
    uint32_t currentSourceId() const noexcept { return ref_.domain == RefDomain::AudioAsset ? ref_.sourceId : 0; }

    bool canAcceptRef(const RefId& ref) const;

    void setInheritSupport(bool supported) { inheritSupport_ = supported; }
    void setInherited(bool inherited, const QString& tooltip = {});
    bool isInherited() const noexcept { return inherited_; }

    void setClearSupport(bool supported) { clearSupport_ = supported; }
    void setClearText(const QString& text) { clearText_ = text; }

signals:
    void refChanged(const harken::studio::RefId& newRef);

protected:
    bool event(QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    void bindChanged();
    void applySelection(const RefId& ref);
    bool canEdit() const;
    bool isDimmed() const { return locked_ || !selectorEnabled_; }
    bool canAcceptMime(const QMimeData* mime) const;
    void refreshDisplay();
    void refreshToolTip();
    void refreshMetrics();
    void refreshLayout();
    void refreshIcon();
    void refreshStyle();
    void updatePickVisibility();
    void setHovered(bool hovered);
    void setDropActive(bool active);

    RefDomain domain_ = RefDomain::ProjectObject;
    ProjectItem::Type filterType_ = ProjectItem::Type::Bus;
    std::vector<ProjectItem::Type> filterTypes_;
    QUuid directChildParentGuid_;
    QString selectorTitle_;
    QString unresolvedReference_;
    QString validationError_;
    QString supplementalToolTip_;
    QString emptyText_;
    QString clearText_ = tr("Clear Reference");
    EmptyRole emptyRole_ = EmptyRole::Placeholder;
    RefId ref_;
    bool readOnly_ = false;
    bool locked_ = false;
    bool required_ = true;
    bool selectorEnabled_ = true;
    bool compact_ = false;
    bool compactPickable_ = false;
    bool dropActive_ = false;
    bool hasItem_ = false;
    bool inherited_ = false;
    bool inheritSupport_ = false;
    bool clearSupport_ = false;
    QString inheritedTooltip_;
    std::function<bool(const RefId&)> isSelectable_;
    std::function<QString(const RefId&)> selectionError_;
    std::function<bool()> editGuard_;
    uint64_t selectionGeneration_ = 0;
    std::unique_ptr<QObject> changeSubscription_;
    QTimer refreshTimer_;
    QLabel* iconLabel_ = nullptr;
    QLabel* nameLabel_ = nullptr;
    QToolButton* pickButton_ = nullptr;
};

}
