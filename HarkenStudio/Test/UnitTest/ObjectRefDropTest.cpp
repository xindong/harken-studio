#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/PathUtils.h"
#include "Core/Components/VSound.h"
#include "Core/ItemTypeCatalog.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/Selector/ObjectRefNavigation.h"
#include "Widgets/Selector/RefDomainAdapter.h"
#include "Widgets/Selector/SelectorWindow.h"
#include "Widgets/Shared/AudioAssetLabels.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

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

class DesktopFocusIsolation : public QObject
{
public:
    DesktopFocusIsolation() { qApp->installEventFilter(this); }
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        return event->type() == QEvent::WindowDeactivate && event->spontaneous()
            && qobject_cast<SelectorWindow*>(watched);
    }
};

SelectorWindow* selectPickerRow(const RefId& id)
{
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* selector = qobject_cast<SelectorWindow*>(widget);
        if (!selector || !selector->isVisible())
            continue;
        auto* tree = selector->findChild<QTreeWidget*>();
        if (!tree)
            continue;
        for (QTreeWidgetItemIterator row(tree); *row; ++row) {
            if (qvariant_cast<RefId>((*row)->data(0, kRoleRefId)) == id
                && (*row)->data(0, kRoleSelectable).toBool()) {
                tree->setCurrentItem(*row);
                return selector;
            }
        }
    }
    return nullptr;
}

class ObjectRefDropTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        focusIsolation_.emplace();
        ASSERT_TRUE(tempDir_.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("ObjectRefDropProject");
        config.location = tempDir_.path();
        ASSERT_TRUE(ProjectManager::instance().createProject(config));

        masterBus_ = ProjectManager::instance().getMasterBusItem();
        ASSERT_NE(masterBus_, nullptr);

        ProjectItem* layer = ProjectManager::instance().createItem(
            nullptr, QStringLiteral("DropLayer"), ProjectItem::Type::Layer);
        ASSERT_NE(layer, nullptr);
        sound_ = ProjectManager::instance().createItem(
            layer, QStringLiteral("DropSound"), ProjectItem::Type::Sound);
        ASSERT_NE(sound_, nullptr);
    }

    void TearDown() override
    {
        SelectorWindow::dismiss();
        if (ProjectManager::instance().currentProject())
            ProjectManager::instance().closeProject();
    }

    AssetInfo registerSource(const QString& path)
    {
        auto& registry = AssetRegistry::instance();
        AssetInfo asset;
        asset.sourceID = registry.allocateStableID();
        asset.relativePath = path;
        asset.absolutePath = QDir(PathUtils::getAudioSourcesDir(registry.projectRoot())).filePath(path);
        EXPECT_TRUE(QDir().mkpath(QFileInfo(asset.absolutePath).absolutePath()));
        QFile file(asset.absolutePath);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly));
        file.close();
        EXPECT_TRUE(registry.registerAsset(asset));
        return asset;
    }

    std::optional<DesktopFocusIsolation> focusIsolation_;
    QTemporaryDir tempDir_;
    ProjectItem* masterBus_ = nullptr;
    ProjectItem* sound_ = nullptr;
};

}

TEST_F(ObjectRefDropTest, CancellingAnOldWidgetDoesNotCloseAnotherWidgetsPicker)
{
    ObjectRefWidget first;
    ObjectRefWidget second;
    int firstChanges = 0;
    int secondChanges = 0;
    QObject::connect(&first, &ObjectRefWidget::refChanged, [&] { ++firstChanges; });
    QObject::connect(&second, &ObjectRefWidget::refChanged, [&] { ++secondChanges; });
    auto* firstPick = first.findChild<QToolButton*>(QStringLiteral("refPick"));
    auto* secondPick = second.findChild<QToolButton*>(QStringLiteral("refPick"));
    ASSERT_NE(firstPick, nullptr);
    ASSERT_NE(secondPick, nullptr);
    firstPick->click();
    secondPick->click();
    auto* selector = selectPickerRow(RefId::projectObject(masterBus_->guid()));
    ASSERT_NE(selector, nullptr);
    first.cancelPendingSelection();
    EXPECT_TRUE(selector->isVisible());
    selector->accept();
    EXPECT_EQ(firstChanges, 0);
    EXPECT_EQ(secondChanges, 1);
    EXPECT_EQ(second.currentGuid(), masterBus_->guid());
}

TEST_F(ObjectRefDropTest, OnlyAnUnavailableReferenceLooksDisabled)
{
    ObjectRefWidget reference;
    reference.setCurrentGuid(masterBus_->guid());
    const auto* name = reference.findChild<QLabel*>(QStringLiteral("refName"));
    const auto* pick = reference.findChild<QToolButton*>(QStringLiteral("refPick"));
    ASSERT_TRUE(name && pick);
    const auto expect = [&](bool editable, bool disabledLook) {
        EXPECT_EQ(reference.canAcceptRef(RefId::projectObject(masterBus_->guid())), editable);
        EXPECT_EQ(!pick->isHidden(), editable);
        EXPECT_EQ(!name->isEnabled(), disabledLook);
    };
    expect(true, false);
    reference.setReadOnly(true);
    expect(false, false);
    reference.setLocked(true);
    expect(false, true);
    reference.setReadOnly(false);
    expect(false, true);
    reference.setLocked(false);
    expect(true, false);
}

TEST_F(ObjectRefDropTest, NoneIsAlwaysListedAndSaysWhyItCannotBeChosen)
{
    const RefId bus = RefId::projectObject(masterBus_->guid());
    const std::vector<RefId> none{RefId::projectObject(QUuid())};
    ObjectRefWidget reference;
    std::vector<RefId> changes;
    QObject::connect(&reference, &ObjectRefWidget::refChanged, [&](const RefId& ref) { changes.push_back(ref); });
    const auto pickNone = [&](bool allowed) {
        changes.clear();
        reference.openSelector();
        SelectorWindow* picker = nullptr;
        for (auto* window : QApplication::topLevelWidgets())
            if (auto* selector = qobject_cast<SelectorWindow*>(window); selector && selector->isVisible()) picker = selector;
        ASSERT_NE(picker, nullptr);
        auto* tree = picker->findChild<QTreeWidget*>();
        QTreeWidgetItem* row = nullptr;
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            if (const QVariant ref = (*it)->data(0, kRoleRefId); ref.isValid() && ref.value<RefId>().isNull()) row = *it;
        ASSERT_NE(row, nullptr);
        EXPECT_EQ(row->flags().testFlag(Qt::ItemIsEnabled), allowed);
        EXPECT_EQ(row->toolTip(0).isEmpty(), allowed);
        tree->setCurrentItem(row);
        picker->accept();
    };
    const std::vector<std::pair<const char*, std::function<void()>>> states{
        {"object", [&] { reference.setCurrentRef(bus); }},
        {"missing", [&] { reference.setUnresolvedReference(QStringLiteral("gone")); }},
        {"mixed", [&] { reference.setIndeterminate(); }}};
    for (const auto& [name, show] : states) {
        SCOPED_TRACE(name);
        show();
        reference.setRequired(true);
        pickNone(false);
        EXPECT_TRUE(changes.empty());
        reference.setRequired(false);
        pickNone(true);
        EXPECT_EQ(changes, none);
        pickNone(true);
        EXPECT_TRUE(changes.empty());
    }
    reference.setCurrentRef(bus);
    reference.setSelectionError([](const RefId& ref) { return ref.isNull() ? QStringLiteral("needed") : QString(); });
    pickNone(false);
    EXPECT_TRUE(changes.empty());
    EXPECT_EQ(reference.currentGuid(), masterBus_->guid());
}

TEST_F(ObjectRefDropTest, AnEmptyReferenceNamesWhatItExpects)
{
    ObjectRefWidget reference;
    const auto* name = reference.findChild<QLabel*>(QStringLiteral("refName"));
    for (const auto type : ItemTypeCatalog::allTypes()) {
        reference.setFilterType(type);
        reference.setCurrentRef(RefId::projectObject(QUuid()));
        const QString none = name->text();
        EXPECT_TRUE(none.contains(ItemTypeCatalog::displayName(type))) << none.toStdString();
        reference.setIndeterminate();
        EXPECT_NE(name->text(), none);
    }
}

TEST_F(ObjectRefDropTest, DeferredNavigationDoesNotOpenAReplacedOrDestroyedReference)
{
    QWidget host;
    ObjectRefNavigation navigation(&host);
    auto widget = std::make_unique<ObjectRefWidget>(&host);
    widget->setCurrentGuid(masterBus_->guid());
    int navigated = 0;
    QObject::connect(&navigation, &ObjectRefNavigation::navigateRequested,
                     [&] { ++navigated; });
    const auto doubleClick = [&] {
        QMouseEvent event(QEvent::MouseButtonDblClick, QPointF(5, 5), QPointF(5, 5),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(widget.get(), &event);
    };
    doubleClick();
    widget->setCurrentGuid(sound_->guid());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    EXPECT_EQ(navigated, 0);
    doubleClick();
    widget.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    EXPECT_EQ(navigated, 0);
}

TEST_F(ObjectRefDropTest, ReferenceChangesFollowDependenciesAndCoalesce)
{
    auto& registry = AssetRegistry::instance();
    const auto first = registerSource(QStringLiteral("first.wav"));
    const auto second = registerSource(QStringLiteral("second.wav"));
    auto* sound = sound_->comp<VSound>();
    ASSERT_NE(sound, nullptr);
    sound->sources.plain.entries = {{.entryId = QUuid::createUuid(), .sourceId = first.sourceID}};
    sound->sources.localized[QStringLiteral("en")].entries = {
        {.entryId = QUuid::createUuid(), .sourceId = second.sourceID}};

    ObjectRefWidget soundRef;
    soundRef.setCurrentGuid(sound_->guid());
    ObjectRefWidget sourceRef;
    sourceRef.setRefDomain(RefDomain::AudioAsset);
    sourceRef.setCurrentSourceId(first.sourceID);
    QObject observer;
    int unrelatedChanges = 0;
    int soundChanges = 0;
    const auto& adapter = refDomainAdapter(RefDomain::ProjectObject);
    auto busSubscription = adapter.connectChanged(&observer, [&] { ++unrelatedChanges; }, RefId::projectObject(masterBus_->guid()));
    auto soundSubscription = adapter.connectChanged(&observer, [&] { ++soundChanges; }, RefId::projectObject(sound_->guid()));
    registry.relocateSourcePaths(QStringLiteral("second.wav"), QStringLiteral("inactive.wav"));
    QApplication::processEvents();
    EXPECT_EQ(unrelatedChanges, 0);
    EXPECT_EQ(soundChanges, 0);

    const QString previousSoundTip = soundRef.toolTip();
    const QString previousSourceTip = sourceRef.toolTip();
    registry.relocateSourcePaths(QStringLiteral("first.wav"), QStringLiteral("intermediate.wav"));
    registry.relocateSourcePaths(QStringLiteral("intermediate.wav"), QStringLiteral("final.wav"));
    EXPECT_EQ(soundRef.toolTip(), previousSoundTip);
    EXPECT_EQ(sourceRef.toolTip(), previousSourceTip);
    QApplication::processEvents();
    const QString finalPath = assetDisplayPath(*registry.getAsset(first.sourceID));
    EXPECT_TRUE(soundRef.toolTip().contains(finalPath));
    EXPECT_TRUE(sourceRef.toolTip().contains(finalPath));
    EXPECT_EQ(unrelatedChanges, 0);

    sound->distinguishLanguage = true;
    emit ProjectManager::instance().itemPropertyChanged(sound_, QStringLiteral("distinguishLanguage"), nullptr);
    QApplication::processEvents();
    EXPECT_TRUE(soundRef.toolTip().contains(assetDisplayPath(*registry.getAsset(second.sourceID))));
    soundChanges = 0;
    registry.relocateSourcePaths(QStringLiteral("final.wav"), QStringLiteral("unused.wav"));
    QApplication::processEvents();
    EXPECT_EQ(soundChanges, 0);
    EXPECT_EQ(unrelatedChanges, 0);

    registry.unregisterAsset(second.sourceID);
    soundRef.setCurrentGuid(masterBus_->guid());
    sourceRef.setCurrentSourceId(second.sourceID);
    QApplication::processEvents();
    EXPECT_EQ(soundRef.toolTip(), adapter.tooltip(RefId::projectObject(masterBus_->guid())));
    EXPECT_EQ(sourceRef.currentSourceId(), second.sourceID);
    EXPECT_FALSE(sourceRef.toolTip().contains(finalPath));
}

TEST_F(ObjectRefDropTest, PickerRefreshPreservesSelectionSearchExpansionAndScroll)
{
    const auto first = registerSource(QStringLiteral("A/Common/first.wav"));
    const auto selected = registerSource(QStringLiteral("B/Common/selected.wav"));
    for (int index = 0; index < 40; ++index)
        registerSource(QStringLiteral("B/Common/source%1.wav").arg(index));

    int selections = 0;
    SelectorRequest request;
    request.domain = RefDomain::AudioAsset;
    request.currentRef = RefId::audioAsset(selected.sourceID);
    request.onSelected = [&](const RefId&) { ++selections; };
    auto* selector = SelectorWindow::open(request);
    auto* tree = selector->findChild<QTreeWidget*>();
    auto* search = selector->findChild<QLineEdit*>();
    ASSERT_NE(tree, nullptr);
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral(".wav"));
    QApplication::processEvents();
    tree->topLevelItem(0)->child(0)->setExpanded(false);
    tree->verticalScrollBar()->setValue(tree->verticalScrollBar()->maximum() / 2);
    const int scroll = tree->verticalScrollBar()->value();
    ASSERT_GT(scroll, 0);
    int rebuilds = 0;
    QObject observer;
    QObject::connect(tree->model(), &QAbstractItemModel::modelReset, &observer, [&] { ++rebuilds; });

    const QString renamedPath = QStringLiteral("A/Common/renamed.wav");
    ASSERT_TRUE(QFile::rename(first.absolutePath,
        QFileInfo(first.absolutePath).dir().filePath(QStringLiteral("renamed.wav"))));
    auto& registry = AssetRegistry::instance();
    registry.relocateSourcePaths(first.relativePath, renamedPath);
    emit registry.assetModified(selected.sourceID);
    QApplication::processEvents();
    EXPECT_EQ(rebuilds, 1);
    ASSERT_NE(tree->currentItem(), nullptr);
    EXPECT_EQ(qvariant_cast<RefId>(tree->currentItem()->data(0, kRoleRefId)), RefId::audioAsset(selected.sourceID));
    EXPECT_EQ(search->text(), QStringLiteral(".wav"));
    EXPECT_EQ(tree->verticalScrollBar()->value(), scroll);
    EXPECT_FALSE(tree->topLevelItem(0)->child(0)->isExpanded());
    EXPECT_TRUE(tree->topLevelItem(1)->child(0)->isExpanded());
    EXPECT_TRUE(tree->topLevelItem(0)->child(0)->child(0)->toolTip(0).contains(renamedPath));
    EXPECT_EQ(selections, 0);
}

TEST_F(ObjectRefDropTest, PickerSubscriptionsFollowTheActiveRequestAndVisibility)
{
    auto& manager = ProjectManager::instance();
    auto& registry = AssetRegistry::instance();
    const auto first = registerSource(QStringLiteral("first.wav"));
    const auto second = registerSource(QStringLiteral("second.wav"));
    auto* sound = sound_->comp<VSound>();
    ASSERT_NE(sound, nullptr);
    sound->sources.plain.entries = {{.entryId = QUuid::createUuid(), .sourceId = first.sourceID}};
    SelectorRequest request;
    request.filterType = ProjectItem::Type::Sound;
    request.currentRef = RefId::projectObject(sound_->guid());
    auto* selector = SelectorWindow::open(request);
    auto* tree = selector->findChild<QTreeWidget*>();
    ASSERT_NE(tree, nullptr);
    QApplication::processEvents();
    ASSERT_NE(tree->currentItem(), nullptr);
    EXPECT_TRUE(tree->currentItem()->toolTip(0).contains(first.relativePath));

    ASSERT_TRUE(manager.renameItem(sound_->parent(), QStringLiteral("RenamedLayer")));
    sound->sources.plain.entries.front().sourceId = second.sourceID;
    emit manager.itemPropertyChanged(sound_, QStringLiteral("sources"), nullptr);
    QApplication::processEvents();
    ASSERT_NE(tree->currentItem(), nullptr);
    EXPECT_EQ(qvariant_cast<RefId>(tree->currentItem()->data(0, kRoleRefId)), RefId::projectObject(sound_->guid()));
    EXPECT_TRUE(tree->currentItem()->toolTip(0).contains(QStringLiteral("RenamedLayer")));
    EXPECT_TRUE(tree->currentItem()->toolTip(0).contains(second.relativePath));
    registry.unregisterAsset(second.sourceID);
    QApplication::processEvents();
    EXPECT_FALSE(tree->currentItem()->toolTip(0).contains(second.relativePath));

    SelectorWindow::refresh();
    request = {};
    request.domain = RefDomain::AudioAsset;
    request.currentRef = RefId::audioAsset(first.sourceID);
    SelectorWindow::open(request);
    int rebuilds = 0;
    QObject observer;
    QObject::connect(tree->model(), &QAbstractItemModel::modelReset, &observer, [&] { ++rebuilds; });
    ASSERT_TRUE(manager.renameItem(sound_->parent(), QStringLiteral("AnotherLayer")));
    QApplication::processEvents();
    EXPECT_EQ(rebuilds, 0);

    emit registry.assetModified(first.sourceID);
    selector->hide();
    QApplication::processEvents();
    emit registry.assetModified(first.sourceID);
    QApplication::processEvents();
    EXPECT_EQ(rebuilds, 0);
    SelectorWindow::open(request);
    QApplication::processEvents();
    rebuilds = 0;
    emit registry.assetModified(first.sourceID);
    QApplication::processEvents();
    EXPECT_EQ(rebuilds, 1);
    manager.closeProject();
    EXPECT_FALSE(selector->isVisible());
}
