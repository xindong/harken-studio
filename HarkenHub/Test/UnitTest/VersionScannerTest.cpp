#include "Versions/VersionScanner.h"
#include "Support/StudioProtocolTestUtils.h"

#include "Platform/PlatformPaths.h"
#include "Transactions/InstallIndex.h"
#include "Versions/LocalBuildRegistry.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

using harken::hub::VersionScanner;

namespace {

class EnvGuard
{
public:
    EnvGuard(const char* name, const QString& value) : name_(name)
    {
        qputenv(name, value.toUtf8());
    }
    ~EnvGuard() { qunsetenv(name_); }

private:
    const char* name_;
};

bool writeJson(const QString& path, const QJsonObject& object)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(object).toJson());
    file.close();
    return true;
}

bool makeVersionDir(const QString& root, const QString& directoryName,
                    const QString& buildId, const QString& version,
                    bool withManifest = true, bool withCapabilities = true,
                    bool withBinary = true)
{
    const QString installPath = root + QStringLiteral("/") + directoryName;
    if (!QDir().mkpath(installPath))
        return false;

    if (withManifest) {
        QJsonObject manifest;
        manifest[QStringLiteral("product")] = QStringLiteral("HarkenStudio");
        manifest[QStringLiteral("buildId")] = buildId;
        manifest[QStringLiteral("version")] = version;
        manifest[QStringLiteral("channel")] = QStringLiteral("stable");
        manifest[QStringLiteral("releaseSequence")] = 12;
        if (!writeJson(installPath + QStringLiteral("/package-manifest.json"), manifest))
            return false;
    }

    if (withCapabilities) {
        const auto capabilities = HarkenHubTest::studioCapabilities(buildId, version);
        if (!writeJson(installPath + QStringLiteral("/capabilities.json"), capabilities))
            return false;
    }

    if (withBinary) {
        const QString binaryPath =
            installPath + QStringLiteral("/") + harken::hub::studioBinaryRelativePath();
        if (!QDir().mkpath(QFileInfo(binaryPath).absolutePath()))
            return false;
        QFile binary(binaryPath);
        if (!binary.open(QIODevice::WriteOnly))
            return false;
        binary.write("stub");
        binary.close();
    }

    return true;
}

}

TEST(VersionScanner, FindsCompleteVersionDirectory)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(makeVersionDir(dir.path(), QStringLiteral("1.4.0-run12.abcd1234"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0")));

    const auto versions = VersionScanner::scan(dir.path());
    ASSERT_EQ(versions.size(), 1u);
    EXPECT_EQ(versions[0].directoryName, QStringLiteral("1.4.0-run12.abcd1234"));
    EXPECT_EQ(versions[0].buildId, QStringLiteral("run12.abcd1234"));
    EXPECT_EQ(versions[0].semanticVersion, QStringLiteral("1.4.0"));
    EXPECT_EQ(versions[0].channel, QStringLiteral("stable"));
    EXPECT_EQ(versions[0].executablePath,
              QDir(versions[0].installPath)
                  .filePath(harken::hub::studioBinaryRelativePath()));
    EXPECT_EQ(versions[0].releaseSequence, 12);
}

TEST(VersionScanner, KeepsLegacyInstalledVersionsAvailable)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString directoryName = QStringLiteral("0.1.19-dev-legacy");
    ASSERT_TRUE(makeVersionDir(dir.path(), directoryName,
                               QStringLiteral("legacy.aaaa1111"),
                               QStringLiteral("0.1.19-dev")));

    const QJsonObject legacyCapabilities{
        {QStringLiteral("readableSchemaMin"), 1},
        {QStringLiteral("readableSchemaMax"), 2},
        {QStringLiteral("writableSchema"), 2},
    };
    ASSERT_TRUE(writeJson(dir.path() + QStringLiteral("/") + directoryName +
                              QStringLiteral("/capabilities.json"),
                          legacyCapabilities));

    const auto versions = VersionScanner::scan(dir.path());
    ASSERT_EQ(versions.size(), 1u);
    EXPECT_TRUE(versions.front().available);
}

TEST(VersionScanner, SkipsDirectoryWithoutManifest)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(makeVersionDir(dir.path(), QStringLiteral("1.4.0-run12.abcd1234"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0"), false));

    EXPECT_TRUE(VersionScanner::scan(dir.path()).empty());
}

TEST(VersionScanner, AcceptsDirectoryWithoutTheRetiredCapabilitiesFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(makeVersionDir(dir.path(), QStringLiteral("1.4.0-run12.abcd1234"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0"), true, false));

    EXPECT_EQ(VersionScanner::scan(dir.path()).size(), 1u);
}

TEST(VersionScanner, SkipsDirectoryWithoutBinary)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(makeVersionDir(dir.path(), QStringLiteral("1.4.0-run12.abcd1234"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0"), true, true, false));

    EXPECT_TRUE(VersionScanner::scan(dir.path()).empty());
}

TEST(VersionScanner, SkipsTransientDotPrefixedDirectories)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(makeVersionDir(dir.path(),
                               QStringLiteral(".staging-0123456789abcdef0123456789abcdef"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0")));
    ASSERT_TRUE(makeVersionDir(dir.path(),
                               QStringLiteral(".uninstall-0123456789abcdef0123456789abcdef"),
                               QStringLiteral("run13.bcde2345"),
                               QStringLiteral("1.5.0")));
    ASSERT_TRUE(makeVersionDir(dir.path(), QStringLiteral("1.6.0-run14.cdef3456"),
                               QStringLiteral("run14.cdef3456"),
                               QStringLiteral("1.6.0")));

    const auto versions = VersionScanner::scan(dir.path());
    ASSERT_EQ(versions.size(), 1u);
    EXPECT_EQ(versions[0].buildId, QStringLiteral("run14.cdef3456"));
}

TEST(VersionScanner, MissingRootYieldsEmpty)
{
    EXPECT_TRUE(VersionScanner::scan(QStringLiteral("Z:/no/such/root")).empty());
}

TEST(VersionScanner, InstalledScanUsesIndexAsSourceOfTruth)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const EnvGuard machine("HARKEN_HUB_MACHINE_ROOT",
                           dir.filePath(QStringLiteral("machine")));
    const EnvGuard versions("HARKEN_HUB_VERSIONS_ROOT",
                            dir.filePath(QStringLiteral("versions")));
    ASSERT_TRUE(makeVersionDir(harken::hub::studioVersionsRoot(),
                               QStringLiteral("1.4.0-run12.abcd1234"),
                               QStringLiteral("run12.abcd1234"),
                               QStringLiteral("1.4.0")));
    ASSERT_TRUE(makeVersionDir(harken::hub::studioVersionsRoot(),
                               QStringLiteral("9.9.9-unknown"),
                               QStringLiteral("unknown"),
                               QStringLiteral("9.9.9")));

    harken::hub::InstalledVersionRecord record;
    record.buildId = QStringLiteral("run12.abcd1234");
    record.semanticVersion = QStringLiteral("1.4.0");
    record.channel = QStringLiteral("stable");
    record.installPath = harken::hub::studioVersionsRoot() +
                         QStringLiteral("/1.4.0-run12.abcd1234");
    record.healthState = QStringLiteral("Installed");
    QString error;
    ASSERT_TRUE(harken::hub::InstallIndex::commitInstallation(record, 7, &error))
        << error.toStdString();

    const auto installed = VersionScanner::scanInstalled();
    ASSERT_EQ(installed.size(), 1u);
    EXPECT_EQ(installed.front().buildId, QStringLiteral("run12.abcd1234"));
}

TEST(VersionScanner, InspectionDistinguishesMissingInvalidUnreadableAndMismatchedMetadata)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const EnvGuard root("HARKEN_HUB_VERSIONS_ROOT", dir.path());
    harken::hub::InstalledVersionRecord record;
    record.buildId = "registered-build";
    record.semanticVersion = "0.1.20-dev";
    record.installPath = dir.filePath("installed");
    QString error;
    EXPECT_EQ(VersionScanner::inspect(record, nullptr, &error), harken::hub::InstallationIssue::Missing);
    EXPECT_TRUE(error.contains("directory"));
    ASSERT_TRUE(makeVersionDir(dir.path(), "installed", "other-build", record.semanticVersion,
                               true, true, false));
    EXPECT_EQ(VersionScanner::inspect(record, nullptr, &error), harken::hub::InstallationIssue::IdentityMismatch);
    EXPECT_TRUE(error.contains("identity"));
    record.buildId = "other-build";
    EXPECT_EQ(VersionScanner::inspect(record, nullptr, &error), harken::hub::InstallationIssue::Missing);
    EXPECT_TRUE(error.contains("executable"));
    const auto manifest = record.installPath + "/package-manifest.json";
    ASSERT_TRUE(writeJson(manifest, {}));
    EXPECT_EQ(VersionScanner::inspect(record, nullptr, &error), harken::hub::InstallationIssue::InvalidMetadata);
    ASSERT_TRUE(QFile::remove(manifest));
    ASSERT_TRUE(QDir().mkpath(manifest));
    EXPECT_EQ(VersionScanner::inspect(record, nullptr, &error), harken::hub::InstallationIssue::Unreadable);
    EXPECT_TRUE(error.contains("Cannot read"));
}

TEST(VersionScanner, KeepsDistinctMissingLocalBuildsVisibleAndRemovable)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const EnvGuard user("HARKEN_HUB_USER_ROOT", dir.filePath("user"));
    const EnvGuard machine("HARKEN_HUB_MACHINE_ROOT", dir.filePath("machine"));
    const EnvGuard root("HARKEN_HUB_VERSIONS_ROOT", dir.filePath("versions"));
    harken::hub::LocalBuildRecord first;
    first.executablePath = dir.filePath("first/HarkenStudio.exe");
    first.reportedBuildId = "first-build";
    first.semanticVersion = "1.4.0";
    auto second = first;
    second.executablePath = dir.filePath("second/HarkenStudio.exe");
    second.reportedBuildId = "second-build";
    QString error;
    ASSERT_TRUE(harken::hub::LocalBuildRegistry::upsert(first, &error));
    ASSERT_TRUE(harken::hub::LocalBuildRegistry::upsert(second, &error));

    const auto versions = VersionScanner::scanManaged();
    ASSERT_EQ(versions.size(), 2u);
    EXPECT_FALSE(versions[0].available);
    EXPECT_FALSE(versions[1].available);
    EXPECT_NE(versions[0].buildId, versions[1].buildId);
    EXPECT_TRUE(VersionScanner::scanAvailable().empty());
    ASSERT_TRUE(harken::hub::LocalBuildRegistry::remove(first.executablePath, &error));
    const auto remaining = VersionScanner::scanManaged();
    ASSERT_EQ(remaining.size(), 1u);
    EXPECT_EQ(remaining.front().executablePath, second.executablePath);
}

TEST(VersionScanner, DeduplicatesTheSameExecutableButKeepsSeparateCopies)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const EnvGuard user("HARKEN_HUB_USER_ROOT", dir.filePath("user"));
    const EnvGuard machine("HARKEN_HUB_MACHINE_ROOT", dir.filePath("machine"));
    const EnvGuard root("HARKEN_HUB_VERSIONS_ROOT", dir.filePath("versions"));
    ASSERT_TRUE(makeVersionDir(harken::hub::studioVersionsRoot(), "installed", "shared-build", "1.4.0"));
    ASSERT_TRUE(makeVersionDir(dir.path(), "local", "shared-build", "1.4.0"));
    harken::hub::InstalledVersionRecord installed;
    installed.buildId = "shared-build";
    installed.semanticVersion = "1.4.0";
    installed.installPath = QDir(harken::hub::studioVersionsRoot()).filePath("installed");
    installed.healthState = "Installed";
    QString error;
    ASSERT_TRUE(harken::hub::InstallIndex::commitInstallation(installed, 7, &error));
    harken::hub::LocalBuildRecord local;
    local.executablePath = QDir(installed.installPath).filePath(harken::hub::studioBinaryRelativePath());
    local.reportedBuildId = installed.buildId;
    local.semanticVersion = installed.semanticVersion;
    ASSERT_TRUE(harken::hub::LocalBuildRegistry::upsert(local, &error));
    const auto sameFile = VersionScanner::scanManaged();
    ASSERT_EQ(sameFile.size(), 1u);
    EXPECT_FALSE(sameFile.front().isLocalBuild());

    local.executablePath = QDir(dir.filePath("local")).filePath(harken::hub::studioBinaryRelativePath());
    ASSERT_TRUE(harken::hub::LocalBuildRegistry::upsert(local, &error));
    const auto copies = VersionScanner::scanManaged();
    ASSERT_EQ(copies.size(), 2u);
    EXPECT_EQ(copies[0].expectedBuildId(), copies[1].expectedBuildId());
    EXPECT_NE(copies[0].executablePath, copies[1].executablePath);
}

TEST(VersionScanner, DisambiguationSuffixesKeepIdenticalSemanticVersionsDistinct)
{
    harken::hub::InstalledVersion official;
    official.buildId = "official-0101";
    official.semanticVersion = "0.10.1";
    official.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.10.1-stable-windows-x64";
    official.executablePath = official.installPath + "/HarkenStudio.exe";

    harken::hub::InstalledVersion localA;
    localA.buildId = "local-user-aaaa";
    localA.runtimeBuildId = "local-build-a";
    localA.semanticVersion = "0.10.1";
    localA.installPath = "D:/Work/build-nc/bin/Release";
    localA.executablePath = localA.installPath + "/HarkenStudio.exe";
    localA.source = harken::hub::VersionSource::LocalBuild;

    harken::hub::InstalledVersion localB = localA;
    localB.buildId = "local-user-bbbb";
    localB.runtimeBuildId = "local-build-b";
    localB.installPath = "D:/Work/build-dev/bin/Release";
    localB.executablePath = localB.installPath + "/HarkenStudio.exe";

    harken::hub::InstalledVersion singleLocal = localA;
    singleLocal.buildId = "local-user-cccc";
    singleLocal.semanticVersion = "0.9.5";
    singleLocal.installPath = "D:/Work/solo/bin/Release";
    singleLocal.executablePath = singleLocal.installPath + "/HarkenStudio.exe";

    harken::hub::InstalledVersion managedDev1 = official;
    managedDev1.buildId = "dev-1";
    managedDev1.semanticVersion = "0.9.0";
    managedDev1.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.9.0-dev-windows-x64";
    managedDev1.executablePath = managedDev1.installPath + "/HarkenStudio.exe";

    harken::hub::InstalledVersion managedDev2 = managedDev1;
    managedDev2.buildId = "dev-2";
    managedDev2.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.9.0-dev-windows-x64-2";
    managedDev2.executablePath = managedDev2.installPath + "/HarkenStudio.exe";

    harken::hub::InstalledVersion localPkg0101 = official;
    localPkg0101.buildId = "local-pkg-0101";
    localPkg0101.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.10.1-dev-windows-x64";
    localPkg0101.executablePath = localPkg0101.installPath + "/HarkenStudio.exe";
    localPkg0101.standalonePackage = true;

    harken::hub::InstalledVersion localPkg090A = managedDev1;
    localPkg090A.buildId = "local-pkg-090-a";
    localPkg090A.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.9.0-local-a";
    localPkg090A.executablePath = localPkg090A.installPath + "/HarkenStudio.exe";
    localPkg090A.standalonePackage = true;

    harken::hub::InstalledVersion localPkg090B = localPkg090A;
    localPkg090B.buildId = "local-pkg-090-b";
    localPkg090B.installPath = "C:/Program Files/HarkenSound/HarkenStudio/Versions/0.9.0-local-b";
    localPkg090B.executablePath = localPkg090B.installPath + "/HarkenStudio.exe";

    const auto suffixes = VersionScanner::disambiguationSuffixes(
        {official, localPkg0101, localA, localB, singleLocal, managedDev1, managedDev2, localPkg090A, localPkg090B});
    EXPECT_TRUE(suffixes.value(official.buildId).isEmpty());
    EXPECT_EQ(suffixes.value(localPkg0101.buildId), QStringLiteral(" (Local Package)"));
    EXPECT_EQ(suffixes.value(singleLocal.buildId), QStringLiteral(" (Standalone)"));
    EXPECT_EQ(suffixes.value(localA.buildId), QStringLiteral(" (Standalone, build-nc)"));
    EXPECT_EQ(suffixes.value(localB.buildId), QStringLiteral(" (Standalone, build-dev)"));
    EXPECT_EQ(suffixes.value(localPkg090A.buildId), QStringLiteral(" (Local Package, 0.9.0-local-a)"));
    EXPECT_EQ(suffixes.value(localPkg090B.buildId), QStringLiteral(" (Local Package, 0.9.0-local-b)"));
    EXPECT_NE(suffixes.value(managedDev1.buildId), suffixes.value(managedDev2.buildId));
    EXPECT_FALSE(suffixes.value(managedDev1.buildId).isEmpty());
    EXPECT_FALSE(suffixes.value(managedDev2.buildId).isEmpty());

    harken::hub::InstalledVersion macBundleA;
    macBundleA.buildId = "local-user-mac1";
    macBundleA.runtimeBuildId = "shared-mac-build";
    macBundleA.semanticVersion = "0.10.1";
    macBundleA.installPath = "/Applications/StudioA.app/Contents/MacOS";
    macBundleA.executablePath = macBundleA.installPath + "/HarkenStudio";
    macBundleA.source = harken::hub::VersionSource::LocalBuild;

    harken::hub::InstalledVersion macBundleB = macBundleA;
    macBundleB.buildId = "local-user-mac2";
    macBundleB.installPath = "/Applications/StudioB.app/Contents/MacOS";
    macBundleB.executablePath = macBundleB.installPath + "/HarkenStudio";

    const auto macSuffixes = VersionScanner::disambiguationSuffixes({macBundleA, macBundleB});
    EXPECT_EQ(macSuffixes.value(macBundleA.buildId), QStringLiteral(" (Standalone, StudioA.app)"));
    EXPECT_EQ(macSuffixes.value(macBundleB.buildId), QStringLiteral(" (Standalone, StudioB.app)"));

    harken::hub::InstalledVersion emptyPathA = macBundleA;
    emptyPathA.buildId = "local-user-fallback1";
    emptyPathA.installPath.clear();
    emptyPathA.executablePath.clear();

    harken::hub::InstalledVersion emptyPathB = emptyPathA;
    emptyPathB.buildId = "local-user-fallback2";

    const auto fallbackSuffixes = VersionScanner::disambiguationSuffixes({emptyPathA, emptyPathB});
    EXPECT_EQ(fallbackSuffixes.value(emptyPathA.buildId), QStringLiteral(" (Standalone, local-user-fallback1)"));
    EXPECT_EQ(fallbackSuffixes.value(emptyPathB.buildId), QStringLiteral(" (Standalone, local-user-fallback2)"));
}
