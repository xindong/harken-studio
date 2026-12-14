#include "Versions/VersionScanner.h"

#include "Platform/PlatformPaths.h"
#include "Transactions/InstallIndex.h"
#include "Versions/LocalBuildRegistry.h"

#include <QDir>
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>

namespace harken::hub {

namespace {

InstallationIssue fail(InstallationIssue issue, const QString& message, QString* error)
{
    if (error)
        *error = message;
    return issue;
}

QString text(const char* source)
{
    return QCoreApplication::translate("HarkenHub", source);
}

InstallationIssue readJsonObject(const QString& path, QJsonObject& out, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (!QFileInfo::exists(path) && QFileInfo(QFileInfo(path).absolutePath()).isReadable())
            return fail(InstallationIssue::Missing,
                        text("Installation metadata is missing: %1").arg(path), error);
        return fail(InstallationIssue::Unreadable,
                    text("Cannot read %1: %2").arg(path, file.errorString()), error);
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return fail(InstallationIssue::Unreadable,
                    text("Cannot read %1: %2").arg(path, file.errorString()), error);

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return fail(InstallationIssue::InvalidMetadata,
                    text("Invalid installation metadata: %1").arg(path), error);
    out = doc.object();
    return InstallationIssue::None;
}

InstallationIssue readVersion(const QString& path, InstalledVersion* version, QString* error)
{
    if (!QFileInfo(path).isDir())
        return fail(InstallationIssue::Missing,
                    text("Installation directory is missing: %1").arg(path), error);
    QJsonObject manifest;
    auto issue = readJsonObject(QDir(path).filePath(QStringLiteral("package-manifest.json")),
                                manifest, error);
    if (issue != InstallationIssue::None)
        return issue;
    const QString buildId = manifest.value(QStringLiteral("buildId")).toString();
    const QString semanticVersion = manifest.value(QStringLiteral("version")).toString();
    if (manifest.value(QStringLiteral("product")).toString() != QStringLiteral("HarkenStudio")
        || buildId.isEmpty() || semanticVersion.isEmpty())
        return fail(InstallationIssue::InvalidMetadata,
                    text("The package manifest has an invalid Studio identity."), error);
    version->buildId = buildId;
    version->semanticVersion = semanticVersion;
    const QString executable = QDir(path).filePath(studioBinaryRelativePath());
    if (!QFileInfo(executable).isFile())
        return fail(InstallationIssue::Missing,
                    text("Studio executable is missing: %1").arg(executable), error);
    version->directoryName = QFileInfo(path).fileName();
    version->installPath = path;
    version->executablePath = executable;
    version->channel = manifest.value(QStringLiteral("channel")).toString();
    version->releaseSequence = manifest.value(QStringLiteral("releaseSequence")).toInteger();
    return InstallationIssue::None;
}

}

std::vector<InstalledVersion> VersionScanner::scan(const QString& versionsRoot)
{
    std::vector<InstalledVersion> versions;

    const QDir root(versionsRoot);
    if (!root.exists())
        return versions;

    const QStringList entries =
        root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& entry : entries) {
        if (entry.startsWith(QLatin1Char('.')))
            continue;
        InstalledVersion version;
        if (readVersion(root.filePath(entry), &version, nullptr) == InstallationIssue::None)
            versions.push_back(std::move(version));
    }

    return versions;
}

InstallationIssue VersionScanner::inspect(const InstalledVersionRecord& record,
                                          InstalledVersion* version, QString* error)
{
    const QString root = QDir::cleanPath(QFileInfo(studioVersionsRoot()).absoluteFilePath());
    const QFileInfo path(record.installPath);
    if (record.installPath.isEmpty() || QDir::cleanPath(path.absolutePath()) != root
        || path.fileName().startsWith(QLatin1Char('.')))
        return fail(InstallationIssue::IdentityMismatch,
                    text("The registered installation path is outside the versions directory."), error);
    InstalledVersion found;
    const auto issue = readVersion(record.installPath, &found, error);
    if (!found.buildId.isEmpty()
        && (found.buildId != record.buildId || found.semanticVersion != record.semanticVersion))
        return fail(InstallationIssue::IdentityMismatch,
                    text("The installed version identity does not match its installation record."), error);
    if (issue != InstallationIssue::None)
        return issue;
    found.standalonePackage = record.standalonePackage;
    if (version)
        *version = std::move(found);
    return InstallationIssue::None;
}

std::vector<InstalledVersion> VersionScanner::scanInstalled()
{
    const InstallIndexSnapshot index = InstallIndex::snapshot();
    if (!index.ok)
        return {};

    std::vector<InstalledVersion> versions;
    for (const auto& record : index.records) {
        if (record.healthState != QStringLiteral("Installed"))
            continue;
        InstalledVersion version;
        if (inspect(record, &version) == InstallationIssue::None)
            versions.push_back(std::move(version));
    }
    return versions;
}

std::vector<InstalledVersion> VersionScanner::scanLocalBuilds()
{
    std::vector<LocalBuildRecord> records = LocalBuildRegistry::load();
    std::vector<InstalledVersion> versions;
    versions.reserve(records.size());
    for (const auto& record : records) {
        const QFileInfo executable(record.executablePath);
        InstalledVersion version;
        version.directoryName =
            LocalBuildRegistry::stableIdForPath(record.executablePath);
        version.installPath = executable.absolutePath();
        version.executablePath = executable.absoluteFilePath();
        version.buildId = version.directoryName;
        version.runtimeBuildId = record.reportedBuildId;
        version.executableFingerprint = record.executableFingerprint;
        version.semanticVersion = record.semanticVersion;
        version.channel = record.channel;
        version.releaseSequence = record.releaseSequence;
        version.source = VersionSource::LocalBuild;
        const bool exists = executable.exists() && executable.isFile();
        version.available =
            exists && LocalBuildRegistry::metadataMatchesFile(record);
        if (!exists)
            version.availabilityError =
                QStringLiteral("The registered executable no longer exists: %1")
                    .arg(executable.absoluteFilePath());
        else if (!version.available)
            version.availabilityError = record.lastProbeError.isEmpty()
                ? QStringLiteral("This local build changed and is being checked again")
                : record.lastProbeError;
        versions.push_back(std::move(version));
    }
    return versions;
}

std::vector<InstalledVersion> VersionScanner::scanManaged()
{
    std::vector<InstalledVersion> versions = scanInstalled();
    const std::vector<InstalledVersion> local = scanLocalBuilds();
    for (const auto& candidate : local) {
        const QString identity = LocalBuildRegistry::stableIdForPath(candidate.executablePath);
        const bool duplicate = std::any_of(
            versions.begin(), versions.end(), [&identity](const auto& installed) {
                return identity == LocalBuildRegistry::stableIdForPath(installed.executablePath);
            });
        if (!duplicate)
            versions.push_back(candidate);
    }
    return versions;
}

std::vector<InstalledVersion> VersionScanner::scanAvailable()
{
    std::vector<InstalledVersion> versions = scanManaged();
    versions.erase(
        std::remove_if(versions.begin(), versions.end(),
                       [](const InstalledVersion& version) {
                           return !version.available;
                       }),
        versions.end());
    return versions;
}

QHash<QString, QString> VersionScanner::disambiguationSuffixes(
    const std::vector<InstalledVersion>& versions)
{
    QHash<QString, QString> suffixes;
    QHash<QString, std::vector<size_t>> groups;
    for (size_t index = 0; index < versions.size(); ++index) {
        const auto& version = versions[index];
        const QChar kind = version.isLocalBuild()
            ? QLatin1Char('1')
            : (version.isStandalonePackage() ? QLatin1Char('2') : QLatin1Char('0'));
        const QString key = version.semanticVersion + QLatin1Char('\0') + kind;
        groups[key].push_back(index);
    }

    const auto sameSegment = [](const QString& left, const QString& right) {
#ifdef Q_OS_WIN
        return left.compare(right, Qt::CaseInsensitive) == 0;
#else
        return left == right;
#endif
    };
    const auto isGenericOutputSegment = [](const QString& segment) {
        const QString lower = segment.toLower();
        return lower == QStringLiteral("bin") ||
               lower == QStringLiteral("release") ||
               lower == QStringLiteral("debug") ||
               lower == QStringLiteral("relwithdebinfo") ||
               lower == QStringLiteral("minsizerel");
    };
    const auto directorySegments = [](const InstalledVersion& version) {
        QString base = version.isLocalBuild()
            ? QFileInfo(version.executablePath).absolutePath()
            : version.installPath;
        QString clean = QDir::cleanPath(QDir::fromNativeSeparators(base));
        if (version.isLocalBuild() &&
            clean.endsWith(QStringLiteral(".app/Contents/MacOS"), Qt::CaseInsensitive)) {
            clean.chop(QStringLiteral("/Contents/MacOS").size());
        }
        QStringList parts = clean.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.isEmpty() && !clean.isEmpty())
            parts.append(clean);
        return parts;
    };

    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const auto& indices = it.value();
        if (indices.size() == 1) {
            const auto& single = versions[indices.front()];
            const QString label = single.isLocalBuild()
                ? text(" (Standalone)")
                : (single.isStandalonePackage() ? text(" (Local Package)") : QString());
            suffixes.insert(single.buildId, label);
            continue;
        }

        std::vector<QStringList> partsList;
        partsList.reserve(indices.size());
        for (size_t index : indices)
            partsList.push_back(directorySegments(versions[index]));

        while (true) {
            bool canTrimCommonTail = !partsList.empty() && partsList.front().size() > 1;
            if (canTrimCommonTail) {
                const QString candidate = partsList.front().back();
                for (size_t i = 1; i < partsList.size(); ++i) {
                    if (partsList[i].size() <= 1 || !sameSegment(partsList[i].back(), candidate)) {
                        canTrimCommonTail = false;
                        break;
                    }
                }
            }
            if (!canTrimCommonTail)
                break;
            for (auto& parts : partsList)
                parts.removeLast();
        }

        std::vector<QStringList> trimmedGeneric = partsList;
        for (auto& parts : trimmedGeneric) {
            while (parts.size() > 1 && isGenericOutputSegment(parts.back()))
                parts.removeLast();
        }
        auto distinctCount = [&sameSegment](const std::vector<QStringList>& lists) {
            int count = 0;
            for (size_t i = 0; i < lists.size(); ++i) {
                bool seen = false;
                for (size_t j = 0; j < i; ++j) {
                    if (lists[i].size() == lists[j].size()) {
                        bool equal = true;
                        for (qsizetype k = 0; k < lists[i].size(); ++k) {
                            if (!sameSegment(lists[i][k], lists[j][k])) {
                                equal = false;
                                break;
                            }
                        }
                        if (equal) {
                            seen = true;
                            break;
                        }
                    }
                }
                if (!seen)
                    ++count;
            }
            return count;
        };
        if (distinctCount(trimmedGeneric) == distinctCount(partsList))
            partsList = std::move(trimmedGeneric);

        qsizetype maxDepth = 1;
        for (const auto& parts : partsList)
            maxDepth = std::max(maxDepth, parts.size());

        const int targetDistinct = distinctCount(partsList);
        qsizetype chosenDepth = maxDepth;
        for (qsizetype depth = 1; depth <= maxDepth; ++depth) {
            std::vector<QStringList> tails;
            tails.reserve(partsList.size());
            for (const auto& parts : partsList)
                tails.push_back(parts.mid(std::max<qsizetype>(0, parts.size() - depth)));
            if (distinctCount(tails) == targetDistinct) {
                chosenDepth = depth;
                break;
            }
        }

        QHash<QString, int> tagCounts;
        QHash<QString, int> launchIdCounts;
        QVector<QString> tags;
        tags.reserve(static_cast<qsizetype>(indices.size()));
        for (size_t pos = 0; pos < indices.size(); ++pos) {
            const auto& parts = partsList[pos];
            const QString tag = parts.mid(std::max<qsizetype>(0, parts.size() - chosenDepth))
                                    .join(QLatin1Char('/'));
            tags.push_back(tag);
#ifdef Q_OS_WIN
            ++tagCounts[tag.toLower()];
#else
            ++tagCounts[tag];
#endif
            ++launchIdCounts[versions[indices[pos]].launchBuildId()];
        }

        for (size_t pos = 0; pos < indices.size(); ++pos) {
            const auto& version = versions[indices[pos]];
            QString tag = tags[static_cast<qsizetype>(pos)];
#ifdef Q_OS_WIN
            const bool duplicateTag = tagCounts.value(tag.toLower()) > 1;
#else
            const bool duplicateTag = tagCounts.value(tag) > 1;
#endif
            if (tag.isEmpty() || duplicateTag) {
                const QString launchId = version.launchBuildId();
                tag = (!launchId.isEmpty() && launchIdCounts.value(launchId) == 1)
                    ? launchId
                    : version.buildId;
            }
            suffixes.insert(
                version.buildId,
                version.isLocalBuild()
                    ? text(" (Standalone, %1)").arg(tag)
                    : (version.isStandalonePackage()
                           ? text(" (Local Package, %1)").arg(tag)
                           : text(" (%1)").arg(tag)));
        }
    }
    return suffixes;
}

}
