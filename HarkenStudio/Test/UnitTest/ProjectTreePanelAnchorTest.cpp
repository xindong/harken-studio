#include "ActionManager.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "Components/VSelection.h"
#include "ThemeManager.h"
#include "UndoCommands.h"
#include "Widgets/Common/PaneSection.h"
#include "Widgets/Hierarchy/Hierarchy.h"
#include "Widgets/ProjectExplorer/ProjectExplorer.h"
#include "Widgets/Shared/InlineRenameEdit.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QColorDialog>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QPixmap>
#include <QPointer>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>

using namespace harken::studio;

namespace {

void ensureApp()
{
    if (qApp) return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}

class AnchorProbeHierarchy : public Hierarchy
{
public:
    using ProjectTreePanel::onRename;
    using ProjectTreePanel::rebuildTree;
    using ProjectTreePanel::setItemColorViaDialog;
    using ProjectTreePanel::treeItemForProjectItem;

    void armMenuContext(ProjectItem* item)
    {
        prepareItemContextMenu(treeItemForProjectItem(item), item);
    }
};

class PresentationProbeExplorer : public ProjectExplorer
{
public:
    using ProjectTreePanel::rebuildTree;
    using ProjectTreePanel::treeItemForProjectItem;
    using ProjectTreePanel::updateTreeItem;
};

class ProjectTreePanelAnchorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        ASSERT_TRUE(tempDir_.isValid());

        panel_ = std::make_unique<AnchorProbeHierarchy>();

        ProjectConfig config;
        config.name = QStringLiteral("PanelAnchorProject");
        config.location = tempDir_.path();
        ASSERT_TRUE(ProjectManager::instance().createProject(config));

        auto& pm = ProjectManager::instance();
        contextLayer_ = pm.createItem(nullptr, QStringLiteral("Ctx_Layer"), ProjectItem::Type::Layer);
        ASSERT_NE(contextLayer_, nullptr);
        selectedLayer_ = pm.createItem(nullptr, QStringLiteral("Sel_Layer"), ProjectItem::Type::Layer);
        ASSERT_NE(selectedLayer_, nullptr);
        ASSERT_TRUE(panel_->selectProjectItem(selectedLayer_));
    }

    void TearDown() override
    {
        UndoRedoManager::instance().clear();
        ProjectManager::instance().closeProject();
    }

    QTemporaryDir tempDir_;
    std::unique_ptr<AnchorProbeHierarchy> panel_;
    ProjectItem* contextLayer_ = nullptr;
    ProjectItem* selectedLayer_ = nullptr;
};

}

TEST_F(ProjectTreePanelAnchorTest, LocateRevealsTheOwningSectionWithoutChangingTheSelection)
{
    auto& pm = ProjectManager::instance();
    PresentationProbeExplorer explorer;
    auto* effect = pm.createItem(nullptr, QStringLiteral("Limiter"), ProjectItem::Type::Effect);
    ASSERT_NE(effect, nullptr);
    ASSERT_TRUE(explorer.selectProjectItem(selectedLayer_));
    explorer.assetsSection()->setExpanded(false);
    explorer.sharedSection()->setExpanded(false);
    ASSERT_TRUE(explorer.pingProjectItem(effect));
    EXPECT_TRUE(explorer.sharedSection()->isExpanded());
    EXPECT_FALSE(explorer.assetsSection()->isExpanded());
    EXPECT_EQ(explorer.selectedItem(), selectedLayer_);

    ASSERT_TRUE(explorer.selectProjectItem(effect));
    EXPECT_EQ(explorer.selectedItems(), QList<ProjectItem*>{effect});
    explorer.rebuildTree();
    ASSERT_TRUE(explorer.pingProjectItem(selectedLayer_));
    EXPECT_TRUE(explorer.assetsSection()->isExpanded());
    EXPECT_EQ(explorer.selectedItem(), effect);
    EXPECT_EQ(explorer.selectedItems(), QList<ProjectItem*>{effect});
    EXPECT_EQ(panel_->selectedItem(), selectedLayer_);
}

TEST_F(ProjectTreePanelAnchorTest, RebuildKeepsKeyboardNavigationInBothExplorerSections)
{
    PresentationProbeExplorer explorer;
    auto& pm = ProjectManager::instance();
    auto* first = pm.createItem(nullptr, QStringLiteral("Compressor"), ProjectItem::Type::Effect);
    auto* next = pm.createItem(nullptr, QStringLiteral("Limiter"), ProjectItem::Type::Effect);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(next, nullptr);
    explorer.setSelectedProjectItems({selectedLayer_, first});
    auto* shared = explorer.treeItemForProjectItem(first)->treeWidget();
    ASSERT_EQ(explorer.selectedItems().size(), 2);
    EXPECT_EQ(explorer.selectedItem(), selectedLayer_);
    EXPECT_EQ(shared->currentItem(), explorer.treeItemForProjectItem(first));

    explorer.rebuildTree();
    EXPECT_EQ(explorer.selectedItem(), selectedLayer_);
    EXPECT_EQ(explorer.selectedItems().size(), 2);
    EXPECT_EQ(shared->currentItem(), explorer.treeItemForProjectItem(first));
    QKeyEvent extend(QEvent::KeyPress, Qt::Key_Down, Qt::ShiftModifier);
    QApplication::sendEvent(shared, &extend);
    EXPECT_EQ(explorer.selectedItem(), next);
    EXPECT_TRUE(explorer.treeItemForProjectItem(first)->isSelected());
    EXPECT_TRUE(explorer.treeItemForProjectItem(next)->isSelected());
}

TEST_F(ProjectTreePanelAnchorTest, ColorDialogDoesNotUseDestroyedTargets)
{
    auto& pm = ProjectManager::instance();
    const auto originalColor = selectedLayer_->color;
    panel_->setSelectedProjectItems({contextLayer_, selectedLayer_});
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        ASSERT_TRUE(pm.deleteItem(contextLayer_));
        UndoRedoManager::instance().clear();
        dialog->setCurrentColor(QColor(12, 34, 56));
        dialog->accept();
    });
    panel_->setItemColorViaDialog({contextLayer_, selectedLayer_});
    EXPECT_EQ(selectedLayer_->color, originalColor);
}

TEST_F(ProjectTreePanelAnchorTest, InlineRenameDoesNotTouchADeletedTarget)
{
    auto& pm = ProjectManager::instance();
    const QUuid guid = contextLayer_->guid();
    const QString survivingName = selectedLayer_->name();
    panel_->armMenuContext(contextLayer_);
    panel_->onRename();
    QPointer<InlineRenameEdit> editor = panel_->findChild<InlineRenameEdit*>();
    ASSERT_NE(editor, nullptr);
    editor->setText(QStringLiteral("RenamedAfterDeletion"));
    ASSERT_TRUE(pm.deleteItem(contextLayer_));
    UndoRedoManager::instance().clear();
    if (editor) editor->finish(true);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(pm.findItemByGuid(guid), nullptr);
    EXPECT_EQ(selectedLayer_->name(), survivingName);
}

TEST_F(ProjectTreePanelAnchorTest, NewParentCreatesAContainerThatIsReadyForItsMode)
{
    using Type = ProjectItem::Type;
    auto& pm = ProjectManager::instance();
    auto& undo = UndoRedoManager::instance();
    ActionManager::instance().clearAllForTesting();
    const auto reset = qScopeGuard([] { ActionManager::instance().clearAllForTesting(); });
    registerProjectActions(ActionManager::instance(), &pm, nullptr);
    const auto choose = [&](const QStringList& path) {
        const QMenu* menu = nullptr;
        for (const auto* candidate : panel_->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly))
            for (const QAction* action : candidate->actions())
                if (action->text() == path.front()) menu = candidate;
        for (const QString& title : path) {
            const auto actions = menu ? menu->actions() : QList<QAction*>{};
            const auto action = std::find_if(actions.begin(), actions.end(), [&](const QAction* entry) {
                return entry->isVisible() && entry->isEnabled() && entry->text() == title;
            });
            if (action == actions.end()) return false;
            menu = (*action)->menu();
            if (!menu) (*action)->trigger();
        }
        return true;
    };
    for (const auto& [ownerType, childType] : {std::pair{Type::Segment, Type::Track}, std::pair{Type::Layer, Type::Sound}}) {
        for (const auto& [title, mode] : {std::pair{QStringLiteral("Random"), SelectionMode::Random},
                                          std::pair{QStringLiteral("Sequence"), SelectionMode::Sequence},
                                          std::pair{QStringLiteral("Match"), SelectionMode::Match},
                                          std::pair{QStringLiteral("Blend"), SelectionMode::Blend}}) {
            SCOPED_TRACE((ItemTypeCatalog::displayName(ownerType) + QLatin1Char(' ') + title).toStdString());
            auto* owner = pm.createItem(nullptr, QStringLiteral("Owner"), ownerType);
            auto* first = pm.createItem(owner, QStringLiteral("First"), childType);
            auto* second = pm.createItem(owner, QStringLiteral("Second"), childType);
            ASSERT_NE(second, nullptr);
            undo.clear();
            panel_->setSelectedProjectItems({first, second});
            panel_->armMenuContext(first);
            ASSERT_TRUE(choose({QStringLiteral("New Parent"), QStringLiteral("Container"), title}));
            auto* container = first->parent();
            ASSERT_NE(container, owner);
            EXPECT_EQ(second->parent(), container);
            EXPECT_EQ(panel_->selectedItem(), container);
            const auto& selection = *container->comp<VSelection>();
            EXPECT_EQ(selection.mode, mode);
            const auto rows = selection.activeRows();
            ASSERT_EQ(rows.size(), 2u);
            EXPECT_EQ(rows[0].childGuid, first->guid());
            EXPECT_EQ(rows[1].childGuid, second->guid());
            if (mode == SelectionMode::Match)
                EXPECT_EQ(selection.variableResponse(), ownerType == Type::Segment
                    ? VariableResponse::Live : VSelection().variableResponse());
            ASSERT_EQ(undo.undoStack()->count(), 1);
            ASSERT_TRUE(undo.undo());
            EXPECT_EQ(first->parent(), owner);
            EXPECT_EQ(second->parent(), owner);
            undo.clear();
        }
    }
}

TEST_F(ProjectTreePanelAnchorTest, RefreshedPresentationMatchesFreshRowsAcrossAuthoringAndThemeChanges)
{
    auto& pm = ProjectManager::instance();
    auto* container = pm.createItem(selectedLayer_, QStringLiteral("PresentationContainer"),
                                    ProjectItem::Type::Container);
    ASSERT_NE(container, nullptr);
    auto* selection = container->comp<VSelection>();
    ASSERT_NE(selection, nullptr);
    PresentationProbeExplorer explorer;
    auto& theme = ThemeManager::instance();
    const auto committedAppearance = theme.appearance();
    const auto committedSnapshot = theme.snapshot();
    const auto cancelPreview = qScopeGuard([&] { theme.cancelAppearancePreview(); });

    const auto verify = [&](const char* stage) {
        SCOPED_TRACE(stage);
        explorer.onProjectSaved();
        explorer.onProjectSaved();
        for (auto* item : {selectedLayer_, container}) {
            SCOPED_TRACE(item->name().toStdString());
            auto* row = explorer.treeItemForProjectItem(item);
            ASSERT_NE(row, nullptr);
            QTreeWidgetItem fresh;
            explorer.updateTreeItem(&fresh, item);
            EXPECT_EQ(row->text(0), fresh.text(0));
            EXPECT_EQ(row->font(0).resolve(explorer.treeWidget()->font()),
                      fresh.font(0).resolve(explorer.treeWidget()->font()));
            EXPECT_EQ(row->toolTip(0), fresh.toolTip(0));
            EXPECT_EQ(row->data(0, Qt::ForegroundRole), fresh.data(0, Qt::ForegroundRole));
            const int extent = theme.metrics().iconExtent;
            for (const auto mode : {QIcon::Normal, QIcon::Disabled, QIcon::Selected}) {
                for (const auto state : {QIcon::Off, QIcon::On}) {
                    for (const qreal scale : {1.0, 2.0}) {
                        const auto actual = row->icon(0).pixmap(
                            QSize(extent, extent), scale, mode, state).toImage();
                        const auto expected = fresh.icon(0).pixmap(
                            QSize(extent, extent), scale, mode, state).toImage();
                        ASSERT_FALSE(expected.isNull());
                        EXPECT_EQ(actual, expected);
                    }
                }
            }
        }
    };

    verify("initial");
    ASSERT_TRUE(pm.setItemsColor({selectedLayer_, container}, QColor(12, 146, 213).rgba()));
    verify("color");
    selection->mode = SelectionMode::Sequence;
    explorer.onItemPropertyChanged(container, QStringLiteral("mode"));
    verify("sequence");
    selection->playType = SelectionPlayType::Queue;
    explorer.onItemPropertyChanged(container, QStringLiteral("playType"));
    verify("queue");

    auto preview = committedAppearance;
    preview.themeId = builtinThemeId();
    const QColor previewAccent(201, 47, 129);
    const QColor previewText(41, 192, 156);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.state.activated"), previewAccent);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.foreground.primary"), previewText);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    ASSERT_EQ(theme.snapshot()->ui.colors.activated, previewAccent);
    ASSERT_EQ(theme.snapshot()->ui.colors.textPrimary, previewText);
    ASSERT_NE(theme.snapshot()->ui.colors.activated, committedSnapshot->ui.colors.activated);
    ASSERT_NE(theme.snapshot()->ui.colors.textPrimary, committedSnapshot->ui.colors.textPrimary);
    verify("theme preview");
    EXPECT_EQ(theme.appearance(), committedAppearance);
    theme.cancelAppearancePreview();
    verify("theme restored");

    ASSERT_TRUE(pm.saveProject());
    verify("saved");
    EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*container));
    EXPECT_FALSE(explorer.treeItemForProjectItem(container)->font(0).italic());
    ASSERT_TRUE(pm.setItemsColor({selectedLayer_, container}, 0));
    selection->mode = SelectionMode::Random;
    selection->playType = SelectionPlayType::Single;
    explorer.onItemPropertyChanged(container, QStringLiteral("mode"));
    verify("restored authoring");
}

TEST_F(ProjectTreePanelAnchorTest, ViewStateRemainsLocalAcrossSaveAndReopen)
{
    auto& pm = ProjectManager::instance();
    auto* nested = pm.createItem(selectedLayer_, QStringLiteral("Nested"), ProjectItem::Type::Layer);
    ASSERT_NE(nested, nullptr);
    ASSERT_NE(pm.createItem(nested, QStringLiteral("Tone"), ProjectItem::Type::Sound), nullptr);
    ASSERT_NE(pm.createItem(contextLayer_, QStringLiteral("ContextChild"), ProjectItem::Type::Sound), nullptr);
    ASSERT_TRUE(pm.saveProject());
    const QString projectPath = pm.currentProject()->projectPath;
    const QString projectId = pm.currentProject()->projectId;
    const QUuid rootGuid = contextLayer_->guid();
    const QUuid nestedGuid = nested->guid();
    const auto cleanup = qScopeGuard([&] {
        QSettings settings;
        settings.remove(QStringLiteral("ProjectTree/Items/") + projectId);
    });
    const auto documents = [&] {
        QMap<QString, QByteArray> result;
        QDirIterator files(QFileInfo(projectPath).absolutePath(),
                           {QStringLiteral("*.hsp"), QStringLiteral("*.vp")},
                           QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            QFile file(files.next());
            EXPECT_TRUE(file.open(QIODevice::ReadOnly));
            result.insert(file.fileName(), file.readAll());
        }
        return result;
    };
    const auto saved = documents();
    auto explorer = std::make_unique<PresentationProbeExplorer>();
    panel_->treeItemForProjectItem(contextLayer_)->setExpanded(false);
    panel_->treeItemForProjectItem(nested)->setExpanded(true);
    explorer->treeItemForProjectItem(contextLayer_)->setExpanded(true);
    explorer->treeItemForProjectItem(nested)->setExpanded(false);
    panel_->rebuildTree();
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_TRUE(panel_->treeItemForProjectItem(nested)->isExpanded());
    EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*contextLayer_));
    EXPECT_FALSE(harken::studio::ProjectManager::instance().isItemDirty(*nested));
    ASSERT_TRUE(pm.saveProject());
    EXPECT_EQ(documents(), saved);

    panel_.reset();
    panel_ = std::make_unique<AnchorProbeHierarchy>();
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_TRUE(panel_->treeItemForProjectItem(nested)->isExpanded());
    ASSERT_TRUE(pm.renameItem(nested, QStringLiteral("Renamed")));
    ASSERT_TRUE(pm.saveProject());
    ASSERT_TRUE(pm.closeProject());
    panel_.reset();
    explorer.reset();
    ASSERT_TRUE(pm.loadProject(projectPath));
    panel_ = std::make_unique<AnchorProbeHierarchy>();
    explorer = std::make_unique<PresentationProbeExplorer>();
    contextLayer_ = pm.findItemByGuid(rootGuid);
    nested = pm.findItemByGuid(nestedGuid);
    ASSERT_NE(contextLayer_, nullptr);
    ASSERT_NE(nested, nullptr);
    EXPECT_EQ(nested->name(), QStringLiteral("Renamed"));
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_TRUE(panel_->treeItemForProjectItem(nested)->isExpanded());
    EXPECT_TRUE(explorer->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_FALSE(explorer->treeItemForProjectItem(nested)->isExpanded());
    const auto reopened = documents();
    ASSERT_TRUE(pm.saveProject());
    EXPECT_EQ(documents(), reopened);
}
