
#include "../CommandSchemas.h"
#include "../CommandArgumentValidator.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../AudioEngine.h"
#include "../ProjectManager.h"
#include "../ProjectLanguageSemantics.h"
#include "../UndoCommands.h"
#include "../AssetPipeline/ImportAssetsCommand.h"
#include "../AssetPipeline/ImportSoundSourcesCommand.h"
#include "../AssetPipeline/AudioImportGate.h"
#include "../AssetPipeline/AssetRegistry.h"
#include "../AssetPipeline/AssetGarbageCollector.h"
#include "../AssetPipeline/MediaPool.h"
#include "../AssetPipeline/SourceFileSystem.h"
#include "AssetPipeline/AudioImportTarget.h"
#include "Core/Build/PackagingBridge.h"
#include "../CommandErrors.h"
#include <QFileInfo>
#include <QJsonArray>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace harken::studio {


static std::optional<QMap<uint32_t, QString>> replacementMapFromArgs(const QJsonObject& args)
{
    QMap<uint32_t, QString> replacements;

    const QJsonObject replacementsObj = args.value(QStringLiteral("replacements")).toObject();
    for (auto it = replacementsObj.begin(); it != replacementsObj.end(); ++it) {
        bool valid = false;
        const uint32_t id = it.key().toUInt(&valid);
        const QString path = it.value().toString();
        if (!valid || id == 0 || QString::number(id) != it.key() || !it.value().isString() || path.isEmpty())
            return std::nullopt;
        replacements[id] = path;
    }

    const QJsonArray items = args.value(QStringLiteral("items")).toArray();
    for (const QJsonValue& value : items) {
        const QJsonObject item = value.toObject();
        const auto idValue = item.value(QStringLiteral("source_id"));
        const qint64 idNumber = idValue.toInteger();
        const QString path = item.value(QStringLiteral("path")).toString();
        if (!value.isObject() || !idValue.isDouble() || idValue.toDouble() != idNumber
            || idNumber < 1 || idNumber > UINT32_MAX || path.isEmpty()
            || replacements.contains(static_cast<uint32_t>(idNumber)))
            return std::nullopt;
        replacements[static_cast<uint32_t>(idNumber)] = path;
    }

    return replacements;
}

void registerAssetActions(ActionManager& mgr,
                          AudioEngine* engine,
                          ProjectManager* projectManager)
{
    (void)projectManager;

    {
        ActionDef def;
        def.id = "add_project_language";
        def.displayName = "Add Project Language";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            QString name = args["name"].toString().trimmed();
            if (name.isEmpty()) return {false, {}, CommandError::kInvalidArguments, "'name' required"};
            bool ok = ProjectManager::instance().addProjectLanguage(name);
            if (!ok)
                return {false, {}, CommandError::kInvalidLanguage, "The language name is invalid or conflicts with an existing language"};
            return {true, QJsonObject{{"success", ok}, {"language", name}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_project_language";
        def.displayName = "Remove Project Language";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            QString name = args["name"].toString().trimmed();
            if (name.isEmpty()) return {false, {}, CommandError::kInvalidArguments, "'name' required"};
            bool ok = ProjectManager::instance().removeProjectLanguage(name);
            if (!ok)
                return {false, {}, CommandError::kLanguageNotFound, "The language is not in the project"};
            return {true, QJsonObject{{"success", ok}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_default_language";
        def.displayName = "Set Default Language";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            QString name = args["name"].toString().trimmed();
            if (name.isEmpty()) return {false, {}, CommandError::kInvalidArguments, "'name' required"};
            if (!ProjectManager::instance().getProjectLanguages().contains(name))
                return {false, {}, CommandError::kLanguageNotFound, "The default language must be in the project"};
            ProjectManager::instance().setDefaultLanguage(name);
            return {true, QJsonObject{{"success", true}, {"default_language", name}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_voice_language";
        def.displayName = "Set Voice Language";
        def.category = "asset";
        def.paramSchema = QJsonObject{{"language", "string"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            QString lang = args["language"].toString().trimmed();
            if (lang.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "language is required"};
            const auto normalized = ProjectLanguageSemantics::normalize({lang});
            if (!normalized.ok())
                return {false, {}, CommandError::kInvalidArguments, normalized.error};
            uint32_t langId = harken::studio::bridge::packLanguageIdFromName(lang);
            if (engine)
                engine->setRuntimeLanguage(lang);
            return {true, QJsonObject{
                {"success", true}, {"language", lang},
                {"language_id", static_cast<int>(langId)}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_runtime_language";
        def.displayName = "Set Runtime Language";
        def.category = "asset";
        def.paramSchema = QJsonObject{{"code", "string"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            QString code = args["code"].toString();
            if (code.isEmpty()) return {false, {}, CommandError::kInvalidArguments, "'code' required"};
            if (engine)
                engine->setRuntimeLanguage(code);
            return {true, QJsonObject{{"success", true}, {"language", code}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "import_audio";
        def.displayName = "Import Audio";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            QString path = args["path"].toString();
            const bool asMusicSource = args["as_music_source"].toBool(false);
            ProjectItem* targetParent = nullptr;

            if (path.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Audio file path is required"};

            ProjectData* project = ProjectManager::instance().currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};

            if (args.contains(QStringLiteral("parent_id"))) {
                const auto resolved = resolveObject(project, args.value(QStringLiteral("parent_id")).toString());
                if (!resolved.item)
                    return {false, {}, resolved.code, resolved.message};
                targetParent = resolved.item;
            }
            const auto requested = readCreateGuid(project, args.value(QStringLiteral("id")));
            if (!requested.code.isEmpty())
                return {false, {}, requested.code, requested.message};
            if (requested.present && targetParent && targetParent->type == ProjectItem::Type::Sound)
                return {false, {}, CommandError::kInvalidArguments,
                        "id is not accepted when importing a source into an existing Sound"};
            const QList<QUuid> itemGuids = requested.present ? QList<QUuid>{requested.guid} : QList<QUuid>{};
            if (!targetParent)
            {
                auto* cmd = ImportAssetsCommand::pushImportAtRoot({path}, {}, itemGuids);
                if (cmd->successCount() <= 0)
                    return {false, {}, CommandError::kImportFailed, "Failed to import audio file"};

                QList<uint32_t> ids = cmd->importedIDs();
                QList<QUuid> itemGuids = cmd->importedItemGuids();
                if (!ids.isEmpty()) {
                    uint32_t sourceID = ids.first();
                    AssetInfo* info = AssetRegistry::instance().getAsset(sourceID);
                    if (info) {
                        ProjectItem* rootItem = nullptr;
                        if (!itemGuids.isEmpty() && !itemGuids.first().isNull())
                            rootItem = ProjectManager::instance().findItemByGuid(itemGuids.first());
                        QJsonObject resp{
                            {"source_id", static_cast<qint64>(sourceID)},
                            {"relative_path", info->relativePath},
                            {"absolute_path", info->absolutePath},
                            {"sample_rate", static_cast<qint64>(info->metadata.sampleRate)},
                            {"channels", info->metadata.channels},
                            {"duration_sec", info->metadata.durationSec},
                            {"parent", rootItem ? QJsonValue(objectIdentity(project, rootItem)) : QJsonValue(QJsonValue::Null)},
                            {"is_music_source", asMusicSource}};
                        if (asMusicSource)
                            resp["music_source_id"] = static_cast<qint64>(sourceID);
                        return {true, resp};
                    }
                }
                return {true, QJsonObject{
                    {"success", true}, {"count", cmd->successCount()},
                    {"is_music_source", asMusicSource}}};
            }

            if (!ProjectManager::canAcceptImportedAudioParent(targetParent))
                return {false, {}, CommandError::kInvalidArguments,
                    QString("Item '%1' cannot contain imported audio children").arg(targetParent->name())};

            QStringList files;
            files << path;
            int successCount = 0;
            QList<uint32_t> ids;
            if (targetParent->type == ProjectItem::Type::Sound) {
                auto* cmd = ImportSoundSourcesCommand::pushImport(
                    files, findFileBindingForItem(*project, targetParent), targetParent);
                successCount = cmd->successCount();
                ids = cmd->importedIDs();
            } else {
                auto* cmd = ImportAssetsCommand::pushImport(
                    files, findFileBindingForItem(*project, targetParent), targetParent, itemGuids);
                successCount = cmd->successCount();
                ids = cmd->importedIDs();
            }

            if (successCount > 0) {
                if (!ids.isEmpty()) {
                    uint32_t sourceID = ids.first();
                    AssetInfo* info = AssetRegistry::instance().getAsset(sourceID);
                    if (info) {
                        QJsonObject resp{
                            {"source_id", static_cast<qint64>(sourceID)},
                            {"relative_path", info->relativePath},
                            {"absolute_path", info->absolutePath},
                            {"sample_rate", static_cast<qint64>(info->metadata.sampleRate)},
                            {"channels", info->metadata.channels},
                            {"duration_sec", info->metadata.durationSec},
                            {"parent", objectIdentity(project, targetParent)},
                            {"is_music_source", asMusicSource}};
                        if (asMusicSource) {
                            resp["music_source_id"] = static_cast<qint64>(sourceID);
                        }
                        return {true, resp};
                    }
                }
                return {true, QJsonObject{
                    {"success", true}, {"count", successCount},
                    {"parent", objectIdentity(project, targetParent)},
                    {"is_music_source", asMusicSource}}};
            }
            return {false, {}, CommandError::kImportFailed, "Failed to import audio file"};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "import_audio_files";
        def.displayName = "Import Audio Files";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            QString error;
            if (!validateCommandArguments(args, commandInputSchema("import_audio_files"), &error))
                return {false, {}, CommandError::kInvalidArguments, error};
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            QJsonArray filesArr = args["files"].toArray();

            if (filesArr.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "'files' array is required and non-empty"};

            QStringList files;
            files.reserve(filesArr.size());
            for (const QJsonValue& v : filesArr) {
                const QString p = v.toString();
                if (!v.isString() || p.isEmpty())
                    return {false, {}, CommandError::kInvalidArguments, "files must contain only non-empty path strings"};
                files.push_back(p);
            }
            const qsizetype requestedFiles = files.size();
            files = AudioImportGate::expandDirectories(files);
            if (files.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "'files' contains no valid path strings"};

            ProjectData* project = ProjectManager::instance().currentProject();
            if (!project) return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};

            QList<QUuid> itemGuids;
            if (args.contains(QStringLiteral("ids"))) {
                const QJsonArray ids = args.value(QStringLiteral("ids")).toArray();
                if (ids.size() != requestedFiles || files.size() != requestedFiles
                    || std::any_of(filesArr.begin(), filesArr.end(),
                        [](const QJsonValue& v) { return QFileInfo(v.toString()).isDir(); }))
                    return {false, {}, CommandError::kInvalidArguments,
                            "ids must align one-to-one with distinct file paths; folders are not accepted with ids"};
                for (const QJsonValue& id : ids) {
                    const auto requested = readCreateGuid(project, id);
                    if (!requested.code.isEmpty())
                        return {false, {}, requested.code, requested.message};
                    if (itemGuids.contains(requested.guid))
                        return {false, {}, CommandError::kInvalidArguments, "ids must be distinct"};
                    itemGuids.append(requested.guid);
                }
            }

            ProjectItem* dropContext = nullptr;
            if (args.contains(QStringLiteral("parent_id"))) {
                const auto resolved = resolveObject(project, args.value(QStringLiteral("parent_id")).toString());
                if (!resolved.item)
                    return {false, {}, resolved.code, resolved.message};
                dropContext = resolved.item;
            }

            const auto target = resolveAudioImportTarget(dropContext);
            if (!target.ok())
                return {false, {}, CommandError::kInvalidArguments, target.error};

            using Kind = AudioImportKind;
            ProjectItem* targetParent = target.kind == Kind::Parent ? target.item : nullptr;
            ProjectItem* targetSound = target.kind == Kind::Sources ? target.item : nullptr;
            ProjectItem* targetBus = target.kind == Kind::RootOutput ? target.item : nullptr;
            if (!targetSound && (args.contains("language") || args.contains("entry_id")))
                return {false, {}, CommandError::kInvalidArguments, "language and entry_id require a target Sound"};
            if (targetSound && !itemGuids.isEmpty())
                return {false, {}, CommandError::kInvalidArguments,
                        "ids are not accepted when importing sources into an existing Sound"};
            int successCount = 0;
            int failCount = 0;
            int duplicateCount = 0;
            QList<uint32_t> importedSources;
            QList<QUuid> importedGuids;
            if (targetSound) {
                const QString language = args.value("language").toString(target.language);
                const auto* sound = targetSound->comp<VSound>();
                if (args.contains("language") && (!sound->distinguishLanguage
                    || !ProjectLanguageSemantics::buildLanguages(*project).contains(language)))
                    return {false, {}, CommandError::kInvalidArguments, "language must be a project language of a localized Sound"};
                const QUuid entry(args.value("entry_id").toString());
                if (args.contains("entry_id") && entry.isNull())
                    return {false, {}, CommandError::kInvalidArguments, "entry_id must identify a Sound source row"};
                if (args.contains("language") && args.contains("entry_id")) {
                    const auto group = sound->sources.localized.constFind(language);
                    if (group == sound->sources.localized.cend()
                        || std::none_of(group->entries.begin(), group->entries.end(),
                            [&entry](const SoundSourceDef& row) { return row.entryId == entry; }))
                        return {false, {}, CommandError::kInvalidArguments, "entry_id is not in the specified language group"};
                }
                auto* command = ImportSoundSourcesCommand::pushImport(files,
                    findFileBindingForItem(*project, targetSound), targetSound, language, entry);
                successCount = command->successCount();
                failCount = command->failCount();
                duplicateCount = command->duplicateCount();
                importedSources = command->importedIDs();
            } else {
                auto* command = targetParent
                    ? ImportAssetsCommand::pushImport(files,
                        findFileBindingForItem(*project, targetParent), targetParent, itemGuids)
                    : ImportAssetsCommand::pushImportAtRoot(files,
                        targetBus ? targetBus->guid() : QUuid{}, itemGuids);
                successCount = command->successCount();
                failCount = command->failCount();
                duplicateCount = command->duplicateCount();
                importedSources = command->importedIDs();
                importedGuids = command->importedItemGuids();
            }
            QJsonArray created;
            QJsonArray sourceIds;
            for (uint32_t sourceID : importedSources)
                sourceIds.append(static_cast<qint64>(sourceID));
            for (const QUuid& guid : importedGuids) {
                if (auto* child = ProjectManager::instance().findItemByGuid(guid))
                    created.append(objectIdentity(project, child));
            }

            QJsonObject data{
                {"success", successCount > 0 && failCount == 0},
                {"scenario", targetSound ? "sources" : targetParent ? "into_container"
                    : targetBus ? "root_output" : "root"},
                {"success_count", successCount},
                {"fail_count", failCount},
                {"duplicate_count", duplicateCount},
                {"source_ids", sourceIds},
                {"items", created}
            };
            if (targetParent) data.insert(QStringLiteral("parent"), objectIdentity(project, targetParent));
            if (targetSound) data.insert(QStringLiteral("sound"), objectIdentity(project, targetSound));
            if (targetBus) data.insert(QStringLiteral("bus"), objectIdentity(project, targetBus));
            if (successCount == 0)
                return {false, data, CommandError::kImportFailed, "No audio file was imported"};
            if (failCount > 0)
                return {false, data, CommandError::kImportPartialFailure, "Some audio files could not be imported; successful imports remain in the project"};
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "cleanup_cache";
        def.displayName = "Cleanup Cache";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            int maxAgeDays = args["max_age_days"].toInt(90);
            qint64 maxSizeBytes = args["max_size_bytes"].toInteger(0);
            AssetGarbageCollector tempGC;
            tempGC.setProjectRoot(AssetRegistry::instance().projectRoot());
            CleanupResult result = tempGC.cleanupLRU(maxAgeDays, static_cast<uint64_t>(maxSizeBytes));
            return {true, QJsonObject{
                {"deleted_count", result.deletedCount},
                {"freed_bytes", static_cast<qint64>(result.freedBytes)},
                {"deleted_files", QJsonArray::fromStringList(result.deletedFiles)}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "rescan_media_sources";
        def.displayName = "Rescan Media Sources";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto id = ProjectPlatformSemantics::parseId(args["platform_id"].toString());
            const auto* project = ProjectManager::instance().currentProject();
            if (args.contains("platform") || !id || !project
                || !ProjectPlatformSemantics::find(project->platforms, *id))
                return {false, {}, CommandError::kInvalidPlatform, "platform_id must identify a platform in the current project"};
            const auto platform = *id;
            const int queued = MediaPool::instance().rescan(platform);
            return {true, QJsonObject{
                {"queued", queued},
                {"platform_id", ProjectPlatformSemantics::idString(platform)},
                {"message", QStringLiteral("Media source status rescan queued.")}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "batch_replace_media";
        def.displayName = "Batch Replace Media";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            if (!ProjectManager::instance().isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            const auto replacements = replacementMapFromArgs(args);
            if (!replacements || replacements->isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Provide nonempty replacements with unique positive uint32 source IDs and nonempty paths"};

            auto& registry = AssetRegistry::instance();
            QMap<QString, QString> fileChanges;
            QMap<uint32_t, QString> rowErrors;
            for (auto it = replacements->cbegin(); it != replacements->cend(); ++it) {
                const uint32_t sourceID = it.key();
                const QString& newPath = it.value();
                const AssetInfo* asset = registry.getAsset(sourceID);
                if (!asset) {
                    rowErrors.insert(sourceID, QStringLiteral("Asset not found: %1").arg(sourceID));
                    continue;
                }
                if (!QFileInfo(newPath).isFile()) {
                    rowErrors.insert(sourceID, QStringLiteral("Replacement file not found: %1").arg(newPath));
                    continue;
                }
                const QString destination = SourceFileSystem::absolutePath(asset->relativePath);
                if (destination.isEmpty()) {
                    rowErrors.insert(sourceID, QStringLiteral("Source path must stay inside AudioSources: %1").arg(asset->relativePath));
                    continue;
                }
                if (QFileInfo(newPath).canonicalFilePath() != QFileInfo(destination).canonicalFilePath())
                    fileChanges.insert(asset->relativePath, newPath);
            }

            const auto buildResponse = [&](const QString& batchError) -> ActionResult {
                QJsonArray resultsArr;
                int succeeded = 0;
                int failed = 0;
                for (auto it = replacements->cbegin(); it != replacements->cend(); ++it) {
                    QJsonObject entry;
                    entry["source_id"] = static_cast<qint64>(it.key());
                    const QString rowError = rowErrors.value(it.key(), batchError);
                    const bool ok = rowError.isEmpty() && rowErrors.isEmpty() && batchError.isEmpty();
                    entry["success"] = ok;
                    if (!rowError.isEmpty())
                        entry["error"] = rowError;
                    resultsArr.append(entry);
                    if (ok) ++succeeded; else ++failed;
                }
                const QJsonObject data{
                    {"results", resultsArr}, {"succeeded", succeeded}, {"failed", failed}};
                if (failed > 0) {
                    const QString message = !batchError.isEmpty()
                        ? batchError
                        : QStringLiteral("One or more media sources could not be replaced; no files were modified");
                    return {false, data, CommandError::kBatchReplaceFailed, message};
                }
                return {true, data};
            };

            if (!rowErrors.isEmpty())
                return buildResponse({});

            if (!fileChanges.isEmpty()) {
                QString error;
                auto command = SourceFileSystem::replaceFiles(fileChanges, &error);
                if (!command)
                    return buildResponse(error.isEmpty()
                        ? QStringLiteral("Failed to replace audio sources") : error);
                UndoRedoManager::instance().push(command.release());
            }
            return buildResponse({});
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_buffer_size";
        def.displayName = "Set Buffer Size";
        def.category = "asset";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return {false, {}, CommandError::kEngineNotAvailable, "AudioEngine not available"};
            int blockSize = args["block_size"].toInt(0);
            if (blockSize < 64 || blockSize > 4096 || (blockSize & (blockSize - 1)) != 0)
                return {false, {}, CommandError::kInvalidArguments,
                    "block_size must be power of 2 between 64 and 4096"};
            bool ok = engine->reconfigureBufferSize(blockSize);
            if (!ok) return {false, {}, CommandError::kReconfigureFailed, "Buffer resize failed"};
            return {true, QJsonObject{{"block_size", blockSize}}};
        };
        mgr.registerAction(def);
    }
}

}
