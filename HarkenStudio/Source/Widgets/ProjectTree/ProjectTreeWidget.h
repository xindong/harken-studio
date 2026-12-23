
#pragma once

#include "Widgets/Shared/TreeExpansionWidget.h"

#include "Core/ContextInfo.h"
#include "Core/ProjectTypes.h"
#include "Core/ToolTip.h"
#include "Widgets/Common/AudioDropTarget.h"

#include <optional>

class QMouseEvent;

namespace harken::studio {

class ProjectTreePanel;

class ProjectTreeWidget : public TreeExpansionWidget, public AudioDropTarget, public IContextInfoSource,
                          public IItemViewToolTipSource
{
    Q_OBJECT

public:
    explicit ProjectTreeWidget(QWidget* parent = nullptr);

    void setPanel(ProjectTreePanel* panel) { panel_ = panel; }

    void setExternalDropHighlight(const QPoint& localPos, bool hasAudio);
    void clearExternalDropHighlight();
    ProjectItem* projectItemAt(const QPoint& localPos) const;

    ContextTopic contextTopicAt(const QPoint& pos) const override;
    QString itemToolTipAt(const QPoint& pos, QRect& area) const override;

    bool canDropSelectionOn(ProjectItem* target) const;
    QList<ProjectItem*> itemsAcceptedBy(ProjectItem* target) const;
    void showDropPreview(const QPoint& position, const QString& text);
    bool canDropSelectionAtBucketRoot(const QString& bucketKey) const;
    bool canDropSelectionIntoFolderRow(QTreeWidgetItem* row) const;
    void selectAll() override;

signals:
    void internalMoveRequested(ProjectItem* item,
                               ProjectItem* newParent,
                               const QString& bucketKey,
                               const QString& folderPath,
                               bool folderAddressValid);
    void externalFilesDropped(const QStringList& filePaths, QTreeWidgetItem* targetItem, const QString& bucketKey);

protected:
    bool event(QEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void startDrag(Qt::DropActions actions) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override;
    void drawRow(QPainter* painter, const QStyleOptionViewItem& option,
                 const QModelIndex& index) const override;
    void drawBranches(QPainter* painter, const QRect& rect,
                      const QModelIndex& index) const override;

private:
    QRect auditionMarkerAt(const QPoint& pos) const;
    void updateAuditionMarkerPointer(std::optional<QPoint> position);
    void clearDropHighlight();
    QList<ProjectItem*> draggedItems() const;
    QList<PhysicalFolder*> draggedFolders() const;

    ProjectTreePanel* panel_ = nullptr;
    QList<QUuid> draggedGuids_;
    QList<PhysicalFolder*> draggedFolders_;
    bool typedDrag_ = false;
    QTreeWidgetItem* highlightedItem_ = nullptr;
    QList<QTreeWidgetItem*> mousePressSelection_;
    QTreeWidgetItem* mousePressCurrent_ = nullptr;
    bool additiveSelection_ = false;
    QUuid auditionMarkerPressed_;
    bool mouseReleaseHandled_ = false;
    QString dropPreview_;
};

}
