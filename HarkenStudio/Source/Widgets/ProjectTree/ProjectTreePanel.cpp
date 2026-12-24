
#include "ProjectTreePanel.h"
#include "Core/ContainerCreation.h"
#include "Core/FontManager.h"
#include "Widgets/Common/TreeExpansion.h"
#include "Widgets/Shared/ProjectObjectLabels.h"
#include "Core/ThemeAssetCatalog.h"
#include "Widgets/Shared/ProjectItemMenuController.h"
#include "Widgets/Shared/TreeRowPing.h"
#include "Widgets/Shared/TreeRowStyle.h"
#include "Widgets/Shared/UiHiddenBucket.h"
#include "Core/ActionStepUtils.h"
#include "Core/AuthoringPolicy.h"
#include "Core/ConversionResults.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/NameValidator.h"
#include "Core/ObjectCommand.h"
#include "Core/LanguageContextService.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/ShortcutManager.h"
#include "Core/ThemeManager.h"
#include "Core/Components/VBus.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VSound.h"

#include "Widgets/Shared/InlineRenameEdit.h"
#include <QMessageBox>
#include "Core/MessageBox.h"
#include <QStyle>
#include <QApplication>
#include <QDebug>
#include <QProgressDialog>
#include <QPersistentModelIndex>
#include <QColorDialog>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <functional>
#include <optional>
#include <vector>

#include "Core/AssetPipeline/ImportAssetsCommand.h"
#include "Core/AssetPipeline/ImportSoundSourcesCommand.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/AssetPipeline/MediaPool.h"
#include "Core/SoundSourceEditing.h"
#include "Core/UndoCommands.h"
#include "Core/AppSettings.h"

namespace harken::studio {

namespace {
constexpr int kBucketRole = TreeRowStyle::kBucketRole;

QColor mediaStatusColor(MediaStatus status)
{
    const auto& colors = ThemeManager::instance().colors();
    switch (status) {
    case MediaStatus::Missing:
    case MediaStatus::Error: return colors.error;
    case MediaStatus::Orphaned: return colors.textSecondary;
    default: return {};
    }
}

struct TreeRowIconKey
{
    quint64 themeGeneration = 0;
    qint64 paletteKey = 0;
    qreal devicePixelRatio = 1.0;
    int extent = 0;
    int itemType = -1;
    QString logicalId;
    QString alternateLogicalId;
    QColor tint;
    uint32_t color = 0;

    bool operator==(const TreeRowIconKey&) const = default;
};

QColor soundRowColor(const ProjectItem& item)
{
    const auto language = SoundSourceEditing::previewLanguage(
        item, LanguageContextService::instance().language());
    const auto source = SoundSourceEditing::activeSourceId(
        item, PlatformContextService::instance().context().primary, language);
    return source ? mediaStatusColor(MediaPool::instance().cachedStatus(source)) : QColor{};
}

QString itemToolTip(const ProjectItem& item)
{
    QString tooltip = QString("%1 - %2").arg(ItemTypeCatalog::displayName(item.type), item.name());
    const QString language = SoundSourceEditing::previewLanguage(
        item, LanguageContextService::instance().language());
    const uint32_t activeSourceID = item.type == ProjectItem::Type::Sound
        ? SoundSourceEditing::activeSourceId(
              item, PlatformContextService::instance().context().primary, language)
        : 0;
    const AssetInfo* asset = activeSourceID != 0
        ? AssetRegistry::instance().getAsset(activeSourceID) : nullptr;
    const QString activePath = asset ? asset->relativePath : QString{};
    if (!activePath.isEmpty())
    {
        tooltip = ProjectTreePanel::tr("Sound: %1\nSource: %2").arg(item.name(), activePath);
    }

    if (activeSourceID != 0)
    {
        const MediaStatus mediaStatus = MediaPool::instance().cachedStatus(activeSourceID);
        QString statusLabel;

        switch (mediaStatus) {
            case MediaStatus::Available:
                statusLabel = ProjectTreePanel::tr("Available");
                if (const auto* project = ProjectManager::instance().currentProject(); project && asset) {
                    const auto platform = PlatformContextService::instance().context().primary;
                    const auto* source = SoundSourceEditing::activeSource(item, platform, language);
                    const auto* sound = item.comp<VSound>();
                    if (source && sound) {
                        const auto conversion = resolveConversion(*project, item, platform, *asset);
                        if (conversion)
                            statusLabel = ConversionResults::hasCachedSource(*project, *conversion,
                                *source, *asset, sound->scheduleOffsetSec)
                                ? ProjectTreePanel::tr("Converted") : ProjectTreePanel::tr("Not Converted");
                    }
                }
                break;
            case MediaStatus::Missing:
                statusLabel = ProjectTreePanel::tr("Missing");
                break;
            case MediaStatus::Orphaned:
                statusLabel = ProjectTreePanel::tr("Orphaned");
                break;
            case MediaStatus::Error:
                statusLabel = ProjectTreePanel::tr("Error");
                break;
        }

        tooltip += QStringLiteral("\nMedia Status: ") + statusLabel;

        if (asset) {
            tooltip += QStringLiteral("\nFormat: ") + asset->metadata.originalFormat;
            tooltip += QStringLiteral("\nDuration: ") +
                       QString::number(asset->metadata.durationSec, 'f', 2) + QStringLiteral("s");
            tooltip += QStringLiteral("\nSample Rate: ") +
                       QString::number(asset->metadata.sampleRate) + QStringLiteral(" Hz");
            tooltip += QStringLiteral("\nChannels: ") +
                       QString::number(asset->metadata.channels);
        }
    }

    if (const auto* project = ProjectManager::instance().currentProject())
        tooltip += QStringLiteral("\nPath: ") + project->itemPath(&item);
    tooltip += QStringLiteral("\nGUID: ") + item.guid().toString(QUuid::WithoutBraces);
    return tooltip;
}

class ProjectTreeRow final : public QTreeWidgetItem
{
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    explicit ProjectTreeRow(const QUuid& guid) : guid_(guid) {}

    QVariant data(int column, int role) const override
    {
        if (column == 0 && role == Qt::ToolTipRole && !guid_.isNull()) {
            if (const auto* item = ProjectManager::instance().findItemByGuid(guid_))
                return itemToolTip(*item);
            return {};
        }
        return QTreeWidgetItem::data(column, role);
    }

    std::optional<TreeRowIconKey> iconKey;

private:
    QUuid guid_;
};

TreeRowIconKey treeRowIconKey(const QWidget& widget)
{
    const auto& theme = ThemeManager::instance();
    TreeRowIconKey key;
    key.themeGeneration = theme.snapshot()->generation;
    key.paletteKey = QApplication::palette().cacheKey();
    key.devicePixelRatio = widget.devicePixelRatioF();
    key.extent = theme.metrics().iconExtent;
    return key;
}

QString actionStepMenuLabel(VActionStep::Type type)
{
    switch (type) {
        case VActionStep::Type::Play:               return QStringLiteral("Play");
        case VActionStep::Type::Stop:               return QStringLiteral("Stop");
        case VActionStep::Type::SetVariable:           return QStringLiteral("Set Variable");
        case VActionStep::Type::PostAction:          return QStringLiteral("Trigger Action");
        default: {
            VActionStep action;
            action.type = type;
            return action.typeString();
        }
    }
}

constexpr VActionStep::Type kNewActionSteps[] = {
    VActionStep::Type::Play,
    VActionStep::Type::Stop,
    VActionStep::Type::SetVariable,
    VActionStep::Type::PostAction,
};


}

ProjectTreePanel::ProjectTreePanel(PanelId settingsPanelId, QWidget* parent)
    : QWidget(parent)
    , settingsPanelId_(settingsPanelId)
{
}

ProjectTreePanel::~ProjectTreePanel()
{
    saveItemExpansion();
}

void ProjectTreePanel::initPanel()
{
    setupUI();

    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, this, &ProjectTreePanel::onProjectOpened);
    connect(&ProjectManager::instance(), &ProjectManager::projectClosed, this, &ProjectTreePanel::onProjectClosed);
    connect(&ProjectManager::instance(), &ProjectManager::projectSaved, this, &ProjectTreePanel::onProjectSaved);
    connect(&UndoRedoManager::instance(), &UndoRedoManager::indexChanged,
            this, &ProjectTreePanel::updateBucketRows);
    connect(&ProjectManager::instance(), &ProjectManager::itemCreated, this, &ProjectTreePanel::onItemCreated);
    connect(&ProjectManager::instance(), &ProjectManager::itemRenamed, this, &ProjectTreePanel::onItemRenamed);
    connect(&ProjectManager::instance(), &ProjectManager::itemDeleted, this, &ProjectTreePanel::onItemDeleted);
    connect(&ProjectManager::instance(), &ProjectManager::itemMoved, this, &ProjectTreePanel::onItemMoved);
    connect(&ProjectManager::instance(), &ProjectManager::itemPropertyChanged, this, &ProjectTreePanel::onItemPropertyChanged);
    connect(&ProjectManager::instance(), &ProjectManager::folderCreated, this, &ProjectTreePanel::onFolderCreated);
    connect(&ProjectManager::instance(), &ProjectManager::folderDeleted, this, &ProjectTreePanel::onFolderDeleted);
    connect(&ProjectManager::instance(), &ProjectManager::folderMoved, this, [this](PhysicalFolder*) {
        updateFolderExpansionPaths();
        rebuildTree();
    });
    connect(&ProjectManager::instance(), &ProjectManager::folderRenamed, this,
            [this](PhysicalFolder*, const QString&) {
                updateFolderExpansionPaths();
                refreshVisibility();
            });
    const auto scheduleVisibilityRefresh = [this]() {
        if (visibilityRefreshPending_) return;
        visibilityRefreshPending_ = true;
        QTimer::singleShot(0, this, [this]() {
            visibilityRefreshPending_ = false;
            refreshVisibility();
        });
    };
    connect(&ProjectManager::instance(), &ProjectManager::itemCreated, this, scheduleVisibilityRefresh);
    connect(&ProjectManager::instance(), &ProjectManager::itemDeleted, this, scheduleVisibilityRefresh);
    connect(&ProjectManager::instance(), &ProjectManager::itemMoved, this, scheduleVisibilityRefresh);
    connect(&LanguageContextService::instance(), &LanguageContextService::languageChanged,
            this, [this]() {
        for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it) {
            const auto* sound = it.value()->comp<VSound>();
            if (sound && sound->distinguishLanguage)
                updateTreeItem(it.key(), it.value());
        }
    });

    connect(&MediaPool::instance(), &MediaPool::statusCacheRefreshed,
            this, [this]() {
        for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it)
            if (it.value()->type == ProjectItem::Type::Sound)
                updateTreeItem(it.key(), it.value());
    }, Qt::QueuedConnection);

    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, [this]() {
        for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it)
            if (it.value()->type == ProjectItem::Type::Sound)
                updateTreeItem(it.key(), it.value());
    });

    connect(&ProjectManager::instance(), &ProjectManager::busChanged,
            this, [this](const QUuid& busGuid, const QString& propertyName, const QObject*) {
        if (auto* item = ProjectManager::instance().findBusItem(busGuid))
            onItemPropertyChanged(item, propertyName);
        if ((propertyName == QLatin1String("send")
             || propertyName == QLatin1String("sends")) && treeWidget_)
            treeWidget_->viewport()->update();
    });
    connect(&AppSettings::instance(), &AppSettings::fontSizeChanged,
            this, &ProjectTreePanel::onFontSettingsChanged);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                const int extent = ThemeManager::instance().metrics().iconExtent;
                for (auto* tree : trees_) tree->setIconSize(QSize(extent, extent));
            });
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this,
            [this]() {
                std::vector<QSignalBlocker> blockers;
                for (auto* tree : trees_) blockers.emplace_back(tree->model());
                for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it) {
                    QColor color;
                    const auto* item = it.value();
                    if (item->type == ProjectItem::Type::Sound) {
                        color = soundRowColor(*item);
                        it.key()->setData(0, Qt::ForegroundRole,
                            color.isValid() ? QVariant::fromValue(QBrush(color)) : QVariant());
                    }
                    it.key()->setIcon(0, decorateItemIcon(iconForItem(*item, color), item));
                }
                const auto folderIcon = ThemeManager::instance().resolveToggleIcon(
                    QString::fromLatin1(ThemeAssetIds::TreeFolderOpen),
                    QString::fromLatin1(ThemeAssetIds::TreeFolderClosed)).icon;
                for (auto it = folderMap_.cbegin(); it != folderMap_.cend(); ++it)
                    it.key()->setIcon(0, folderIcon);
                for (QTreeWidgetItem* folder : std::as_const(categoryFolders_)) {
                    if (folder)
                        folder->setIcon(0, folderIcon);
                }
                for (auto* tree : trees_) tree->viewport()->update();
            });

    connect(&FontManager::instance(), &FontManager::fontChanged, this, [this] {
        onFontSettingsChanged(settingsPanelId_, AppSettings::instance().panelFontSize(settingsPanelId_));
    });
    onFontSettingsChanged(settingsPanelId_, AppSettings::instance().panelFontSize(settingsPanelId_));

    if (ProjectManager::instance().isProjectOpen())
    {
        onProjectOpened(ProjectManager::instance().currentProject());
    }
}

void ProjectTreePanel::setupUI()
{
    searchBox_ = new SearchField();
    searchBox_->setObjectName("projectSearchBox");
    connect(searchBox_, &QLineEdit::textChanged, this, &ProjectTreePanel::onSearchTextChanged);

    treeWidget_ = createTree();
    activeTree_ = treeWidget_;

    setupPanelChrome();

    setupContextMenu();
}

ProjectTreeWidget* ProjectTreePanel::createTree(const QStringList& buckets)
{
    auto* tree = new ProjectTreeWidget();
    trees_.append(tree);
    for (const auto& bucket : buckets)
        bucketTrees_.insert(bucket, tree);
    tree->setPanel(this);
    tree->setHeaderHidden(true);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree->setDragEnabled(true);
    tree->setAcceptDrops(true);
    tree->setDropIndicatorShown(true);
    tree->setDragDropMode(QAbstractItemView::DragDrop);
    tree->setContextMenuPolicy(Qt::CustomContextMenu);

    connect(tree, &ProjectTreeWidget::internalMoveRequested,
            this, &ProjectTreePanel::onInternalMoveRequested);

    connect(tree, &ProjectTreeWidget::externalFilesDropped,
            this, &ProjectTreePanel::onExternalFilesDropped);
    tree->setAnimated(false);
    const int iconExtent = ThemeManager::instance().metrics().iconExtent;
    tree->setIconSize(QSize(iconExtent, iconExtent));
    auto* delegate = new TreeRowStyle::ItemRowDelegate(tree);
    delegate->setRenameEditorFactory([this, tree](QWidget* parent, const QModelIndex& index) {
        auto* row = tree->itemFromIndex(index);
        if (auto* folder = folderMap_.value(row))
            return new InlineRenameEdit(folder->name, InlineRenameEdit::folderHandler(folder), parent);
        auto* item = itemMap_.value(row, nullptr);
        return item ? new InlineRenameEdit(item->name(),
            InlineRenameEdit::projectItemHandler(item->guid()), parent) : nullptr;
    });
    delegate->setAuditionMarkerProvider([this, tree](const QModelIndex& index) {
        const auto* item = itemMap_.value(tree->itemFromIndex(index), nullptr);
        if (!item || auditionTarget_.isNull() || item->guid() != auditionTarget_)
            return TreeRowStyle::AuditionMarker::None;
        return auditionTargetLocked_ ? TreeRowStyle::AuditionMarker::Locked : TreeRowStyle::AuditionMarker::Following;
    });
    tree->setItemDelegate(delegate);
    tree->setEditTriggers(QAbstractItemView::EditKeyPressed);
    tree->setExpandsOnDoubleClick(false);
    tree->setRootIsDecorated(false);

    connect(tree, &QTreeWidget::itemClicked, this, &ProjectTreePanel::onItemClicked);
    connect(tree, &QTreeWidget::itemDoubleClicked, this, &ProjectTreePanel::onItemDoubleClicked);
    connect(tree, &QTreeWidget::itemExpanded, this, &ProjectTreePanel::onItemExpanded);
    connect(tree, &QTreeWidget::itemCollapsed, this, &ProjectTreePanel::onItemCollapsed);
    connect(tree, &QTreeWidget::customContextMenuRequested, this,
            [this, tree](const QPoint& pos) { onContextMenu(tree, pos); });
    return tree;
}

ProjectTreeWidget* ProjectTreePanel::treeForBucket(const QString& bucket) const
{
    return bucketTrees_.value(bucket, treeWidget_);
}

std::vector<QSignalBlocker> ProjectTreePanel::blockTreeSignals() const
{
    std::vector<QSignalBlocker> blockers;
    blockers.reserve(trees_.size());
    for (auto* tree : trees_) blockers.emplace_back(tree);
    return blockers;
}

void ProjectTreePanel::activateTree(QTreeWidget* tree, bool keepSelection)
{
    activeTree_ = tree;
    if (keepSelection) return;
    for (auto* other : trees_) {
        if (other == tree) continue;
        const QSignalBlocker blocker(other);
        other->clearSelection();
        other->setCurrentItem(nullptr, 0, QItemSelectionModel::NoUpdate);
    }
}

void ProjectTreePanel::setupContextMenu()
{
    contextMenu_ = new QMenu(this);

    ProjectItemMenuController::Callbacks cb;
    cb.getSelected     = [this]() { return selectedItem(); };
    cb.getSelection    = [this]() { return selectedItems(); };
    cb.selectResult    = [this](ProjectItem* item) { selectCreatedItem(item); };
    cb.selectFolderResult = [this](PhysicalFolder* folder) {
        if (selectFolder(folder)) editCreatedRow(reverseFolderMap_.value(folder));
    };
    cb.folderPath = [this](const QString& bucketFolderName) {
        return deriveFolderPathForBucket(bucketFolderName);
    };
    cb.currentBucketName = [this]() -> QString {
        QTreeWidgetItem* curItem = activeTree_->currentItem();
        return curItem ? folderAddressForRow(curItem).bucketFolderName : QString();
    };
    menuController_ = std::make_unique<ProjectItemMenuController>(std::move(cb), this);
    menuController_->buildNewChildMenu(contextMenu_);

    contextMenu_->addSeparator();

    buildItemMenu();

    for (auto* tree : trees_) {
        const auto bind = [this, tree](const auto& shortcut, auto handler) {
            ShortcutManager::instance().bindWidgetAction(shortcut, tree, [this, tree, handler] {
                activateTree(tree, !tree->selectedItems().isEmpty());
                (this->*handler)();
            }, Qt::WidgetWithChildrenShortcut);
        };
        bind(Shortcuts::Cut, &ProjectTreePanel::onCut);
        bind(Shortcuts::Copy, &ProjectTreePanel::onCopy);
        bind(Shortcuts::Paste, &ProjectTreePanel::onPaste);
        bind(Shortcuts::Delete, &ProjectTreePanel::onDelete);
        bind(Shortcuts::Duplicate, &ProjectTreePanel::onDuplicate);
    }
}

void ProjectTreePanel::buildItemMenu()
{
    using PT   = ProjectItem::Type;
    using Spec = ProjectItemMenuController::StandardItemSpec;
    using Ctx  = ProjectItemMenuController::MenuContext;
    auto anyTarget = [this](auto matches) {
        return [this, matches](const Ctx& ctx) {
            const auto items = resolveMenuItems(ctx.selectionGuids);
            return std::any_of(items.begin(), items.end(), matches);
        };
    };
    const auto hasObjects = [this](const Ctx& ctx) {
        return !resolveMenuItems(ctx.selectionGuids).isEmpty() || !menuFolders().isEmpty();
    };
    const auto hasClipboardObjects = anyTarget(&ProjectManager::isClipboardEligible);
    const auto hasEditors = anyTarget([](const ProjectItem*) { return true; });

    std::vector<Spec> stdItems;

    {
        Spec s;
        s.label = tr("New Parent");
        s.buildSubmenu = [this](QMenu* sub, const Ctx& ctx) {
            const auto items = resolveMenuItems(ctx.selectionGuids);
            for (PT c : newParentCandidateTypes(items)) {
                const QString title = ProjectItemMenuController::typeDisplayName(c);
                QAction* action = nullptr;
                if (c == PT::Container) {
                    QMenu* modes = sub->addMenu(title);
                    ProjectItemMenuController::addContainerModeActions(modes,
                        [this, c](SelectionMode mode) { onNewParent(c, mode); });
                    action = modes->menuAction();
                } else {
                    action = sub->addAction(title, this, [this, c]() { onNewParent(c); });
                }
                action->setEnabled(menuFolders().isEmpty()
                    && ProjectManager::instance().canCreateParentContainer(items, c));
            }
        };
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("New Action");
        s.buildSubmenu = [this](QMenu* sub, const Ctx& ctx) {
            const auto items = resolveMenuItems(ctx.selectionGuids);
            auto& pm = ProjectManager::instance();
            for (VActionStep::Type t : kNewActionSteps) {
                const auto& types = EditorUtils::actionStepTargetTypes(t);
                if (std::none_of(items.begin(), items.end(), [&](const ProjectItem* item) {
                        return std::find(types.begin(), types.end(), item->type) != types.end();
                    })) continue;
                QAction* action = sub->addAction(actionStepMenuLabel(t), this,
                                                 [this, t]() { onNewAction(t); });
                action->setEnabled(menuFolders().isEmpty() && pm.canCreateActionsTargeting(items, t));
            }
        };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Duplicate");
        s.shortcutHintId = Shortcuts::Duplicate;
        s.canShow = hasClipboardObjects;
        s.canEnable = [this](const Ctx&) {
            return menuFolders().isEmpty() && ProjectManager::instance().canDuplicateItems(uniqueMenuItems());
        };
        s.handler = [this]() { onDuplicate(); };
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Rename");
        s.canShow = hasObjects;
        s.canEnable = [this](const Ctx& ctx) { return hasSingleObjectTarget(ctx) || hasSingleFolderTarget(ctx); };
        s.handler = [this]() { onRename(); };
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Delete");
        s.shortcutHintId = Shortcuts::Delete;
        s.canShow = hasObjects;
        s.canEnable = [this](const Ctx&) {
            const auto items = uniqueMenuItems();
            return ProjectManager::instance().canDeleteEntries(items, menuFolders());
        };
        s.handler = [this]() { onDelete(); };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Cut");
        s.shortcutHintId = Shortcuts::Cut;
        s.canShow = hasClipboardObjects;
        s.canEnable = [this](const Ctx&) {
            return menuFolders().isEmpty() && ProjectManager::instance().canSetClipboard(uniqueMenuItems());
        };
        s.handler = [this]() { onCut(); };
        stdItems.push_back(std::move(s));
    }
    {
        Spec s;
        s.label = tr("Copy");
        s.shortcutHintId = Shortcuts::Copy;
        s.canShow = hasClipboardObjects;
        s.canEnable = [this](const Ctx&) {
            return menuFolders().isEmpty() && ProjectManager::instance().canSetClipboard(uniqueMenuItems());
        };
        s.handler = [this]() { onCopy(); };
        stdItems.push_back(std::move(s));
    }
    {
        Spec s;
        s.label = tr("Paste");
        s.shortcutHintId = Shortcuts::Paste;
        s.canShow = [hasDestination = anyTarget([](const ProjectItem* item) {
            return ItemTypeCatalog::bucketOf(item->type) == ItemTypeCatalog::Bucket::Layers;
        })](const Ctx& ctx) {
            if (ctx.kind == ProjectItemMenuController::ContextKind::BucketRoot) {
                const auto* bucket = ItemTypeCatalog::bucketFactsForFolder(ctx.bucketFolderName);
                return bucket && bucket->bucket != ItemTypeCatalog::Bucket::Busses;
            }
            return hasDestination(ctx);
        };
        s.canEnable = [this](const Ctx& ctx) { return canPasteAtContext(ctx); };
        s.handler = [this]() { onPaste(); };
        stdItems.push_back(std::move(s));
    }
    {
        Spec s;
        s.label = tr("Paste Properties");
        s.canShow = anyTarget([](const ProjectItem* item) {
            return ProjectManager::isClipboardEligible(item) && item->comp<VMixNode>();
        });
        s.canEnable = [this](const Ctx&) {
            return menuFolders().isEmpty()
                && ProjectManager::instance().canPastePropertiesFromClipboard(uniqueMenuItems());
        };
        s.handler = [this]() { onPasteProperties(); };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Open Containing Folder");
        s.canShow = anyTarget([](const ProjectItem* item) { return item->type == PT::Sound; });
        auto canOpen = [this](const Ctx& ctx) {
            if (!hasSingleObjectTarget(ctx))
                return false;
            ProjectItem* item = menuAnchorItem();
            if (!item || item->type != PT::Sound) return false;
            const auto sourceId = SoundSourceEditing::activeSourceId(
                *item, PlatformContextService::instance().context().primary,
                SoundSourceEditing::previewLanguage(*item, LanguageContextService::instance().language()));
            const auto* asset = AssetRegistry::instance().getAsset(sourceId);
            return asset && QFileInfo(asset->absolutePath).isFile();
        };
        s.canEnable = canOpen;
        s.handler = [this, canOpen]() {
            if (!canOpen(captureCommandContext())) return;
            if (ProjectItem* item = menuAnchorItem())
                emit openContainingFolderRequested(item);
        };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Open in New Tab");
        s.canShow = hasEditors;
        s.canEnable = [this](const Ctx&) {
            const auto items = uniqueMenuItems();
            if (items.isEmpty() || !menuFolders().isEmpty())
                return false;
            for (ProjectItem* item : items) {
                if (!item)
                    return false;
            }
            return true;
        };
        s.handler = [this]() {
            const QList<ProjectItem*> items = uniqueMenuItems();
            if (!menuFolders().isEmpty()) return;
            for (ProjectItem* item : items) {
                if (item)
                    emit openInNewTabRequested(item);
            }
        };
        stdItems.push_back(std::move(s));
    }
    {
        Spec s;
        s.label = tr("Open in New Window");
        s.canShow = hasEditors;
        s.canEnable = [this](const Ctx& ctx) {
            if (!hasSingleObjectTarget(ctx))
                return false;
            ProjectItem* item = menuAnchorItem();
            return item != nullptr;
        };
        s.handler = [this]() {
            if (!hasSingleObjectTarget(captureCommandContext())) return;
            if (ProjectItem* item = menuAnchorItem())
                emit openInNewWindowRequested(item);
        };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Set Color...");
        s.canShow = [this, hasObjects](const Ctx& ctx) {
            return AuthoringPolicy::supportsObjectColorEditing() && hasObjects(ctx)
                && !uniqueMenuItems().isEmpty();
        };
        s.canEnable = [this](const Ctx&) { return !uniqueMenuItems().isEmpty(); };
        s.handler = [this]() { setItemColorViaDialog(uniqueMenuItems()); };
        s.separatorAfter = true;
        stdItems.push_back(std::move(s));
    }

    {
        Spec s;
        s.label = tr("Operation");
        s.canEnable = [](const Ctx&) { return true; };
        s.buildSubmenu = [this](QMenu* sub, const Ctx&) {
            const auto expansionStates = [](const QList<QTreeWidgetItem*>& roots) {
                std::pair<bool, bool> states{false, false};
                std::function<void(QTreeWidgetItem*)> visit = [&](QTreeWidgetItem* row) {
                    if (row->childCount() == 0) return;
                    states.first |= !row->isExpanded();
                    states.second |= row->isExpanded();
                    for (int i = 0; i < row->childCount(); ++i) visit(row->child(i));
                };
                for (QTreeWidgetItem* row : roots) visit(row);
                return states;
            };
            auto* expandAll = sub->addAction(tr("Expand All"), this, [this]() {
                for (QTreeWidgetItem* node : expandTargetRows())
                    TreeExpansion::setExpanded(node, true, true);
            });
            auto* collapseAll = sub->addAction(tr("Collapse All"), this, [this]() {
                for (QTreeWidgetItem* node : expandTargetRows())
                    TreeExpansion::setExpanded(node, false, true);
            });
            const auto [canExpandAll, canCollapseAll] = expansionStates(expandTargetRows());
            expandAll->setEnabled(canExpandAll);
            collapseAll->setEnabled(canCollapseAll);
        };
        stdItems.push_back(std::move(s));
    }

    menuController_->buildStandardItems(contextMenu_, std::move(stdItems));
}

void ProjectTreePanel::prepareItemContextMenu(QTreeWidgetItem* row, ProjectItem* item)
{
    const auto blockers = blockTreeSignals();
    const bool selectable = item || folderMap_.contains(row);
    auto* tree = row ? row->treeWidget() : activeTree_;
    const bool keepSelection = selectable && row->isSelected();
    activateTree(tree, keepSelection);
    if (!keepSelection) {
        tree->clearSelection();
        if (selectable) row->setSelected(true);
    }
    tree->setCurrentItem(row, 0, QItemSelectionModel::NoUpdate);
    contextItem_ = item;
    if (menuController_) menuController_->clearMenuContext();
    const auto context = captureCommandContext();
    contextBucketFolder_ = context.bucketFolderName;
    applyMenuContext(context);
}

void ProjectTreePanel::applyMenuContext(const ProjectItemMenuController::MenuContext& context)
{
    if (menuController_)
        menuController_->setMenuContext(context);
}

void ProjectTreePanel::onNewParent(ProjectItem::Type type, SelectionMode mode)
{
    if (!menuFolders().isEmpty()) return;
    const auto ctx = captureCommandContext();
    QList<ProjectItem*> sel = resolveMenuItems(ctx.selectionGuids);
    auto& pm = ProjectManager::instance();
    if (!pm.canCreateParentContainer(sel, type)) return;
    QString typeName = ProjectItemMenuController::typeDisplayName(type);
    ProjectItem* parent = type == ProjectItem::Type::Container
        ? ContainerCreation::createParent(sel, mode)
        : pm.createParentContainer(sel, type, QStringLiteral("New_%1").arg(typeName.remove(' ')));
    if (parent) selectCreatedItem(parent);
}

void ProjectTreePanel::onNewAction(VActionStep::Type actionType)
{
    if (!menuFolders().isEmpty()) return;
    const QList<ProjectItem*> targets = uniqueMenuItems();
    auto& pm = ProjectManager::instance();
    if (!pm.canCreateActionsTargeting(targets, actionType))
        return;
    const std::vector<ProjectItem*> created = pm.createActionsTargeting(targets, actionType);
    QList<ProjectItem*> results;
    for (ProjectItem* item : created)
        results.append(item);
    if (results.size() == 1)
        selectCreatedItem(results.front());
    else if (!results.isEmpty())
        selectResultItems(results);
}

std::vector<ProjectItem::Type>
ProjectTreePanel::newParentCandidateTypes(const QList<ProjectItem*>& selection) const
{
    using PT = ProjectItem::Type;
    std::vector<PT> out;
    for (PT c : ItemTypeCatalog::allTypes()) {
        if (ItemTypeCatalog::isUserFacingType(c)
            && std::any_of(selection.begin(), selection.end(), [c](const ProjectItem* item) {
                return ItemTypeCatalog::canBeChildOf(item->type, c);
            }))
            out.push_back(c);
    }
    return out;
}

QIcon ProjectTreePanel::decorateItemIcon(const QIcon& icon, const ProjectItem*) const
{
    return icon;
}

void ProjectTreePanel::populateCreatedSubtree(ProjectItem* item, QTreeWidgetItem* row)
{
    std::function<void(ProjectItem*, QTreeWidgetItem*)> buildChildren =
        [&](ProjectItem* node, QTreeWidgetItem* nodeTree) {
            for (auto& child : node->children()) {
                QTreeWidgetItem* childTree = createTreeItem(child.get());
                nodeTree->addChild(childTree);
                addToItemMap(childTree, child.get());
                childTree->setExpanded(itemExpansion_.value(child->guid(), false));
                buildChildren(child.get(), childTree);
            }
        };
    buildChildren(item, row);
}

QList<ProjectItem*> ProjectTreePanel::resolveMenuItems(const QList<QUuid>& guids) const
{
    QList<ProjectItem*> items;
    QSet<QUuid> seen;
    auto& pm = ProjectManager::instance();
    for (const QUuid& guid : guids) {
        if (guid.isNull()) return {};
        if (seen.contains(guid))
            continue;
        if (ProjectItem* item = pm.findItemByGuid(guid)) {
            seen.insert(guid);
            items.append(item);
        } else return {};
    }
    return items;
}

ProjectItemMenuController::MenuContext ProjectTreePanel::captureCommandContext() const
{
    if (menuController_ && menuController_->hasMenuContext())
        return menuController_->menuContext();
    ProjectItemMenuController::MenuContext ctx;
    QTreeWidgetItem* current = activeTree_->currentItem();
    const FolderRowAddress address = folderAddressForRow(current);
    ctx.bucketFolderName = address.valid ? address.bucketFolderName : bucketKeyForTreeItem(current);
    ctx.folderPath = address.valid ? address.relPath : QString();
    for (ProjectItem* item : itemsInTreeOrder(selectedItems()))
        ctx.selectionGuids.append(item->guid());
    ctx.selectionFolders = selectedFolders();
    if (PhysicalFolder* folder = folderMap_.value(current)) {
        ctx.kind = ProjectItemMenuController::ContextKind::Folder;
        ctx.contextFolder = folder;
    } else if (ProjectItem* item = itemMap_.value(current)) {
        ctx.kind = ProjectItemMenuController::ContextKind::Object;
        ctx.contextItemGuid = item->guid();
    } else if (current && address.valid && address.isBucketRoot) {
        ctx.kind = ProjectItemMenuController::ContextKind::BucketRoot;
    } else {
        ctx.kind = ProjectItemMenuController::ContextKind::Empty;
        ctx.bucketFolderName.clear();
        ctx.folderPath.clear();
    }
    return ctx;
}

bool ProjectTreePanel::hasSingleObjectTarget(const ProjectItemMenuController::MenuContext& ctx) const
{
    return ctx.selectionFolders.isEmpty() && ctx.selectionGuids.size() == 1
        && !ctx.contextItemGuid.isNull() && ctx.selectionGuids.front() == ctx.contextItemGuid
        && ProjectManager::instance().findItemByGuid(ctx.contextItemGuid)
        && ctx.kind == ProjectItemMenuController::ContextKind::Object;
}

bool ProjectTreePanel::hasSingleFolderTarget(const ProjectItemMenuController::MenuContext& ctx) const
{
    const auto* project = ProjectManager::instance().currentProject();
    return project && ctx.selectionGuids.isEmpty() && ctx.selectionFolders.size() == 1
        && ctx.contextFolder == ctx.selectionFolders.front()
        && !project->folderBucket(ctx.contextFolder).isEmpty()
        && ctx.kind == ProjectItemMenuController::ContextKind::Folder;
}

QList<PhysicalFolder*> ProjectTreePanel::menuFolders() const
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project) return {};
    const auto folders = captureCommandContext().selectionFolders;
    for (const PhysicalFolder* folder : folders)
        if (project->folderBucket(folder).isEmpty()) return {};
    return folders;
}

QList<ProjectItem*> ProjectTreePanel::itemsInTreeOrder(const QList<ProjectItem*>& items) const
{
    QList<ProjectItem*> ordered;
    QSet<ProjectItem*> wanted;
    for (ProjectItem* item : items) {
        if (item)
            wanted.insert(item);
    }
    if (wanted.isEmpty() || !treeWidget_)
        return ordered;

    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* row) {
        if (!row)
            return;
        if (ProjectItem* item = itemMap_.value(row, nullptr)) {
            if (wanted.contains(item))
                ordered.append(item);
        }
        for (int i = 0; i < row->childCount(); ++i)
            walk(row->child(i));
    };
    for (auto* tree : trees_)
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            walk(tree->topLevelItem(i));
    return ordered;
}

QList<QTreeWidgetItem*> ProjectTreePanel::expandTargetRows() const
{
    const auto ctx = captureCommandContext();
    QList<QTreeWidgetItem*> rows;
    QSet<QTreeWidgetItem*> seen;
    auto addRow = [&](QTreeWidgetItem* row) {
        if (!row || seen.contains(row))
            return;
        for (QTreeWidgetItem* ancestor = row->parent(); ancestor; ancestor = ancestor->parent()) {
            if (seen.contains(ancestor))
                return;
        }
        seen.insert(row);
        rows.append(row);
    };

    if (ctx.kind == ProjectItemMenuController::ContextKind::Object
        || ctx.kind == ProjectItemMenuController::ContextKind::Folder) {
        const QList<ProjectItem*> items = uniqueMenuItems();
        for (PhysicalFolder* folder : menuFolders()) addRow(reverseFolderMap_.value(folder));
        for (ProjectItem* item : itemsInTreeOrder(items)) addRow(findTreeItem(item));
        return rows;
    }

    if (treeWidget_ && ctx.kind == ProjectItemMenuController::ContextKind::BucketRoot
        && !ctx.bucketFolderName.isEmpty()) {
        addRow(categoryFolders_.value(ctx.bucketFolderName, nullptr));
        return rows;
    }

    return rows;
}

bool ProjectTreePanel::canPasteAtContext(const ProjectItemMenuController::MenuContext& ctx) const
{
    if (ctx.kind == ProjectItemMenuController::ContextKind::BucketRoot
        && ctx.selectionGuids.isEmpty())
        return ProjectManager::instance().canPasteClipboardAtBucketRoot(ctx.bucketFolderName);
    if (ctx.kind != ProjectItemMenuController::ContextKind::Object) {
        return false;
    }
    if (!hasSingleObjectTarget(ctx))
        return false;
    ProjectItem* target = ProjectManager::instance().findItemByGuid(ctx.contextItemGuid);
    return ProjectManager::instance().canPasteClipboard(target);
}

ProjectItem* ProjectTreePanel::menuAnchorItem() const
{
    const auto ctx = captureCommandContext();
    if (ctx.kind == ProjectItemMenuController::ContextKind::Object
        || ctx.kind == ProjectItemMenuController::ContextKind::Folder) {
        return ProjectManager::instance().findItemByGuid(ctx.contextItemGuid);
    }
    return nullptr;
}

QList<ProjectItem*> ProjectTreePanel::menuAnchorItems() const
{
    return uniqueMenuItems();
}

QList<ProjectItem*> ProjectTreePanel::uniqueMenuItems() const
{
    const auto context = captureCommandContext();
    if (!context.selectionFolders.isEmpty() && menuFolders().isEmpty()) return {};
    return resolveMenuItems(context.selectionGuids);
}

QList<ProjectItem*> ProjectTreePanel::subtreeMenuItems() const
{
    return ProjectManager::instance().normalizeSubtreeItems(uniqueMenuItems());
}

ProjectItem* ProjectTreePanel::projectItemForTreeItem(QTreeWidgetItem* treeItem) const
{
    return itemMap_.value(treeItem, nullptr);
}

QTreeWidgetItem* ProjectTreePanel::treeItemForProjectItem(ProjectItem* item) const
{
    return reverseItemMap_.value(item, nullptr);
}

QString ProjectTreePanel::bucketKeyForTreeItem(QTreeWidgetItem* treeItem) const
{
    return categoryFolders_.key(treeItem);
}

QTreeWidgetItem* ProjectTreePanel::ensureCategoryFolder(const QString& folderName)
{
    auto it = categoryFolders_.find(folderName);
    if (it != categoryFolders_.end()) return it.value();

    QTreeWidgetItem* item = TreeRowStyle::makeBucketRow(folderName);
    treeForBucket(folderName)->addTopLevelItem(item);
    item->setExpanded(true);
    categoryFolders_[folderName] = item;
    return item;
}

void ProjectTreePanel::updateBucketRows()
{
    const auto changed = ProjectManager::instance().bucketsWithPendingFileChanges();
    for (auto it = categoryFolders_.cbegin(); it != categoryFolders_.cend(); ++it) {
        const QString& name = it.key();
        const bool dirty = changed.contains(name);
        it.value()->setText(0, dirty ? name + QStringLiteral(" *") : name);
        QFont font = it.value()->font(0);
        font.setItalic(dirty);
        it.value()->setFont(0, font);
    }
}

QTreeWidgetItem* ProjectTreePanel::ensureFolderRow(const PhysicalFolder* folder)
{
    auto* mutableFolder = const_cast<PhysicalFolder*>(folder);
    if (QTreeWidgetItem* row = reverseFolderMap_.value(mutableFolder)) return row;
    QTreeWidgetItem* parentRow = folder->parent
        ? ensureFolderRow(folder->parent)
        : ensureCategoryFolder(ProjectManager::instance().currentProject()->folderBucket(folder));
    auto* row = new ProjectTreeRow(parentRow);
    row->setFlags(row->flags() | Qt::ItemIsEditable);
    folderMap_.insert(row, mutableFolder);
    reverseFolderMap_.insert(mutableFolder, row);
    const auto* project = ProjectManager::instance().currentProject();
    const QString path = project->folderBucket(folder) + QLatin1Char('/') + project->folderRelPath(folder);
    folderRowPaths_.insert(folder, path);
    updateFolderRow(row, mutableFolder);
    row->setExpanded(!collapsedFolderPaths_.contains(path));
    return row;
}

void ProjectTreePanel::updateFolderRow(QTreeWidgetItem* row, PhysicalFolder* folder)
{
    const bool dirty = ProjectManager::instance().isFolderDirty(folder);
    const QString name = objectLabels_ && searchBox_ && !searchBox_->text().isEmpty()
        ? objectLabels_->label(*folder) : folder->name;
    row->setText(0, dirty ? name + QStringLiteral(" *") : name);
    QFont font = row->font(0);
    font.setItalic(dirty);
    row->setFont(0, font);
    auto key = treeRowIconKey(*this);
    key.logicalId = QString::fromLatin1(ThemeAssetIds::TreeFolderOpen);
    key.alternateLogicalId = QString::fromLatin1(ThemeAssetIds::TreeFolderClosed);
    auto* cachedRow = dynamic_cast<ProjectTreeRow*>(row);
    if (!cachedRow || !cachedRow->iconKey || *cachedRow->iconKey != key) {
        const QIcon icon = ThemeManager::instance().resolveToggleIcon(
            key.logicalId, key.alternateLogicalId).icon;
        row->setIcon(0, icon);
        if (cachedRow) {
            if (icon.isNull())
                cachedRow->iconKey.reset();
            else
                cachedRow->iconKey = std::move(key);
        }
    }
    const auto* project = ProjectManager::instance().currentProject();
    row->setToolTip(0, tr("Folder: %1").arg(project
        ? project->folderBucket(folder) + QLatin1Char('/') + project->folderRelPath(folder)
        : folder->name));
}

void ProjectTreePanel::setFolderExpanded(PhysicalFolder* folder, bool expanded)
{
    const QString path = folderRowPaths_.value(folder);
    if (path.isEmpty()) return;
    if (expanded) collapsedFolderPaths_.remove(path);
    else collapsedFolderPaths_.insert(path);
    saveFolderExpansion();
}

void ProjectTreePanel::saveItemExpansion() const
{
    if (itemExpansionSettingsKey_.isEmpty()) return;
    QSettings settings;
    settings.beginGroup(itemExpansionSettingsKey_);
    for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it)
        settings.setValue(it.value()->guid().toString(QUuid::WithoutBraces), it.key()->isExpanded());
}

void ProjectTreePanel::updateFolderExpansionPaths()
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project) return;
    bool changed = false;
    for (auto it = folderRowPaths_.begin(); it != folderRowPaths_.end(); ++it) {
        const QString path = project->folderBucket(it.key()) + QLatin1Char('/') + project->folderRelPath(it.key());
        if (path == it.value()) continue;
        const bool collapsed = collapsedFolderPaths_.remove(it.value());
        collapsedFolderPaths_.remove(path);
        if (collapsed) collapsedFolderPaths_.insert(path);
        it.value() = path;
        changed = true;
    }
    if (changed) saveFolderExpansion();
}

void ProjectTreePanel::saveFolderExpansion() const
{
    if (folderExpansionSettingsKey_.isEmpty()) return;
    QStringList paths = collapsedFolderPaths_.values();
    paths.sort();
    QSettings settings;
    settings.setValue(folderExpansionSettingsKey_, paths);
}

PhysicalFolder* ProjectTreePanel::folderForTreeItem(QTreeWidgetItem* row) const
{
    return folderMap_.value(row, nullptr);
}

QTreeWidgetItem* ProjectTreePanel::treeItemForFolder(PhysicalFolder* folder) const
{
    return reverseFolderMap_.value(folder, nullptr);
}

void ProjectTreePanel::onFolderCreated(PhysicalFolder* folder)
{
    const auto state = captureViewState();
    const auto blockers = blockTreeSignals();
    const auto add = [this](auto&& self, PhysicalFolder* node) -> void {
        ensureFolderRow(node);
        for (const auto& child : node->children) self(self, child.get());
    };
    add(add, folder);
    applyVisibility();
    restoreViewState(state);
}

void ProjectTreePanel::onFolderDeleted(PhysicalFolder* folder)
{
    const auto state = captureViewState();
    const auto blockers = blockTreeSignals();
    if (menuController_) menuController_->clearMenuContext();
    if (QTreeWidgetItem* row = reverseFolderMap_.value(folder)) {
        const auto unmap = [this](auto&& self, QTreeWidgetItem* node) -> void {
            for (int i = 0; i < node->childCount(); ++i) self(self, node->child(i));
            removeFromItemMap(node);
            if (auto* physical = folderMap_.take(node)) {
                reverseFolderMap_.remove(physical);
                folderRowPaths_.remove(physical);
            }
        };
        unmap(unmap, row);
        delete row;
    }
    applyVisibility();
    restoreViewState(state);
}

void ProjectTreePanel::onProjectOpened(ProjectData* project)
{
    clear();
    itemExpansion_.clear();
    folderExpansionSettingsKey_ = QStringLiteral("ProjectTree/Folders/%1/%2/collapsed")
        .arg(project->projectId, QString::fromLatin1(PanelRegistry::key(settingsPanelId_)));
    itemExpansionSettingsKey_ = QStringLiteral("ProjectTree/Items/%1/%2")
        .arg(project->projectId, QString::fromLatin1(PanelRegistry::key(settingsPanelId_)));
    QSettings settings;
    const QStringList paths = settings.value(folderExpansionSettingsKey_).toStringList();
    collapsedFolderPaths_ = QSet<QString>(paths.begin(), paths.end());
    settings.beginGroup(itemExpansionSettingsKey_);
    for (const auto& guid : settings.childKeys())
        itemExpansion_.insert(QUuid::fromString(guid), settings.value(guid).toBool());
    rebuildTree();
}

void ProjectTreePanel::onProjectClosed()
{
    saveItemExpansion();
    clear();
    folderExpansionSettingsKey_.clear();
    itemExpansionSettingsKey_.clear();
    collapsedFolderPaths_.clear();
    itemExpansion_.clear();
}

void ProjectTreePanel::rebuildTree()
{
    const auto state = captureViewState();
    const auto blockers = blockTreeSignals();
    clear();

    ProjectData* project = ProjectManager::instance().currentProject();
    if (!project) return;

    for (const QString& cat : ProjectManager::getStandardDirectories())
    {
        if (harken::studio::isUiHiddenBucket(cat)) continue;
        ensureCategoryFolder(cat);
    }


    std::function<void(ProjectItem*, QTreeWidgetItem*)> addChildren =
        [this, &addChildren](ProjectItem* item, QTreeWidgetItem* treeItem) {
        for (const auto& child : item->children())
        {
            if (!child) continue;
            if (child->type == ProjectItem::Type::Bus)
                continue;

            QTreeWidgetItem* childTreeItem = createTreeItem(child.get());
            treeItem->addChild(childTreeItem);
            addToItemMap(childTreeItem, child.get());
            childTreeItem->setExpanded(itemExpansion_.value(child->guid(), false));

            addChildren(child.get(), childTreeItem);
        }
    };

    for (const ProjectFolderBinding& binding : project->folders)
    {
        if (!binding.rootFolder) continue;
        if (harken::studio::isUiHiddenBucket(binding.parentFolder)) continue;
        const auto addFolders = [this](auto&& self, PhysicalFolder* folder) -> void {
            ensureFolderRow(folder);
            for (const auto& child : folder->children) self(self, child.get());
        };
        addFolders(addFolders, binding.rootFolder.get());
    }

    for (const auto* binding : project->allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        if (harken::studio::isUiHiddenBucket(binding->parentFolder)) continue;
        const auto* root = binding->rootItem.get();

        if (root->type == ProjectItem::Type::Bus)
            continue;

        QTreeWidgetItem* parentItem = ensureCategoryFolder(binding->parentFolder);

        const PhysicalFolder* folder = project->folderForItem(root);
        QTreeWidgetItem* slotParent = folder ? ensureFolderRow(folder) : parentItem;

        QTreeWidgetItem* rootTreeItem = createTreeItem(const_cast<ProjectItem*>(root));
        slotParent->addChild(rootTreeItem);
        addToItemMap(rootTreeItem, const_cast<ProjectItem*>(root));
        rootTreeItem->setExpanded(itemExpansion_.value(root->guid(), true));

        addChildren(const_cast<ProjectItem*>(root), rootTreeItem);
    }

    rebuildBusTree();
    applyVisibility();
    restoreViewState(state);
}

void ProjectTreePanel::rebuildBusTree()
{
    bussesFolder_ = categoryFolders_.value(ItemTypeCatalog::kBussesFolderName, nullptr);
    if (!bussesFolder_) return;
    const auto state = captureViewState();
    const auto blockers = blockTreeSignals();

    if (busTreeRootItem_) {
        std::function<void(QTreeWidgetItem*)> unmapRecursive =
            [this, &unmapRecursive](QTreeWidgetItem* row) {
            removeFromItemMap(row);
            for (int i = 0; i < row->childCount(); ++i)
                unmapRecursive(row->child(i));
        };
        unmapRecursive(busTreeRootItem_);
        if (QTreeWidgetItem* parent = busTreeRootItem_->parent())
            parent->removeChild(busTreeRootItem_);
        delete busTreeRootItem_;
        busTreeRootItem_ = nullptr;
    }

    auto& pm = ProjectManager::instance();
    if (!pm.currentProject()) return;
    ProjectItem* master = pm.getMasterBusItem();
    if (!master) return;

    QTreeWidgetItem* busParent = bussesFolder_;
    for (int i = 0; i < bussesFolder_->childCount(); ++i) {
        QTreeWidgetItem* child = bussesFolder_->child(i);
        if (itemMap_.contains(child)) {
            busParent = child;
            break;
        }
    }

    std::function<QTreeWidgetItem*(ProjectItem*, QTreeWidgetItem*)> addBus =
        [&](ProjectItem* item, QTreeWidgetItem* parentRow) -> QTreeWidgetItem* {
        const auto* bc = item->comp<VBus>();
        if (!bc) return nullptr;

        QTreeWidgetItem* row = createTreeItem(item);
        parentRow->addChild(row);
        addToItemMap(row, item);
        row->setExpanded(itemExpansion_.value(item->guid(), true));

        for (const auto& child : item->children())
            if (child) addBus(child.get(), row);
        return row;
    };
    busTreeRootItem_ = addBus(master, busParent);

    bussesFolder_->setExpanded(true);

    bussesFolder_->setHidden(false);
    applyVisibility();
    restoreViewState(state);
}

bool ProjectTreePanel::selectProjectItem(ProjectItem* item)
{
    if (!item) {
        return false;
    }

    QTreeWidgetItem* treeItem = findTreeItem(item);
    if (!treeItem) {
        return false;
    }

    prepareItemReveal(treeItem);
    setSelectedEntries({item}, {});
    onItemClicked(treeItem, 0);
    return true;
}

bool ProjectTreePanel::pingProjectItem(ProjectItem* item)
{
    if (!item) return false;
    QTreeWidgetItem* treeItem = findTreeItem(item);
    if (!treeItem) return false;
    for (auto* row = treeItem; row; row = row->parent()) {
        if (row->isHidden()) {
            searchBox_->clear();
            break;
        }
    }
    prepareItemReveal(treeItem);
    TreeRowPing::ping(treeItem->treeWidget(), treeItem);
    return true;
}

void ProjectTreePanel::setAuditionTarget(const QUuid& guid, bool locked)
{
    if (auditionTarget_ == guid && auditionTargetLocked_ == locked) return;
    auditionTarget_ = guid;
    auditionTargetLocked_ = locked;
    for (auto* tree : trees_) tree->viewport()->update();
}

void ProjectTreePanel::setSelectedProjectItems(const QList<ProjectItem*>& items)
{
    setSelectedEntries(items, {});
}

ProjectTreePanel::ViewState ProjectTreePanel::captureViewState()
{
    ViewState state;
    state.items = selectedItems();
    state.folders = selectedFolders();
    for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it)
        itemExpansion_.insert(it.value()->guid(), it.key()->isExpanded());
    for (auto it = folderMap_.cbegin(); it != folderMap_.cend(); ++it) {
        state.folderExpansion.insert(it.value(), it.key()->isExpanded());
        const QString path = folderRowPaths_.value(it.value());
        if (it.key()->isExpanded()) collapsedFolderPaths_.remove(path);
        else collapsedFolderPaths_.insert(path);
    }
    for (auto it = categoryFolders_.cbegin(); it != categoryFolders_.cend(); ++it) {
        state.bucketExpansion.insert(it.key(), it.value()->isExpanded());
        if (it.value()->isSelected()) state.selectedBuckets.append(it.key());
    }
    for (auto* tree : trees_) {
        auto* current = tree->currentItem();
        auto& view = state.trees[tree];
        view.currentItem = itemMap_.value(current);
        view.currentFolder = folderMap_.value(current);
        view.currentBucket = categoryFolders_.key(current);
        view.scroll = QPoint(tree->horizontalScrollBar()->value(), tree->verticalScrollBar()->value());
    }
    return state;
}

void ProjectTreePanel::restoreViewState(const ViewState& state)
{
    const auto blockers = blockTreeSignals();
    for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it) {
        const auto expanded = itemExpansion_.constFind(it.value()->guid());
        if (expanded != itemExpansion_.cend()) it.key()->setExpanded(expanded.value());
    }
    for (auto it = state.folderExpansion.cbegin(); it != state.folderExpansion.cend(); ++it) {
        if (auto* row = reverseFolderMap_.value(it.key())) row->setExpanded(it.value());
    }
    for (auto it = state.bucketExpansion.cbegin(); it != state.bucketExpansion.cend(); ++it) {
        if (auto* row = categoryFolders_.value(it.key())) row->setExpanded(it.value());
    }
    setSelectedEntries(state.items, state.folders, false);
    for (const QString& bucket : state.selectedBuckets) {
        if (auto* row = categoryFolders_.value(bucket)) row->setSelected(true);
    }
    for (auto* tree : trees_) {
        const auto view = state.trees.value(tree);
        auto* current = reverseItemMap_.value(view.currentItem);
        if (!current) current = reverseFolderMap_.value(view.currentFolder);
        if (!current) current = categoryFolders_.value(view.currentBucket);
        tree->setCurrentItem(current, 0, QItemSelectionModel::NoUpdate);
        tree->doItemsLayout();
        tree->horizontalScrollBar()->setValue(view.scroll.x());
        tree->verticalScrollBar()->setValue(view.scroll.y());
    }
}

void ProjectTreePanel::refreshVisibility()
{
    const auto state = captureViewState();
    const auto blockers = blockTreeSignals();
    applyVisibility();
    restoreViewState(state);
}

void ProjectTreePanel::setSelectedEntries(const QList<ProjectItem*>& items, const QList<PhysicalFolder*>& folders)
{
    setSelectedEntries(items, folders, true);
}

void ProjectTreePanel::setSelectedEntries(const QList<ProjectItem*>& items,
                                         const QList<PhysicalFolder*>& folders, bool reveal)
{
    const auto blockers = blockTreeSignals();
    const QList<ProjectItem*> ordered = itemsInTreeOrder(items);
    QList<QTreeWidgetItem*> rows;
    for (auto* item : ordered) {
        if (auto* row = reverseItemMap_.value(item, nullptr)) rows.push_back(row);
    }
    for (auto* folder : folders)
        if (auto* row = reverseFolderMap_.value(folder)) rows.push_back(row);
    auto* first = rows.value(0);
    if (reveal && first) activeTree_ = first->treeWidget();
    for (auto* tree : trees_) {
        tree->clearSelection();
        if (reveal) {
            const auto it = std::find_if(rows.cbegin(), rows.cend(),
                                         [tree](auto* row) { return row->treeWidget() == tree; });
            tree->setCurrentItem(it == rows.cend() ? nullptr : *it, 0, QItemSelectionModel::NoUpdate);
        }
    }
    for (auto* row : rows) {
        row->setSelected(true);
        if (reveal) {
            for (auto* parent = row->parent(); parent; parent = parent->parent())
                parent->setExpanded(true);
        }
    }
    if (reveal && first) activeTree_->scrollToItem(first);
}

void ProjectTreePanel::selectResultItems(const QList<ProjectItem*>& items)
{
    QList<ProjectItem*> live;
    for (ProjectItem* item : items) {
        if (item && ProjectManager::instance().findItemByGuid(item->guid()) == item)
            live.append(item);
    }
    if (live.isEmpty()) {
        selectNone();
        return;
    }
    setSelectedProjectItems(live);
    onSelectionChanged();
}

void ProjectTreePanel::selectCreatedItem(ProjectItem* item)
{
    if (selectProjectItem(item)) editCreatedRow(findTreeItem(item));
}

void ProjectTreePanel::editCreatedRow(QTreeWidgetItem* row)
{
    auto* tree = row->treeWidget();
    const QPersistentModelIndex index(tree->indexFromItem(row));
    QTimer::singleShot(0, this, [this, tree, index] {
        if (tree != activeTree_ || !index.isValid() || tree->currentIndex() != index) return;
        auto* row = tree->itemFromIndex(index);
        for (auto* ancestor = row; ancestor; ancestor = ancestor->parent()) {
            if (ancestor->isHidden()) {
                searchBox_->clear();
                break;
            }
        }
        tree->scrollToItem(row);
        tree->setFocus(Qt::OtherFocusReason);
        tree->editItem(row, 0);
    });
}

void ProjectTreePanel::setItemColorViaDialog(const QList<ProjectItem*>& items)
{
    if (items.isEmpty()) return;

    auto& pm = ProjectManager::instance();
    QList<QUuid> guids;
    for (ProjectItem* item : items) {
        if (!item) return;
        guids.append(item->guid());
    }
    const uint32_t initialColor = items.front()->color;
    QColor initial = initialColor != 0
        ? QColor::fromRgba(initialColor)
        : ThemeManager::instance().colors().activated;
    QColor color = QColorDialog::getColor(initial, this, tr("Select Color"));
    if (!color.isValid())
        return;

    const auto targets = resolveMenuItems(guids);
    const auto* project = pm.currentProject();
    if (!project) return;
    AutoComplexUndo macro(tr("Set Color"));
    if (targets.size() > 1) macro.open();
    if (!targets.isEmpty())
        pm.setItemsColor(targets, color.rgba());
}

void ProjectTreePanel::onItemCreated(ProjectItem* item)
{
    if (!item) return;

    // Buses render in the dedicated Busses region with specialized styling; the
    // lifecycle signals now drive that region through a single rebuild path
    // rather than the generic per-item tree ops used for other types.
    if (item->type == ProjectItem::Type::Bus) {
        rebuildBusTree();
        return;
    }

    const auto blockers = blockTreeSignals();

    QTreeWidgetItem* parentTreeItem = nullptr;
    if (!item->parent())
    {
        ProjectData* project = ProjectManager::instance().currentProject();
        if (!project) return;

        QString parentFolder;
        const PhysicalFolder* folder = nullptr;
        if (const ProjectFileBinding* binding = findFileBindingForItem(*project, item)) {
            parentFolder = binding->parentFolder;
            folder = project->folderForItem(item);
        }
        if (parentFolder.isEmpty())
        {
            qWarning() << "[ProjectTreePanel] onItemCreated: top-level item"
                       << item->name() << "has no bucket owner; tree out of sync";
            return;
        }

        QTreeWidgetItem* categoryItem = ensureCategoryFolder(parentFolder);
        if (!categoryItem) return;

        parentTreeItem = folder ? ensureFolderRow(folder) : categoryItem;
    } else {
        parentTreeItem = findTreeItem(item->parent());
    }
    if (!parentTreeItem) return;

    QTreeWidgetItem* newItem = createTreeItem(item);
    parentTreeItem->addChild(newItem);
    addToItemMap(newItem, item);

    populateCreatedSubtree(item, newItem);

    newItem->setExpanded(itemExpansion_.value(item->guid(), true));
}

void ProjectTreePanel::onItemRenamed(ProjectItem* item, const QString& oldName)
{
    Q_UNUSED(oldName)

    if (item && item->type == ProjectItem::Type::Bus) {
        rebuildBusTree();
        return;
    }

    QTreeWidgetItem* treeItem = findTreeItem(item);
    if (treeItem)
    {
        updateTreeItem(treeItem, item);
    }
    refreshVisibility();
}

void ProjectTreePanel::onItemPropertyChanged(ProjectItem* item, const QString& propertyName)
{
    QTreeWidgetItem* treeItem = findTreeItem(item);
    if (treeItem)
    {
        if (propertyName == QLatin1String("childOrder")) {
            const auto state = captureViewState();
            const auto blockers = blockTreeSignals();
            for (int targetIndex = 0;
                 targetIndex < static_cast<int>(item->children().size());
                 ++targetIndex) {
                QTreeWidgetItem* childTree = findTreeItem(
                    item->children()[static_cast<size_t>(targetIndex)].get());
                if (!childTree || childTree->parent() != treeItem) continue;
                const int currentIndex = treeItem->indexOfChild(childTree);
                if (currentIndex == targetIndex) continue;
                treeItem->takeChild(currentIndex);
                treeItem->insertChild(targetIndex, childTree);
            }
            restoreViewState(state);
        }
        updateTreeItem(treeItem, item);
    }
}

void ProjectTreePanel::onProjectSaved()
{
    updateBucketRows();
    for (auto it = itemMap_.constBegin(); it != itemMap_.constEnd(); ++it)
    {
        updateTreeItem(it.key(), it.value());
    }
    for (auto it = folderMap_.cbegin(); it != folderMap_.cend(); ++it)
        updateFolderRow(it.key(), it.value());
}

void ProjectTreePanel::onItemDeleted(ProjectItem* item)
{
    if (item && contextItem_) {
        for (ProjectItem* p = contextItem_; p; p = p->parent()) {
            if (p == item) {
                contextItem_ = nullptr;
                break;
            }
        }
    }

    const auto state = captureViewState();
    {
        const auto blockers = blockTreeSignals();
        if (item && item->type == ProjectItem::Type::Bus) {
            rebuildBusTree();
        } else if (auto* treeItem = findTreeItem(item)) {
            std::function<void(QTreeWidgetItem*)> removeRecursive =
                [this, &removeRecursive](QTreeWidgetItem* row) {
                for (int i = 0; i < row->childCount(); ++i)
                    removeRecursive(row->child(i));
                removeFromItemMap(row);
            };
            removeRecursive(treeItem);
            delete treeItem;
        }
        restoreViewState(state);
    }
}

void ProjectTreePanel::onItemMoved(ProjectItem* item, ProjectItem* oldParent, ProjectItem* newParent)
{
    if (!item) return;

    if (item->type == ProjectItem::Type::Bus) {
        rebuildBusTree();
        return;
    }

    if (!newParent)
    {
        rebuildTree();
        return;
    }

    QTreeWidgetItem* treeItem = findTreeItem(item);
    QTreeWidgetItem* newParentTreeItem = findTreeItem(newParent);

    if (treeItem && newParentTreeItem)
    {
        const auto state = captureViewState();
        const auto blockers = blockTreeSignals();
        QTreeWidgetItem* oldParentTreeItem = treeItem->parent();
        if (oldParentTreeItem)
        {
            int index = oldParentTreeItem->indexOfChild(treeItem);
            if (index >= 0)
            {
                oldParentTreeItem->takeChild(index);
            }
        }
        else
        {
            int index = treeItem->treeWidget()->indexOfTopLevelItem(treeItem);
            if (index >= 0)
            {
                treeItem->treeWidget()->takeTopLevelItem(index);
            }
        }

        if (oldParent == newParent) {
            int targetIndex = 0;
            for (int i = 0; i < static_cast<int>(newParent->children().size()); ++i) {
                if (newParent->children()[static_cast<size_t>(i)].get() == item) {
                    targetIndex = i;
                    break;
                }
            }
            newParentTreeItem->insertChild(targetIndex, treeItem);
        } else {
            newParentTreeItem->addChild(treeItem);
        }
        restoreViewState(state);
    }
}

QTreeWidgetItem* ProjectTreePanel::findTreeItem(ProjectItem* item) const
{
    auto it = reverseItemMap_.find(item);
    if (it != reverseItemMap_.end()) {
        return it.value();
    }
    return nullptr;
}

void ProjectTreePanel::addToItemMap(QTreeWidgetItem* treeItem, ProjectItem* projectItem)
{
    itemMap_[treeItem] = projectItem;
    reverseItemMap_[projectItem] = treeItem;
}

void ProjectTreePanel::removeFromItemMap(QTreeWidgetItem* treeItem)
{
    auto it = itemMap_.find(treeItem);
    if (it != itemMap_.end()) {
        reverseItemMap_.remove(it.value());
        itemMap_.erase(it);
    }
}

void ProjectTreePanel::newProject(const QString& name)
{
    Q_UNUSED(name)
}

bool ProjectTreePanel::loadProject(const QString& path)
{
    return ProjectManager::instance().loadProject(path);
}

bool ProjectTreePanel::saveProject(const QString& path)
{
    Q_UNUSED(path)
    return ProjectManager::instance().saveProject();
}

void ProjectTreePanel::clear()
{
    objectLabels_.reset();
    contextItem_ = nullptr;
    contextBucketFolder_.clear();
    for (auto* tree : trees_) tree->clear();
    itemMap_.clear();
    reverseItemMap_.clear();
    folderMap_.clear();
    reverseFolderMap_.clear();
    folderRowPaths_.clear();
    categoryFolders_.clear();
    busTreeRootItem_ = nullptr;
}

QString ProjectTreePanel::deriveFolderPathForBucket(const QString& bucketFolderName) const
{
    const FolderRowAddress address = folderAddressForRow(activeTree_->currentItem());
    if (!address.valid || address.bucketFolderName != bucketFolderName) return {};
    return address.relPath;
}

ProjectTreePanel::FolderRowAddress
ProjectTreePanel::folderAddressForRow(QTreeWidgetItem* row) const
{
    FolderRowAddress address;
    if (!row) return address;

    QStringList segments;
    QTreeWidgetItem* walk = row;
    while (walk && bucketKeyForTreeItem(walk).isEmpty()) {
        ProjectItem* item = itemMap_.value(walk, nullptr);
        if (item) return address;
        const PhysicalFolder* folder = folderMap_.value(walk, nullptr);
        if (!folder) return address;
        const QString segment = folder->name;
        // A segment reaches mkpath verbatim once the address is saved, so a
        // name the filesystem would read as a traversal disqualifies the whole
        // row rather than silently relocating the object.
        if (!NameValidator::validateFileName(segment)
            || segment == QStringLiteral(".") || segment == QStringLiteral("..")) {
            return address;
        }
        segments.prepend(segment);
        walk = walk->parent();
    }
    if (!walk) return address;

    address.valid            = true;
    address.isBucketRoot     = segments.isEmpty();
    address.bucketFolderName = bucketKeyForTreeItem(walk);
    address.relPath          = segments.join(QChar('/'));
    return address;
}

bool ProjectTreePanel::canAddressItemAt(const ProjectItem* item,
                                        const FolderRowAddress& address)
{
    if (!item || !address.valid) return false;
    if (!ItemTypeCatalog::isFolderAddressable(item->type)) return false;
    return ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(item->type))
           == address.bucketFolderName;
}

ProjectItem* ProjectTreePanel::selectedItem() const
{
    QTreeWidgetItem* currentItem = activeTree_->currentItem();
    if (!currentItem) return nullptr;

    return itemMap_.value(currentItem, nullptr);
}

QList<ProjectItem*> ProjectTreePanel::selectedItems() const
{
    QList<ProjectItem*> result;
    for (auto* tree : trees_) {
        for (auto* row : tree->selectedItems())
            if (auto* item = itemMap_.value(row)) result.append(item);
    }
    return result;
}

PhysicalFolder* ProjectTreePanel::selectedFolder() const
{
    return folderMap_.value(activeTree_->currentItem(), nullptr);
}

QList<PhysicalFolder*> ProjectTreePanel::selectedFolders() const
{
    QList<PhysicalFolder*> folders;
    for (auto* tree : trees_) {
        for (auto* row : tree->selectedItems())
            if (auto* folder = folderMap_.value(row)) folders.append(folder);
    }
    return folders;
}

bool ProjectTreePanel::selectFolder(PhysicalFolder* folder)
{
    auto* row = reverseFolderMap_.value(folder);
    if (!row) return false;
    prepareItemReveal(row);
    setSelectedEntries({}, {folder});
    onItemClicked(row, 0);
    return true;
}

void ProjectTreePanel::selectAll()
{
    activeTree_->selectAll();
}

void ProjectTreePanel::selectNone()
{
    for (auto* tree : trees_) tree->clearSelection();
    onSelectionChanged();
}

void ProjectTreePanel::batchDelete()
{
    ProjectManager::instance().deleteEntries(selectedItems(), selectedFolders());
}

void ProjectTreePanel::batchMove(const QString& targetFolder)
{
    QList<ProjectItem*> items = selectedItems();
    if (items.isEmpty())
    {
        QMessageBox::information(this, tr("Batch Move"), tr("Please select items to move."));
        return;
    }

    ProjectItem* targetParent = nullptr;
    if (auto* project = ProjectManager::instance().currentProject()) {
        targetParent = resolveObject(project, targetFolder).item;
    }
    if (!targetParent || targetParent->parent())
    {
        showWarningMessage(this, tr("Batch Move"),
            tr("Target Pack is missing or ambiguous: %1. Select it by GUID.").arg(targetFolder));
        return;
    }

    items.removeIf([targetParent](const ProjectItem* item) { return item->parent() == targetParent; });
    if (!items.isEmpty() && ProjectManager::instance().moveItems(items, targetParent))
    {
        qDebug() << "[ProjectTreePanel] Moved" << items.size() << "items to" << targetFolder;
    }
}

void ProjectTreePanel::updateSearchLabels()
{
    const auto* project = ProjectManager::instance().currentProject();
    const bool searching = searchBox_ && !searchBox_->text().isEmpty();
    objectLabels_ = project && searching ? std::make_unique<ProjectObjectLabels>(*project) : nullptr;
    if (!project) return;
    for (auto it = itemMap_.cbegin(); it != itemMap_.cend(); ++it)
        updateItemLabel(it.key(), *it.value());
    for (auto it = folderMap_.cbegin(); it != folderMap_.cend(); ++it)
        updateFolderRow(it.key(), it.value());
}

void ProjectTreePanel::applyVisibility()
{
    updateBucketRows();
    updateSearchLabels();
    const QString searchText = searchBox_ ? searchBox_->text() : QString();
    const bool hasSearch = !searchText.isEmpty();

    QSet<QTreeWidgetItem*> categoryRoots;
    for (auto it = categoryFolders_.cbegin(); it != categoryFolders_.cend(); ++it) {
        categoryRoots.insert(it.value());
    }

    std::function<bool(QTreeWidgetItem*)> apply = [&](QTreeWidgetItem* item) -> bool {
        ProjectItem* projItem = itemMap_.value(item, nullptr);
        const bool isCategoryRoot = categoryRoots.contains(item);
        const bool isScaffold = (!projItem && !folderMap_.contains(item) && !isCategoryRoot);

        bool hasVisibleChild = false;
        for (int i = 0; i < item->childCount(); ++i) {
            if (apply(item->child(i))) hasVisibleChild = true;
        }

        if (isCategoryRoot) {
            item->setHidden(false);
            return true;
        }

        bool visible;
        if (!hasSearch) {
            visible = true;
        } else if (isScaffold) {
            visible = hasVisibleChild;
        } else {
            visible = item->text(0).contains(searchText, Qt::CaseInsensitive)
                    || hasVisibleChild;
        }

        item->setHidden(!visible);
        if (visible && hasSearch) {
            item->setExpanded(true);
        }
        return visible;
    };

    for (auto* tree : trees_)
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            apply(tree->topLevelItem(i));
}

void ProjectTreePanel::onItemClicked(QTreeWidgetItem* item, int column)
{
    Q_UNUSED(column)

    if (item && item->data(0, kBucketRole).toBool())
    {
        TreeExpansion::toggle(item, QApplication::keyboardModifiers());
        emit itemSelected(nullptr);
        return;
    }

    if (ProjectItem* projItem = itemMap_.value(item, nullptr))
    {
        const auto items = selectedItems();
        projItem = items.contains(projItem) ? projItem : items.value(0);
        emit itemSelected(projItem);
        if (!projItem) return;

        switch (projItem->type)
        {
            case ProjectItem::Type::Action:
                emit actionSelected(projItem->name());
                break;
            case ProjectItem::Type::Sound:
                emit audioFileSelected(
                    SoundSourceEditing::activeRelativePath(
                        *projItem,
                        PlatformContextService::instance().context().primary,
                        SoundSourceEditing::previewLanguage(
                            *projItem,
                            LanguageContextService::instance().language())));
                break;
            default:
                break;
        }
    }
    else if (folderMap_.contains(item)) {
        emit itemSelected(nullptr);
    }
}

void ProjectTreePanel::onItemDoubleClicked(QTreeWidgetItem* item, int column)
{
    Q_UNUSED(column)

    if (item && item->data(0, kBucketRole).toBool()) {
        TreeExpansion::toggle(item, QApplication::keyboardModifiers());
        return;
    }

    if (ProjectItem* projItem = itemMap_.value(item, nullptr))
        emit itemDoubleClicked(projItem);
    else if (folderMap_.contains(item))
        TreeExpansion::toggle(item, QApplication::keyboardModifiers());
}

void ProjectTreePanel::onItemExpanded(QTreeWidgetItem* item)
{
    if (PhysicalFolder* folder = folderMap_.value(item)) setFolderExpanded(folder, true);
    if (ProjectItem* projItem = itemMap_.value(item, nullptr))
        itemExpansion_.insert(projItem->guid(), true);
}

void ProjectTreePanel::onItemCollapsed(QTreeWidgetItem* item)
{
    if (PhysicalFolder* folder = folderMap_.value(item)) setFolderExpanded(folder, false);
    if (ProjectItem* projItem = itemMap_.value(item, nullptr))
        itemExpansion_.insert(projItem->guid(), false);
}

void ProjectTreePanel::onSearchTextChanged(const QString& )
{
    applyVisibility();
}

void ProjectTreePanel::onContextMenu(ProjectTreeWidget* tree, const QPoint& pos)
{
    activeTree_ = tree;
    QTreeWidgetItem* item = tree->itemAt(pos);
    ProjectItem* projItem = item ? itemMap_.value(item, nullptr) : nullptr;
    prepareItemContextMenu(item, projItem);
    contextMenu_->exec(tree->viewport()->mapToGlobal(pos));
    if (menuController_)
        menuController_->clearMenuContext();
}

void ProjectTreePanel::importFilesToTarget(const QStringList& files, ProjectItem* contextItem, const QString& bucketKey)
{
    ProjectData* project = ProjectManager::instance().currentProject();
    if (!project)
        return;

    ProjectItem* targetSound = contextItem && contextItem->type == ProjectItem::Type::Sound
        ? contextItem : nullptr;

    const ProjectFileBinding* targetBinding = nullptr;
    ProjectItem* importParent = nullptr;
    bool rootLevelImport = false;

    if (targetSound)
    {
        importParent = targetSound;
        targetBinding = findFileBindingForItem(*project, targetSound);
    }
    else if (contextItem)
    {
        const auto placement = AudioImportGate::resolveImportParent(contextItem);
        if (placement.kind == ImportPlacementKind::Rejected)
        {
            showWarningMessage(this, tr("Import Audio"),
                tr("'%1' cannot contain imported audio.").arg(contextItem->name()));
            return;
        }
        importParent = placement.parent;
        targetBinding = findFileBindingForItem(*project, importParent);
    }
    else if (bucketKey.isEmpty() || bucketKey == QString::fromLatin1(ProjectManager::kLayers))
    {
        rootLevelImport = true;
    }
    else
    {
        showWarningMessage(this, tr("Import Audio"),
            tr("'%1' cannot contain imported audio.").arg(bucketKey));
        return;
    }

    if (!rootLevelImport && (!targetBinding || !importParent))
    {
        QMessageBox::warning(this, tr("Import Audio"),
            tr("Could not resolve an import target for the dropped files."));
        return;
    }

    QList<QUuid> importedItems;
    auto dispatchImport = [&](int& successCount, int& failCount) {
        if (targetSound) {
            auto* command = ImportSoundSourcesCommand::pushImport(
                files, targetBinding, targetSound);
            successCount = command->successCount();
            failCount = command->failCount();
        } else if (rootLevelImport) {
            auto* command = ImportAssetsCommand::pushImportAtRoot(files);
            successCount = command->successCount();
            failCount = command->failCount();
            importedItems = command->importedItemGuids();
        } else {
            auto* command = ImportAssetsCommand::pushImport(
                files, targetBinding, importParent);
            successCount = command->successCount();
            failCount = command->failCount();
            importedItems = command->importedItemGuids();
        }
    };

    int successCount = 0;
    int failCount = 0;

    if (files.size() > 5)
    {
        QProgressDialog progress(tr("Importing %1 audio files...").arg(files.size()),
                                 QString(), 0, 0, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(0);
        progress.show();
        QApplication::processEvents();

        dispatchImport(successCount, failCount);

        progress.close();
    }
    else
    {
        dispatchImport(successCount, failCount);
    }

    if (failCount > 0)
    {
        QMessageBox::warning(this, tr("Import Audio"),
            tr("Imported %1 file(s), %2 failed.\nSee log for details.")
                .arg(successCount)
                .arg(failCount));
    }

    if (!importedItems.isEmpty()) {
        QList<ProjectItem*> results;
        for (const QUuid& guid : importedItems) {
            if (auto* item = ProjectManager::instance().findItemByGuid(guid))
                results.append(item);
        }
        selectResultItems(results);
    }
}

void ProjectTreePanel::onExternalFilesDropped(const QStringList& filePaths, QTreeWidgetItem* targetItem, const QString& bucketKey)
{
    if (folderMap_.contains(targetItem)) return;
    ProjectItem* contextItem = nullptr;

    if (targetItem)
    {
        contextItem = itemMap_.value(targetItem, nullptr);
    }

    importFilesToTarget(filePaths, contextItem, bucketKey);
}

void ProjectTreePanel::onRename()
{
    const auto ctx = captureCommandContext();
    if (hasSingleFolderTarget(ctx)) {
        if (auto* row = reverseFolderMap_.value(ctx.contextFolder)) {
            row->treeWidget()->scrollToItem(row);
            row->treeWidget()->editItem(row, 0);
        }
        return;
    }
    if (!hasSingleObjectTarget(ctx))
        return;
    ProjectItem* item = menuAnchorItem();
    if (!item) return;
    if (auto* row = findTreeItem(item)) {
        row->treeWidget()->scrollToItem(row);
        row->treeWidget()->editItem(row, 0);
    }
}

void ProjectTreePanel::onDelete()
{
    const QList<ProjectItem*> items = uniqueMenuItems();
    const auto folders = menuFolders();
    ProjectManager::instance().deleteEntries(items, folders);
}

void ProjectTreePanel::onDuplicate()
{
    if (!menuFolders().isEmpty()) return;
    const QList<ProjectItem*> items = uniqueMenuItems();
    auto& pm = ProjectManager::instance();
    if (!pm.canDuplicateItems(items))
        return;
    const std::vector<ProjectItem*> created = pm.duplicateItems(items);
    QList<ProjectItem*> results;
    for (ProjectItem* item : created)
        results.append(item);
    if (!results.isEmpty())
        selectResultItems(results);
}

void ProjectTreePanel::onCut()
{
    if (!menuFolders().isEmpty()) return;
    const QList<ProjectItem*> items = uniqueMenuItems();
    if (!ProjectManager::instance().canSetClipboard(items))
        return;
    ProjectManager::instance().setClipboard(items, ProjectManager::ClipboardOp::Cut);
}

void ProjectTreePanel::onCopy()
{
    if (!menuFolders().isEmpty()) return;
    const QList<ProjectItem*> items = uniqueMenuItems();
    if (!ProjectManager::instance().canSetClipboard(items))
        return;
    ProjectManager::instance().setClipboard(items, ProjectManager::ClipboardOp::Copy);
}

void ProjectTreePanel::onPasteProperties()
{
    if (!menuFolders().isEmpty()) return;
    const QList<ProjectItem*> items = uniqueMenuItems();
    if (!ProjectManager::instance().canPastePropertiesFromClipboard(items))
        return;
    ProjectManager::instance().pastePropertiesFromClipboard(items);
}

void ProjectTreePanel::onPaste()
{
    const auto ctx = captureCommandContext();
    if (!canPasteAtContext(ctx))
        return;
    std::vector<ProjectItem*> created;
    auto& pm = ProjectManager::instance();
    ProjectItem* target = ctx.kind == ProjectItemMenuController::ContextKind::BucketRoot
        ? nullptr : menuAnchorItem();
    if (ctx.kind == ProjectItemMenuController::ContextKind::BucketRoot) {
        created = pm.pasteClipboardAtBucketRoot(ctx.bucketFolderName);
    } else {
        if (!target || pm.clipboardEmpty())
            return;
        created = pm.pasteClipboard(target);
    }
    QList<ProjectItem*> results;
    for (ProjectItem* item : created)
        results.append(item);
    if (!results.isEmpty())
        selectResultItems(results);
}

void ProjectTreePanel::pasteInto(ProjectItem* target)
{
    auto& pm = ProjectManager::instance();
    if (!target || pm.clipboardEmpty()) return;
    std::vector<ProjectItem*> created = pm.pasteClipboard(target);
    QList<ProjectItem*> results;
    for (ProjectItem* item : created)
        results.append(item);
    if (!results.isEmpty())
        selectResultItems(results);
}

void ProjectTreePanel::onSelectionChanged()
{
    if (!treeWidget_)
        return;
    auto* row = activeTree_->currentItem();
    if (folderMap_.contains(row) || (row && row->data(0, kBucketRole).toBool())) {
        emit itemSelected(nullptr);
        return;
    }
    const auto items = selectedItems();
    auto* current = selectedItem();
    emit itemSelected(items.contains(current) ? current : items.value(0));
}

void ProjectTreePanel::onSelectAll()
{
    selectAll();
}

void ProjectTreePanel::onSelectNone()
{
    selectNone();
}

bool ProjectTreePanel::wouldCreateCycle(const ProjectItem* item, const ProjectItem* target)
{
    if (!item || !target) return false;

    for (const ProjectItem* cursor = target; cursor; cursor = cursor->parent()) {
        if (cursor == item) {
            return true;
        }
    }
    return false;
}

void ProjectTreePanel::onInternalMoveRequested(ProjectItem* projectItem,
                                               ProjectItem* targetParent,
                                               const QString& bucketKey,
                                               const QString& folderPath,
                                               bool folderAddressValid)
{
    if (!projectItem) return;

    if (folderAddressValid
        && ItemTypeCatalog::isFolderAddressable(projectItem->type)
        && ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(projectItem->type))
               == bucketKey) {
        if (!projectItem->parent()
            && ProjectManager::instance().currentProject()->itemFolderPath(projectItem) == folderPath)
            return;
        ProjectManager::instance().moveEntriesToFolder({projectItem}, {}, bucketKey, folderPath);
        return;
    }

    if (!targetParent) {
        if (bucketKey.isEmpty()) {
            qWarning() << "[ProjectTreePanel] Invalid drop target";
            return;
        }
        ProjectManager::instance().moveItemToBucketRoot(projectItem, bucketKey);
        return;
    }

    if (projectItem == targetParent) return;

    if (wouldCreateCycle(projectItem, targetParent)) {
        qWarning() << "[ProjectTreePanel] Cannot move item to its own descendant";
        return;
    }

    qDebug() << "[ProjectTreePanel] Moving item:" << projectItem->name()
             << "to:" << targetParent->name();

    ProjectManager::instance().moveItems({projectItem}, targetParent);
}

void ProjectTreePanel::updateItemLabel(QTreeWidgetItem* row, const ProjectItem& item) const
{
    const bool dirty = ProjectManager::instance().isItemDirty(item);
    const QString name = objectLabels_ ? objectLabels_->label(item) : item.name();
    row->setText(0, dirty ? name + QStringLiteral(" *") : name);
    QFont font = row->font(0);
    font.setItalic(dirty);
    row->setFont(0, font);
}

void ProjectTreePanel::updateTreeItem(QTreeWidgetItem* treeItem, ProjectItem* projectItem)
{
    if (!treeItem || !projectItem) return;
    updateItemLabel(treeItem, *projectItem);

    QColor statusColor;
    if (projectItem->type == ProjectItem::Type::Sound) {
        statusColor = soundRowColor(*projectItem);
        if (statusColor.isValid())
            treeItem->setForeground(0, statusColor);
        else
            treeItem->setData(0, Qt::ForegroundRole, QVariant());
    }

    auto key = treeRowIconKey(*this);
    key.itemType = static_cast<int>(projectItem->type);
    key.logicalId = QString::fromLatin1(iconLogicalIdForItem(*projectItem));
    key.tint = statusColor;
    key.color = projectItem->color;
    auto* cachedRow = dynamic_cast<ProjectTreeRow*>(treeItem);
    if (!cachedRow || !cachedRow->iconKey || *cachedRow->iconKey != key) {
        const QIcon base = iconForItem(*projectItem, statusColor);
        const QIcon icon = decorateItemIcon(base, projectItem);
        treeItem->setIcon(0, icon);
        if (cachedRow) {
            if (base.isNull() || icon.isNull())
                cachedRow->iconKey.reset();
            else
                cachedRow->iconKey = std::move(key);
        }
    }

    if (!cachedRow)
        treeItem->setToolTip(0, itemToolTip(*projectItem));
}

QTreeWidgetItem* ProjectTreePanel::createTreeItem(ProjectItem* item)
{
    QTreeWidgetItem* treeItem = new ProjectTreeRow(item->guid());
    treeItem->setFlags(treeItem->flags() | Qt::ItemIsEditable);

    updateTreeItem(treeItem, item);

    return treeItem;
}

void ProjectTreePanel::onFontSettingsChanged(PanelId panelId, int size)
{
    if (panelId == settingsPanelId_)
    {
        QFont font = FontManager::instance().getFont(FontRole::Body, size);
        for (auto* tree : trees_) tree->setFont(font);
    }
}

}
