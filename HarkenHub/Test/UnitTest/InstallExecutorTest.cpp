#include "Transactions/InstallExecutor.h"

#include "Packaging/PackageReader.h"
#include "Platform/PlatformPaths.h"
#include "Support/ManifestTestUtils.h"
#include "Transactions/HandoffArea.h"
#include "Transactions/InstallIndex.h"
#include "Transactions/InstallRequest.h"
#include "Transactions/RepairExecutor.h"
#include "Transactions/UninstallExecutor.h"
#include "Transactions/TransactionJournal.h"
#include "Transactions/TransactionReclaimer.h"
#include "Transactions/TransactionDiagnostics.h"
#include "Versions/VersionScanner.h"
#include "ZipTestUtils.h"

#include <gtest/gtest.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <QProcess>
#include "Versions/IntegrityChecker.h"

#include <algorithm>
#include <memory>

using harken::hub::InstallExecutor;
using harken::hub::InstallIndex;
using harken::hub::PackageReader;
using HarkenHubTest::baseManifestPayload;
using HarkenHubTest::makeKeypair;
using HarkenHubTest::signEnvelope;
using HarkenHubTest::TestEntry;
using HarkenHubTest::TestKeypair;
using HarkenHubTest::writeArchive;

namespace {

const QDateTime kNow =
    QDateTime::fromString(QStringLiteral("2026-07-23T12:00:00Z"), Qt::ISODate);

class EnvGuard
{
public:
    EnvGuard(const char* name, const QString& value)
        : name_(name)
    {
        qputenv(name, value.toUtf8());
    }
    ~EnvGuard() { qunsetenv(name_); }

private:
    const char* name_;
};

QByteArray sha256Hex(const QByteArray& data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

QString buildPackage(const QString& path,
                     const QString& buildId = QStringLiteral("run12.abcd1234"))
{
    const QByteArray binary = QByteArrayLiteral("stub-binary");
    const QByteArray asset = QByteArrayLiteral("payload-data");

    QJsonArray files;
    QJsonObject binaryRecord;
    binaryRecord[QStringLiteral("path")] = harken::hub::studioBinaryRelativePath();
    binaryRecord[QStringLiteral("size")] = binary.size();
    binaryRecord[QStringLiteral("sha256")] = QString::fromLatin1(sha256Hex(binary));
    files.append(binaryRecord);
    QJsonObject assetRecord;
    assetRecord[QStringLiteral("path")] = QStringLiteral("data/asset.bin");
    assetRecord[QStringLiteral("size")] = asset.size();
    assetRecord[QStringLiteral("sha256")] = QString::fromLatin1(sha256Hex(asset));
    files.append(assetRecord);

    QJsonObject manifest;
    manifest[QStringLiteral("product")] = QStringLiteral("HarkenStudio");
    manifest[QStringLiteral("version")] = QStringLiteral("1.4.0");
    manifest[QStringLiteral("buildId")] = buildId;
    manifest[QStringLiteral("channel")] = QStringLiteral("stable");
    manifest[QStringLiteral("files")] = files;

    QJsonObject capabilities;
    capabilities[QStringLiteral("studioVersion")] = QStringLiteral("1.4.0");
    capabilities[QStringLiteral("buildId")] = buildId;
    capabilities[QStringLiteral("capabilitiesVersion")] = 2;

    const std::vector<TestEntry> entries = {
        {harken::hub::studioBinaryRelativePath().toUtf8(), binary},
        {QByteArrayLiteral("data/asset.bin"), asset},
        {QByteArrayLiteral("package-manifest.json"),
         QJsonDocument(manifest).toJson(QJsonDocument::Compact)},
        {QByteArrayLiteral("capabilities.json"),
         QJsonDocument(capabilities).toJson(QJsonDocument::Compact)},
    };
    if (!writeArchive(path, entries))
        return QString();
    return path;
}

class InstallExecutorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(dir.isValid());
        machineGuard = std::make_unique<EnvGuard>(
            "HARKEN_HUB_MACHINE_ROOT",
            dir.filePath(QStringLiteral("machine")));
        versionsGuard = std::make_unique<EnvGuard>(
            "HARKEN_HUB_VERSIONS_ROOT",
            dir.filePath(QStringLiteral("versions")));
        keys = makeKeypair();
        archivePath = buildPackage(dir.filePath(QStringLiteral("studio.zip")));
        ASSERT_FALSE(archivePath.isEmpty());
    }

    QJsonObject payloadForArchive(
        const QString& buildId = QStringLiteral("run12.abcd1234")) const
    {
        QJsonObject payload = baseManifestPayload();
        payload[QStringLiteral("buildId")] = buildId;
        payload[QStringLiteral("packageSize")] = QFileInfo(archivePath).size();
        payload[QStringLiteral("sha256")] =
            PackageReader::fileSha256Hex(archivePath);
        return payload;
    }

    QString placeHandoff(const QJsonObject& payload)
    {
        const auto envelope = signEnvelope(
            QJsonDocument(payload).toJson(QJsonDocument::Compact), keys);
        const auto placement = harken::hub::HandoffArea::place(archivePath, envelope);
        EXPECT_TRUE(placement.ok) << placement.error.toStdString();
        return placement.transactionId;
    }

    QString targetPath() const
    {
        return QDir(harken::hub::studioVersionsRoot()).filePath(
            QStringLiteral("1.4.0-stable-%1-%2").arg(
                harken::hub::ManifestVerifier::hostPlatform(),
                harken::hub::ManifestVerifier::hostArchitecture()));
    }

    QTemporaryDir dir;
    std::unique_ptr<EnvGuard> machineGuard;
    std::unique_ptr<EnvGuard> versionsGuard;
    TestKeypair keys;
    QString archivePath;
};

QByteArray readAll(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

}

TEST_F(InstallExecutorTest, ApprovedDestinationAndIndexMustStillMatchAfterElevation)
{
    const auto reviewedTransaction = placeHandoff(payloadForArchive());
    const auto reviewedManifest = PackageReader::fileSha256Hex(harken::hub::HandoffArea::manifestPath(reviewedTransaction));
    ASSERT_TRUE(harken::hub::HandoffArea::discard(reviewedTransaction));
    auto substituted = payloadForArchive();
    substituted["releaseSequence"] = 8;
    const auto changed = InstallExecutor::run(placeHandoff(substituted), keys.publicKey, kNow,
        false, targetPath(), PackageReader::fileSha256Hex(InstallIndex::filePath()), reviewedManifest);
    EXPECT_EQ(changed.failureCode, "ReviewChanged");
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
    const auto rejectedIndex = InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow,
        false, targetPath(), QStringLiteral("changed-index"));
    EXPECT_EQ(rejectedIndex.failureCode, "ReviewChanged");
    ASSERT_TRUE(QDir().mkpath(targetPath()));
    const auto occupied = InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow,
        false, targetPath(), PackageReader::fileSha256Hex(InstallIndex::filePath()));
    EXPECT_EQ(occupied.failureCode, "ReviewChanged");
    EXPECT_FALSE(QDir(targetPath() + "-2").exists());
    ASSERT_TRUE(QDir().rmdir(targetPath()));
    const auto installed = InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow,
        false, targetPath(), PackageReader::fileSha256Hex(InstallIndex::filePath()));
    EXPECT_TRUE(installed.ok) << installed.error.toStdString();
    EXPECT_EQ(installed.installPath, targetPath());
}

TEST_F(InstallExecutorTest, HappyPathInstallsAndCommits)
{
    const QString transactionId = placeHandoff(payloadForArchive());

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    EXPECT_EQ(outcome.exitCode(), 0);
    EXPECT_EQ(outcome.installPath, targetPath());
    EXPECT_EQ(outcome.buildId, QStringLiteral("run12.abcd1234"));

    EXPECT_EQ(readAll(targetPath() + QStringLiteral("/") +
                      harken::hub::studioBinaryRelativePath()),
              QByteArrayLiteral("stub-binary"));
    EXPECT_EQ(readAll(targetPath() + QStringLiteral("/data/asset.bin")),
              QByteArrayLiteral("payload-data"));

    EXPECT_FALSE(QFile::exists(harken::hub::HandoffArea::packagePath(transactionId)));
    EXPECT_FALSE(QFile::exists(harken::hub::HandoffArea::manifestPath(transactionId)));
    EXPECT_FALSE(QDir(harken::hub::machineDataDir() + QStringLiteral("/staging/") +
                      transactionId)
                     .exists());
    EXPECT_FALSE(QDir(harken::hub::studioVersionsRoot() + QStringLiteral("/.staging-") +
                      transactionId)
                     .exists());

    const auto index = InstallIndex::snapshot();
    ASSERT_TRUE(index.ok);
    EXPECT_EQ(index.lastReleaseSequence, 7);
    ASSERT_EQ(index.records.size(), 1u);
    EXPECT_EQ(index.records[0].healthState, QStringLiteral("Installed"));
    EXPECT_EQ(index.records[0].installPath, targetPath());

    const QByteArray journal =
        readAll(harken::hub::TransactionJournal::filePath());
    EXPECT_TRUE(journal.contains(QByteArrayLiteral("\"Installed\"")));
}

TEST_F(InstallExecutorTest, RepairRestoresTamperedInstallFromVerifiedCache)
{
    const QString transactionId = placeHandoff(payloadForArchive());
    ASSERT_TRUE(InstallExecutor::run(transactionId, keys.publicKey, kNow).ok);

    QFile damaged(targetPath() + QStringLiteral("/data/asset.bin"));
    ASSERT_TRUE(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
    damaged.write("tampered");
    damaged.close();

    const EnvGuard trustAnchor("HARKEN_HUB_MANIFEST_PUBKEY",
                               QString::fromLatin1(keys.publicKey.toHex()));
    QFile unowned(targetPath() + "/user.txt");
    ASSERT_TRUE(unowned.open(QIODevice::WriteOnly));
    unowned.write("user data");
    unowned.close();
    const auto snapshot = harken::hub::IntegrityChecker::snapshot(targetPath());
    const auto source = harken::hub::RepairExecutor::verifySource("run12.abcd1234", kNow.addDays(90));
    ASSERT_TRUE(source.ok) << source.error.toStdString();
    const auto rejected = harken::hub::RepairExecutor::run("run12.abcd1234", kNow.addDays(90), QString(), snapshot.hash, "changed-manifest");
    EXPECT_EQ(rejected.failureCode, "ReviewChanged");
    EXPECT_EQ(readAll(unowned.fileName()), "user data");
    {
        const EnvGuard userRoot("HARKEN_HUB_USER_ROOT", dir.filePath("cli-user"));
        QProcess cli;
        cli.start(QString::fromUtf8(HARKEN_HUB_CLI_FIXTURE), {"--cli", "versions", "repair", "--build", "run12.abcd1234"});
        ASSERT_TRUE(cli.waitForFinished(15000));
        const auto output = cli.readAllStandardOutput();
        ASSERT_EQ(cli.exitCode(), 4) << output.toStdString();
        const auto plan = QJsonDocument::fromJson(output).object()["plan"].toObject();
        EXPECT_TRUE(plan["changes"].toArray().contains(QJsonObject{{"path", "user.txt"}, {"action", "remove"}}));
        EXPECT_TRUE(plan["changes"].toArray().contains(QJsonObject{{"path", "data/asset.bin"}, {"action", "replace"}}));
        EXPECT_EQ(plan["manifestSha256"].toString(), source.manifestHash);
    }
    const auto repaired = harken::hub::RepairExecutor::run(
        QStringLiteral("run12.abcd1234"), kNow.addDays(90), QString(), snapshot.hash, source.manifestHash);
    ASSERT_TRUE(repaired.ok) << repaired.error.toStdString();
    EXPECT_EQ(readAll(targetPath() + QStringLiteral("/data/asset.bin")),
              QByteArrayLiteral("payload-data"));
    EXPECT_EQ(InstallIndex::snapshot().records.front().healthState,
              QStringLiteral("Installed"));
}

TEST_F(InstallExecutorTest, InterruptedActivationIsRecoveredOrRemainsRepairableAtItsOriginalPath)
{
    ASSERT_TRUE(InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow).ok);
    const auto original = InstallIndex::snapshot().records.front();
    const EnvGuard trustAnchor("HARKEN_HUB_MANIFEST_PUBKEY", QString::fromLatin1(keys.publicKey.toHex()));
    for (const QString& damage : {QStringLiteral("none"), QStringLiteral("recovery-blocked"),
                                  QStringLiteral("missing"), QStringLiteral("tampered")}) {
        SCOPED_TRACE(damage.toStdString());
        QString error;
        ASSERT_TRUE(InstallIndex::setHealthState(original.buildId, QStringLiteral("Installing"), &error));
        const bool recoveryBlocked = damage == QStringLiteral("recovery-blocked");
        if (recoveryBlocked) {
            ASSERT_TRUE(QDir().mkpath(InstallExecutor::lockFilePath()));
        } else if (damage == QStringLiteral("missing")) {
            ASSERT_TRUE(QDir(original.installPath).removeRecursively());
        } else if (damage == QStringLiteral("tampered")) {
            QFile asset(original.installPath + "/data/asset.bin");
            ASSERT_TRUE(asset.open(QIODevice::WriteOnly));
            asset.write("tampered");
        }
        const auto reclaimed = harken::hub::TransactionReclaimer::reclaimAtStartup(kNow);
        EXPECT_EQ(reclaimed.locked, !recoveryBlocked);
        EXPECT_EQ(reclaimed.installRecoveryErrors.isEmpty(), !recoveryBlocked);
        auto index = InstallIndex::snapshot();
        ASSERT_EQ(index.records.size(), 1u);
        EXPECT_EQ(index.records.front().installPath, original.installPath);
        EXPECT_EQ(index.records.front().healthState,
                  recoveryBlocked ? QStringLiteral("Installing")
                      : damage == QStringLiteral("none") ? QStringLiteral("Installed") : QStringLiteral("NeedsRepair"));
        if (recoveryBlocked) {
            EXPECT_TRUE(reclaimed.installRecoveryErrors.first().contains(original.installPath));
            ASSERT_TRUE(QDir().rmdir(InstallExecutor::lockFilePath()));
        }
        const auto retry = InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow);
        EXPECT_FALSE(retry.ok);
        EXPECT_EQ(retry.failureCode, QStringLiteral("TargetConflict"));
        const auto repaired = harken::hub::RepairExecutor::run(original.buildId, kNow);
        ASSERT_TRUE(repaired.ok) << repaired.error.toStdString();
        EXPECT_EQ(readAll(original.installPath + "/data/asset.bin"), "payload-data");
        EXPECT_EQ(harken::hub::VersionScanner::scanInstalled().size(), 1u);
        EXPECT_FALSE(QFileInfo::exists(original.installPath + "-2"));
    }
}

TEST_F(InstallExecutorTest, RepairNeverReplacesAReferencedRunningVersion)
{
    ASSERT_TRUE(InstallExecutor::run(placeHandoff(payloadForArchive()), keys.publicKey, kNow).ok);
    const auto record = InstallIndex::snapshot().records.front();
    const EnvGuard trustAnchor("HARKEN_HUB_MANIFEST_PUBKEY", QString::fromLatin1(keys.publicKey.toHex()));
    QFile asset(record.installPath + "/data/asset.bin");
    ASSERT_TRUE(asset.open(QIODevice::WriteOnly));
    asset.write("original damaged data");
    asset.close();
    for (int startAt : {1, 2}) {
        int probes = 0;
        const QString repairTransactionId = harken::hub::HandoffArea::newTransactionId();
        const auto result = harken::hub::RepairExecutor::run(record.buildId, kNow, [&](const QString& root) {
            EXPECT_EQ(root, record.installPath);
            return ++probes >= startAt ? QStringList{root + '/' + harken::hub::studioBinaryRelativePath()} : QStringList{};
        }, repairTransactionId);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.failureCode, "VersionInUse");
        const QString diagnostic = harken::hub::TransactionDiagnostics::failureMessage(repairTransactionId);
        EXPECT_TRUE(diagnostic.contains(result.error));
        EXPECT_TRUE(diagnostic.contains(QStringLiteral("Close Studio")));
        EXPECT_TRUE(harken::hub::TransactionDiagnostics::failureMessage(harken::hub::HandoffArea::newTransactionId()).isEmpty());
        EXPECT_EQ(readAll(asset.fileName()), "original damaged data");
        EXPECT_TRUE(QDir(harken::hub::studioVersionsRoot()).entryList({".repair-*"},
            QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
    }
    EXPECT_TRUE(harken::hub::RepairExecutor::run(record.buildId, kNow,
        [](const QString&) { return QStringList{}; }).ok);
    EXPECT_EQ(readAll(asset.fileName()), "payload-data");
}

TEST_F(InstallExecutorTest, FailedRepairVerificationRestoresTheOriginalTreeAndKeepsTheMarker)
{
    const QString transactionId = placeHandoff(payloadForArchive());
    ASSERT_TRUE(InstallExecutor::run(transactionId, keys.publicKey, kNow).ok);
    auto record = InstallIndex::snapshot().records.front();
    record.packageManifestHash = QString(64, QLatin1Char('f'));
    QString error;
    ASSERT_TRUE(InstallIndex::commitInstallation(record, 7, &error));
    QFile damaged(targetPath() + QStringLiteral("/data/asset.bin"));
    ASSERT_TRUE(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
    damaged.write("original damaged payload");
    damaged.close();

    const EnvGuard trustAnchor("HARKEN_HUB_MANIFEST_PUBKEY",
                               QString::fromLatin1(keys.publicKey.toHex()));
    const auto repaired = harken::hub::RepairExecutor::run(record.buildId, kNow);
    EXPECT_FALSE(repaired.ok);
    EXPECT_EQ(repaired.failureCode, QStringLiteral("RepairVerificationFailed"));
    EXPECT_EQ(readAll(targetPath() + QStringLiteral("/data/asset.bin")),
              QByteArrayLiteral("original damaged payload"));
    EXPECT_EQ(InstallIndex::snapshot().records.front().healthState,
              QStringLiteral("NeedsRepair"));
    EXPECT_TRUE(QDir(harken::hub::studioVersionsRoot()).entryList(
        {QStringLiteral(".repair-*")}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
}

TEST_F(InstallExecutorTest, TamperedManifestIsRejected)
{
    QJsonObject payload = payloadForArchive();
    const auto envelope =
        signEnvelope(QJsonDocument(payload).toJson(QJsonDocument::Compact),
                     makeKeypair(0x24));
    const auto placement = harken::hub::HandoffArea::place(archivePath, envelope);
    ASSERT_TRUE(placement.ok);

    const auto outcome =
        InstallExecutor::run(placement.transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("ManifestRejected"));
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
    EXPECT_FALSE(
        QFile::exists(harken::hub::HandoffArea::packagePath(placement.transactionId)));
}

TEST_F(InstallExecutorTest, ReplayedSequenceIsRejected)
{
    QString error;
    harken::hub::InstalledVersionRecord existing;
    existing.buildId = QStringLiteral("run99.99999999");
    existing.semanticVersion = QStringLiteral("2.0.0");
    existing.installPath = dir.filePath("versions/existing");
    existing.healthState = QStringLiteral("Installed");
    ASSERT_TRUE(InstallIndex::commitInstallation(existing, 100, &error));

    const QString transactionId = placeHandoff(payloadForArchive());
    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("SequenceReplayed"));
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
}

TEST_F(InstallExecutorTest, ExpiredManifestIsRejected)
{
    QJsonObject payload = payloadForArchive();
    payload[QStringLiteral("expiresAt")] = QStringLiteral("2026-07-23T11:00:00Z");
    const QString transactionId = placeHandoff(payload);

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("ManifestRejected"));
    EXPECT_TRUE(outcome.error.contains(QStringLiteral("expired")));
}

TEST_F(InstallExecutorTest, ExplicitInstallAcceptsOlderSequence)
{
    QString error;
    harken::hub::InstalledVersionRecord existing;
    existing.buildId = QStringLiteral("run99.99999999");
    existing.semanticVersion = QStringLiteral("2.0.0");
    existing.installPath = dir.filePath("versions/existing");
    existing.healthState = QStringLiteral("Installed");
    ASSERT_TRUE(InstallIndex::commitInstallation(existing, 100, &error));

    const QString transactionId = placeHandoff(payloadForArchive());
    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow, true);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    EXPECT_TRUE(QFileInfo::exists(targetPath()));

    const auto index = InstallIndex::snapshot();
    ASSERT_TRUE(index.ok);
    EXPECT_EQ(index.lastReleaseSequence, 100);
}

TEST_F(InstallExecutorTest, ExplicitInstallAcceptsExpiredManifest)
{
    QJsonObject payload = payloadForArchive();
    payload[QStringLiteral("expiresAt")] = QStringLiteral("2026-07-23T11:00:00Z");
    const QString transactionId = placeHandoff(payload);

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow, true);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    EXPECT_TRUE(QFileInfo::exists(targetPath()));
}

TEST_F(InstallExecutorTest, ExplicitInstallStillRejectsBadSignature)
{
    QJsonObject payload = payloadForArchive();
    const auto envelope =
        signEnvelope(QJsonDocument(payload).toJson(QJsonDocument::Compact),
                     makeKeypair(0x24));
    const auto placement = harken::hub::HandoffArea::place(archivePath, envelope);
    ASSERT_TRUE(placement.ok);

    const auto outcome = InstallExecutor::run(placement.transactionId,
                                              keys.publicKey, kNow, true);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("ManifestRejected"));
}

TEST_F(InstallExecutorTest, PackageHashMismatchIsRejected)
{
    QJsonObject payload = payloadForArchive();
    payload[QStringLiteral("sha256")] = QString(64, QLatin1Char('b'));
    const QString transactionId = placeHandoff(payload);

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("PackageRejected"));
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
}

TEST_F(InstallExecutorTest, OccupiedTargetIsPreserved)
{
    ASSERT_TRUE(QDir().mkpath(targetPath()));
    QFile existing(targetPath() + QStringLiteral("/existing.txt"));
    ASSERT_TRUE(existing.open(QIODevice::WriteOnly));
    existing.write("keep");
    existing.close();
    const QString transactionId = placeHandoff(payloadForArchive());

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    EXPECT_NE(outcome.installPath, targetPath());
    EXPECT_EQ(readAll(existing.fileName()), QByteArrayLiteral("keep"));
    ASSERT_EQ(InstallIndex::snapshot().records.size(), 1u);
    EXPECT_EQ(harken::hub::VersionScanner::scanInstalled().size(), 1u);
}

TEST_F(InstallExecutorTest, RegisteredBuildCannotBeInstalledAgainAtANewPath)
{
    auto outcome = InstallExecutor::run(placeHandoff(payloadForArchive()),
                                        keys.publicKey, kNow);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    auto record = InstallIndex::snapshot().records.front();
    for (const bool legacyPath : {false, true}) {
        if (legacyPath) {
            const QString path = QDir(harken::hub::studioVersionsRoot()).filePath(
                record.semanticVersion + QLatin1Char('-') + record.buildId);
            ASSERT_TRUE(QDir().rename(record.installPath, path));
            record.installPath = path;
            QString error;
            ASSERT_TRUE(InstallIndex::commitInstallation(record, 7, &error));
        }
        const QString transactionId = placeHandoff(payloadForArchive());
        outcome = InstallExecutor::run(transactionId, keys.publicKey, kNow, true);
        EXPECT_FALSE(outcome.ok);
        EXPECT_EQ(outcome.failureCode, QStringLiteral("TargetConflict"));
        const auto summaries = harken::hub::TransactionDiagnostics::summarize();
        const auto summary = std::find_if(
            summaries.begin(), summaries.end(), [&transactionId](const auto& item) {
                return item.transactionId == transactionId;
            });
        ASSERT_NE(summary, summaries.end());
        EXPECT_EQ(summary->failureDetail, outcome.error);
        const QString message = harken::hub::TransactionDiagnostics::failureMessage(transactionId);
        EXPECT_TRUE(message.contains(record.installPath));
        EXPECT_TRUE(message.contains(QStringLiteral("TargetConflict")));
        ASSERT_EQ(InstallIndex::snapshot().records.size(), 1u);
        EXPECT_EQ(InstallIndex::snapshot().records.front().installPath, record.installPath);
        EXPECT_EQ(harken::hub::VersionScanner::scanInstalled().size(), 1u);
    }
}

TEST_F(InstallExecutorTest, MissingRegisteredDirectoryIsReservedForRepair)
{
    harken::hub::InstalledVersionRecord existing;
    existing.buildId = QStringLiteral("previous-build");
    existing.semanticVersion = QStringLiteral("1.4.0");
    existing.installPath = targetPath();
    existing.healthState = QStringLiteral("NeedsRepair");
    QString error;
    ASSERT_TRUE(InstallIndex::commitInstallation(existing, 6, &error));
    const auto outcome = InstallExecutor::run(placeHandoff(payloadForArchive()),
                                              keys.publicKey, kNow);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();
    EXPECT_NE(outcome.installPath, existing.installPath);
    EXPECT_FALSE(QFileInfo::exists(existing.installPath));
    EXPECT_EQ(InstallIndex::snapshot().records.size(), 2u);
}

TEST_F(InstallExecutorTest, SameVersionBuildsHaveIndependentInstallAndMaintenancePaths)
{
    const auto first = InstallExecutor::run(placeHandoff(payloadForArchive()),
                                            keys.publicKey, kNow);
    ASSERT_TRUE(first.ok) << first.error.toStdString();
    const QString secondBuild = QStringLiteral("run13.ef567890");
    ASSERT_FALSE(buildPackage(archivePath, secondBuild).isEmpty());
    const auto second = InstallExecutor::run(
        placeHandoff(payloadForArchive(secondBuild)), keys.publicKey, kNow);
    ASSERT_TRUE(second.ok) << second.error.toStdString();
    EXPECT_NE(first.installPath, second.installPath);
    ASSERT_EQ(InstallIndex::snapshot().records.size(), 2u);
    EXPECT_EQ(harken::hub::VersionScanner::scanInstalled().size(), 2u);

    QFile damaged(second.installPath + QStringLiteral("/data/asset.bin"));
    ASSERT_TRUE(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
    damaged.write("tampered");
    damaged.close();
    const EnvGuard trustAnchor("HARKEN_HUB_MANIFEST_PUBKEY",
                               QString::fromLatin1(keys.publicKey.toHex()));
    const auto repaired = harken::hub::RepairExecutor::run(secondBuild, kNow.addDays(90));
    ASSERT_TRUE(repaired.ok) << repaired.error.toStdString();
    EXPECT_EQ(readAll(damaged.fileName()), QByteArrayLiteral("payload-data"));
    const auto removed = harken::hub::UninstallExecutor::run(secondBuild, kNow);
    ASSERT_TRUE(removed.ok) << removed.error.toStdString();
    EXPECT_FALSE(QFileInfo::exists(second.installPath));
    EXPECT_EQ(readAll(first.installPath + QStringLiteral("/data/asset.bin")),
              QByteArrayLiteral("payload-data"));
    ASSERT_EQ(InstallIndex::snapshot().records.size(), 1u);
    EXPECT_EQ(InstallIndex::snapshot().records.front().buildId, first.buildId);
    EXPECT_EQ(harken::hub::VersionScanner::scanInstalled().size(), 1u);
}

TEST_F(InstallExecutorTest, MissingHandoffIsRejected)
{
    const auto transactionId = harken::hub::HandoffArea::newTransactionId();
    const auto outcome = InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("HandoffRejected"));
    EXPECT_EQ(outcome.exitCode(), 2);
    EXPECT_TRUE(harken::hub::TransactionDiagnostics::failureMessage(transactionId).contains(outcome.error));
}

TEST_F(InstallExecutorTest, UnavailableMachineDirectoryReportsWithoutJournal)
{
    QFile blocker(harken::hub::machineDataDir());
    ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
    blocker.close();

    const auto transactionId = harken::hub::HandoffArea::newTransactionId();
    const auto outcome = InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("MachineDataUnavailable"));
    EXPECT_EQ(outcome.exitCode(), harken::hub::kInstallMachineDataUnavailableExitCode);
    EXPECT_FALSE(QFileInfo::exists(harken::hub::TransactionJournal::filePath()));

    const auto message = harken::hub::TransactionDiagnostics::failureMessage(
        transactionId, outcome.exitCode());
    EXPECT_TRUE(message.contains(QStringLiteral("could not create its shared data folder")));
    EXPECT_TRUE(message.contains(harken::hub::machineDataDir()));
    EXPECT_TRUE(message.contains(QStringLiteral("permissions and available disk space")));
}

TEST_F(InstallExecutorTest, InvalidTransactionIdIsRejected)
{
    const auto outcome = InstallExecutor::run(QStringLiteral("../escape"),
                                              keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("InvalidTransaction"));
}

TEST_F(InstallExecutorTest, StaleStagingIsSweptUnderLock)
{
    const QString staleTx(32, QLatin1Char('e'));
    const QString machineStale =
        harken::hub::machineDataDir() + QStringLiteral("/staging/") + staleTx;
    const QString extractStale = harken::hub::studioVersionsRoot() +
                                 QStringLiteral("/.staging-") + staleTx;
    ASSERT_TRUE(QDir().mkpath(machineStale));
    ASSERT_TRUE(QDir().mkpath(extractStale));

    const QString transactionId = placeHandoff(payloadForArchive());
    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    ASSERT_TRUE(outcome.ok) << outcome.error.toStdString();

    EXPECT_FALSE(QDir(machineStale).exists());
    EXPECT_FALSE(QDir(extractStale).exists());
}

TEST_F(InstallExecutorTest, AuthenticodeGateBlocksWhenRequired)
{
    const EnvGuard gate("HARKEN_HUB_REQUIRE_AUTHENTICODE",
                        QStringLiteral("1"));
    const QString transactionId = placeHandoff(payloadForArchive());

    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("BinaryTrustRejected"));
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
    EXPECT_EQ(InstallIndex::snapshot().lastReleaseSequence, 0);
}

TEST_F(InstallExecutorTest, CorruptIndexBlocksInstall)
{
    ASSERT_TRUE(QDir().mkpath(harken::hub::machineDataDir()));
    QFile file(InstallIndex::filePath());
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("not json"));
    file.close();

    const QString transactionId = placeHandoff(payloadForArchive());
    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("IndexCorrupted"));
    EXPECT_FALSE(QFileInfo::exists(targetPath()));
}

TEST_F(InstallExecutorTest, ConcurrentInstallIsRejected)
{
    ASSERT_TRUE(QDir().mkpath(harken::hub::machineDataDir()));
    QLockFile heldLock(harken::hub::machineDataDir() + QStringLiteral("/install.lock"));
    heldLock.setStaleLockTime(0);
    ASSERT_TRUE(heldLock.tryLock(0));

    const QString transactionId = placeHandoff(payloadForArchive());
    const auto outcome =
        InstallExecutor::run(transactionId, keys.publicKey, kNow);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.failureCode, QStringLiteral("InstallBusy"));
    EXPECT_TRUE(
        QFile::exists(harken::hub::HandoffArea::packagePath(transactionId)));
}

TEST_F(InstallExecutorTest, StandalonePackageInstallsAndRepairsWithoutManifestOrSequencePollution)
{
    auto officialPayload = payloadForArchive();
    officialPayload[QStringLiteral("releaseSequence")] = 42;
    const QString officialTx = placeHandoff(officialPayload);
    ASSERT_TRUE(InstallExecutor::run(officialTx, keys.publicKey, kNow).ok);
    ASSERT_EQ(InstallIndex::snapshot().lastReleaseSequence, 42);

    const QString tamperedZip = dir.filePath(QStringLiteral("tampered-standalone.zip"));
    {
        QJsonObject badManifest;
        badManifest[QStringLiteral("product")] = QStringLiteral("HarkenStudio");
        badManifest[QStringLiteral("version")] = QStringLiteral("1.5.0");
        badManifest[QStringLiteral("buildId")] = QStringLiteral("local-zip-bad");
        badManifest[QStringLiteral("channel")] = QStringLiteral("dev");
        badManifest[QStringLiteral("files")] = QJsonArray{
            QJsonObject{{QStringLiteral("path"), harken::hub::studioBinaryRelativePath()},
                        {QStringLiteral("size"), 11},
                        {QStringLiteral("sha256"), QString(64, QLatin1Char('0'))}}};
        ASSERT_TRUE(writeArchive(tamperedZip, {
            {harken::hub::studioBinaryRelativePath().toUtf8(), QByteArrayLiteral("stub-binary")},
            {QByteArrayLiteral("package-manifest.json"),
             QJsonDocument(badManifest).toJson(QJsonDocument::Compact)}}));
    }
    const auto rejectedPrep = harken::hub::InstallRequest::prepareStandalone(tamperedZip);
    EXPECT_FALSE(rejectedPrep.ok);

    const QString standaloneZip = buildPackage(
        dir.filePath(QStringLiteral("standalone-studio.zip")),
        QStringLiteral("standalone.build99"));
    ASSERT_FALSE(standaloneZip.isEmpty());
    const QString replacementZip = buildPackage(
        dir.filePath(QStringLiteral("replacement-studio.zip")),
        QStringLiteral("standalone.swapped"));
    ASSERT_FALSE(replacementZip.isEmpty());

    const QString deletedManifestTx = placeHandoff(
        payloadForArchive(QStringLiteral("signed.missing.manifest")));
    ASSERT_TRUE(QFile::remove(harken::hub::HandoffArea::manifestPath(deletedManifestTx)));
    const auto downgradeAttempt =
        InstallExecutor::run(deletedManifestTx, keys.publicKey, kNow, true);
    EXPECT_FALSE(downgradeAttempt.ok);
    EXPECT_EQ(downgradeAttempt.failureCode, QStringLiteral("HandoffRejected"));
    harken::hub::HandoffArea::discard(deletedManifestTx);

    const auto nonExplicitPrep = harken::hub::InstallRequest::prepareStandalone(standaloneZip);
    ASSERT_TRUE(nonExplicitPrep.ok) << nonExplicitPrep.error.toStdString();
    const auto nonExplicitOutcome = InstallExecutor::run(
        nonExplicitPrep.transactionId, keys.publicKey, kNow, false, {}, {}, {},
        nonExplicitPrep.packageSha256, true);
    EXPECT_FALSE(nonExplicitOutcome.ok);
    EXPECT_EQ(nonExplicitOutcome.failureCode, QStringLiteral("HandoffRejected"));
    harken::hub::HandoffArea::discard(nonExplicitPrep.transactionId);

    const auto missingHashPrep = harken::hub::InstallRequest::prepareStandalone(standaloneZip);
    ASSERT_TRUE(missingHashPrep.ok) << missingHashPrep.error.toStdString();
    const auto missingHashOutcome = InstallExecutor::run(
        missingHashPrep.transactionId, keys.publicKey, kNow, true, {}, {}, {},
        {}, true);
    EXPECT_FALSE(missingHashOutcome.ok);
    EXPECT_EQ(missingHashOutcome.failureCode, QStringLiteral("HandoffRejected"));
    harken::hub::HandoffArea::discard(missingHashPrep.transactionId);

    const auto swappedPrep = harken::hub::InstallRequest::prepareStandalone(standaloneZip);
    ASSERT_TRUE(swappedPrep.ok) << swappedPrep.error.toStdString();
    const QString swappedHandoffPath =
        harken::hub::HandoffArea::packagePath(swappedPrep.transactionId);
    ASSERT_TRUE(QFile::remove(swappedHandoffPath));
    ASSERT_TRUE(QFile::copy(replacementZip, swappedHandoffPath));
    const auto swappedOutcome = InstallExecutor::run(
        swappedPrep.transactionId, keys.publicKey, kNow, true, {}, {}, {},
        swappedPrep.packageSha256, true);
    EXPECT_FALSE(swappedOutcome.ok);
    EXPECT_EQ(swappedOutcome.failureCode, QStringLiteral("ReviewChanged"));
    EXPECT_EQ(InstallIndex::snapshot().records.size(), 1u);

    const auto prep = harken::hub::InstallRequest::prepareStandalone(standaloneZip);
    ASSERT_TRUE(prep.ok) << prep.error.toStdString();
    const auto installOutcome = InstallExecutor::run(
        prep.transactionId, keys.publicKey, kNow, true, {}, {}, {},
        prep.packageSha256, true);
    ASSERT_TRUE(installOutcome.ok) << installOutcome.error.toStdString();

    const auto snapshot = InstallIndex::snapshot();
    ASSERT_TRUE(snapshot.ok);
    EXPECT_EQ(snapshot.lastReleaseSequence, 42);
    const auto recordIt = std::find_if(
        snapshot.records.begin(), snapshot.records.end(),
        [](const auto& item) { return item.buildId == QStringLiteral("standalone.build99"); });
    ASSERT_NE(recordIt, snapshot.records.end());
    EXPECT_TRUE(recordIt->standalonePackage);
    EXPECT_TRUE(harken::hub::IntegrityChecker::quickCheck(
                    recordIt->installPath, recordIt->packageManifestHash)
                    .ok);

    ASSERT_TRUE(QFile::remove(recordIt->installPath + QStringLiteral("/data/asset.bin")));
    EXPECT_FALSE(harken::hub::IntegrityChecker::quickCheck(
                     recordIt->installPath, recordIt->packageManifestHash)
                     .ok);

    const auto source =
        harken::hub::RepairExecutor::verifySource(QStringLiteral("standalone.build99"), kNow);
    ASSERT_TRUE(source.ok) << source.error.toStdString();
    const auto snapshotBeforeRepair =
        harken::hub::IntegrityChecker::snapshot(recordIt->installPath);
    const auto repairOutcome = harken::hub::RepairExecutor::run(
        QStringLiteral("standalone.build99"), kNow,
        harken::hub::HandoffArea::newTransactionId(),
        snapshotBeforeRepair.hash, source.manifestHash);
    ASSERT_TRUE(repairOutcome.ok) << repairOutcome.error.toStdString();
    EXPECT_TRUE(harken::hub::IntegrityChecker::check(
                    recordIt->installPath, recordIt->packageManifestHash)
                    .ok);
}
