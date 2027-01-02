
#pragma once

#include "ContextInfo.h"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace harken::studio {

struct HelpEntry
{
    QString title;
    QString body;
    QHash<QString, QString> byType;
};

struct Changelog
{
    QString version;
    QString body;
    QUrl link;

    bool isReleased() const { return version != QStringLiteral("current"); }
};

namespace HelpCatalog {

QString keyFor(const ContextTopic& topic);
const HelpEntry* entryFor(const ContextTopic& topic);
QString bodyFor(const ContextTopic& topic);

Changelog changelog();

// What an upgrade between two project generations does to the user's settings, oldest first.
QStringList upgradeNotices(int fromSchema, int toSchema);

}

}
