
#include "BlueprintImportUtils.h"

#include "Core/ActionManager.h"
#include "Core/CommandErrors.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectTypes.h"
#include "Widgets/LogPanel/LogPanel.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace harken::studio {
namespace Blueprint {

QString commonPrefix(const QStringList& filePaths)
{
    if (filePaths.size() < 2) {
        return QString();
    }

    QStringList basenames;
    basenames.reserve(filePaths.size());
    for (const QString& p : filePaths) {
        if (p.isEmpty()) {
            return QString();
        }
        basenames.push_back(QFileInfo(p).baseName());
    }

    for (const QString& b : basenames) {
        if (b.isEmpty()) {
            return QString();
        }
    }

    qsizetype minLen = basenames.front().size();
    for (const QString& b : basenames) {
        minLen = std::min(minLen, b.size());
    }

    qsizetype prefixLen = 0;
    for (qsizetype i = 0; i < minLen; ++i) {
        const QChar c = basenames.front().at(i);
        bool allMatch = true;
        for (qsizetype k = 1; k < basenames.size(); ++k) {
            if (basenames[k].at(i) != c) {
                allMatch = false;
                break;
            }
        }
        if (!allMatch) break;
        ++prefixLen;
    }

    if (prefixLen <= 0) {
        return QString();
    }

    QString shared = basenames.front().left(prefixLen);

    while (!shared.isEmpty() && shared.back().isDigit()) {
        shared.chop(1);
    }
    while (!shared.isEmpty() && !shared.back().isLetterOrNumber()) {
        shared.chop(1);
    }

    if (shared.size() < 2) {
        return QString();
    }
    return shared;
}

QPointF snapToGrid(QPointF scenePoint, double cellPx)
{
    if (cellPx <= 0.0) {
        return scenePoint;
    }
    const double sx = std::round(scenePoint.x() / cellPx) * cellPx;
    const double sy = std::round(scenePoint.y() / cellPx) * cellPx;
    return QPointF(sx, sy);
}

std::optional<QList<ProjectItem*>> importAudioFiles(const QStringList& files, const QUuid& target)
{
    auto& manager = ProjectManager::instance();
    QJsonObject args;
    args.insert(QStringLiteral("files"), QJsonArray::fromStringList(files));
    if (const auto* item = target.isNull() ? nullptr : manager.findItemByGuid(target))
        args.insert(QStringLiteral("parent_id"), item->guid().toString(QUuid::WithoutBraces));
    const auto result = ActionManager::instance().execute(QStringLiteral("import_audio_files"), args);
    if (!result.success && result.errorCode != CommandError::kImportPartialFailure) {
        if (result.errorCode != CommandError::kImportFailed)
            LogPanel::logError(LogCategory::Import, result.errorMessage);
        return {};
    }
    const auto failed = result.data.value(QStringLiteral("fail_count")).toInt();
    if (failed > 0)
        LogPanel::logWarning(LogCategory::Import,
            QObject::tr("%1 imported; %2 failed")
                .arg(result.data.value(QStringLiteral("success_count")).toInt()).arg(failed));

    QList<ProjectItem*> created;
    for (const auto& value : result.data.value(QStringLiteral("items")).toArray()) {
        const auto id = value.toObject().value(QStringLiteral("id")).toString();
        if (auto* item = manager.findItemByGuid(QUuid::fromString(id))) created.push_back(item);
    }
    return created;
}

}
}
