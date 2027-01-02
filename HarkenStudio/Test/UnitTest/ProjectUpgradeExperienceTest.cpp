#include "Core/ChangelogRecord.h"
#include "Core/HelpCatalog.h"
#include "Core/MigrationManager.h"
#include "Core/ProjectOpenApproval.h"
#include "Core/ProjectTransaction.h"
#include "Core/ProjectUpgradeManager.h"
#include "Dialogs/ChangelogWindow.h"
#include "Dialogs/ProjectUpgradePage.h"
#include "Dialogs/StartupLoadingWindow.h"
#include "MainWindow.h"
#include "Support/AITestSupport.h"
#include "Support/ProjectDocumentTestUtils.h"

#include <gtest/gtest.h>

#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>

#include <set>

using namespace harken::studio;

namespace {

constexpr int kCurrentSchema = ProjectSchema::kProjectSchemaVersion;

QByteArray readBytes(const QString& path)
{
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << path.toStdString();
    return file.readAll();
}

void writeObject(const QString& path, const QJsonObject& object)
{
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(object).toJson());
}

QMap<QString, QByteArray> treeBytes(const QString& directory)
{
    QMap<QString, QByteArray> result;
    QDirIterator files(directory, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        result.insert(QDir(directory).relativeFilePath(path), readBytes(path));
    }
    return result;
}

// A project of the current generation plus a migration to the next one.
struct UpgradeFixture
{
    QTemporaryDir root;
    QTemporaryDir backups;
    QString projectPath = root.filePath(QStringLiteral("Game/Game.hsp"));
    QString projectDirectory = QFileInfo(projectPath).absolutePath();
    MigrationManager migrations;
    ProjectUpgradeManager manager{&migrations};

    explicit UpgradeFixture(int schema = kCurrentSchema)
    {
        writeProject(schema);
        ProjectMigrationStep step;
        step.id = QStringLiteral("test-current-to-next");
        step.fromSchema = kCurrentSchema;
        step.toSchema = kCurrentSchema + 1;
        step.writeSet = {QStringLiteral("<all-documents>")};
        step.transform = [](ProjectMigrationWorkspace& workspace, QStringList*, QString* error) {
            for (const QString& path : workspace.writeSet()) {
                QJsonObject document;
                if (!workspace.readObject(path, &document, error)
                    || !workspace.writeObject(path, atSchema(document, kCurrentSchema + 1), error))
                    return false;
            }
            return true;
        };
        EXPECT_TRUE(migrations.registerMigration(std::move(step)));
        migrations.setTreeValidatorForTesting([](const QString&, int, QString*) { return true; });
        manager.setTargetSchemaForTesting(kCurrentSchema + 1);
        manager.setProjectTreeValidatorForTesting(
            [](const QString&, const QJsonObject&, bool) { return QStringList(); });
    }

    static QJsonObject atSchema(QJsonObject document, int schema)
    {
        QJsonObject header = HarkenTest::projectHeader(document);
        header.insert(QStringLiteral("schemaVersion"), schema);
        document.insert(QStringLiteral("harkenDocument"), header);
        return document;
    }

    void writeProject(int schema)
    {
        writeObject(projectPath, HarkenTest::projectRoot({
            {QStringLiteral("metadata"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Game")}}},
        }, schema));
        const QString busId = QStringLiteral("bbbbbbbb-1111-2222-3333-444444444444");
        const bool legacyComponents = schema < 10;
        writeObject(QDir(projectDirectory).filePath(QStringLiteral("Busses/Master.vp")),
            HarkenTest::projectDocument(QStringLiteral("project.bus"), busId, HarkenTest::kProjectId, {
                {QStringLiteral("type"), QStringLiteral("Bus")},
                {QStringLiteral("guid"), busId},
                {QStringLiteral("name"), QStringLiteral("Master")},
                {QStringLiteral("parentRef"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("root")}}},
                {legacyComponents ? QStringLiteral("componentData") : QStringLiteral("components"),
                 legacyComponents ? QJsonObject{} : QJsonObject{{QStringLiteral("bus"), QJsonObject{}}}},
                {QStringLiteral("playableProperties"), QJsonObject{
                    {QStringLiteral("presence"), QStringLiteral("0000000000000000")}}},
            }, schema));
    }

    // Leaves the project as a power failure would after the new files replaced the old ones.
    void interruptUpgrade(bool committed)
    {
        const QMap<QString, QByteArray> original = treeBytes(projectDirectory);
        QTemporaryDir staging;
        for (auto file = original.cbegin(); file != original.cend(); ++file) {
            writeObject(staging.filePath(file.key()),
                        atSchema(QJsonDocument::fromJson(file.value()).object(), kCurrentSchema + 1));
        }
        QString error;
        auto transaction = ProjectTransaction::begin(projectPath, original.keys(), backups.path(), &error);
        ASSERT_NE(transaction, nullptr) << error.toStdString();
        ASSERT_TRUE(transaction->replaceFromDirectory(staging.path(), &error)) << error.toStdString();
        if (committed)
            ASSERT_TRUE(transaction->commit(true, &error)) << error.toStdString();
        ASSERT_NE(treeBytes(projectDirectory), original);
    }

    QString upgrade()
    {
        const auto analysis = manager.analyze(projectPath);
        EXPECT_TRUE(analysis.ok) << analysis.detail.toStdString();
        auto result = manager.execute(analysis, backups.path());
        EXPECT_TRUE(result.ok) << result.error.toStdString();
        QString error;
        EXPECT_TRUE(manager.finalize(result, &error)) << error.toStdString();
        return result.backupPath;
    }
};

template<typename Widget>
Widget* visibleTopLevel()
{
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (auto* match = qobject_cast<Widget*>(widget); match && match->isVisible())
            return match;
    }
    return nullptr;
}

ProjectUpgradePage::Content pageContent(int changeCount)
{
    ProjectUpgradePage::Content content;
    content.title = QStringLiteral("Game");
    content.description = QStringLiteral("Description");
    for (int i = 0; i < changeCount; ++i)
        content.changes.append(QStringLiteral("Change %1 <b>").arg(i));
    content.backupNote = QStringLiteral("Note");
    content.backupProblem = [](const QString& directory) {
        return directory.endsWith(QStringLiteral("bad")) ? QStringLiteral("Problem") : QString();
    };
    return content;
}

}

TEST(ProjectUpgradeBackup, ChosenFolderReceivesOnlyTheOriginalFilesAndKeepsThem)
{
    UpgradeFixture fixture;
    const auto original = treeBytes(fixture.projectDirectory);

    const QString first = fixture.upgrade();
    EXPECT_EQ(QFileInfo(first).absolutePath(), QDir::cleanPath(fixture.backups.path()));
    EXPECT_EQ(treeBytes(first), original);
    EXPECT_NE(treeBytes(fixture.projectDirectory), original);

    fixture.writeProject(kCurrentSchema);
    const QString second = fixture.upgrade();
    EXPECT_NE(second, first);
    EXPECT_EQ(treeBytes(first), original);
    EXPECT_EQ(QDir(fixture.root.path()).entryList({QStringLiteral("*backup*")}), QStringList());
}

TEST(ProjectUpgradeBackup, FoldersThatCannotRestoreAnInterruptedUpgradeAreRejected)
{
    UpgradeFixture fixture;
    auto analysis = fixture.manager.analyze(fixture.projectPath);
    ASSERT_TRUE(analysis.ok) << analysis.detail.toStdString();
    const auto check = [&](const QString& directory) {
        return ProjectUpgradeManager::checkBackupDirectory(analysis, directory);
    };
    const auto original = treeBytes(fixture.root.path());

    EXPECT_EQ(check(fixture.backups.path()), ProjectBackupIssue::None);
    EXPECT_TRUE(QDir(fixture.backups.path()).isEmpty());
    EXPECT_EQ(check({}), ProjectBackupIssue::FolderUnavailable);
    EXPECT_EQ(check(fixture.backups.filePath(QStringLiteral("missing"))), ProjectBackupIssue::FolderUnavailable);
    EXPECT_EQ(check(fixture.projectDirectory), ProjectBackupIssue::InsideProject);

    const QByteArray cloud = qgetenv("OneDrive");
    const auto restoreCloud = qScopeGuard([&] { cloud.isNull() ? qunsetenv("OneDrive") : qputenv("OneDrive", cloud); });
    qputenv("OneDrive", QFileInfo(fixture.backups.path()).canonicalFilePath().toUtf8());
    EXPECT_EQ(check(fixture.backups.path()), ProjectBackupIssue::UnsupportedLocation);
    EXPECT_FALSE(fixture.manager.execute(analysis, fixture.backups.path()).ok);
    qunsetenv("OneDrive");

    analysis.storage.backupBytes = analysis.storage.combinedBytes = std::numeric_limits<qint64>::max();
    EXPECT_EQ(check(fixture.backups.path()), ProjectBackupIssue::InsufficientSpace);
    EXPECT_EQ(treeBytes(fixture.root.path()), original);
}

TEST(ProjectUpgradeBackup, InterruptedUpgradeIsRestoredFromTheChosenFolderBeforeAsking)
{
    for (const bool committed : {false, true}) {
        for (const bool upgradedBefore : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "committed " << committed << ", earlier receipt " << upgradedBefore);
            UpgradeFixture fixture;
            if (upgradedBefore) {
                fixture.upgrade();
                fixture.writeProject(kCurrentSchema);
            }
            const auto original = treeBytes(fixture.projectDirectory);
            ASSERT_NO_FATAL_FAILURE(fixture.interruptUpgrade(committed));

            const auto analysis = fixture.manager.recoverAndAnalyze(fixture.projectPath);
            EXPECT_TRUE(analysis.ok) << analysis.detail.toStdString();
            EXPECT_TRUE(analysis.upgradeRequired);
            EXPECT_EQ(treeBytes(fixture.projectDirectory), original);
            EXPECT_FALSE(ProjectTransaction::recoveryRequired(fixture.projectPath));
        }
    }
}

TEST(ProjectUpgradeBackup, RestoringNeverWritesThroughALinkedFolder)
{
    UpgradeFixture fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.interruptUpgrade(false));
    const QString linked = QDir(fixture.projectDirectory).filePath(QStringLiteral("Busses"));
    const QString outside = fixture.root.filePath(QStringLiteral("Outside"));
    ASSERT_TRUE(QDir().rename(linked, outside));
#ifdef Q_OS_WIN
    ASSERT_EQ(QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"),
        QStringLiteral("/J"), QDir::toNativeSeparators(linked), QDir::toNativeSeparators(outside)}), 0);
#else
    ASSERT_TRUE(QFile::link(outside, linked));
#endif
    const auto original = treeBytes(outside);

    EXPECT_FALSE(fixture.manager.recoverAndAnalyze(fixture.projectPath).ok);
    EXPECT_EQ(treeBytes(outside), original);
    EXPECT_TRUE(ProjectTransaction::recoveryRequired(fixture.projectPath));
}

TEST(ProjectUpgradeBackup, SharingADriveNeedsRoomForTheUpdateAndTheBackup)
{
    const qint64 staging = 50'000'000, source = 20'000'000, target = 30'000'000;
    const auto storage = ProjectUpgradeManager::storageRequirements(staging, source, target, 100);
    // Staged tree, backup, installed files and the copy they are installed from exist at the same time.
    EXPECT_GE(storage.combinedBytes, staging + source + 2 * target);
    EXPECT_GE(storage.projectBytes, staging + target);
    EXPECT_GE(storage.backupBytes, source + target);
}

TEST(ProjectUpgradeProgress, EveryFilePhaseNamesTheFileItIsWorkingOn)
{
    UpgradeFixture fixture;
    const auto analysis = fixture.manager.analyze(fixture.projectPath);
    ASSERT_TRUE(analysis.ok) << analysis.detail.toStdString();
    std::map<ProjectUpgradePhase, std::set<QString>> files;
    const auto result = fixture.manager.execute(analysis, fixture.backups.path(), {},
        [&](const ProjectUpgradeProgress& progress) {
            if (!progress.detail.isEmpty())
                files[progress.phase].insert(progress.detail);
        });
    ASSERT_TRUE(result.ok) << result.error.toStdString();
    const QStringList written = analysis.migrationPlan.writeSet;
    const std::set<QString> expected(written.cbegin(), written.cend());
    for (const auto phase : {ProjectUpgradePhase::CopyingStaging, ProjectUpgradePhase::Migrating,
                             ProjectUpgradePhase::BackingUp, ProjectUpgradePhase::Replacing})
        EXPECT_EQ(files[phase], expected) << static_cast<int>(phase);
}

TEST(ProjectUpgradePage, KeepsTheStartupWindowSizeAndItsActionsVisible)
{
    TestSupport::ensureApp();
    for (const int changeCount : {0, 5, 200}) {
        SCOPED_TRACE(changeCount);
        StartupLoadingWindow window;
        window.show();
        const QSize size = window.size();
        auto* page = new ProjectUpgradePage(pageContent(changeCount), &window);
        window.showPage(page);
        QCoreApplication::processEvents();

        EXPECT_EQ(window.size(), size);
        EXPECT_TRUE(window.rect().contains(page->geometry()));
        for (const auto* name : {"projectUpgradeAccept", "projectUpgradeCancel", "projectUpgradeChangelog",
                                 "projectUpgradeBackupFolder"}) {
            const auto* control = page->findChild<QWidget*>(QString::fromLatin1(name));
            ASSERT_NE(control, nullptr) << name;
            EXPECT_TRUE(page->rect().contains(QRect(control->mapTo(page, QPoint()), control->size()))) << name;
        }
        const auto* changes = page->findChild<QLabel*>(QStringLiteral("projectUpgradeChanges"));
        EXPECT_EQ(changes != nullptr, changeCount > 0);
        if (const auto* scroll = page->findChild<QAbstractScrollArea*>(QStringLiteral("projectUpgradeChangesScroll")))
            EXPECT_EQ(scroll->verticalScrollBar()->maximum() > 0, changeCount == 200);

        window.closePage();
        EXPECT_EQ(window.size(), size);
        EXPECT_EQ(window.progressValue(), 0);
        window.dismiss();
    }
}

TEST(ProjectUpgradePage, UpdatesOnlyAfterAUsableBackupFolderIsChosen)
{
    TestSupport::ensureApp();
    ProjectUpgradePage page(pageContent(1));
    auto* accept = page.findChild<QPushButton*>(QStringLiteral("projectUpgradeAccept"));
    ASSERT_NE(accept, nullptr);
    EXPECT_FALSE(accept->isEnabled());
    page.setBackupDirectory(QStringLiteral("D:/bad"));
    EXPECT_FALSE(accept->isEnabled());
    page.setBackupDirectory(QStringLiteral("D:/good"));
    EXPECT_TRUE(accept->isEnabled());
    EXPECT_EQ(page.backupDirectory(), QStringLiteral("D:/good"));
}

TEST(StudioProjectOpen, DecliningAnUpgradeFromARunningStudioChangesNothing)
{
    TestSupport::ensureApp();
    UpgradeFixture fixture(kCurrentSchema - 1);
    const auto original = treeBytes(fixture.root.path());
    MainWindow window;
    int pages = 0;
    QTimer responder;
    QObject::connect(&responder, &QTimer::timeout, [&] {
        if (auto* failure = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            ADD_FAILURE() << failure->text().toStdString() << failure->detailedText().toStdString();
            failure->done(QMessageBox::Ok);
        }
        auto* loading = visibleTopLevel<StartupLoadingWindow>();
        auto* page = loading ? loading->findChild<ProjectUpgradePage*>() : nullptr;
        if (!page) return;
        ++pages;
        EXPECT_EQ(loading->parentWidget(), &window);
        page->findChild<QPushButton*>(QStringLiteral("projectUpgradeCancel"))->click();
    });
    responder.start(5);
    EXPECT_FALSE(window.loadProject(fixture.projectPath));
    EXPECT_EQ(pages, 1);
    EXPECT_EQ(visibleTopLevel<StartupLoadingWindow>(), nullptr);
    EXPECT_EQ(treeBytes(fixture.root.path()), original);
}

TEST(ChangelogRecord, AnnouncesEachReleasedVersionOnceAndIgnoresUnreleasedOnes)
{
    TestSupport::ensureApp();
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope,
                       QStringLiteral("HarkenSound"), QStringLiteral("HarkenStudio"));
    settings.remove(QStringLiteral("Changelog"));
    settings.sync();
    const auto cleanup = qScopeGuard([&] { settings.remove(QStringLiteral("Changelog")); });

    EXPECT_FALSE(ChangelogRecord::isUnseen(QStringLiteral("current")));
    ChangelogRecord::markSeen(QStringLiteral("current"));
    EXPECT_TRUE(ChangelogRecord::isUnseen(QStringLiteral("0.11.0")));
    ChangelogRecord::markSeen(QStringLiteral("0.11.0"));
    EXPECT_FALSE(ChangelogRecord::isUnseen(QStringLiteral("0.11.0")));
    EXPECT_TRUE(ChangelogRecord::isUnseen(QStringLiteral("0.11.1")));
    ChangelogRecord::markSeen(QStringLiteral("0.11.10"));
    ChangelogRecord::markSeen(QStringLiteral("0.11.2"));
    EXPECT_FALSE(ChangelogRecord::isUnseen(QStringLiteral("0.11.9")));
}

TEST(ChangelogWindow, ShowsTheBundledChangelogAndReusesItsWindow)
{
    TestSupport::ensureApp();
    QWidget owner;
    owner.show();
    ChangelogWindow::open(&owner);
    ChangelogWindow::open(&owner);
    const auto windows = owner.findChildren<ChangelogWindow*>();
    ASSERT_EQ(windows.size(), 1);
    const auto* text = windows.front()->findChild<QTextBrowser*>();
    ASSERT_NE(text, nullptr);
    EXPECT_GT(text->toPlainText().size(), 100);
    EXPECT_FALSE(text->toPlainText().contains(QStringLiteral("##")));
    const auto* link = windows.front()->findChild<QLabel*>(QStringLiteral("changelogDetailsLink"));
    ASSERT_NE(link, nullptr);
    EXPECT_EQ(link->isVisible(), !HelpCatalog::changelog().link.isEmpty());
}
