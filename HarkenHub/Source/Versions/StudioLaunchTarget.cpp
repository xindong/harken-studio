#include "Versions/StudioLaunchTarget.h"

#include <QSettings>
#include <QVersionNumber>

#include <tuple>

namespace harken::hub {

namespace {

QString pinnedBuildIdKey()
{
    return QStringLiteral("launchStudioBuildId");
}

}

const InstalledVersion* StudioLaunchTarget::pick(
    const std::vector<InstalledVersion>& versions,
    const QString& pinnedBuildId,
    const QSet<QString>& excludedBuildIds)
{
    if (!pinnedBuildId.isEmpty() &&
        !excludedBuildIds.contains(pinnedBuildId)) {
        for (const auto& version : versions) {
            if (version.buildId == pinnedBuildId)
                return &version;
        }
    }

    const auto rank = [](const InstalledVersion& version) {
        const bool released = !version.semanticVersion.contains(QLatin1Char('-'));
        return std::make_tuple(released,
                               QVersionNumber::fromString(version.semanticVersion),
                               version.buildId);
    };
    const InstalledVersion* best = nullptr;
    for (const auto& version : versions) {
        if (excludedBuildIds.contains(version.buildId))
            continue;
        if (!best || rank(*best) < rank(version))
            best = &version;
    }
    return best;
}

QString StudioLaunchTarget::pinnedBuildId()
{
    return QSettings().value(pinnedBuildIdKey()).toString();
}

void StudioLaunchTarget::setPinnedBuildId(const QString& buildId)
{
    QSettings settings;
    if (buildId.isEmpty())
        settings.remove(pinnedBuildIdKey());
    else
        settings.setValue(pinnedBuildIdKey(), buildId);
}

}
