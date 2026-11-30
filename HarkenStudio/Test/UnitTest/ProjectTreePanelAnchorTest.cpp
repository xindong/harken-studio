#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "Components/VSelection.h"
#include "Core/HarkenStyle.h"
#include "ThemeManager.h"
#include "UndoCommands.h"
#include "Widgets/Hierarchy/Hierarchy.h"
#include "Widgets/ProjectExplorer/ProjectExplorer.h"
#include "Widgets/Shared/InlineRenameEdit.h"

#include <gtest/gtest.h>

#include <QAccessible>
#include <QApplication>
#include <QColorDialog>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QLineEdit>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QPointer>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QStyleFactory>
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
    const QUuid guid = contextLayer_->guid;
    const QString survivingName = selectedLayer_->name;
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
    EXPECT_EQ(selectedLayer_->name, survivingName);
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
            SCOPED_TRACE(item->name.toStdString());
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
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("state.activated"), previewAccent);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("text.primary"), previewText);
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
    EXPECT_FALSE(container->isDirtyObject());
    EXPECT_FALSE(explorer.treeItemForProjectItem(container)->font(0).italic());
    ASSERT_TRUE(pm.setItemsColor({selectedLayer_, container}, 0));
    selection->mode = SelectionMode::Random;
    selection->playType = SelectionPlayType::Single;
    explorer.onItemPropertyChanged(container, QStringLiteral("mode"));
    verify("restored authoring");
}

TEST_F(ProjectTreePanelAnchorTest, RefreshPreservesEachPanelsSelectionExpansionAndScroll)
{
    auto& pm = ProjectManager::instance();
    QList<ProjectItem*> children;
    for (int index = 0; index < 40; ++index) {
        auto* child = pm.createItem(selectedLayer_, QStringLiteral("Child_%1").arg(index),
                                    ProjectItem::Type::Sound);
        ASSERT_NE(child, nullptr);
        children.append(child);
    }
    ASSERT_NE(pm.createItem(contextLayer_, QStringLiteral("ContextChild"),
                            ProjectItem::Type::Sound), nullptr);
    AnchorProbeHierarchy other;
    panel_->resize(320, 240);
    other.resize(320, 240);
    panel_->show();
    other.show();
    ASSERT_TRUE(panel_->selectProjectItem(children.front()));
    ASSERT_TRUE(other.selectProjectItem(children.back()));
    panel_->treeItemForProjectItem(contextLayer_)->setExpanded(false);
    other.treeItemForProjectItem(contextLayer_)->setExpanded(true);
    QApplication::processEvents();
    auto* firstScroll = panel_->treeWidget()->verticalScrollBar();
    auto* secondScroll = other.treeWidget()->verticalScrollBar();
    ASSERT_GT(firstScroll->maximum(), 0);
    firstScroll->setValue(firstScroll->maximum() / 2);
    secondScroll->setValue(0);
    const int firstPosition = firstScroll->value();
    int activations = 0;
    QObject::connect(panel_.get(), &ProjectTreePanel::itemSelected, &other,
            [&] { ++activations; });
    QObject::connect(&other, &ProjectTreePanel::itemSelected, &other,
            [&] { ++activations; });

    panel_->rebuildTree();
    other.rebuildTree();
    QApplication::processEvents();

    EXPECT_EQ(panel_->selectedItems(), QList<ProjectItem*>{children.front()});
    EXPECT_EQ(other.selectedItems(), QList<ProjectItem*>{children.back()});
    EXPECT_EQ(panel_->selectedItem(), children.front());
    EXPECT_EQ(other.selectedItem(), children.back());
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_TRUE(other.treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_EQ(firstScroll->value(), firstPosition);
    EXPECT_EQ(secondScroll->value(), 0);
    EXPECT_EQ(activations, 0);

    auto* search = panel_->findChild<QLineEdit*>(QStringLiteral("projectSearchBox"));
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral("Child"));
    QApplication::processEvents();
    panel_->treeItemForProjectItem(contextLayer_)->setExpanded(false);
    firstScroll->setValue(firstScroll->maximum() / 2);
    const int filteredPosition = firstScroll->value();
    ASSERT_NE(pm.createItem(contextLayer_, QStringLiteral("AnotherChild"),
                            ProjectItem::Type::Sound), nullptr);
    ASSERT_TRUE(pm.renameItem(selectedLayer_, QStringLiteral("Renamed_Layer")));
    QApplication::processEvents();
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_EQ(panel_->selectedItem(), children.front());
    EXPECT_EQ(firstScroll->value(), filteredPosition);
    EXPECT_EQ(activations, 0);

    auto* bucket = panel_->treeItemForProjectItem(contextLayer_);
    while (bucket->parent()) bucket = bucket->parent();
    panel_->treeWidget()->setCurrentItem(bucket, 0, QItemSelectionModel::ClearAndSelect);
    panel_->rebuildTree();
    bucket = panel_->treeItemForProjectItem(contextLayer_);
    while (bucket->parent()) bucket = bucket->parent();
    EXPECT_TRUE(bucket->isSelected());
    EXPECT_EQ(panel_->treeWidget()->currentItem(), bucket);
    EXPECT_EQ(activations, 0);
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
    const QUuid rootGuid = contextLayer_->guid;
    const QUuid nestedGuid = nested->guid;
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
    EXPECT_FALSE(contextLayer_->isDirtyObject());
    EXPECT_FALSE(nested->isDirtyObject());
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
    EXPECT_EQ(nested->name, QStringLiteral("Renamed"));
    EXPECT_FALSE(panel_->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_TRUE(panel_->treeItemForProjectItem(nested)->isExpanded());
    EXPECT_TRUE(explorer->treeItemForProjectItem(contextLayer_)->isExpanded());
    EXPECT_FALSE(explorer->treeItemForProjectItem(nested)->isExpanded());
    const auto reopened = documents();
    ASSERT_TRUE(pm.saveProject());
    EXPECT_EQ(documents(), reopened);
}

TEST_F(ProjectTreePanelAnchorTest, KeyboardCurrentFolderAndCategoryClearObjectContextInMixedSelections)
{
    auto* folder = ProjectManager::instance().createFolder(
        nullptr, QStringLiteral("MixedFolder"), QStringLiteral("Layers"));
    ASSERT_NE(folder, nullptr);
    panel_->resize(320, 480);
    panel_->show();
    ASSERT_TRUE(panel_->selectProjectItem(selectedLayer_));
    auto* tree = panel_->treeWidget();
    tree->setFocus();
    QApplication::processEvents();
    QList<ProjectItem*> activations;
    QObject observer;
    QObject::connect(panel_.get(), &ProjectTreePanel::itemSelected, &observer,
                    [&](ProjectItem* item) { activations.append(item); });

    QKeyEvent next(QEvent::KeyPress, Qt::Key_Down, Qt::ShiftModifier);
    QApplication::sendEvent(tree, &next);
    ASSERT_EQ(panel_->selectedFolder(), folder);
    EXPECT_TRUE(panel_->selectedItems().contains(selectedLayer_));
    EXPECT_TRUE(panel_->selectedFolders().contains(folder));
    ASSERT_EQ(activations.size(), 1);
    EXPECT_EQ(activations.back(), nullptr);

    QKeyEvent first(QEvent::KeyPress, Qt::Key_Home, Qt::ShiftModifier);
    QApplication::sendEvent(tree, &first);
    ASSERT_NE(tree->currentItem(), nullptr);
    EXPECT_EQ(tree->currentItem()->parent(), nullptr);
    EXPECT_FALSE(panel_->selectedItems().isEmpty());
    ASSERT_EQ(activations.size(), 2);
    EXPECT_EQ(activations.back(), nullptr);
}

TEST_F(ProjectTreePanelAnchorTest, CollapsedBucketsPreserveAccessibleChildAndSiblingIdentity)
{
    HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    const auto previousHandler = QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
        if (!QAccessible::isActive() && event->type() == QAccessible::TableModelChanged) {
            auto* interface = event->accessibleInterface();
            if (auto* table = interface ? interface->tableInterface() : nullptr)
                table->modelChange(static_cast<QAccessibleTableModelChangeEvent*>(event));
        }
    });
    const auto restoreHandler = qScopeGuard([previousHandler] {
        QAccessible::installUpdateHandler(previousHandler);
    });
    PresentationProbeExplorer explorer;
    explorer.treeWidget()->setStyle(&style);
    explorer.resize(420, 900);
    explorer.show();
    QApplication::processEvents();
    auto* tree = explorer.treeWidget();
    auto* interface = QAccessible::queryAccessibleInterface(tree);
    ASSERT_NE(interface, nullptr);
    ASSERT_NE(interface->tableInterface(), nullptr);
    const auto verifyChildren = [&] {
        QSet<QAccessible::Id> identities;
        for (int index = 0; index < interface->childCount(); ++index) {
            auto* child = interface->child(index);
            ASSERT_NE(child, nullptr);
            ASSERT_TRUE(child->isValid());
            EXPECT_EQ(child->parent(), interface);
            EXPECT_EQ(interface->indexOfChild(child), index);
            const auto identity = QAccessible::uniqueId(child);
            EXPECT_FALSE(identities.contains(identity));
            identities.insert(identity);
            if (index + 1 < interface->childCount())
                EXPECT_NE(interface->child(interface->indexOfChild(child) + 1), child);
        }
    };
    int checkedBuckets = 0;
    for (int index = 0; index < tree->topLevelItemCount(); ++index) {
        auto* bucket = tree->topLevelItem(index);
        if (!bucket->childCount()) continue;
        SCOPED_TRACE(bucket->text(0).toStdString());
        for (int input = 0; input < 3; ++input) {
            SCOPED_TRACE(input);
            bucket->setExpanded(true);
            tree->doItemsLayout();
            QAccessibleTableModelChangeEvent reset(tree, QAccessibleTableModelChangeEvent::ModelReset);
            interface->tableInterface()->modelChange(&reset);
            verifyChildren();
            if (input == 2) {
                bucket->setExpanded(false);
            } else {
                tree->scrollToItem(bucket);
                const QRect rect = tree->visualItemRect(bucket);
                const int caretExtent = ThemeManager::instance().metrics().iconExtent;
                const QPoint local(input == 0 ? rect.right() - caretExtent / 2
                                               : rect.left() + rect.width() / 2,
                                   rect.center().y());
                const QPoint global = tree->viewport()->mapToGlobal(local);
                QMouseEvent press(QEvent::MouseButtonPress, local, global,
                                  Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent release(QEvent::MouseButtonRelease, local, global,
                                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(tree->viewport(), &press);
                QApplication::sendEvent(tree->viewport(), &release);
            }
            ASSERT_FALSE(bucket->isExpanded());
            verifyChildren();
        }
        ++checkedBuckets;
    }
    EXPECT_GE(checkedBuckets, 2);
}
