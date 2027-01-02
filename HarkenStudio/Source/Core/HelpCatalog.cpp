
#include "HelpCatalog.h"

#include "AppSettings.h"
#include "ComponentCatalog.h"
#include "ItemTypeCatalog.h"

#include <QDebug>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>

#include <utility>

namespace harken::studio {
namespace HelpCatalog {

namespace {

constexpr int kSchemaVersion = 1;

const QString kTypePrefix = QStringLiteral("types.");
const QString kFieldPrefix = QStringLiteral("fields.");
const QString kPanelPrefix = QStringLiteral("panels.");
const QString kOwnerlessField = QStringLiteral("item");

void loadSection(const QJsonObject& root,
                 const QString& section,
                 const QString& prefix,
                 QHash<QString, HelpEntry>& out)
{
    const QJsonObject entries = root.value(section).toObject();
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it)
    {
        const QJsonObject entry = it.value().toObject();
        HelpEntry loaded{entry.value(QStringLiteral("title")).toString(),
                         entry.value(QStringLiteral("body")).toString(),
                         {}};
        const QJsonObject byType = entry.value(QStringLiteral("byType")).toObject();
        for (auto type = byType.constBegin(); type != byType.constEnd(); ++type)
            loaded.byType.insert(type.key(), type.value().toString());
        out.insert(prefix + it.key(), std::move(loaded));
    }
}

struct Catalog
{
    QHash<QString, HelpEntry> entries;
    Changelog changelog;
    QMap<int, QStringList> upgrades;
};

Catalog loadCatalog(const QString& language)
{
    Catalog catalog;

    const QString path = QStringLiteral(":/Resources/help/help.%1.json").arg(language);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        qWarning() << "HelpCatalog:" << path << "is missing from the resource bundle";
        return catalog;
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError)
    {
        qWarning() << "HelpCatalog:" << path << "is malformed:" << error.errorString();
        return catalog;
    }

    const QJsonObject root = document.object();
    const int schema = root.value(QStringLiteral("schema")).toInt();
    if (schema != kSchemaVersion)
    {
        qWarning() << "HelpCatalog: unsupported schema" << schema
                   << "- expected" << kSchemaVersion;
        return catalog;
    }

    loadSection(root, QStringLiteral("types"), kTypePrefix, catalog.entries);
    loadSection(root, QStringLiteral("fields"), kFieldPrefix, catalog.entries);
    loadSection(root, QStringLiteral("panels"), kPanelPrefix, catalog.entries);

    const QJsonObject changelog = root.value(QStringLiteral("changelog")).toObject();
    catalog.changelog = {changelog.value(QStringLiteral("version")).toString(),
                         changelog.value(QStringLiteral("body")).toString(),
                         QUrl(changelog.value(QStringLiteral("link")).toString())};
    const QJsonObject upgrades = root.value(QStringLiteral("upgrades")).toObject();
    for (auto it = upgrades.constBegin(); it != upgrades.constEnd(); ++it)
    {
        bool published = false;
        const int schema = it.key().toInt(&published);
        if (published)
            catalog.upgrades.insert(schema, it.value().toString().split(
                QLatin1Char('\n'), Qt::SkipEmptyParts));
    }
    return catalog;
}

const Catalog& catalog()
{
    static Catalog loaded;
    static QString loadedLanguage;

    const QString language = AppSettings::instance().language();
    if (language != loadedLanguage)
    {
        loaded = loadCatalog(language);
        if (loaded.entries.isEmpty() && language != QStringLiteral("en"))
            loaded = loadCatalog(QStringLiteral("en"));
        loadedLanguage = language;
    }
    return loaded;
}

}

QString keyFor(const ContextTopic& topic)
{
    switch (topic.kind)
    {
        case ContextTopicKind::Folder:
            return kTypePrefix + QStringLiteral("Folder");
        case ContextTopicKind::Object:
            return kTypePrefix + ItemTypeCatalog::canonicalName(topic.objectType);
        case ContextTopicKind::Field:
            return kFieldPrefix
                   + (topic.ownerComponent
                          ? ComponentCatalog::componentName(*topic.ownerComponent)
                          : kOwnerlessField)
                   + QStringLiteral(".") + topic.field;
        case ContextTopicKind::Panel:
            return kPanelPrefix + topic.panelKey;
        case ContextTopicKind::None:
            break;
    }
    return {};
}

const HelpEntry* entryFor(const ContextTopic& topic)
{
    const QString key = keyFor(topic);
    if (key.isEmpty())
    {
        return nullptr;
    }

    const QHash<QString, HelpEntry>& entries = catalog().entries;
    const auto it = entries.constFind(key);
    return it == entries.constEnd() ? nullptr : &it.value();
}

QString bodyFor(const ContextTopic& topic)
{
    const HelpEntry* entry = entryFor(topic);
    if (!entry)
    {
        return {};
    }

    QString body = entry->body;
    const auto it = entry->byType.constFind(ItemTypeCatalog::canonicalName(topic.objectType));
    if (it != entry->byType.constEnd() && !it.value().isEmpty())
        body += QStringLiteral("\n\n") + it.value();
    for (const QString& argument : topic.helpArguments)
        body = body.arg(argument);
    return body;
}

Changelog changelog()
{
    return catalog().changelog;
}

QStringList upgradeNotices(int fromSchema, int toSchema)
{
    QStringList notices;
    const QMap<int, QStringList>& upgrades = catalog().upgrades;
    for (auto it = upgrades.upperBound(fromSchema); it != upgrades.constEnd() && it.key() <= toSchema; ++it)
        notices += it.value();
    return notices;
}

}
}
