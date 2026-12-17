
#include "IntegrityScanner.h"
#include "SoundSourceSemantics.h"

#include "AssetPipeline/AssetTypes.h"
#include "AssetPipeline/PathUtils.h"
#include "BusRouteGraph.h"
#include "ProjectTypes.h"
#include "Components/VAudio.h"
#include "Components/VMixNode.h"
#include "Components/VBus.h"
#include "Components/VAction.h"
#include "Components/VSound.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <unordered_set>

namespace harken::studio {

namespace {

struct LookupTables
{
    QSet<QUuid>                                 allGuids;
    QSet<QUuid>                                 busGuids;
    std::unordered_set<uint32_t>                sourceIDs;
    std::vector<const ProjectItem*>             buses;
};

void collectIdsRecursive(const ProjectItem* item, LookupTables& tbl)
{
    if (!item) return;
    if (!item->guid().isNull()) {
        tbl.allGuids.insert(item->guid());
        if (item->comp<VBus>()) {
            tbl.busGuids.insert(item->guid());
            tbl.buses.push_back(item);
        }
    }
    for (const auto& child : item->children()) {
        collectIdsRecursive(child.get(), tbl);
    }
}

LookupTables buildLookups(const ProjectData& project, const QList<AssetInfo>& assets)
{
    LookupTables tbl;
    for (const auto* binding : project.allFileBindings()) {
        if (binding && binding->rootItem) collectIdsRecursive(binding->rootItem.get(), tbl);
    }
    for (const auto& asset : assets)
        tbl.sourceIDs.insert(asset.sourceID);
    return tbl;
}

void scanItemRecursive(const ProjectItem* item,
                       const LookupTables& tbl,
                       std::vector<IntegrityScanner::Issue>& out)
{
    if (!item) return;

    if (const auto* mix = item->comp<VMixNode>();
        mix && item->type != ProjectItem::Type::Bus) {
        if (!mix->outputBusGuid.isNull() && !tbl.busGuids.contains(mix->outputBusGuid))
        {
            IntegrityScanner::Issue iss;
            iss.kind          = IntegrityScanner::RefKind::OutputBus;
            iss.sourceGuid    = item->guid();
            iss.sourceName    = item->name();
            iss.detail        = QStringLiteral("outputBusId");
            iss.missingTarget = mix->outputBusGuid.toString(QUuid::WithoutBraces);
            out.push_back(std::move(iss));
        }
    }

    if (item->type == ProjectItem::Type::Sound)
    {
        const auto* sound = item->comp<VSound>();
        if (sound) {
            for (const auto* set : SoundSourceSemantics::sourceSets(sound->sources))
            for (const SoundSourceDef& source : set->entries) {
                if (tbl.sourceIDs.contains(source.sourceId)) continue;
                IntegrityScanner::Issue iss;
                iss.kind = IntegrityScanner::RefKind::ItemSourceID;
                iss.sourceGuid = item->guid();
                iss.sourceName = item->name();
                iss.detail = source.entryId.toString(QUuid::WithoutBraces);
                iss.missingTarget = QString::number(source.sourceId);
                out.push_back(std::move(iss));
            }
        }
    }

    if (const auto* ev = item->comp<VAction>()) {
        for (const auto& action : ev->steps) {
            if (action.targetGuid.isNull()) continue;
            if (!tbl.allGuids.contains(action.targetGuid))
            {
                IntegrityScanner::Issue iss;
                iss.kind          = IntegrityScanner::RefKind::ActionStep;
                iss.sourceGuid    = item->guid();
                iss.sourceName    = item->name();
                iss.detail        = action.typeString();
                iss.missingTarget = action.targetGuid.toString(QUuid::WithoutBraces);
                out.push_back(std::move(iss));
            }
        }
    }


    for (const auto& child : item->children()) {
        scanItemRecursive(child.get(), tbl, out);
    }
}

void scanBuses(const LookupTables& tbl,
               std::vector<IntegrityScanner::Issue>& out)
{
    for (const auto* item : tbl.buses) {
        const auto* mix = item->comp<VMixNode>();
        if (!mix) continue;

        if (item->parent() && !tbl.busGuids.contains(item->parent()->guid()))
        {
            IntegrityScanner::Issue iss;
            iss.kind          = IntegrityScanner::RefKind::BusParent;
            iss.sourceGuid    = item->guid();
            iss.sourceName    = item->name();
            iss.detail        = QStringLiteral("parent");
            iss.missingTarget = item->parent()->guid().toString(QUuid::WithoutBraces);
            out.push_back(std::move(iss));
        }

        for (const auto& send : mix->sends) {
            if (send.targetBusGuid.isNull()) continue;
            if (!tbl.busGuids.contains(send.targetBusGuid)) {
                IntegrityScanner::Issue iss;
                iss.kind          = IntegrityScanner::RefKind::BusSend;
                iss.sourceGuid    = item->guid();
                iss.sourceName    = item->name();
                iss.detail        = QStringLiteral("sends.targetBusID");
                iss.missingTarget = send.targetBusGuid.toString(QUuid::WithoutBraces);
                out.push_back(std::move(iss));
            }
        }

    }

    BusRouteSnapshot g;
    QHash<QUuid, QString> busNames;
    for (const auto* item : tbl.buses) {
        if (!item || item->guid().isNull()) continue;
        const auto* mix = item->comp<VMixNode>();
        if (!mix) continue;
        busNames.insert(item->guid(), item->name());
        const bool hasBusParent = item->parent() && tbl.busGuids.contains(item->parent()->guid());
        g.parentOf.insert(item->guid(), hasBusParent ? item->parent()->guid() : QUuid());
        QVector<QUuid> targets;
        for (const auto& send : mix->sends) {
            if (!send.targetBusGuid.isNull() && tbl.busGuids.contains(send.targetBusGuid))
                targets.push_back(send.targetBusGuid);
        }
        if (!targets.isEmpty()) g.sendTargets.insert(item->guid(), targets);
    }

    const QVector<QUuid> cycleNodes = findBusRouteCycle(g);
    if (!cycleNodes.isEmpty()) {
        QSet<QUuid> inCycle(cycleNodes.begin(), cycleNodes.end());
        const QUuid start = cycleNodes.first();
        QStringList chain;
        QUuid cur = start;
        do {
            chain << busNames.value(cur, cur.toString(QUuid::WithoutBraces));
            QUuid next;
            if (inCycle.contains(g.parentOf.value(cur)))
                next = g.parentOf.value(cur);
            if (next.isNull()) {
                for (const QUuid& t : g.sendTargets.value(cur)) {
                    if (inCycle.contains(t)) { next = t; break; }
                }
            }
            cur = next;
        } while (!cur.isNull() && cur != start && chain.size() <= cycleNodes.size());
        chain << busNames.value(start, start.toString(QUuid::WithoutBraces));

        IntegrityScanner::Issue iss;
        iss.kind          = IntegrityScanner::RefKind::BusRouteCycle;
        iss.sourceGuid    = start;
        iss.sourceName    = busNames.value(start);
        iss.detail        = chain.join(QStringLiteral(" -> "));
        iss.missingTarget = start.toString(QUuid::WithoutBraces);
        out.push_back(std::move(iss));
    }
}

QJsonObject issueToJson(const IntegrityScanner::Issue& iss)
{
    QJsonObject o;
    o["kind"]          = static_cast<int>(iss.kind);
    o["sourceGuid"]    = iss.sourceGuid.toString(QUuid::WithoutBraces);
    o["sourceName"]    = iss.sourceName;
    o["detail"]        = iss.detail;
    o["missingTarget"] = iss.missingTarget;
    return o;
}

bool issueFromJson(const QJsonObject& o, IntegrityScanner::Issue& iss)
{
    const int kind = o.value("kind").toInt(-1);
    if (kind < 0 || kind > static_cast<int>(IntegrityScanner::RefKind::BusRouteCycle)
        || !o.value("missingTarget").isString())
        return false;
    iss.kind          = static_cast<IntegrityScanner::RefKind>(kind);
    iss.sourceGuid    = QUuid::fromString(o["sourceGuid"].toString());
    iss.sourceName    = o["sourceName"].toString();
    iss.detail        = o["detail"].toString();
    iss.missingTarget = o["missingTarget"].toString();
    return true;
}

}

IntegrityScanner::Report
IntegrityScanner::scan(const ProjectData& project, const QList<AssetInfo>& assets) const
{
    Report report;
    report.version = kIntegrityFormatVersion;

    const LookupTables tbl = buildLookups(project, assets);

    for (const auto* binding : project.allFileBindings()) {
        if (binding && binding->rootItem) {
            scanItemRecursive(binding->rootItem.get(), tbl, report.issues);
        }
    }
    scanBuses(tbl, report.issues);

    report.scannedAtMs = QDateTime::currentMSecsSinceEpoch();
    return report;
}

bool IntegrityScanner::loadFromCache(const QString& projectRoot, Report& outReport) const
{
    const QString path = QDir(projectRoot).filePath(
        QStringLiteral(".cache/project_index/integrity.json"));
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;

    const QByteArray bytes = f.readAll();
    f.close();

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &perr);
    if (doc.isNull() || !doc.isObject()) return false;

    const QJsonObject root = doc.object();
    const int version = root.value("version").toInt(0);
    if (version != kIntegrityFormatVersion) return false;
    if (!root.value("scannedAtMs").isDouble()
        || !root.value("indexHash").isString()
        || !root.value("issues").isArray())
        return false;

    Report r;
    r.version     = version;
    r.scannedAtMs = root.value("scannedAtMs").toVariant().toLongLong();
    r.indexHash   = root.value("indexHash").toString().toUtf8();
    const QJsonArray arr = root.value("issues").toArray();
    r.issues.reserve(static_cast<size_t>(arr.size()));
    for (const auto& v : arr) {
        Issue iss;
        if (!v.isObject() || !issueFromJson(v.toObject(), iss))
            return false;
        r.issues.push_back(std::move(iss));
    }
    outReport = std::move(r);
    return true;
}

bool IntegrityScanner::saveToCache(const QString& projectRoot, const Report& report) const
{
    const QString path = QDir(projectRoot).filePath(
        QStringLiteral(".cache/project_index/integrity.json"));
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) return false;

    QJsonArray issues;
    for (const auto& iss : report.issues) {
        issues.append(issueToJson(iss));
    }
    QJsonObject root;
    root["version"]     = report.version;
    root["scannedAtMs"] = static_cast<qint64>(report.scannedAtMs);
    root["indexHash"]   = QString::fromUtf8(report.indexHash);
    root["issues"]      = issues;

    if (report.version != kIntegrityFormatVersion)
        return false;

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (out.write(bytes) != bytes.size()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

QString IntegrityScanner::summarize(const Report& report)
{
    if (report.issues.empty()) {
        return QStringLiteral("Integrity scan: OK (0 broken references)");
    }
    return QStringLiteral("Integrity scan: %1 broken reference(s) — see .cache/project_index/integrity.json")
        .arg(report.issues.size());
}

}
