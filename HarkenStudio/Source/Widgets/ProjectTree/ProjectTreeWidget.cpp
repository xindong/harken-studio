
#include "ProjectTreeWidget.h"
#include "ProjectTreePanel.h"
#include "Widgets/Shared/PartArrivalText.h"
#include "Widgets/Shared/ProjectItemMime.h"
#include "Widgets/Shared/TreeRowStyle.h"
#include "Core/ProjectManager.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"

#include "Core/MessageBox.h"
#include <QDrag>
#include <QDropEvent>
#include <QDragMoveEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QContextMenuEvent>
#include <QPainter>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>

namespace harken::studio {

QString ProjectTreeWidget::itemToolTipAt(const QPoint& pos, QRect& area) const
{
    area = auditionMarkerAt(pos);
    if (area.isEmpty()) return {};
    return panel_->auditionTargetLocked_ ? tr("Unlock current audition target")
                                         : tr("Lock current audition target");
}

QRect ProjectTreeWidget::auditionMarkerAt(const QPoint& pos) const
{
    const auto index = indexAt(pos);
    const auto* delegate = dynamic_cast<const TreeRowStyle::ItemRowDelegate*>(itemDelegateForIndex(index));
    if (!panel_ || !index.isValid() || !delegate) return {};
    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.rect = visualRect(index);
    const auto marker = delegate->auditionMarkerRect(option, index);
    return marker.contains(pos) ? marker : QRect();
}

namespace {
constexpr int kBucketRole = TreeRowStyle::kBucketRole;

class PhysicalFolderMimeData final : public QMimeData
{
public:
    QList<PhysicalFolder*> folders;
};

bool canMoveFolder(const PhysicalFolder* folder, const PhysicalFolder* parent, const QString& bucket)
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project || project->folderBucket(folder) != bucket || folder->parent == parent)
        return false;
    for (auto* cursor = parent; cursor; cursor = cursor->parent)
        if (cursor == folder) return false;
    return true;
}
}

ProjectTreeWidget::ProjectTreeWidget(QWidget* parent)
    : TreeExpansionWidget(parent)
    , AudioDropTarget()
{
    setObjectName("ProjectTreeWidget");
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);

    QScrollBar* scrollBar = verticalScrollBar();
    connect(scrollBar, &QScrollBar::rangeChanged, scrollBar,
            [scrollBar](int minimum, int maximum) {
                scrollBar->setEnabled(minimum < maximum);
            });
    scrollBar->setEnabled(scrollBar->minimum() < scrollBar->maximum());
    connect(this, &QTreeWidget::itemClicked, this, [this] {
        mouseReleaseHandled_ = true;
        if (panel_) panel_->activateTree(this, additiveSelection_);
    });
    connect(this, &QTreeWidget::itemExpanded, this, [this] { mouseReleaseHandled_ = true; });
    connect(this, &QTreeWidget::itemCollapsed, this, [this] { mouseReleaseHandled_ = true; });
}

bool ProjectTreeWidget::event(QEvent* event)
{
    if (event->type() == QEvent::ContextMenu
        && static_cast<QContextMenuEvent*>(event)->reason() == QContextMenuEvent::Keyboard) {
        QTreeWidgetItem* row = currentItem();
        if (row) scrollToItem(row);
        emit customContextMenuRequested(row ? visualItemRect(row).center() : QPoint(-1, -1));
        event->accept();
        return true;
    }
    return QTreeWidget::event(event);
}

bool ProjectTreeWidget::viewportEvent(QEvent* event)
{
    switch (event->type()) {
    case QEvent::DragEnter:
    case QEvent::DragMove:
    case QEvent::Drop:
        if (panel_ && static_cast<QDropEvent*>(event)->mimeData()->hasUrls()
            && panel_->treeForBucket(ItemTypeCatalog::kLayersFolderName) != this) {
            event->ignore();
            return true;
        }
        break;
    case QEvent::Enter:
        updateAuditionMarkerPointer(static_cast<QEnterEvent*>(event)->position().toPoint());
        break;
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
        updateAuditionMarkerPointer(static_cast<QMouseEvent*>(event)->position().toPoint());
        break;
    case QEvent::Leave:
    case QEvent::Hide:
        updateAuditionMarkerPointer(std::nullopt);
        break;
    default: break;
    }
    return TreeExpansionWidget::viewportEvent(event);
}

void ProjectTreeWidget::updateAuditionMarkerPointer(std::optional<QPoint> position)
{
    auto* delegate = dynamic_cast<TreeRowStyle::ItemRowDelegate*>(itemDelegate());
    if (!delegate) return;
    const auto previous = delegate->setAuditionMarkerPointer(position);
    const auto before = previous ? auditionMarkerAt(*previous) : QRect();
    const auto after = position ? auditionMarkerAt(*position) : QRect();
    if (before == after) return;
    if (!before.isEmpty()) viewport()->update(before);
    if (!after.isEmpty()) viewport()->update(after);
}

void ProjectTreeWidget::scrollContentsBy(int dx, int dy)
{
    const auto* delegate = dynamic_cast<const TreeRowStyle::ItemRowDelegate*>(itemDelegate());
    const auto pointer = delegate ? delegate->auditionMarkerPointer() : std::nullopt;
    const bool hovered = pointer && !auditionMarkerAt(*pointer).isEmpty();
    TreeExpansionWidget::scrollContentsBy(dx, dy);
    if (hovered || (pointer && !auditionMarkerAt(*pointer).isEmpty()))
        viewport()->update();
}

void ProjectTreeWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->matches(QKeySequence::SelectAll)) {
        selectAll();
        event->accept();
        return;
    }
    const auto selection = selectedItems();
    auto* current = currentItem();
    if (event->key() == Qt::Key_Escape && state() != QAbstractItemView::EditingState) {
        if (panel_) panel_->selectNone();
        else clearSelection();
        event->accept();
        return;
    }
    TreeExpansionWidget::keyPressEvent(event);
    if (panel_ && (selection != selectedItems() || current != currentItem())) {
        panel_->activateTree(this, event->modifiers().testFlag(Qt::ControlModifier));
        panel_->onSelectionChanged();
    }
}

void ProjectTreeWidget::selectAll()
{
    if (panel_) panel_->activateTree(this, false);
    TreeExpansionWidget::selectAll();
    if (panel_) panel_->onSelectionChanged();
}

void ProjectTreeWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        auditionMarkerPressed_ = QUuid();
        if (!auditionMarkerAt(event->position().toPoint()).isEmpty()) {
            auditionMarkerPressed_ = panel_->auditionTarget_;
            event->accept();
            return;
        }
    }
    additiveSelection_ = event->modifiers().testFlag(Qt::ControlModifier);
    if (panel_ && event->button() == Qt::RightButton) {
        auto* row = itemAt(event->position().toPoint());
        panel_->activateTree(this, row && row->isSelected());
    }
    mousePressSelection_ = selectedItems();
    mousePressCurrent_ = currentItem();
    TreeExpansionWidget::mousePressEvent(event);
    if (panel_ && event->button() == Qt::LeftButton && !itemAt(event->position().toPoint())
        && selectedItems().isEmpty()) {
        panel_->activateTree(this, additiveSelection_);
        panel_->onSelectionChanged();
        mousePressSelection_ = selectedItems();
        mousePressCurrent_ = currentItem();
    }
}

void ProjectTreeWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        const QSignalBlocker blocker(this);
        TreeExpansionWidget::mouseReleaseEvent(event);
        return;
    }
    if (!auditionMarkerPressed_.isNull()) {
        const auto target = auditionMarkerPressed_;
        auditionMarkerPressed_ = QUuid();
        if (panel_ && panel_->auditionTarget_ == target && !auditionMarkerAt(event->position().toPoint()).isEmpty())
            emit panel_->auditionTargetLockRequested(target);
        event->accept();
        return;
    }
    mouseReleaseHandled_ = false;
    TreeExpansionWidget::mouseReleaseEvent(event);
    if (panel_ && !mouseReleaseHandled_
        && (mousePressSelection_ != selectedItems() || mousePressCurrent_ != currentItem())) {
        panel_->activateTree(this, additiveSelection_);
        panel_->onSelectionChanged();
    }
}

void ProjectTreeWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && !auditionMarkerAt(event->position().toPoint()).isEmpty()) {
        mousePressEvent(event);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        const QSignalBlocker blocker(this);
        TreeExpansionWidget::mouseDoubleClickEvent(event);
        return;
    }
    TreeExpansionWidget::mouseDoubleClickEvent(event);
}

QMimeData* ProjectTreeWidget::mimeData(const QList<QTreeWidgetItem*>& items) const
{
    auto* mime = new PhysicalFolderMimeData;
    if (!panel_) return mime;

    QList<QUuid> guids;
    for (QTreeWidgetItem* treeItem : items) {
        ProjectItem* pi = panel_->projectItemForTreeItem(treeItem);
        if (pi && !pi->guid().isNull())
            guids.append(pi->guid());
        if (auto* folder = panel_->folderForTreeItem(treeItem))
            mime->folders.append(folder);
    }
    if (!guids.isEmpty()) ProjectItemMime::writeGuids(mime, guids);
    if (!mime->folders.isEmpty()) mime->setData("application/x-harken-physical-folders", {});
    return mime;
}

void ProjectTreeWidget::startDrag(Qt::DropActions)
{
    auto items = selectedItems();
    if (items.isEmpty()) return;
    if (panel_) {
        panel_->activateTree(this, additiveSelection_ || mousePressSelection_.contains(currentItem()));
        for (auto* tree : panel_->trees_)
            if (tree != this) items.append(tree->selectedItems());
    }
    QDrag drag(this);
    drag.setMimeData(mimeData(items));
    drag.setPixmap(items.first()->icon(0).pixmap(iconSize()));
    drag.exec(Qt::CopyAction | Qt::MoveAction, Qt::MoveAction);
    stopDragNavigation();
    clearDropHighlight();
    unsetCursor();
    mousePressSelection_ = selectedItems();
    mousePressCurrent_ = currentItem();
}

QList<ProjectItem*> ProjectTreeWidget::draggedItems() const
{
    QList<ProjectItem*> items;
    if (typedDrag_ || !draggedGuids_.isEmpty()) {
        for (const QUuid& guid : draggedGuids_) {
            if (auto* item = ProjectManager::instance().findItemByGuid(guid))
                items.append(item);
        }
    } else if (panel_) {
        for (auto* row : selectedItems()) {
            if (auto* item = panel_->projectItemForTreeItem(row))
                items.append(item);
        }
    }
    const auto selected = items;
    const auto folders = draggedFolders();
    for (ProjectItem* item : selected) {
        auto* row = panel_->treeItemForProjectItem(item);
        for (auto* parent = row ? row->parent() : nullptr; parent; parent = parent->parent()) {
            if (selected.contains(panel_->projectItemForTreeItem(parent))
                || folders.contains(panel_->folderForTreeItem(parent))) {
                items.removeOne(item);
                break;
            }
        }
    }
    return items;
}

QList<PhysicalFolder*> ProjectTreeWidget::draggedFolders() const
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project || !panel_) return {};
    auto folders = typedDrag_ ? draggedFolders_ : panel_->selectedFolders();
    folders.removeIf([project](const PhysicalFolder* folder) {
        return project->folderBucket(folder).isEmpty();
    });
    const auto selected = folders;
    folders.removeIf([&](const PhysicalFolder* folder) {
        for (auto* parent = folder->parent; parent; parent = parent->parent)
            if (selected.contains(parent)) return true;
        return false;
    });
    return folders;
}

bool ProjectTreeWidget::canDropSelectionOn(ProjectItem* target) const
{
    return !itemsAcceptedBy(target).isEmpty();
}

QList<ProjectItem*> ProjectTreeWidget::itemsAcceptedBy(ProjectItem* target) const
{
    if (!target || !panel_) return {};
    QList<ProjectItem*> accepted = draggedItems();
    accepted.removeIf([target](ProjectItem* source) {
        return ProjectTreePanel::wouldCreateCycle(source, target)
            || source->parent() == target
            || source == ProjectManager::instance().getMasterBusItem()
            || !ProjectManager::canBeChildOf(source->type, target->type);
    });
    return accepted;
}

bool ProjectTreeWidget::canDropSelectionIntoFolderRow(QTreeWidgetItem* row) const
{
    if (!row || !panel_) return false;

    const ProjectTreePanel::FolderRowAddress address = panel_->folderAddressForRow(row);
    if (!address.valid) return false;

    for (PhysicalFolder* source : draggedFolders())
        if (canMoveFolder(source, panel_->folderForTreeItem(row), address.bucketFolderName)) return true;

    for (ProjectItem* source : draggedItems()) {
        if (source == panel_->projectItemForTreeItem(row)) continue;
        if (ProjectTreePanel::canAddressItemAt(source, address)
            && (source->parent()
                || ProjectManager::instance().currentProject()->itemFolderPath(source) != address.relPath))
            return true;
    }
    return false;
}

bool ProjectTreeWidget::canDropSelectionAtBucketRoot(const QString& bucketKey) const
{
    if (bucketKey.isEmpty() || !panel_) return false;
    if (bucketKey == QString::fromLatin1(ItemTypeCatalog::kBussesFolderName))
        return canDropSelectionOn(ProjectManager::instance().getMasterBusItem());

    const std::vector<ProjectItem::Type> allowed =
        ProjectManager::allowedTopLevelTypesForBucket(bucketKey);
    if (allowed.empty()) return false;

    const auto dragged = draggedItems();
    const auto folders = draggedFolders();
    if (dragged.isEmpty() && folders.isEmpty()) return false;

    bool anyMoved = false;
    for (PhysicalFolder* folder : folders) {
        if (ProjectManager::instance().currentProject()->folderBucket(folder) != bucketKey) return false;
        anyMoved |= folder->parent != nullptr;
    }
    for (ProjectItem* source : dragged) {
        if (source == ProjectManager::instance().getMasterBusItem())
            return false;
        if (std::find(allowed.begin(), allowed.end(), source->type) == allowed.end())
            return false;
        anyMoved |= source->parent() != nullptr
            || (ItemTypeCatalog::isFolderAddressable(source->type)
                && ProjectManager::instance().currentProject()->folderForItem(source));
    }
    return anyMoved;
}

void ProjectTreeWidget::showDropPreview(const QPoint& position, const QString& text)
{
    if (dropPreview_ == text) return;
    dropPreview_ = text;
    if (text.isEmpty()) {
        ToolTip::hideText();
        return;
    }
    const int offset = ThemeManager::instance().metrics().controlHeight;
    ToolTip::showText(viewport()->mapToGlobal(position + QPoint(offset / 2, offset)), text, this);
}

void ProjectTreeWidget::clearDropHighlight()
{
    if (highlightedItem_)
    {
        highlightedItem_ = nullptr;
        viewport()->update();
    }
}

void ProjectTreeWidget::setExternalDropHighlight(const QPoint& localPos, bool hasAudio)
{
    clearDropHighlight();

    if (!hasAudio || !panel_)
        return;

    QTreeWidgetItem* targetItem = itemAt(localPos);
    if (!targetItem)
    {
        return;
    }

    ProjectItem* target = panel_->projectItemForTreeItem(targetItem);
    if (AudioImportGate::canDropOnTarget(target))
    {
        highlightedItem_ = targetItem;
        viewport()->update();
    }
}

void ProjectTreeWidget::clearExternalDropHighlight()
{
    clearDropHighlight();
}

void ProjectTreeWidget::drawRow(QPainter* painter, const QStyleOptionViewItem& option,
                                const QModelIndex& index) const
{
    QTreeWidget::drawRow(painter, option, index);
    if (highlightedItem_ && itemFromIndex(index) == highlightedItem_)
        TreeRowStyle::paintDropHighlight(painter, option.rect);
}

void ProjectTreeWidget::drawBranches(QPainter* painter, const QRect& rect,
                                     const QModelIndex& index) const
{
    if (index.data(kBucketRole).toBool())
        return;

    TreeRowStyle::paintBranches(painter, rect, index, model(), indentation(), isExpanded(index));
}

ProjectItem* ProjectTreeWidget::projectItemAt(const QPoint& localPos) const
{
    if (!panel_) return nullptr;
    QTreeWidgetItem* treeItem = itemAt(localPos);
    if (!treeItem) return nullptr;
    return panel_->projectItemForTreeItem(treeItem);
}

ContextTopic ProjectTreeWidget::contextTopicAt(const QPoint& pos) const
{
    const QPoint local = viewport()->mapFrom(this, pos);
    if (panel_) {
        if (const auto* folder = panel_->folderForTreeItem(itemAt(local))) {
            const auto* project = ProjectManager::instance().currentProject();
            return ContextTopic::forFolder(folder->name,
                project->folderBucket(folder) + QLatin1Char('/') + project->folderRelPath(folder));
        }
    }
    ProjectItem* item = projectItemAt(local);
    if (!item) return {};
    return ContextTopic::forObject(item->guid(), item->type, item->name());
}

void ProjectTreeWidget::dragEnterEvent(QDragEnterEvent* event)
{
    draggedGuids_.clear();
    draggedFolders_.clear();
    typedDrag_ = false;
    if (const auto* mime = dynamic_cast<const PhysicalFolderMimeData*>(event->mimeData()))
        draggedFolders_ = mime->folders;
    if (panel_ && (ProjectItemMime::hasGuids(event->mimeData()) || !draggedFolders_.isEmpty())) {
        typedDrag_ = true;
        draggedGuids_ = ProjectItemMime::readGuids(event->mimeData());
        if (draggedItems().isEmpty() && draggedFolders().isEmpty()) {
            event->ignore();
        } else {
            event->setDropAction(Qt::MoveAction);
            event->accept();
        }
        return;
    }
    if (canAcceptAudioDrop(event->mimeData()))
    {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    if (event->mimeData()->hasUrls())
    {
        for (const QUrl& url : event->mimeData()->urls())
        {
            if (QFileInfo(url.toLocalFile()).isDir())
            {
                event->setDropAction(Qt::CopyAction);
                event->accept();
                return;
            }
        }
    }
    QTreeWidget::dragEnterEvent(event);
}

void ProjectTreeWidget::dragMoveEvent(QDragMoveEvent* event)
{
    clearDropHighlight();
    QString preview;
    const auto showPreview = qScopeGuard([&] { showDropPreview(event->position().toPoint(), preview); });
    QTreeWidgetItem* targetItem = itemAt(event->position().toPoint());

    bool isExternalAudioDrag = canAcceptAudioDrop(event->mimeData());
    if (!isExternalAudioDrag && event->mimeData()->hasUrls())
    {
        for (const QUrl& url : event->mimeData()->urls())
        {
            if (QFileInfo(url.toLocalFile()).isDir())
            { isExternalAudioDrag = true; break; }
        }
    }
    if (event->mimeData()->hasUrls() && isExternalAudioDrag)
    {
        clearDropHighlight();

        if (!targetItem)
        {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            setCursor(Qt::DragCopyCursor);
            return;
        }

        if (!panel_)
        {
            event->ignore();
            return;
        }

        if (targetItem->data(0, kBucketRole).toBool())
        {
            if (AudioImportGate::bucketAcceptsAudioDrop(
                    panel_->bucketKeyForTreeItem(targetItem)))
            {
                event->setDropAction(Qt::CopyAction);
                event->accept();
                highlightedItem_ = targetItem;
                viewport()->update();
                setCursor(Qt::DragCopyCursor);
            }
            else
            {
                event->ignore();
                setCursor(Qt::ForbiddenCursor);
            }
            return;
        }

        if (panel_->folderForTreeItem(targetItem)) {
            event->ignore();
            setCursor(Qt::ForbiddenCursor);
            return;
        }
        ProjectItem* target = panel_->projectItemForTreeItem(targetItem);
        if (AudioImportGate::canDropOnTarget(target))
        {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            highlightedItem_ = targetItem;
            viewport()->update();
            setCursor(Qt::DragCopyCursor);
            preview = PartArrivalText::importPreview(
                static_cast<int>(event->mimeData()->urls().size()), target);
        }
        else
        {
            event->ignore();
            setCursor(Qt::ForbiddenCursor);
        }
        return;
    }

    if (!panel_)
    {
        QTreeWidget::dragMoveEvent(event);
        return;
    }

    ProjectItem* target = targetItem ? panel_->projectItemForTreeItem(targetItem)
                                     : nullptr;
    if (!target)
    {
        const bool canDrop = targetItem && targetItem->data(0, kBucketRole).toBool()
            ? canDropSelectionAtBucketRoot(panel_->bucketKeyForTreeItem(targetItem))
            : canDropSelectionIntoFolderRow(targetItem);
        if (canDrop)
        {
            event->setDropAction(Qt::MoveAction);
            event->accept();
            highlightedItem_ = targetItem;
            viewport()->update();
            unsetCursor();
            preview = PartArrivalText::preview(draggedItems(), nullptr);
        }
        else
        {
            event->ignore();
            setCursor(Qt::ForbiddenCursor);
        }
        return;
    }

    const bool ontoObject = canDropSelectionOn(target);
    if (ontoObject || canDropSelectionIntoFolderRow(targetItem))
    {
        event->setDropAction(Qt::MoveAction);
        event->accept();
        highlightedItem_ = targetItem;
        viewport()->update();
        unsetCursor();
        preview = ontoObject ? PartArrivalText::preview(itemsAcceptedBy(target), target)
                             : PartArrivalText::preview(draggedItems(), nullptr);
    }
    else
    {
        event->ignore();
        setCursor(Qt::ForbiddenCursor);
    }
}

void ProjectTreeWidget::dragLeaveEvent(QDragLeaveEvent* event)
{
    showDropPreview({}, {});
    draggedGuids_.clear();
    draggedFolders_.clear();
    typedDrag_ = false;
    clearDropHighlight();
    unsetCursor();
    QTreeWidget::dragLeaveEvent(event);
}

void ProjectTreeWidget::dropEvent(QDropEvent* event)
{
    showDropPreview({}, {});
    clearDropHighlight();
    unsetCursor();

    QTreeWidgetItem* targetItem = itemAt(event->position().toPoint());

    if (event->mimeData()->hasUrls())
    {
        bool hasAudioOrFolder = canAcceptAudioDrop(event->mimeData());

        if (!hasAudioOrFolder)
        {
            for (const QUrl& url : event->mimeData()->urls())
            {
                if (QFileInfo(url.toLocalFile()).isDir())
                {
                    hasAudioOrFolder = true;
                    break;
                }
            }
        }

        if (hasAudioOrFolder)
        {
            if (panel_ && panel_->folderForTreeItem(targetItem)) {
                event->ignore();
                return;
            }
            QStringList audioFiles = AudioImportGate::extractAudioFiles(event->mimeData());

            if (!audioFiles.isEmpty())
            {
                event->setDropAction(Qt::CopyAction);
                event->accept();
                ProjectItem* targetProjItem = panel_ ? panel_->projectItemForTreeItem(targetItem) : nullptr;
                const bool bucketRowTarget = targetItem && !targetProjItem
                                             && targetItem->data(0, kBucketRole).toBool();
                const QString bucketKey = (bucketRowTarget && panel_)
                    ? panel_->bucketKeyForTreeItem(targetItem)
                    : QString();
                emit externalFilesDropped(audioFiles, targetItem, bucketKey);
            }
            else
            {
                event->ignore();
            }
            return;
        }
    }

    const auto items = draggedItems();
    const auto folders = draggedFolders();

    if ((items.isEmpty() && folders.isEmpty()) || !panel_) {
        draggedGuids_.clear();
        draggedFolders_.clear();
        typedDrag_ = false;
        event->ignore();
        return;
    }

    ProjectItem* targetProjItem = panel_->projectItemForTreeItem(targetItem);
    const ProjectTreePanel::FolderRowAddress folderTarget =
        panel_->folderAddressForRow(targetItem);
    const bool bucketRowTarget = targetItem && !targetProjItem
                                 && targetItem->data(0, kBucketRole).toBool();
    const QString bucketKey = bucketRowTarget ? panel_->bucketKeyForTreeItem(targetItem) : QString();
    const bool bucketDropAllowed = !bucketRowTarget || canDropSelectionAtBucketRoot(bucketKey);
    draggedGuids_.clear();
    draggedFolders_.clear();
    typedDrag_ = false;
    if (!bucketDropAllowed) {
        event->ignore();
        return;
    }
    if (bucketKey == QString::fromLatin1(ItemTypeCatalog::kBussesFolderName))
        targetProjItem = ProjectManager::instance().getMasterBusItem();
    if (!targetProjItem && !bucketRowTarget && !folderTarget.valid) {
        event->ignore();
        return;
    }
    const std::vector<ProjectItem::Type> allowedAtRoot = bucketRowTarget
        ? ProjectManager::allowedTopLevelTypesForBucket(
              panel_->bucketKeyForTreeItem(targetItem))
        : std::vector<ProjectItem::Type>{};

    QStringList rejected;
    QList<ProjectItem*> acceptable;
    QList<PhysicalFolder*> acceptableFolders;
    PhysicalFolder* targetFolder = panel_->folderForTreeItem(targetItem);
    for (PhysicalFolder* folder : folders) {
        if (folderTarget.valid && canMoveFolder(folder, targetFolder, folderTarget.bucketFolderName))
            acceptableFolders.append(folder);
        else if (!folderTarget.valid || ProjectManager::instance().currentProject()->folderBucket(folder)
                     != folderTarget.bucketFolderName)
            rejected << tr("Folder '%1' cannot be moved to this location.").arg(folder->name);
    }
    for (ProjectItem* sourceProjItem : items) {
        if (sourceProjItem == targetProjItem
            || (targetProjItem && sourceProjItem->parent() == targetProjItem))
            continue;
        if (sourceProjItem == ProjectManager::instance().getMasterBusItem()) {
            rejected << QString("'%1' is the fixed root of the Bus hierarchy and cannot be moved.")
                            .arg(sourceProjItem->name());
            continue;
        }
        if (ProjectTreePanel::canAddressItemAt(sourceProjItem, folderTarget)) {
            if (sourceProjItem->parent()
                || ProjectManager::instance().currentProject()->itemFolderPath(sourceProjItem)
                != folderTarget.relPath)
                acceptable.append(sourceProjItem);
            continue;
        }
        if (bucketRowTarget && !targetProjItem) {
            if (!sourceProjItem->parent())
                continue;
            if (std::find(allowedAtRoot.begin(), allowedAtRoot.end(),
                          sourceProjItem->type) == allowedAtRoot.end()) {
                rejected << QString("'%1' cannot be placed at the top level of '%2'.")
                                .arg(sourceProjItem->name())
                                .arg(panel_->bucketKeyForTreeItem(targetItem));
                continue;
            }
            acceptable.append(sourceProjItem);
            continue;
        }
        if (!targetProjItem) {
            rejected << QString("'%1' cannot be placed in '%2'.")
                            .arg(sourceProjItem->name())
                            .arg(targetItem->text(0));
            continue;
        }
        if (!ProjectManager::canBeChildOf(sourceProjItem->type, targetProjItem->type)) {
            rejected << QString("'%1' cannot be a child of '%2'.")
                            .arg(sourceProjItem->name())
                            .arg(targetProjItem->name());
            continue;
        }
        QString structuralReason;
        if (sourceProjItem->parent() != targetProjItem
            && !ProjectManager::instance().validateStructuralPlacement(
                   sourceProjItem->type, targetProjItem, &structuralReason, sourceProjItem)) {
            rejected << structuralReason;
            continue;
        }
        acceptable.append(sourceProjItem);
    }

    if (!rejected.isEmpty()) {
        showWarningMessage(this, tr("Cannot Move Item"),
            tr("The following moves were rejected by the hierarchy nesting rules:\n\n%1")
                .arg(rejected.join(QLatin1Char('\n'))));
    }

    if (acceptable.isEmpty() && acceptableFolders.isEmpty()) {
        event->ignore();
        return;
    }

    if (folderTarget.valid && std::all_of(acceptable.cbegin(), acceptable.cend(),
            [&](const ProjectItem* item) { return ProjectTreePanel::canAddressItemAt(item, folderTarget); })) {
        if (ProjectManager::instance().moveEntriesToFolder(acceptable, acceptableFolders,
                folderTarget.bucketFolderName, folderTarget.relPath)) {
            panel_->setSelectedEntries(acceptable, acceptableFolders);
            panel_->onSelectionChanged();
            event->setDropAction(Qt::MoveAction);
            event->accept();
        } else {
            event->ignore();
        }
        return;
    }

    if (ProjectManager::instance().moveItems(acceptable, targetProjItem)) {
        panel_->selectResultItems(acceptable);
        event->setDropAction(Qt::MoveAction);
        event->accept();
    } else {
        event->ignore();
    }
}

}
