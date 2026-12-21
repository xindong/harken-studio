#include "Tooling/Harkenizer/Core/ProjectPackBuildService.h"

#include "Tooling/Harkenizer/Core/CanonicalPackSetExport.h"
#include "Tooling/Harkenizer/Core/ProjectBuildSnapshot.h"
#include "Tooling/Harkenizer/Core/PackBuildState.h"
#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"
#include "Tooling/Harkenizer/BuildIdentity.h"
#include "AssetPipeline/BuildSourceInputs.h"
#include "AssetPipeline/PathUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QMap>

#include <utility>

namespace harken::studio::ProjectPackBuildService {

Result run(const Request& request)
{
    Result result;
    if (!request.options.snapshot) {
        result.preflightError = QStringLiteral("A project build snapshot is required");
        return result;
    }
    const auto& project = request.options.snapshot->project;
    if (request.platforms.isEmpty()) {
        result.preflightError = QStringLiteral("Select at least one platform to export");
        return result;
    }
    if (PathUtils::isProtectedPackOutputPath(request.outputRoot, project.projectPath)) {
        result.preflightError = PathUtils::packBuildOutputLocationError();
        return result;
    }
    bool rootNotWritable = false;
    const auto outputLock = request.outputLock ? request.outputLock
        : ProjectPackExporter::LockPackOutputRoot(request.outputRoot, &result.preflightError, &rootNotWritable);
    result.outputLocked = static_cast<bool>(outputLock);
    if (!result.outputLocked) {
        if (rootNotWritable) {
            const QString cleanRoot = QDir::cleanPath(request.outputRoot);
            const QString reason = QFileInfo(cleanRoot).exists() && !QFileInfo(cleanRoot).isDir()
                ? QStringLiteral("Target is not a directory")
                : QStringLiteral("Directory is not writable");
            result.blockedPaths.append(QJsonObject{{QStringLiteral("path"), cleanRoot}, {QStringLiteral("reason"), reason}});
            result.preflightError = QStringLiteral("Pack outputs are not writable:\n%1: %2").arg(cleanRoot, reason);
        }
        return result;
    }
    const auto cacheDirectory = QDir(PathUtils::getDotCacheDir(request.options.snapshot->media.projectRoot))
        .filePath(QStringLiteral("pack"));
    if (!QDir().mkpath(cacheDirectory)) {
        result.preflightError = QStringLiteral("Cannot create the Pack cache directory: %1").arg(cacheDirectory);
        return result;
    }
    QLockFile cacheLock(QDir(cacheDirectory).filePath(QStringLiteral(".build.lock")));
    cacheLock.setStaleLockTime(0);
    if (!cacheLock.tryLock()) {
        result.preflightError = QStringLiteral("This project's Packs are being built by another request");
        return result;
    }
    const auto canceled = [&] {
        return request.options.cancelCheck && request.options.cancelCheck();
    };
    if (request.options.snapshot->media.sourceInputs)
        request.options.snapshot->media.sourceInputs->beginRequest();
    if (request.options.snapshot->derivativeCache)
        request.options.snapshot->derivativeCache->clear();
    auto options = request.options;
    options.buildContext = ProjectPackExporter::createBuildContext(project);
    options.packBuildState = std::make_shared<PackBuildState>(
        options.snapshot, QByteArray(Harkenizer::projectBuildIdentity()));
    std::optional<ProjectPackExporter::RedundantExportScope> cleanupScope;
    if (options.cleanRedundantExports && !options.updateSelectedOnly)
        cleanupScope = options.packBuildState->redundantExportScope(request.outputRoot, request.platforms);
    options.cleanRedundantExports = false;

    auto preflight = PreflightPackOutputs(request.outputRoot, project, request.platforms,
        options, cleanupScope, request.options.cancelCheck);
    if (preflight.canceled || canceled()) {
        result.canceled = true;
        return result;
    }
    if (!preflight.blockedPaths.isEmpty()) {
        result.blockedPaths = std::move(preflight.blockedPaths);
        result.preflightError = std::move(preflight.error);
        return result;
    }

    options.outputApproval = preflight.approval;
    options.waveformLocks = preflight.waveformLocks;
    if (cleanupScope) {
        cleanupScope->waveformLocks = preflight.waveformLocks;
        cleanupScope->skippedWaveformDirectories = preflight.skippedWaveformCleanupDirs;
    }
    result.preflightSucceeded = true;
    result.allPlatformsSucceeded = true;
    if (request.preflightFinished) request.preflightFinished();
    ProjectPackExporter exporter;
    QMap<QString, QVector<PackArtifactMetadata>> artifactsByPlatform;
    QMap<QString, QJsonArray> outputs;
    QStringList knownPlatforms;
    bool cacheUsed = false;
    const bool singlePlatform = preflight.platforms.size() == 1;
    for (auto& planned : preflight.platforms) {
        if (canceled()) {
            result.canceled = true;
            break;
        }
        PlatformResult built;
        built.platform = planned.platform;
        built.timer.start();
        if (!planned.known) {
            built.result.error = QStringLiteral("Unknown project platform ID: %1").arg(planned.platform);
        } else {
            knownPlatforms.append(planned.platform);
            built.definition = planned.definition;
            built.outputDir = planned.outputDir;
            built.result.outputPath = built.outputDir;
            if (planned.lockedByOther) {
                built.result.error = QStringLiteral("Platform output is being built by another request: %1")
                    .arg(built.outputDir);
            } else if (ProjectPackExporter::PreparePackOutputDirectory(request.outputRoot, built.definition,
                    &built.result.error, planned.platformLock.get())) {
                auto lock = std::move(planned.platformLock);
                if (!lock) {
                    lock = std::make_shared<QLockFile>(
                        QDir(built.outputDir).filePath(QStringLiteral(".harken-pack-platform.lock")));
                    lock->setStaleLockTime(0);
                    if (!lock->tryLock()) {
                        built.result.error = QStringLiteral("Platform output is being built by another request: %1")
                            .arg(built.outputDir);
                        lock.reset();
                    }
                }
                if (lock) {
                    options.platform = planned.platform;
                    options.platformLocks.insert(planned.platform, std::move(lock));
                    options.buildPlan = planned.buildPlan;
                    if (!singlePlatform)
                        options.packBuildState->select(options, built.outputDir);
                    if (planned.restored) {
                        built.result = std::move(planned.restoredResult);
                        built.records = std::move(planned.restoredRecords);
                        if (options.progressCallback)
                            for (const auto& record : built.records)
                                options.progressCallback({planned.platform, record.language, record.unitKey,
                                    100, PackGenerationStage::Skipped});
                    } else {
                        cacheUsed = true;
                        built.result = exporter.ExportAllPacks(project, built.outputDir, options, &built.records);
                    }
                    built.result.publicationPlan = options.packBuildState->publicationPlan();
                    if (!planned.restored) options.packBuildState->save(built.result, built.records);
                    if (built.result.success) options.packBuildState->applyCounts(built.result);
                }
            }
        }
        if (built.result.success) result.succeededPlatforms.append(planned.platform);
        if (request.artifactOrder == ArtifactOrder::PlatformId)
            artifactsByPlatform.insert(planned.platform, built.result.artifacts);
        else
            result.artifacts.append(built.result.artifacts);
        outputs.insert(planned.platform, built.result.outputs);
        result.allPlatformsSucceeded = result.allPlatformsSucceeded && built.result.success;
        result.canceled = built.result.canceled || canceled();
        if (request.platformFinished) request.platformFinished(built);
        result.platforms.push_back(std::move(built));
        if (result.canceled) break;
    }
    result.allPlatformsSucceeded = result.allPlatformsSucceeded && !result.canceled;
    if (request.artifactOrder == ArtifactOrder::PlatformId)
        for (const auto& artifacts : artifactsByPlatform) result.artifacts.append(artifacts);
    if (!result.canceled) {
        if (request.options.observationCallback)
            request.options.observationCallback({{}, {}, {}, PackBuildObservationStage::Finalizing, {}});
        const bool cleanRedundantExports = request.options.cleanRedundantExports
            && !request.options.updateSelectedOnly && result.allPlatformsSucceeded;
        result.finalization = Finalization::Complete;
        result.finalizationResult = ProjectPackExporter::FinalizePackExport(
            request.outputRoot, project, knownPlatforms, cleanRedundantExports,
            outputs, request.options.cancelCheck, cleanupScope, preflight.approval.get());
        options.waveformLocks.clear();
        preflight.waveformLocks.clear();
        if (cleanupScope) cleanupScope->waveformLocks.clear();
        if (cleanRedundantExports && result.finalizationResult.success) {
            QMap<QString, QJsonArray> retained;
            for (const auto& built : result.platforms)
                retained.insert(QDir(built.outputDir).absolutePath(), built.result.outputs);
            options.packBuildState->retainOutputs(cleanupScope->obsoleteTargets.keys(), retained);
        }
        result.canceled = result.finalizationResult.canceled || canceled();
    }
    if (cacheUsed) options.packBuildState->prune();
    if (!options.packBuildState->flush())
        result.finalizationResult.addGlobalWarnings({QStringLiteral("Could not save Pack build state")});
    if (options.snapshot->media.sourceInputs && !options.snapshot->media.sourceInputs->save())
        result.finalizationResult.addGlobalWarnings({QStringLiteral("Could not save source build state")});
    return result;
}

}
