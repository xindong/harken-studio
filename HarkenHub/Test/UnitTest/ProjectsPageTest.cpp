#include "UI/ProjectsPage.h"
#include "Platform/ProcessScan.h"
#include "Projects/ProjectStore.h"
#include "Versions/LocalBuildRegistry.h"
#include "Versions/StudioLaunchTarget.h"
#include "Versions/VersionScanner.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVariantAnimation>

#include <memory>

TEST(ProjectsPageTest, RefreshReturnsBeforeMetadataReadsAndUpdatesRecommendations)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    qputenv("HARKEN_HUB_USER_ROOT", dir.filePath("user").toUtf8());
    qputenv("HARKEN_HUB_MACHINE_ROOT", dir.filePath("machine").toUtf8());
    const auto environment = qScopeGuard([]() {
        qunsetenv("HARKEN_HUB_USER_ROOT");
        qunsetenv("HARKEN_HUB_MACHINE_ROOT");
    });
    harken::hub::ProjectStore store;
    ASSERT_TRUE(store.open(dir.filePath("projects.db")));
    const auto path = dir.filePath("Demo.hsp");
    const auto writeVersion = [&](const QString& version) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return false;
        return file.write(QJsonDocument(QJsonObject{{"harkenDocument", QJsonObject{
            {"type", "project.root"}, {"savedStudioVersion", version}}}}).toJson()) > 0;
    };
    ASSERT_TRUE(writeVersion("1.0"));
    harken::hub::ProjectRecord record;
    record.canonicalPath = path;
    record.displayName = "Demo";
    ASSERT_TRUE(store.addProject(record));
    harken::hub::InstalledVersion first;
    first.buildId = "first-build";
    first.semanticVersion = "1.0";
    auto second = first;
    second.buildId = "second-build";
    second.semanticVersion = "2.0.0";

    auto* pool = QThreadPool::globalInstance();
    ASSERT_TRUE(pool->waitForDone(5000));
    const int previousLimit = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore entered;
    QSemaphore release;
    pool->start([&]() { entered.release(); release.acquire(); });
    bool released = false;
    const auto unblock = qScopeGuard([&]() {
        if (!released)
            release.release();
        pool->waitForDone(5000);
        pool->setMaxThreadCount(previousLimit);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    harken::hub::ProjectsPage page(&store);
    page.setVersionsProvider([=]() { return std::vector<harken::hub::InstalledVersion>{first, second}; });
    page.refresh();
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_TRUE(table->item(0, 2)->data(Qt::UserRole + 2).toString().isEmpty());
    ASSERT_TRUE(writeVersion(second.semanticVersion));
    release.release();
    released = true;

    const auto waitForBuild = [&](const QString& build) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (table->item(0, 2)->data(Qt::UserRole + 2).toString() != build
               && elapsed.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }
        return table->item(0, 2)->data(Qt::UserRole + 2).toString() == build;
    };
    ASSERT_TRUE(waitForBuild(second.buildId));
    ASSERT_TRUE(pool->waitForDone(5000));
    ASSERT_TRUE(writeVersion(first.semanticVersion));
    page.refresh();
    EXPECT_TRUE(waitForBuild(first.buildId));
}

class ProjectsPageSelectionTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(dir.isValid());
        qputenv("HARKEN_HUB_USER_ROOT", dir.filePath("user").toUtf8());
        qputenv("HARKEN_HUB_MACHINE_ROOT", dir.filePath("machine").toUtf8());
        ASSERT_TRUE(store.open(dir.filePath("projects.db")));
        for (const auto* name : {"Alpha", "Bravo", "Charlie"}) {
            harken::hub::ProjectRecord record;
            record.canonicalPath = dir.filePath(QString::fromLatin1(name) + ".hsp");
            record.displayName = QString::fromLatin1(name);
            QFile file(record.canonicalPath);
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            ASSERT_GT(file.write("{}"), 0);
            ASSERT_TRUE(store.addProject(record));
            paths.append(record.canonicalPath);
        }
        page = std::make_unique<harken::hub::ProjectsPage>(&store);
        page->resize(1100, 600);
        page->show();
        table = page->findChild<QTableWidget*>();
        ASSERT_NE(table, nullptr);
        QCoreApplication::processEvents();
    }

    void TearDown() override
    {
        page.reset();
        QThreadPool::globalInstance()->waitForDone(5000);
        QCoreApplication::processEvents();
        qunsetenv("HARKEN_HUB_USER_ROOT");
        qunsetenv("HARKEN_HUB_MACHINE_ROOT");
    }

    void clickRow(int row, Qt::MouseButton button = Qt::LeftButton,
                  Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        const QPoint pos = table->visualItemRect(table->item(row, 0)).center();
        QTest::mouseClick(page->windowHandle(), button, modifiers,
                         table->viewport()->mapTo(page.get(), pos));
    }

    void clickHeader(int column)
    {
        auto* header = table->horizontalHeader();
        QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                         QPoint(header->sectionViewportPosition(column) + header->sectionSize(column) / 2,
                                header->height() / 2));
        QCoreApplication::processEvents();
    }

    QSet<QString> selectedPaths() const
    {
        QSet<QString> result;
        for (const auto& index : table->selectionModel()->selectedRows(0))
            result.insert(index.data(Qt::UserRole + 1).toString());
        return result;
    }

    QTemporaryDir dir;
    harken::hub::ProjectStore store;
    QStringList paths;
    std::unique_ptr<harken::hub::ProjectsPage> page;
    QTableWidget* table = nullptr;
};

TEST_F(ProjectsPageSelectionTest, SelectionSurvivesReorderingAndMetadataRefresh)
{
    harken::hub::InstalledVersion newer;
    newer.buildId = "newer";
    newer.semanticVersion = "1.10.0";
    auto older = newer;
    older.buildId = "older";
    older.semanticVersion = "1.9.0";
    page->setVersionsProvider([=]() { return std::vector<harken::hub::InstalledVersion>{newer, older}; });
    ASSERT_TRUE(store.setPreferredBuild(paths[0], newer.buildId));
    ASSERT_TRUE(store.setPreferredBuild(paths[1], older.buildId));
    ASSERT_TRUE(store.recordSuccessfulOpen(paths[0], "Alpha", newer.buildId, "2026-10-21T10:00:00+08:00"));
    ASSERT_TRUE(store.recordSuccessfulOpen(paths[1], "Bravo", older.buildId, "2026-10-21T03:00:00Z"));
    clickRow(0);
    clickRow(1, Qt::LeftButton, Qt::ShiftModifier);
    const auto selected = selectedPaths();
    ASSERT_EQ(selected.size(), 2);
    const QString currentPath = table->item(table->currentRow(), 0)->data(Qt::UserRole + 1).toString();
    ASSERT_TRUE(store.recordSuccessfulOpen(paths[2], QStringLiteral("Aardvark"), {}, {}));
    page->refresh();
    EXPECT_EQ(table->item(0, 0)->data(Qt::UserRole + 1).toString(), paths[0]);
    EXPECT_EQ(selectedPaths(), selected);
    EXPECT_EQ(table->item(table->currentRow(), 0)->data(Qt::UserRole + 1).toString(), currentPath);
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
    EXPECT_EQ(selectedPaths(), selected);
    const std::vector<std::pair<int, QStringList>> orders{
        {0, {paths[2], paths[1], paths[0]}},
        {1, {paths[0], paths[1], paths[2]}},
        {1, {paths[1], paths[0], paths[2]}},
        {2, {paths[1], paths[0], paths[2]}},
        {2, {paths[0], paths[1], paths[2]}},
        {3, {paths[0], paths[1], paths[2]}},
    };
    for (const auto& [column, expectedPaths] : orders) {
        clickHeader(column);
        for (int row = 0; row < table->rowCount(); ++row)
            EXPECT_EQ(table->item(row, 0)->data(Qt::UserRole + 1).toString(), expectedPaths[row]);
        page->refresh();
        ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        for (int row = 0; row < table->rowCount(); ++row)
            EXPECT_EQ(table->item(row, 0)->data(Qt::UserRole + 1).toString(), expectedPaths[row]);
        EXPECT_EQ(selectedPaths(), selected);
        EXPECT_EQ(table->item(table->currentRow(), 0)->data(Qt::UserRole + 1).toString(), currentPath);
    }
    page.reset();
    harken::hub::ProjectsPage reopened(&store);
    reopened.setVersionsProvider([=]() { return std::vector<harken::hub::InstalledVersion>{newer, older}; });
    reopened.refresh();
    const auto* reopenedTable = reopened.findChild<QTableWidget*>();
    EXPECT_EQ(reopenedTable->horizontalHeader()->sortIndicatorSection(), 2);
    EXPECT_EQ(reopenedTable->horizontalHeader()->sortIndicatorOrder(), Qt::DescendingOrder);
    EXPECT_EQ(reopenedTable->item(0, 0)->data(Qt::UserRole + 1).toString(), paths[0]);
}

TEST_F(ProjectsPageSelectionTest, BatchMenuOnlyRemovesSelectedRecordsAndKeepsFiles)
{
    clickRow(0);
    clickRow(1, Qt::LeftButton, Qt::ControlModifier);
    const auto selected = selectedPaths();
    ASSERT_EQ(selected.size(), 2);
    bool visited = false;
    QTimer::singleShot(0, page.get(), [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        ASSERT_NE(menu, nullptr);
        const auto close = qScopeGuard([&]() { menu->close(); });
        visited = true;
        EXPECT_EQ(selectedPaths(), selected);
        ASSERT_EQ(menu->actions().size(), 1);
        EXPECT_TRUE(menu->actions().front()->isEnabled());
        ASSERT_TRUE(store.recordSuccessfulOpen(paths[2], QStringLiteral("Aardvark"), {}, {}));
        page->refresh();
        menu->actions().front()->trigger();
    });
    clickRow(1, Qt::RightButton);
    EXPECT_TRUE(visited);
    EXPECT_EQ(store.listProjects().size(), 1u);
    for (const auto& path : paths) {
        EXPECT_EQ(store.contains(path), !selected.contains(path));
        EXPECT_TRUE(QFileInfo::exists(path));
    }
}

TEST_F(ProjectsPageSelectionTest, UnselectedRowMenuKeepsProjectIdentityAfterSorting)
{
    clickRow(0);
    clickRow(1, Qt::LeftButton, Qt::ControlModifier);
    ASSERT_EQ(selectedPaths().size(), 2);
    clickHeader(0);
    const QString clickedPath = table->item(0, 0)->data(Qt::UserRole + 1).toString();
    ASSERT_EQ(clickedPath, paths[2]);
    QTimer::singleShot(0, page.get(), [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        ASSERT_NE(menu, nullptr);
        const auto close = qScopeGuard([&]() { menu->close(); });
        ASSERT_EQ(menu->actions().size(), 4);
        EXPECT_EQ(selectedPaths(), QSet<QString>{clickedPath});
        menu->actions().last()->trigger();
    });
    auto* menuButton = table->cellWidget(0, 3)->findChild<QToolButton*>(QStringLiteral("rowMenuButton"));
    ASSERT_NE(menuButton, nullptr);
    menuButton->click();
    EXPECT_EQ(store.listProjects().size(), 2u);
    EXPECT_FALSE(store.contains(clickedPath));
    EXPECT_TRUE(QFileInfo::exists(clickedPath));
}

TEST_F(ProjectsPageSelectionTest, ExplicitCreateVersionSurvivesGuidanceAndRefreshWithoutChangingDefault)
{
    harken::hub::InstalledVersion latest;
    latest.buildId = "latest-build";
    latest.semanticVersion = "2.0.0";
    latest.installPath = dir.path();
    auto older = latest;
    older.buildId = "older-build";
    older.semanticVersion = "1.0.0";
    auto local = older;
    local.buildId = "local-build";
    local.runtimeBuildId = "local-runtime";
    local.source = harken::hub::VersionSource::LocalBuild;
    page->setVersionsProvider([=]() {
        return std::vector<harken::hub::InstalledVersion>{latest, older, local};
    });
    const QString previousDefault = harken::hub::StudioLaunchTarget::pinnedBuildId();
    auto* create = page->findChild<QPushButton*>(QStringLiteral("newProjectButton"));
    auto* versions = page->findChild<QComboBox*>(QStringLiteral("newProjectVersion"));
    auto* guidance = page->findChild<QVariantAnimation*>();
    ASSERT_NE(create, nullptr);
    ASSERT_NE(versions, nullptr);
    ASSERT_NE(guidance, nullptr);

    for (const QString& buildId : {older.buildId, local.buildId}) {
        page->showProjectLaunchGuidance(buildId);
        guidance->setCurrentTime(guidance->totalDuration());
        page->refreshVersions();
        create->click();
        EXPECT_TRUE(versions->isVisible());
        EXPECT_EQ(versions->currentData().toString(), buildId);
        page->refreshVersions();
        EXPECT_EQ(versions->currentData().toString(), buildId);

        const QString manualBuildId = buildId == older.buildId ? local.buildId : older.buildId;
        versions->setCurrentIndex(versions->findData(manualBuildId));
        page->refreshVersions();
        EXPECT_EQ(versions->currentData().toString(), manualBuildId);
        EXPECT_EQ(harken::hub::StudioLaunchTarget::pinnedBuildId(), previousDefault);

        page->showProjectsList();
        create->click();
        EXPECT_EQ(versions->currentData().toString(), latest.buildId);
    }

    page->showProjectLaunchGuidance(older.buildId);
    page->hide();
    page->show();
    create->click();
    EXPECT_EQ(versions->currentData().toString(), latest.buildId);
}

TEST_F(ProjectsPageSelectionTest, MissingProjectsExposeDirectRemovalAndBatchCleanupWithoutTouchingRemainingFiles)
{
    auto* cleanup = page->findChild<QPushButton*>(QStringLiteral("cleanupMissingProjectsButton"));
    ASSERT_NE(cleanup, nullptr);
    EXPECT_FALSE(cleanup->isVisible());

    ASSERT_TRUE(QFile::remove(dir.filePath("Bravo.hsp")));
    ASSERT_TRUE(QFile::remove(dir.filePath("Alpha.hsp")));
    ASSERT_TRUE(QFile::remove(dir.filePath("Charlie.hsp")));
    page->refresh();

    ASSERT_TRUE(QTest::qWaitFor([&]() {
        return cleanup->isVisible() && cleanup->text().contains(QStringLiteral("3"));
    }, 5000));
    ASSERT_EQ(table->rowCount(), 3);

    int alphaRow = -1;
    for (int row = 0; row < table->rowCount(); ++row) {
        const QString path = table->item(row, 0)->data(Qt::UserRole + 1).toString();
        auto* cell = table->cellWidget(row, 3);
        ASSERT_NE(cell, nullptr);
        auto* action = cell->findChild<QPushButton*>();
        ASSERT_NE(action, nullptr);
        EXPECT_EQ(action->text(), QStringLiteral("Remove"));
        if (path.endsWith(QStringLiteral("Alpha.hsp"))) {
            alphaRow = row;
            EXPECT_TRUE(table->item(row, 0)->text().contains(QStringLiteral("File not found")));
        }
    }
    ASSERT_GE(alphaRow, 0);

    table->cellWidget(alphaRow, 3)->findChild<QPushButton*>()->click();
    ASSERT_EQ(table->rowCount(), 2);
    EXPECT_TRUE(cleanup->isVisible());
    EXPECT_TRUE(cleanup->text().contains(QStringLiteral("2")));

    QFile restored(dir.filePath("Charlie.hsp"));
    ASSERT_TRUE(restored.open(QIODevice::WriteOnly));
    ASSERT_GT(restored.write(R"({"harkenDocument":{"type":"project.root"}})"), 0);
    restored.close();

    cleanup->click();
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_TRUE(table->item(0, 0)->data(Qt::UserRole + 1).toString().endsWith(QStringLiteral("Charlie.hsp")));
    EXPECT_TRUE(QFileInfo::exists(dir.filePath("Charlie.hsp")));
    ASSERT_TRUE(QTest::qWaitFor([&]() { return !cleanup->isVisible(); }, 5000));
}

class ProjectsPageLaunchTest : public testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(dir.isValid());
        qputenv("HARKEN_HUB_USER_ROOT", dir.filePath("user").toUtf8());
        qputenv("HARKEN_HUB_MACHINE_ROOT", dir.filePath("machine").toUtf8());
        ASSERT_TRUE(store.open(dir.filePath("projects.db")));
        harken::hub::LocalBuildRecord local;
        QString error;
        ASSERT_TRUE(harken::hub::LocalBuildRegistry::probe(
            QString::fromUtf8(HARKEN_HUB_STUDIO_FIXTURE), &local, &error)) << error.toStdString();
        ASSERT_TRUE(harken::hub::LocalBuildRegistry::upsert(local, &error)) << error.toStdString();
        versions = harken::hub::VersionScanner::scanLocalBuilds();
        ASSERT_EQ(versions.size(), 1u);
        projectPath = dir.filePath(QStringLiteral("Demo.hsp"));
        QFile project(projectPath);
        ASSERT_TRUE(project.open(QIODevice::WriteOnly));
        ASSERT_GT(project.write(QJsonDocument(QJsonObject{{"harkenDocument", QJsonObject{
            {"type", "project.root"}, {"savedStudioVersion", versions.front().semanticVersion}}}}).toJson()), 0);
        project.close();
        QFile scenario(projectPath + QStringLiteral(".scenario.json"));
        ASSERT_TRUE(scenario.open(QIODevice::WriteOnly));
        ASSERT_GT(scenario.write("{}"), 0);
        scenario.close();
        harken::hub::ProjectRecord record;
        record.canonicalPath = projectPath;
        record.displayName = QStringLiteral("Demo");
        ASSERT_TRUE(store.addProject(record));
        page = std::make_unique<harken::hub::ProjectsPage>(&store);
        page->setVersionsProvider([this]() { return versions; });
        page->resize(1100, 600);
        page->show();
        table = page->findChild<QTableWidget*>();
        ASSERT_NE(table, nullptr);
        QCoreApplication::processEvents();
    }

    void TearDown() override
    {
        for (qint64 pid : launchedPids) {
            if (pid > 0) {
                harken::hub::terminateProcessById(pid);
                (void)QTest::qWaitFor([pid]() {
                    return harken::hub::executablePathForPid(pid).isEmpty();
                }, 5000);
            }
        }
        page.reset();
        QThreadPool::globalInstance()->waitForDone(5000);
        QCoreApplication::processEvents();
        qunsetenv("HARKEN_HUB_USER_ROOT");
        qunsetenv("HARKEN_HUB_MACHINE_ROOT");
    }

    qint64 launchPid() const
    {
        QFile file(projectPath + QStringLiteral(".launch.json"));
        if (!file.open(QIODevice::ReadOnly))
            return 0;
        return QJsonDocument::fromJson(file.readAll()).object()
            .value(QStringLiteral("pid")).toInteger();
    }

    QPushButton* rowLaunchButton() const
    {
        QWidget* cell = table->cellWidget(0, 3);
        return cell ? cell->findChild<QPushButton*>() : nullptr;
    }

    void clickLaunch()
    {
        auto* button = rowLaunchButton();
        ASSERT_NE(button, nullptr);
        button->click();
    }

    QTemporaryDir dir;
    harken::hub::ProjectStore store;
    std::vector<harken::hub::InstalledVersion> versions;
    QString projectPath;
    QList<qint64> launchedPids;
    std::unique_ptr<harken::hub::ProjectsPage> page;
    QTableWidget* table = nullptr;
};

TEST_F(ProjectsPageLaunchTest, EarlierLaunchTimeoutCannotClearALaterAttempt)
{
    clickLaunch();
    ASSERT_TRUE(QTest::qWaitFor([&]() { return launchPid() > 0; }, 10000));
    const qint64 firstPid = launchPid();
    launchedPids.append(firstPid);

    ASSERT_TRUE(store.recordSuccessfulOpen(
        projectPath, QStringLiteral("Demo"), versions.front().buildId,
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)));
    page->refresh();
    auto* button = rowLaunchButton();
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), QStringLiteral("Open Project"));
    EXPECT_TRUE(button->isEnabled());

    auto* pool = QThreadPool::globalInstance();
    ASSERT_TRUE(pool->waitForDone(5000));
    const int previousLimit = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore entered;
    QSemaphore release;
    pool->start([&]() { entered.release(); release.acquire(); });
    bool released = false;
    const auto unblock = qScopeGuard([&]() {
        if (!released)
            release.release();
        pool->waitForDone(5000);
        pool->setMaxThreadCount(previousLimit);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));

    clickLaunch();
    button = rowLaunchButton();
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), QStringLiteral("Opening..."));
    EXPECT_FALSE(button->isEnabled());

    QTest::qWait(3800);
    button = rowLaunchButton();
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), QStringLiteral("Opening..."));
    EXPECT_FALSE(button->isEnabled());

    release.release();
    released = true;
    ASSERT_TRUE(QTest::qWaitFor([&]() {
        const qint64 pid = launchPid();
        return pid > 0 && pid != firstPid;
    }, 15000));
    launchedPids.append(launchPid());
}

TEST_F(ProjectsPageLaunchTest, RemovingAProjectDuringLaunchCancelsThePendingLaunch)
{
    auto* pool = QThreadPool::globalInstance();
    ASSERT_TRUE(pool->waitForDone(5000));
    const int previousLimit = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore entered;
    QSemaphore release;
    pool->start([&]() { entered.release(); release.acquire(); });
    bool released = false;
    const auto unblock = qScopeGuard([&]() {
        if (!released)
            release.release();
        pool->waitForDone(5000);
        pool->setMaxThreadCount(previousLimit);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));

    clickLaunch();
    auto* button = rowLaunchButton();
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), QStringLiteral("Opening..."));

    bool visited = false;
    QTimer::singleShot(0, page.get(), [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        ASSERT_NE(menu, nullptr);
        const auto close = qScopeGuard([&]() { menu->close(); });
        visited = true;
        menu->actions().last()->trigger();
    });
    auto* menuButton = table->cellWidget(0, 3)->findChild<QToolButton*>(QStringLiteral("rowMenuButton"));
    ASSERT_NE(menuButton, nullptr);
    menuButton->click();
    ASSERT_TRUE(visited);
    EXPECT_FALSE(store.contains(projectPath));
    EXPECT_EQ(table->rowCount(), 0);

    release.release();
    released = true;
    ASSERT_TRUE(pool->waitForDone(5000));
    QTest::qWait(1500);
    QCoreApplication::processEvents();
    const qint64 pid = launchPid();
    if (pid > 0)
        launchedPids.append(pid);
    EXPECT_EQ(pid, 0);
}
