#include "PackBuildRunner.h"

#include "CommandErrors.h"
#include "PackArtifactCache.h"
#include "PackGenerationRecord.h"
#include "ProjectManager.h"
#include "ProjectPlatformActivity.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QThread>

#include <algorithm>
#include <atomic>

namespace harken::studio {
namespace {

QVector<PackGenerationRecord> generationRecordsFor(const ProjectPackBuildService::PlatformResult& completed,
                                                   PackBuildRunner::Origin origin, const QString& actionName,
                                                   const QString& language)
{
    const auto& platform = completed.platform;
    const auto& definition = completed.definition;
    const auto& platformDir = completed.outputDir;
    const auto& records = completed.records;
    const auto& result = completed.result;
    QVector<PackGenerationRecord> generationRecords;
    for (const auto& record : records) {
        QString source;
        switch (record.source) {
        case ProjectPackExporter::PackBuildRecord::Source::Group:
            source = QStringLiteral("Group");
            break;
        case ProjectPackExporter::PackBuildRecord::Source::Action:
            source = QStringLiteral("Action");
            break;
        case ProjectPackExporter::PackBuildRecord::Source::Init:
            source = QStringLiteral("Init");
            break;
        case ProjectPackExporter::PackBuildRecord::Source::Shared:
            source = QStringLiteral("Shared");
            break;
        }
        generationRecords.push_back({
            record.packName, record.objectGuid, source, record.platform,
            record.language,
            record.success,
            record.omitted ? QStringLiteral("Skipped")
                : result.canceled && !record.success ? QStringLiteral("Canceled")
                : record.success && !record.warnings.isEmpty()
                    ? (record.skipped ? QStringLiteral("Up to date with warnings") : QStringLiteral("Built with warnings"))
                : record.success ? (record.skipped ? QStringLiteral("Up to date") : QStringLiteral("Built"))
                                 : QStringLiteral("Failed"),
            record.outputPath, record.warnings.join(QLatin1Char('\n')),
            record.error, record.fileSize, record.elapsedMs, record.platformName,
            record.basePlatform, record.platformDefinition, record.unitKey, result.canceled && !record.success});
    }
    const bool editor = origin == PackBuildRunner::Origin::Editor;
    if ((editor && records.empty()) || (!result.success
        && std::none_of(records.begin(), records.end(), [](const auto& record) {
            return !record.success;
        }))) {
        generationRecords.push_back({
            editor ? QStringLiteral("All Packs") : actionName.isEmpty() ? QStringLiteral("Pack export") : actionName,
            QUuid(), editor ? QString() : actionName.isEmpty() ? QStringLiteral("Export") : QStringLiteral("Action"),
            platform, editor ? QString() : language, result.success,
            result.canceled ? QStringLiteral("Canceled") : result.success ? QStringLiteral("Built") : QStringLiteral("Failed"),
            editor ? result.outputPath : platformDir, result.globalWarnings.join(QLatin1Char('\n')),
            result.error, result.fileSize, editor ? -1 : completed.timer.elapsed(), definition.name,
            definition.basePlatform, definition.toJson(), {}, result.canceled});
    }

    return generationRecords;
}

void finishRun(PackBuildRunner::Run& run, const ProjectPackBuildService::Result& build)
{
    if (build.canceled) {
        run.state = QStringLiteral("canceled");
        run.progress = 0;
        run.message = QStringLiteral("Pack export canceled");
        run.result = {{"status", "error"}, {"code", "CANCELED"}, {"message", run.message}};
        return;
    }
    const bool allSuccess = build.preflightSucceeded && build.allPlatformsSucceeded
        && build.finalizationResult.success;
    const auto& publicationWarnings = build.finalizationResult.warnings;
    QString firstError = build.preflightError;
    QJsonArray platformResults;
    for (const auto& completed : build.platforms) {
        const auto& platform = completed.platform;
        const auto& definition = completed.definition;
        const auto& result = completed.result;
        if (!result.success && firstError.isEmpty()) firstError = result.error;
        QJsonObject entry{
            {"platform_id", platform},
            {"platform_name", definition.name},
            {"base_platform", ProjectPlatformSemantics::basePlatformName(definition.basePlatform)},
            {"path", result.outputPath},
            {"success", result.success},
            {"file_size", result.fileSize},
            {"object_count", result.objectCount},
            {"media_count", result.mediaCount},
            {"resident_media_count", result.residentMediaCount},
            {"resident_media_bytes", result.residentMediaBytes},
            {"media_cache_hits", result.mediaCacheHits},
            {"media_conversions", result.mediaConversions},
            {"media", result.media},
            {"publication_plan", result.publicationPlan},
            {"warnings", QJsonArray::fromStringList(result.warnings)},
            {"global_warnings", QJsonArray::fromStringList(result.globalWarnings)}
        };
        if (!result.success)
            entry["error"] = result.error;
        platformResults.append(entry);
    }
    if (!build.finalizationResult.error.isEmpty()) firstError = build.finalizationResult.error;
    run.state = allSuccess ? QStringLiteral("succeeded") : QStringLiteral("failed");
    run.progress = 100;
    run.message = allSuccess ? QStringLiteral("Export complete") : firstError;
    if (!build.blockedPaths.isEmpty()) {
        run.result = {{"status", "error"}, {"code", CommandError::kOutputNotWritable}, {"message", firstError},
                      {"result", QJsonObject{{"blocked_paths", build.blockedPaths}}}};
        return;
    }
    if (!build.preflightSucceeded || (platformResults.size() == 1 && !allSuccess))
    {
        run.result = QJsonObject{
            {"status", "error"},
            {"code", build.preflightSucceeded ? CommandError::kExportPackFailed : CommandError::kPackBuildPreflightFailed},
            {"message", firstError}
        };
    }
    else
    {
        QJsonObject resultObj{
            {"success", allSuccess},
            {"platforms", platformResults}
        };
        if (platformResults.size() == 1)
        {
            const QJsonObject single = platformResults.first().toObject();
            for (auto it = single.begin(); it != single.end(); ++it)
                resultObj[it.key()] = it.value();
        }
        if (!publicationWarnings.isEmpty()) {
            QJsonArray warnings = resultObj.value("warnings").toArray();
            for (const QString& warning : publicationWarnings) warnings.append(warning);
            resultObj["warnings"] = warnings;
            QJsonArray globalWarnings = resultObj.value("global_warnings").toArray();
            for (const QString& warning : publicationWarnings) globalWarnings.append(warning);
            resultObj["global_warnings"] = globalWarnings;
        }
        run.result = QJsonObject{
            {"status", "ok"},
            {"result", resultObj}
        };
    }
}

}

PackBuildRunner& PackBuildRunner::instance()
{
    static PackBuildRunner runner;
    return runner;
}

bool PackBuildRunner::matchesProject(const std::weak_ptr<ProjectData>& owner,
                                     const ProjectData* project) const
{
    if (!project) return true;
    const auto locked = owner.lock();
    return locked && locked.get() == project;
}

void PackBuildRunner::watchProjectManager(ProjectManager& manager)
{
    if (watchedManager_ == &manager) return;
    if (watchedManager_) disconnect(watchedManager_, nullptr, this, nullptr);
    watchedManager_ = &manager;
    connect(&manager, &ProjectManager::projectClosed, this, [this] {
        clearStaleHistory(nullptr);
    });
    connect(&manager, &ProjectManager::projectSessionOpened, this, [this, mgr = QPointer<ProjectManager>(&manager)] {
        clearStaleHistory(mgr ? mgr->currentProject() : nullptr);
    });
}

void PackBuildRunner::clearStaleHistory(const ProjectData* activeProject)
{
    if (!last_.id) return;
    if (!activeProject || !matchesProject(lastProject_, activeProject)) {
        last_ = {};
        lastProject_.reset();
    }
}

std::optional<PackBuildRunner::Run> PackBuildRunner::find(quint64 id, const ProjectData* project) const
{
    if (current_.id && (!id || id == current_.id) && matchesProject(currentProject_, project))
        return current_;
    if (last_.id && (!id || id == last_.id) && matchesProject(lastProject_, project))
        return last_;
    return std::nullopt;
}

std::optional<PackBuildRunner::Run> PackBuildRunner::cancel(quint64 id, const ProjectData* project)
{
    if (!id) return std::nullopt;
    if (current_.id && id == current_.id && matchesProject(currentProject_, project)) {
        if (PackGenerationRecordStore::instance().isCurrentRun(id)) {
            current_.message = QStringLiteral("Canceling pack build...");
            PackGenerationRecordStore::instance().cancelExport();
        }
        return current_;
    }
    if (last_.id && id == last_.id && matchesProject(lastProject_, project))
        return last_;
    return std::nullopt;
}

void PackBuildRunner::cancelActive()
{
    if (current_.id && PackGenerationRecordStore::instance().isCurrentRun(current_.id))
        current_.message = QStringLiteral("Canceling pack build...");
    PackGenerationRecordStore::instance().cancelExport();
}

void PackBuildRunner::wait()
{
    if (!thread_) return;
    thread_->wait();
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

quint64 PackBuildRunner::start(ProjectPackBuildService::Request request, Origin origin,
                               ProjectManager& manager, const QString& actionName, Feedback feedback)
{
    if (thread_ || request.platforms.isEmpty()) return 0;
    const auto project = manager.currentProjectLease();
    if (!project) return 0;
    watchProjectManager(manager);
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    auto& store = PackGenerationRecordStore::instance();
    const quint64 id = store.beginProgress(cancel);
    if (!id) return 0;
    current_ = {id, origin, QStringLiteral("running"), 0, QStringLiteral("Starting pack build..."), {}};
    currentProject_ = project;
    unitProgress_.clear();
    completedPlatforms_ = 0;
    totalPlatforms_ = static_cast<int>(request.platforms.size());
    const auto isCurrent = [id, manager = QPointer<ProjectManager>(&manager), project] {
        return manager && manager->currentProject() == project.get()
            && PackGenerationRecordStore::instance().isCurrentRun(id);
    };
    auto activity = ProjectPlatformActivity::acquire();
    request.options.cancelCheck = [cancel] { return cancel->load(std::memory_order_relaxed); };
    request.preflightFinished = [this, id, isCurrent, cancel] {
        QMetaObject::invokeMethod(this, [this, id, isCurrent, cancel] {
            if (!isCurrent()) return;
            PackGenerationRecordStore::instance().finishPreflight(id);
            if (!cancel->load(std::memory_order_relaxed))
                current_.message = QStringLiteral("Building packs...");
        }, Qt::QueuedConnection);
    };
    request.options.progressCallback = [this, id, isCurrent](const auto& progress) {
        QMetaObject::invokeMethod(this, [this, id, isCurrent, progress] {
            if (!isCurrent()) return;
            PackGenerationRecordStore::instance().updateProgress(id, progress);
            if (totalPlatforms_ <= 0) return;
            const QString key = progress.platform + QChar(0) + progress.language + QChar(0) + progress.unitKey;
            unitProgress_.insert(key, std::clamp(progress.percent, 0, 100));
            qint64 platformSum = 0;
            int platformUnits = 0;
            const QString prefix = progress.platform + QChar(0);
            for (auto it = unitProgress_.cbegin(); it != unitProgress_.cend(); ++it) {
                if (!it.key().startsWith(prefix)) continue;
                platformSum += it.value();
                ++platformUnits;
            }
            if (platformUnits > 0) {
                const int platformPercent = static_cast<int>(platformSum / platformUnits);
                const int overall = (completedPlatforms_ * 100 + platformPercent) / totalPlatforms_;
                current_.progress = std::max(current_.progress, std::min(overall, 99));
            }
        }, Qt::QueuedConnection);
    };
    request.options.observationCallback = [this, id, isCurrent](const PackBuildObservation& observation) {
        QMetaObject::invokeMethod(this, [id, isCurrent, observation] {
            if (isCurrent()) PackGenerationRecordStore::instance().updateObservation(id, observation);
        }, Qt::QueuedConnection);
    };
    const bool partial = request.options.updateSelectedOnly || !request.options.onlyActionStableIds.empty();
    request.platformFinished = [this, isCurrent, cancel, partial, origin, actionName, language = request.options.language,
                                platforms = request.platforms, callback = std::move(feedback.platform)](const auto& completed) {
        const auto records = generationRecordsFor(completed, origin, actionName, language);
        QMetaObject::invokeMethod(this, [this, isCurrent, cancel, partial, platforms, callback, completed, records] {
            if (!isCurrent()) return;
            const auto& result = completed.result;
            ++completedPlatforms_;
            if (!cancel->load(std::memory_order_relaxed) && totalPlatforms_ > 0) {
                const int done = std::min(completedPlatforms_, totalPlatforms_);
                const int percent = done * 100 / totalPlatforms_;
                current_.progress = std::max(current_.progress, std::min(percent, 99));
                current_.message = (result.success ? QStringLiteral("Exported %1 (%2/%3)")
                                                   : QStringLiteral("Failed %1 (%2/%3)"))
                    .arg(completed.definition.name).arg(done).arg(totalPlatforms_);
            }
            if (result.success || !result.artifacts.isEmpty())
                PackArtifactCache::instance().publish(completed.platform, result.artifacts, partial || !result.success);
            for (const auto& record : records) PackGenerationRecordStore::instance().add(record);
            if (callback) callback(completed, records);
        }, Qt::QueuedConnection);
    };

    const auto build = std::make_shared<ProjectPackBuildService::Result>();
    const auto outputLock = request.outputLock;
    ProjectPackExporter::beginBackgroundExport();
    thread_ = QThread::create([request = std::move(request), build] {
        *build = ProjectPackBuildService::run(request);
        ProjectPackExporter::endBackgroundExport();
    });
    connect(thread_, &QThread::finished, this,
        [this, id, isCurrent, project, build, activity, lock = outputLock,
         finished = std::move(feedback.finished)]() mutable {
            thread_->wait();
            delete thread_;
            thread_ = nullptr;
            lock.reset();
            const bool valid = isCurrent();
            if (valid) {
                PackArtifactCache::instance().removePaths(build->finalizationResult.removedPackPaths);
                finishRun(current_, *build);
                last_ = std::move(current_);
                lastProject_ = project;
            }
            current_ = {};
            currentProject_.reset();
            unitProgress_.clear();
            completedPlatforms_ = 0;
            totalPlatforms_ = 0;
            activity.reset();
            PackGenerationRecordStore::instance().finishProgress(id, !valid || build->canceled);
            if (valid && finished) finished(*build);
        }, Qt::QueuedConnection);
    thread_->start();
    return id;
}

}
