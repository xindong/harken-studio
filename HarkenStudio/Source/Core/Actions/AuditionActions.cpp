
#include "../CommandSchemas.h"
#include "../CommandArgumentValidator.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../PartLayer.h"
#include "../AudioEngine.h"
#include "AdvancedActionResult.h"

#include <QJsonObject>
#include "../ProjectManager.h"
#include "../ProjectTypes.h"
#include "../AuditionManager.h"
#include "../Components/VSelection.h"
#include "../LanguageContextService.h"
#include "../PlatformContextService.h"
#include "../PreviewMediaModeService.h"
#include "../CommandErrors.h"

#include <cmath>
#include <limits>
#include <optional>

namespace harken::studio {


static ActionResult auditionNotAvailable()
{
    return {false, {}, CommandError::kNotInit, "AuditionManager not available"};
}

static bool parsePositiveUint32(const QJsonValue& value, uint32_t& parsed)
{
    if (!value.isDouble())
        return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || number <= 0.0
        || number > static_cast<double>(std::numeric_limits<uint32_t>::max())
        || std::trunc(number) != number) {
        return false;
    }
    parsed = static_cast<uint32_t>(number);
    return true;
}

static bool parseExactInt64(const QJsonValue& value, int64_t& parsed)
{
    constexpr double kMaximumExactJsonInteger = 9007199254740991.0;
    if (!value.isDouble())
        return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::abs(number) > kMaximumExactJsonInteger
        || std::trunc(number) != number) {
        return false;
    }
    parsed = static_cast<int64_t>(number);
    return true;
}


void registerAuditionActions(ActionManager& mgr,
                              harken::studio::AuditionManager* auditionManager,
                              AudioEngine* engine)
{
    using namespace harken::studio;

    for (const auto* name : {"get_preview_context", "set_preview_context"}) {
        ActionDef def;
        def.id = QLatin1String(name);
        def.displayName = def.id == "get_preview_context" ? "Get Preview Context" : "Set Preview Context";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [id = def.id](const QJsonObject& args) -> ActionResult {
            const auto failure = [](const QString& code, const QString& message) {
                ActionResult result{};
                result.errorCode = code;
                result.errorMessage = message;
                return result;
            };
            QString error;
            if (!validateCommandArguments(args, commandInputSchema(id), &error))
                return failure(CommandError::kInvalidArguments, error);
            const auto* project = ProjectManager::instance().currentProject();
            if (!project)
                return failure(CommandError::kNoProjectOpen, "No project is currently open");

            auto& platforms = PlatformContextService::instance();
            auto& languages = LanguageContextService::instance();
            auto& media = PreviewMediaModeService::instance();
            const auto platform = ProjectPlatformSemantics::parseId(args.value("platform_id").toString());
            if (args.contains("platform_id") && (!platform || !ProjectPlatformSemantics::find(project->platforms, *platform)))
                return failure(CommandError::kInvalidArguments, "platform_id must identify a platform in the open project");
            const QString language = args.value("language").toString();
            if (args.contains("language") && !languages.availableLanguages().contains(language))
                return failure(CommandError::kInvalidArguments, "language must identify a language in the open project");

            if (platform)
                platforms.setPrimary(*platform);
            if (args.contains("language"))
                languages.setLanguage(language);
            if (args.contains("media_mode"))
                media.setMode(args.value("media_mode").toString() == "Converted"
                    ? PreviewMediaMode::Converted : PreviewMediaMode::Original);

            ActionResult result{};
            result.success = true;
            result.data = {{"platform_id", ProjectPlatformSemantics::idString(platforms.context().primary)},
                           {"language", languages.language()},
                           {"media_mode", media.mode() == PreviewMediaMode::Converted ? "Converted" : "Original"}};
            return result;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_get_state";
        def.displayName = "Get Audition State";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject&) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            QJsonArray auditions;
            for (const auto& info : auditionManager->getActiveAuditions()) {
                QJsonObject entry = auditionManager->previewIpcSnapshot(info.playingId);
                entry.insert(QStringLiteral("audition_id"), static_cast<int>(info.playingId));
                entry.insert(QStringLiteral("object_name"), info.objectName);
                entry.insert(QStringLiteral("game_object_id"), static_cast<double>(info.gameObjId));
                auditions.append(entry);
            }
            return {true, QJsonObject{{"auditions", auditions},
                {"active_count", auditionManager->activeAuditionCount()}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_get_position";
        def.displayName = "Get Audition Position";
        def.category = "audition";
        def.paramSchema = QJsonObject{{"audition_id", "uint32"}};
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t id = 0;
            if (!parsePositiveUint32(args["audition_id"], id))
                return {false, {}, CommandError::kInvalidArguments, "audition_id must be a positive uint32 integer"};
            const auto position = auditionManager->getPositionSamples(id);
            return {true, QJsonObject{
                {"sample_position", static_cast<double>(position.samplePosition)},
                {"time_seconds", position.timeSeconds},
                {"beat", static_cast<int>(position.beat)},
                {"bar", static_cast<int>(position.bar)},
                {"beat_fraction", static_cast<double>(position.beatFraction)},
                {"is_music", position.isMusic}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_get_speed";
        def.displayName = "Get Audition Speed";
        def.category = "audition";
        def.paramSchema = QJsonObject{{"audition_id", "uint32"}};
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t id = 0;
            if (!parsePositiveUint32(args["audition_id"], id))
                return {false, {}, CommandError::kInvalidArguments, "audition_id must be a positive uint32 integer"};
            return {true, QJsonObject{{"audition_id", static_cast<int>(id)},
                {"speed", static_cast<double>(auditionManager->getPlaybackSpeed(id))}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_play";
        def.displayName = "Audition Play";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            auto* project = ProjectManager::instance().currentProject();
            const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            if (!resolved.item)
                return {false, {}, resolved.code, resolved.message};
            if (const ProjectItem* segment = PartLayer::owningSegment(*resolved.item))
                return {false, {{"segment_id", segment->guid().toString(QUuid::WithoutBraces)}},
                        CommandError::kPlayFailed,
                        QStringLiteral("%1 only plays with its Segment. Audition %2 instead.")
                            .arg(resolved.item->name(), segment->name())};
            uint64_t gameObjId = static_cast<uint64_t>(args["game_object_id"].toDouble(0));
            std::optional<int64_t> start;
            if (args.contains(QStringLiteral("sample_position"))) {
                if (resolved.item->type != ProjectItem::Type::Segment && resolved.item->type != ProjectItem::Type::Track)
                    return {false, {}, CommandError::kInvalidArguments,
                            QStringLiteral("%1 has no timeline to start on. Only a Segment or a Track has one.")
                                .arg(resolved.item->name())};
                if (!parseExactInt64(args["sample_position"], start.emplace()))
                    return {false, {}, CommandError::kInvalidArguments, "sample_position must be an exact integer"};
            }
            uint32_t id = auditionManager->playItem(*resolved.item, gameObjId, start);
            QJsonObject data = auditionManager->previewIpcSnapshot(id);
            data.insert(QStringLiteral("audition_id"), static_cast<int>(id));
            const auto identity = objectIdentity(project, resolved.item);
            for (auto it = identity.constBegin(); it != identity.constEnd(); ++it)
                data.insert(it.key(), it.value());
            const bool pending = data.value(QStringLiteral("pending")).toBool();
            if (pending)
                data.insert(QStringLiteral("state"), QStringLiteral("queued"));
            else if (id != 0)
                data.insert(QStringLiteral("state"), QStringLiteral("playing"));
            else
                data.insert(QStringLiteral("state"), QStringLiteral("idle"));
            if (id == 0)
                return {false, data, CommandError::kPlayFailed,
                        "Failed to start playback for: " + resolved.item->name()};
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_stop";
        def.displayName = "Audition Stop";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t tid = static_cast<uint32_t>(args["audition_id"].toInteger(0));
            float fadeMs = static_cast<float>(args["fade_ms"].toDouble(0));
            if (tid == 0) {
                auditionManager->stopAll(fadeMs);
            } else {
                auditionManager->stop(tid, fadeMs);
            }
            QJsonObject data = auditionManager->stopIpcSnapshot(tid);
            data.insert("audition_id", static_cast<qint64>(tid));
            data.insert("action", tid == 0 ? "stop_all" : "stop");
            data.insert("fade_ms", static_cast<double>(fadeMs));
            if (data.value("failed_count").toInt() != 0)
                return {false, data, CommandError::kStopAuditionFailed,
                        "The audition could not be stopped. It remains available for another stop request."};
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_set_position";
        def.displayName = "Audition Set Position";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager, engine](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t tid = 0;
            if (!parsePositiveUint32(args["audition_id"], tid)) {
                return {false,
                        QJsonObject{{"state", "rejected"}},
                        CommandError::kInvalidArguments,
                        "audition_id must be a positive uint32 integer"};
            }
            int64_t samplePos = 0;
            if (!parseExactInt64(args["sample_position"], samplePos)) {
                return {false,
                        QJsonObject{{"audition_id", static_cast<int>(tid)},
                                    {"state", "rejected"}},
                        CommandError::kInvalidArguments,
                        "sample_position must be an exact integer"};
            }
            const auto result = auditionManager->setPositionSamples(tid, samplePos);
            const QString state = result.result
                    == harken::studio::bridge::kEngineOk
                ? QStringLiteral("accepted")
                : QStringLiteral("rejected");
            auto response = AdvancedActionDetail::fromEngineResult(
                engine && engine->isInitialized(), result.result,
                QJsonObject{{"audition_id", static_cast<int>(tid)},
                            {"sample_position", static_cast<double>(samplePos)},
                            {"audition_seek_request_id",
                             QString::number(result.requestId)},
                            {"state", state}},
                QStringLiteral("Set audition position"));
            if (response.success) {
                response.data.insert("async", true);
                response.data.insert("operation_id", QString::number(result.requestId));
                response.data.insert("operation", QJsonObject{
                    {"status_command", "audition_get_seek_status"},
                    {"status_args", QJsonObject{{"audition_seek_request_id", QString::number(result.requestId)}}}});
            }
            return response;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_get_seek_status";
        def.displayName = "Get Audition Seek Status";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            const QString id = args.value("audition_seek_request_id").toString();
            bool valid = false;
            const auto requestId = id.toULongLong(&valid);
            if (!valid || requestId == 0 || QString::number(requestId) != id)
                return {false, {}, CommandError::kInvalidArguments, "audition_seek_request_id must be a positive decimal request ID"};
            const auto status = auditionManager->seekStatus(requestId);
            if (!status)
                return {false, {}, CommandError::kNotFound, "Audition seek request is unknown or its completed result has expired"};
            QJsonObject progress{{"audition_seek_request_id", id}, {"in_progress", status->inProgress}};
            if (!status->inProgress) {
                QJsonObject completed{{"status", status->applied ? "ok" : "error"},
                    {"result", QJsonObject{
                        {"audition_id", static_cast<qint64>(status->playingId)},
                        {"audition_seek_request_id", id},
                        {"sample_position", static_cast<qint64>(status->samplePosition)},
                        {"engine_result", static_cast<int32_t>(status->result)},
                        {"state", status->applied ? "applied" : "failed"}}}};
                if (!status->applied) {
                    completed.insert("code", CommandError::kSeekFailed);
                    completed.insert("message", "The audition seek was not applied.");
                }
                progress.insert("result", completed);
            }
            return {true, progress};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_set_speed";
        def.displayName = "Audition Set Speed";
        def.category = "audition";
        def.paramSchema = QJsonObject{{"audition_id", "uint32"}, {"speed", "float"}};
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t tid = static_cast<uint32_t>(args["audition_id"].toInteger(0));
            float speed = static_cast<float>(args["speed"].toDouble(1.0));
            if (tid == 0)
                return {false, {}, CommandError::kInvalidArguments, "audition_id required"};
            auditionManager->setPlaybackSpeed(tid, speed);
            return {true, QJsonObject{{"audition_id", static_cast<int>(tid)}, {"speed", static_cast<double>(speed)}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_close";
        def.displayName = "Audition Close";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            uint32_t tid = static_cast<uint32_t>(args["audition_id"].toInteger(0));
            if (tid == 0)
                return {false, {}, CommandError::kInvalidArguments, "audition_id required"};
            auditionManager->closeAudition(tid);
            return {true, QJsonObject{{"audition_id", static_cast<int>(tid)}, {"action", "closed"}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "audition_reset";
        def.displayName = "Audition Reset";
        def.category = "audition";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [auditionManager, engine](const QJsonObject& args) -> ActionResult {
            if (!auditionManager) return auditionNotAvailable();
            if (!engine) return {false, {}, CommandError::kEngineNotAvailable, "AudioEngine is not available"};
            auto* project = ProjectManager::instance().currentProject();
            const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            ProjectItem* item = resolved.item;
            if (!item)
                return {false, {}, resolved.code, resolved.message};
            if (item->type != ProjectItem::Type::Container)
                return {false, {}, CommandError::kInvalidArguments, "selected item is not a Container"};
            const auto* selection = item->comp<VSelection>();
            if (!selection || selection->mode == SelectionMode::Match || selection->mode == SelectionMode::Blend)
                return {false, {}, CommandError::kInvalidArguments, "Container has no selection memory"};
            if (harken::studio::types::IsNull(item->runtimeId()))
                return {false, {}, CommandError::kNotReady, "Container has no runtime identity"};
            const auto barrier = engine->currentWorldPlaybackBarrier();
            if (barrier.state != RuntimeSyncCoordinator::RevisionBarrierState::Ready) {
                QJsonObject data{
                    {"runtime_sync_status", static_cast<int>(barrier.failure)},
                    {"project_session_id", QString::number(barrier.projectSessionId)},
                    {"authoring_revision", QString::number(barrier.requiredRevision)}};
                if (barrier.state == RuntimeSyncCoordinator::RevisionBarrierState::Pending)
                    return {false, data, CommandError::kRuntimeSyncPending,
                        "The current project is still being prepared for reset. The reset has not been applied."};
                return {false, data, CommandError::kRuntimeSyncFailed, "The current project could not be prepared for reset."};
            }
            const int32_t status = auditionManager->resetPreviewContainer(
                item->runtimeId());
            if (harken::studio::AuditionManager::previewResetSucceeded(status))
                return {true, QJsonObject{{"status", status}}};
            if (harken::studio::AuditionManager::previewResetBackpressured(status))
                return {false, {}, "BACKPRESSURE", "Preview reset was backpressured"};
            return {false, {}, CommandError::kResetFailed, "Preview reset refused"};
        };
        mgr.registerAction(def);
    }
}

}
