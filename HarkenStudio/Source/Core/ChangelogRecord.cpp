#include "ChangelogRecord.h"

#include <QSettings>
#include <QVersionNumber>

namespace harken::studio::ChangelogRecord {

namespace {

const QString kSeenVersionKey = QStringLiteral("Changelog/SeenVersion");

QSettings settings()
{
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("HarkenSound"), QStringLiteral("HarkenStudio"));
}

}

bool isUnseen(const QString& version)
{
    // Unreleased changelogs carry no version number and are never announced.
    const QVersionNumber candidate = QVersionNumber::fromString(version);
    return !candidate.isNull()
        && candidate > QVersionNumber::fromString(settings().value(kSeenVersionKey).toString());
}

void markSeen(const QString& version)
{
    if (isUnseen(version))
        settings().setValue(kSeenVersionKey, version);
}

}
