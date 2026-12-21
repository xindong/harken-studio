#include "SavedProjectBuild.h"
#include "StudioSession.h"

#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/PathUtils.h"
#include "Core/ProjectInstance.h"
#include "Core/ProjectLanguageSemantics.h"
#include "Core/ProjectLocator.h"
#include "Core/SchemaArchive.h"
#include "Tooling/Harkenizer/Core/ProjectBuildSnapshot.h"
#include "Core/ProjectLoader.h"
#include "Tooling/Harkenizer/Core/ProjectPackBuildService.h"
#include "Core/CommandErrors.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonArray>
#include <QTextStream>

namespace harken::studio::cli {
namespace {

QString progressMessage(const harken::studio::PackBuildObservation& observation, const harken::studio::ProjectData& project)
{
    const auto* platform = harken::studio::ProjectPlatformSemantics::find(project.platforms, QUuid(observation.platform));
    const QString prefix = platform ? QStringLiteral("[%1] ").arg(platform->name) : QString();
    const QString unit = observation.language.isEmpty() ? observation.packName
        : observation.language + QLatin1Char('/') + observation.packName;
    switch (observation.stage) {
    case harken::studio::PackBuildObservationStage::PreparingMedia:
        return prefix + QStringLiteral("Preparing media");
    case harken::studio::PackBuildObservationStage::Preparing:
        return prefix + QStringLiteral("Preparing media: ") + unit;
    case harken::studio::PackBuildObservationStage::CompilingProject:
        return prefix + QStringLiteral("Compiling project");
    case harken::studio::PackBuildObservationStage::WritingPacks:
        return prefix + QStringLiteral("Writing packs");
    case harken::studio::PackBuildObservationStage::Writing:
        return prefix + QStringLiteral("Writing pack: ") + unit;
    case harken::studio::PackBuildObservationStage::Finalizing:
        return QStringLiteral("Finalizing outputs");
    default:
        return {};
    }
}

QJsonObject listTargets(const harken::studio::ProjectData& project)
{
    QJsonArray platforms;
    for (const auto& platform : project.platforms) {
        platforms.append(QJsonObject{
            {QStringLiteral("id"), harken::studio::ProjectPlatformSemantics::idString(platform.id)},
            {QStringLiteral("name"), platform.name},
            {QStringLiteral("base_platform"), harken::studio::ProjectPlatformSemantics::basePlatformName(platform.basePlatform)}});
    }
    QJsonArray actions;
    for (const auto& action : harken::studio::ProjectPackExporter::CollectActionPackUnits(project)) {
        actions.append(QJsonObject{
            {QStringLiteral("id"), harken::studio::objectIdString(action.stableId)},
            {QStringLiteral("name"), action.name}});
    }
    return {{QStringLiteral("project_id"), project.projectId},
        {QStringLiteral("platforms"), platforms},
        {QStringLiteral("languages"), QJsonArray::fromStringList(harken::studio::ProjectLanguageSemantics::buildLanguages(project))},
        {QStringLiteral("actions"), actions}};
}

}

QJsonObject runSavedProjectBuild(const QCommandLineParser& parser,
                                const std::function<bool()>& canceled)
{
    const bool listing = parser.positionalArguments().front() == QStringLiteral("list-targets");
    const QStringList allowed = listing
        ? QStringList{QStringLiteral("project"), QStringLiteral("json"), QStringLiteral("verbose")}
        : QStringList{QStringLiteral("project"), QStringLiteral("json"), QStringLiteral("verbose"),
            QStringLiteral("all"), QStringLiteral("platform-id"), QStringLiteral("clean-redundant"),
            QStringLiteral("output"), QStringLiteral("force")};
    for (const auto& option : parser.optionNames()) {
        if (!allowed.contains(option))
            return failure(QStringLiteral("USAGE"), QStringLiteral("--%1 is not supported by %2.")
                .arg(option, parser.positionalArguments().front()));
    }
    if (parser.positionalArguments().size() != 1 || parser.values(QStringLiteral("project")).size() != 1
        || parser.value(QStringLiteral("project")).trimmed().isEmpty())
        return failure(QStringLiteral("USAGE"), QStringLiteral("Specify exactly one saved project with --project <project.hsp>."));
    const auto cleanRedundant = parser.value(QStringLiteral("clean-redundant"));
    if (!listing && (!parser.isSet(QStringLiteral("all"))
        || parser.values(QStringLiteral("platform-id")).isEmpty()
        || parser.values(QStringLiteral("clean-redundant")).size() > 1
        || (parser.isSet(QStringLiteral("clean-redundant"))
            && cleanRedundant != QStringLiteral("on") && cleanRedundant != QStringLiteral("off"))
        || parser.values(QStringLiteral("output")).size() > 1
        || (parser.isSet(QStringLiteral("output")) && parser.value(QStringLiteral("output")).trimmed().isEmpty())))
        return failure(QStringLiteral("USAGE"), QStringLiteral(
            "Use build --project <project.hsp> --all --platform-id <UUID> [--clean-redundant <on|off>] [--output <directory>] [--force] [--json]."));

    QStringList platforms;
    for (const QString& value : parser.values(QStringLiteral("platform-id"))) {
        const auto id = harken::studio::ProjectPlatformSemantics::parseId(value);
        if (!id) return failure(QStringLiteral("USAGE"), QStringLiteral("Invalid project platform UUID: %1").arg(value));
        const QString canonical = harken::studio::ProjectPlatformSemantics::idString(*id);
        if (platforms.contains(canonical))
            return failure(QStringLiteral("USAGE"), QStringLiteral("A platform was requested more than once: %1").arg(value));
        platforms.append(canonical);
    }
    const QFileInfo projectFile(parser.value(QStringLiteral("project")));
    if (!projectFile.isFile() || projectFile.suffix().compare(QStringLiteral("hsp"), Qt::CaseInsensitive) != 0)
        return failure(CommandError::kInvalidProject, QStringLiteral("Project must be an existing .hsp file: %1")
            .arg(parser.value(QStringLiteral("project"))));
    const auto location = harken::studio::ProjectLocator::locate(projectFile.absoluteFilePath());
    if (!location.ok())
        return failure(harken::studio::projectIssueCode(location.issue), QStringLiteral("Cannot locate a unique Harken project: %1")
            .arg(projectFile.absoluteFilePath()));
    const auto instance = harken::studio::ProjectInstance::acquire(location.projectFilePath,
        listing ? harken::studio::ProjectInstance::Role::Cli : harken::studio::ProjectInstance::Role::Build);
    if (instance.status != harken::studio::ProjectInstance::Status::Acquired)
        return projectInUse(instance.error, instance.occupant);
    QString schemaError;
    if (!harken::studio::SchemaArchive::instance().verifyBuildSnapshot(&schemaError))
        return failure(CommandError::kSchemaUnavailable, schemaError);
    auto prepared = harken::studio::ProjectLoader::prepareProject(location.projectFilePath, false, {}, {}, canceled,
        nullptr, harken::studio::ProjectSerializer::LoadMode::ReadOnly);
    if (canceled()) return failure(QStringLiteral("CANCELED"), QStringLiteral("Canceled."));
    if (!prepared.project) return failure(CommandError::kOpenProjectFailed, prepared.error);
    for (const auto& diagnostic : prepared.diagnostics) QTextStream(stderr) << diagnostic << Qt::endl;
    if (listing)
        return {{QStringLiteral("status"), QStringLiteral("ok")}, {QStringLiteral("result"), listTargets(*prepared.project)}};

    auto& project = *prepared.project;
    for (const auto& platform : platforms) {
        if (!harken::studio::ProjectPlatformSemantics::find(project.platforms, QUuid(platform)))
            return failure(CommandError::kInvalidPlatform, QStringLiteral("Unknown project platform UUID: %1").arg(platform));
    }
    const QString projectRoot = QFileInfo(project.projectPath).absolutePath();
    auto& assets = harken::studio::AssetRegistry::instance();
    assets.replaceSnapshot(projectRoot, prepared.assets);
    assets.setPlatforms(project.platforms);
    QString snapshotError;
    const auto snapshot = harken::studio::ProjectBuildSnapshot::capture(project, &snapshotError);
    if (!snapshot) return failure(CommandError::kBuildSnapshotFailed, snapshotError);
    const QString outputRoot = parser.isSet(QStringLiteral("output"))
        ? harken::studio::PathUtils::toAbsolutePath(parser.value(QStringLiteral("output")), projectRoot)
        : harken::studio::PathUtils::packBuildOutputRoot(project.projectPath, project.packBuildOutputDir);
    if (harken::studio::PathUtils::isProtectedPackOutputPath(outputRoot, project.projectPath))
        return failure(CommandError::kInvalidOutput, harken::studio::PathUtils::packBuildOutputLocationError());
    const QFileInfo outputInfo(outputRoot);
    if (outputInfo.isFile() || outputInfo.fileName().endsWith(QStringLiteral(".bytes"), Qt::CaseInsensitive)
        || outputInfo.fileName().endsWith(QStringLiteral(".pack"), Qt::CaseInsensitive))
        return failure(CommandError::kInvalidOutput, QStringLiteral("Output must be a directory, not a pack file."));

    harken::studio::ProjectPackBuildService::Request request;
    request.outputRoot = outputRoot;
    request.platforms = platforms;
    request.options.snapshot = snapshot;
    request.options.includeUnchecked = true;
    request.options.selection.selectedPlatformIds = platforms;
    request.options.selection.currentPlatformId = platforms.front();
    request.options.forceReexport = parser.isSet(QStringLiteral("force"));
    request.options.cleanRedundantExports = parser.isSet(QStringLiteral("clean-redundant"))
        ? cleanRedundant == QStringLiteral("on") : project.buildAutoCleanRedundantExports;
    request.options.cancelCheck = canceled;
    QString lockError;
    bool rootNotWritable = false;
    request.outputLock = harken::studio::ProjectPackExporter::LockPackOutputRoot(outputRoot, &lockError, &rootNotWritable);
    if (!request.outputLock && !rootNotWritable) return failure(CommandError::kOutputLockFailed, lockError);
    QString lastProgress;
    request.options.observationCallback = [&lastProgress, &project](const harken::studio::PackBuildObservation& observation) {
        const auto message = progressMessage(observation, project);
        if (message.isEmpty() || message == lastProgress) return;
        lastProgress = message;
        QTextStream(stderr) << message << Qt::endl;
    };
    request.platformFinished = [](const harken::studio::ProjectPackBuildService::PlatformResult& platform) {
        for (const auto& warning : platform.result.globalWarnings)
            QTextStream(stderr) << '[' << platform.definition.name << "] " << warning << Qt::endl;
        if (!platform.result.success) QTextStream(stderr) << platform.result.error << Qt::endl;
        for (const auto& record : platform.records) {
            const QString context = QStringLiteral("[%1%2] %3")
                .arg(platform.definition.name,
                    record.language.isEmpty() ? QString() : QStringLiteral(", ") + record.language,
                    record.packName);
            QTextStream(stderr) << context
                << ": " << (record.omitted ? "Omitted" : record.skipped ? "Up to date" : record.success ? "Built" : "Failed")
                << Qt::endl;
            for (const auto& warning : record.warnings)
                QTextStream(stderr) << context << ": " << warning << Qt::endl;
        }
    };
    const auto built = harken::studio::ProjectPackBuildService::run(request);
    for (const auto& warning : built.finalizationResult.warnings) QTextStream(stderr) << warning << Qt::endl;
    QJsonArray platformResults;
    QString firstError = built.preflightError;
    for (const auto& platform : built.platforms) {
        QJsonArray records;
        for (const auto& record : platform.records) {
            records.append(QJsonObject{
                {QStringLiteral("pack_name"), record.packName},
                {QStringLiteral("output_path"), record.outputPath},
                {QStringLiteral("language"), record.language},
                {QStringLiteral("success"), record.success},
                {QStringLiteral("skipped"), record.skipped},
                {QStringLiteral("omitted"), record.omitted},
                {QStringLiteral("file_size"), record.fileSize},
                {QStringLiteral("error"), record.error},
                {QStringLiteral("warnings"), QJsonArray::fromStringList(record.warnings)}});
        }
        const auto& result = platform.result;
        platformResults.append(QJsonObject{
            {QStringLiteral("platform_id"), platform.platform},
            {QStringLiteral("platform_name"), platform.definition.name},
            {QStringLiteral("output_path"), platform.outputDir},
            {QStringLiteral("success"), result.success},
            {QStringLiteral("canceled"), result.canceled},
            {QStringLiteral("error"), result.error},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(result.warnings)},
            {QStringLiteral("global_warnings"), QJsonArray::fromStringList(result.globalWarnings)},
            {QStringLiteral("built_pack_count"), result.builtPackCount},
            {QStringLiteral("skipped_pack_count"), result.skippedPackCount},
            {QStringLiteral("removed_pack_count"), result.removedPackCount},
            {QStringLiteral("resident_media_count"), result.residentMediaCount},
            {QStringLiteral("resident_media_bytes"), result.residentMediaBytes},
            {QStringLiteral("media_cache_hits"), result.mediaCacheHits},
            {QStringLiteral("media_conversions"), result.mediaConversions},
            {QStringLiteral("media"), result.media},
            {QStringLiteral("publication_plan"), result.publicationPlan},
            {QStringLiteral("outputs"), result.outputs},
            {QStringLiteral("records"), records}});
        if (!result.success && firstError.isEmpty()) firstError = result.error;
    }
    if (firstError.isEmpty()) firstError = built.finalizationResult.error;
    const bool wasCanceled = built.canceled || canceled();
    const bool finalized = built.finalization == harken::studio::ProjectPackBuildService::Finalization::Complete;
    const bool success = !wasCanceled && built.preflightSucceeded && built.allPlatformsSucceeded
        && finalized && built.finalizationResult.success;
    QJsonObject result{
        {QStringLiteral("success"), success},
        {QStringLiteral("output_path"), outputRoot},
        {QStringLiteral("canceled"), wasCanceled},
        {QStringLiteral("preflight_succeeded"), built.preflightSucceeded},
        {QStringLiteral("succeeded_platforms"), QJsonArray::fromStringList(built.succeededPlatforms)},
        {QStringLiteral("platforms"), platformResults},
        {QStringLiteral("finalization"), QJsonObject{
            {QStringLiteral("attempted"), finalized},
            {QStringLiteral("success"), built.finalizationResult.success},
            {QStringLiteral("error"), built.finalizationResult.error},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(built.finalizationResult.warnings)}}}};
    QJsonObject response;
    if (success) {
        response.insert(QStringLiteral("status"), QStringLiteral("ok"));
    } else if (wasCanceled) {
        response = failure(QStringLiteral("CANCELED"), QStringLiteral("Canceled."));
    } else if (!built.blockedPaths.isEmpty()) {
        response = failure(CommandError::kOutputNotWritable, firstError);
        result.insert(QStringLiteral("blocked_paths"), built.blockedPaths);
    } else {
        response = failure(built.preflightSucceeded ? CommandError::kBuildFailed
                                                   : CommandError::kPackBuildPreflightFailed, firstError);
    }
    response.insert(QStringLiteral("result"), result);
    return response;
}

}
