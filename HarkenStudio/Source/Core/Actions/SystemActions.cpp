
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../ProjectManager.h"
#include "../AudioEngine.h"
#include "../AuditionManager.h"
#include "Core/HarkenMath.h"
#include "../CommandErrors.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QDir>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QMetaObject>
#include <QDateTime>
#include <QDebug>
#include <QThread>
#include <QPointer>
#include <QUuid>

#include <cstdint>
#include <cmath>

namespace harken::studio {


static ActionResult engineNotAvailable()
{
    return {false, {}, CommandError::kEngineNotAvailable, "AudioEngine is not available"};
}

static bool listenerVector(const QJsonObject& args, const QString& key,
                           harken::studio::Vec3* value, bool required = false)
{
    if (!args.contains(key)) return !required;
    if (!args.value(key).isArray()) return false;
    const auto array = args.value(key).toArray();
    if (array.size() != 3) return false;
    float components[3];
    for (int i = 0; i < 3; ++i) {
        if (!array[i].isDouble()) return false;
        components[i] = static_cast<float>(array[i].toDouble());
        if (!std::isfinite(components[i])) return false;
    }
    *value = {components[0], components[1], components[2]};
    return true;
}

static ActionResult playbackResult(const AudioEngine::PlaybackStartResult& result, QJsonObject data)
{
    data.insert(QStringLiteral("engine_result"), static_cast<qint32>(result.engineResult));
    if (result.engineResult != harken::studio::bridge::kEngineOk)
        return {false, data, CommandError::kPlayFailed, "The runtime rejected the playback request"};
    return {true, data};
}



void registerSystemActions(ActionManager& mgr,
                           AudioEngine* engine,
                           harken::studio::AuditionManager* audition,
                           QMap<quintptr, QJsonObject>* activePlaybacks)
{
    const QPointer<harken::studio::AuditionManager> auditionGuard(audition);

    {
        ActionDef def;
        def.id = "init_engine";
        def.displayName = "Initialize Engine";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (engine->isInitialized()) {
                if (engine->isSimulationMode())
                    return {false, {{"initialized", false}}, CommandError::kEngineNotAvailable,
                            "The audio runtime is unavailable. Call shutdown_engine before retrying init_engine."};
                if (!args.isEmpty())
                    return {false, {{"initialized", true}}, CommandError::kAlreadyInitialized,
                            "The audio runtime is already initialized. Call shutdown_engine before changing initialization settings."};
                return {true, {{"initialized", true}, {"already_initialized", true}}};
            }
            harken::studio::bridge::EngineSessionConfig config;
            config.sampleRate = args["sample_rate"].toInt(0);
            config.bufferSize = args["buffer_size"].toInt(0);
            config.maxVoices = args["max_voices"].toInt(64);
            const QString deviceMode = args.value("device_mode").toString("real");
            if (deviceMode != "real" && deviceMode != "null" && deviceMode != "null_realtime")
                return {false, {}, CommandError::kInvalidArguments, "device_mode must be real, null or null_realtime"};
            config.deviceMode = deviceMode == "null" ? harken::studio::bridge::EngineDeviceMode::Null
                : deviceMode == "null_realtime" ? harken::studio::bridge::EngineDeviceMode::NullRealtime
                                                : harken::studio::bridge::EngineDeviceMode::Real;
            if (!engine->initialize(config))
                return {false, {{"initialized", false}}, CommandError::kInitFailed, "Failed to initialize audio engine"};
            if (engine->isSimulationMode()) {
                engine->shutdown();
                return {false, {{"initialized", false}}, CommandError::kEngineNotAvailable,
                        "The audio runtime could not initialize. Check the audio device or use device_mode null for silent execution."};
            }
            return {true, {{"initialized", true}, {"device_mode", deviceMode}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "shutdown_engine";
        def.paramSchema = commandInputSchema(def.id);
        def.displayName = "Shutdown Engine";
        def.category = "system";
        def.undoable = false;
        def.handler = [engine](const QJsonObject&) -> ActionResult {
            if (!engine) return engineNotAvailable();
            engine->shutdown();
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "start_output";
        def.paramSchema = commandInputSchema(def.id);
        def.displayName = "Start Audio Output";
        def.category = "system";
        def.undoable = false;
        def.handler = [engine](const QJsonObject&) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized())
                return {false, {}, CommandError::kNotInitialized, "Audio engine is not initialized"};
            bool success = engine->startOutput();
            if (success)
                return {true, QJsonObject{{"playing", true}}};
            return {false, {}, CommandError::kStartOutputFailed, "Failed to start audio output"};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "stop_output";
        def.paramSchema = commandInputSchema(def.id);
        def.displayName = "Stop Audio Output";
        def.category = "system";
        def.undoable = false;
        def.handler = [engine](const QJsonObject&) -> ActionResult {
            if (!engine) return engineNotAvailable();
            engine->stopOutput();
            return {true, QJsonObject{{"playing", false}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "post_action";
        def.displayName = "Post Action";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine, auditionGuard](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            QString name = args["name"].toString();
            const bool reference = name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
                || name.contains(QLatin1Char(':')) || !QUuid::fromString(name).isNull();
            if (reference) {
                const auto resolved = resolveObject(ProjectManager::instance().currentProject(), name);
                if (!resolved.item || resolved.item->type != ProjectItem::Type::Action)
                    return {false, {}, resolved.item ? CommandError::kInvalidArguments : resolved.code,
                            resolved.item ? QStringLiteral("Object is not an Action") : resolved.message};
                name = resolved.item->name();
            }
            if (name.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Action name is required"};
            auto result = engine->playByNameDetailed(name);
            if (auditionGuard && result.playbackHandle != 0)
                auditionGuard->registerExternalPlayback(name, result.playbackHandle);
            return playbackResult(result, QJsonObject{
                {"action_handle", static_cast<qint64>(result.playbackHandle)},
                {"action_name",   name},
                {"has_sound",    result.hasSound}
            });
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "post_action_3d";
        def.displayName = "Post Action 3D";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine, activePlaybacks](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            QString name = args["name"].toString();
            const bool reference = name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
                || name.contains(QLatin1Char(':')) || !QUuid::fromString(name).isNull();
            if (reference) {
                const auto resolved = resolveObject(ProjectManager::instance().currentProject(), name);
                if (!resolved.item || resolved.item->type != ProjectItem::Type::Action)
                    return {false, {}, resolved.item ? CommandError::kInvalidArguments : resolved.code,
                            resolved.item ? QStringLiteral("Object is not an Action") : resolved.message};
                name = resolved.item->name();
            }
            if (name.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Action name is required"};
            float x = args["x"].toDouble(0.0);
            float y = args["y"].toDouble(0.0);
            float z = args["z"].toDouble(0.0);
            harken::studio::Vec3 position(x, y, z);
            const auto result = engine->playByName3DDetailed(name, position);
            const quintptr handle = result.playbackHandle;
            if (activePlaybacks && handle != 0) {
                (*activePlaybacks)[handle] = QJsonObject{
                    {"handle", static_cast<qint64>(handle)},
                    {"name", name},
                    {"position", QJsonArray{x, y, z}},
                    {"type", "emitter"}
                };
            }
            return playbackResult(result, QJsonObject{
                {"action_handle", static_cast<qint64>(handle)},
                {"action_name", name},
                {"position", QJsonArray{x, y, z}}
            });
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "stop_action";
        def.displayName = "Stop Action";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            qint64 handle = args["handle"].toInteger(0);
            float fadeMs = static_cast<float>(args["fade_ms"].toDouble(0.0));
            if (handle == 0)
                return {false, {}, CommandError::kInvalidArguments,
                        "handle is required"};
            const auto result = engine->stopPlayback(static_cast<quintptr>(handle), fadeMs);
            QJsonObject data{{"engine_result", static_cast<int32_t>(result)}};
            if (result != harken::studio::bridge::kEngineOk
                && result != harken::studio::bridge::kEngineStaleHandle) {
                data.insert("state", "rejected");
                return {false, data, CommandError::kStopActionFailed, "The runtime rejected the playback stop"};
            }
            data.insert("state", result == harken::studio::bridge::kEngineStaleHandle
                ? "stopped" : "stopping");
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "stop_all";
        def.displayName = "Stop All Actions";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine, auditionGuard, activePlaybacks](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            float fadeMs = static_cast<float>(args["fade_ms"].toDouble(0.0));
            if (!engine->stopAll(fadeMs))
                return {false, {}, CommandError::kStopAllFailed, "The runtime rejected the stop request"};
            if (activePlaybacks) activePlaybacks->clear();
            if (auditionGuard)
                auditionGuard->stopAll(fadeMs);
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_listener";
        def.displayName = "Set Listener Transform";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            harken::studio::Vec3 pos, forward(0, 0, -1), up(0, 1, 0);
            if (!listenerVector(args, "pos", &pos, true)
                || !listenerVector(args, "forward", &forward)
                || !listenerVector(args, "up", &up))
                return {false, {}, CommandError::kInvalidArguments, "Listener vectors must contain three finite numbers"};
            if (!engine->setListenerTransform(pos, forward, up))
                return {false, {}, CommandError::kSetListenerFailed, "The runtime rejected the listener transform"};
            return {true, QJsonObject{
                {"position", QJsonArray{pos.x, pos.y, pos.z}},
                {"forward", QJsonArray{forward.x, forward.y, forward.z}},
                {"up", QJsonArray{up.x, up.y, up.z}}
            }};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_action_position";
        def.displayName = "Set Action Position";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine, activePlaybacks](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            qint64 handle = args["handle"].toInteger(0);
            float x = args["x"].toDouble(0.0);
            float y = args["y"].toDouble(0.0);
            float z = args["z"].toDouble(0.0);
            if (handle == 0)
                return {false, {}, CommandError::kInvalidArguments,
                        "handle is required"};
            harken::studio::Vec3 position(x, y, z);
            if (!engine->setPlaybackPosition(static_cast<quintptr>(handle), position))
                return {false, {}, CommandError::kSetActionPositionFailed, "The runtime rejected the playback position"};
            if (activePlaybacks && activePlaybacks->contains(static_cast<quintptr>(handle)))
                (*activePlaybacks)[static_cast<quintptr>(handle)]["position"] = QJsonArray{x, y, z};
            return {true, QJsonObject{
                {"handle", handle},
                {"position", QJsonArray{x, y, z}}
            }};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "add_listener";
        def.displayName = "Add Listener";
        def.category = "system";
        def.undoable = false;
        def.handler = [engine](const QJsonObject&) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint32_t id = engine->addListener();
            if (id == UINT32_MAX)
                return {false, {}, CommandError::kCapabilityUnavailable, "The runtime supports only the primary listener"};
            return {true, QJsonObject{{"listener_id", static_cast<int>(id)}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_listener";
        def.displayName = "Remove Listener";
        def.category = "system";
        def.paramSchema = QJsonObject{{"listener_id", "uint32"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            engine->removeListener(static_cast<uint32_t>(args["listener_id"].toInt()));
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_listener_position";
        def.displayName = "Set Listener Position";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            const auto requestedId = args.value("listener_id").toInteger(-1);
            if (requestedId < 0 || requestedId > UINT32_MAX)
                return {false, {}, CommandError::kInvalidArguments, "listener_id must be an unsigned integer"};
            const auto listenerId = static_cast<uint32_t>(requestedId);
            if (!engine->isListenerActive(listenerId))
                return {false, {}, CommandError::kListenerNotActive,
                    QString("listener_id %1 is not active").arg(listenerId)};
            harken::studio::Vec3 pos, forward(0, 0, -1), up(0, 1, 0);
            if (!listenerVector(args, "pos", &pos, true)
                || !listenerVector(args, "forward", &forward)
                || !listenerVector(args, "up", &up))
                return {false, {}, CommandError::kInvalidArguments, "Listener vectors must contain three finite numbers"};
            if (!engine->setListenerPositionById(listenerId, pos.x, pos.y, pos.z,
                                                forward.x, forward.y, forward.z,
                                                up.x, up.y, up.z))
                return {false, {}, CommandError::kSetListenerFailed, "The runtime rejected the listener transform"};
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_game_object_listeners";
        def.displayName = "Set Game Object Listeners";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}, {"listener_ids", "array"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint64_t goId = static_cast<uint64_t>(args["game_object_id"].toDouble());
            QJsonArray ids = args["listener_ids"].toArray();
            std::vector<uint32_t> listenerIds;
            for (const auto& v : ids) listenerIds.push_back(static_cast<uint32_t>(v.toInt()));
            engine->setGameObjectListeners(goId, listenerIds.data(),
                                           static_cast<uint32_t>(listenerIds.size()));
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_listener_spatialization";
        def.displayName = "Set Listener Spatialization";
        def.category = "system";
        def.paramSchema = QJsonObject{{"listener_id", "uint32"}, {"spatialized", "bool"},
                                      {"panning_rule", "uint8"}, {"speaker_config", "uint8"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint32_t listenerId = static_cast<uint32_t>(args["listener_id"].toInt(0));
            bool spatialized = args["spatialized"].toBool(true);
            uint8_t panningRule = static_cast<uint8_t>(args["panning_rule"].toInt(0));
            uint8_t speakerConfig = static_cast<uint8_t>(args["speaker_config"].toInt(0));
            engine->setListenerSpatialization(listenerId, spatialized, panningRule, speakerConfig);
            return {true, QJsonObject{
                {"listener_id", static_cast<int>(listenerId)},
                {"spatialized", spatialized},
                {"panning_rule", panningRule},
                {"speaker_config", speakerConfig}
            }};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_multi_position";
        def.displayName = "Set Multi-Position";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}, {"positions", "array"}, {"type", "uint8"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint64_t goId = static_cast<uint64_t>(args["game_object_id"].toDouble());
            QJsonArray posArr = args["positions"].toArray();
            std::vector<float> positions;
            for (const auto& v : posArr) positions.push_back(v.toDouble());
            uint32_t count = static_cast<uint32_t>(positions.size()) / 6;
            uint8_t type = static_cast<uint8_t>(args["type"].toInt(0));
            engine->setMultiPosition(goId, positions.data(), count, type);
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "clear_multi_position";
        def.displayName = "Clear Multi-Position";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint64_t goId = static_cast<uint64_t>(args["game_object_id"].toDouble());
            engine->clearMultiPosition(goId);
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_automation_path";
        def.displayName = "Set Automation Path";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}, {"points", "array"},
                                      {"interpolation", "uint8"}, {"loop", "bool"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint64_t goId = static_cast<uint64_t>(args["game_object_id"].toDouble());
            QJsonArray ptArr = args["points"].toArray();
            std::vector<float> points;
            for (const auto& v : ptArr) points.push_back(v.toDouble());
            uint32_t count = static_cast<uint32_t>(points.size()) / 5;
            uint8_t interp = static_cast<uint8_t>(args["interpolation"].toInt(0));
            uint8_t loop = args["loop"].toBool(false) ? 1 : 0;
            engine->setAutomationPath(goId, points.data(), count, interp, loop);
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "start_automation";
        def.displayName = "Start Automation";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            engine->startAutomation(static_cast<uint64_t>(args["game_object_id"].toDouble()));
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "stop_automation";
        def.displayName = "Stop Automation";
        def.category = "system";
        def.paramSchema = QJsonObject{{"game_object_id", "uint64"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            engine->stopAutomation(static_cast<uint64_t>(args["game_object_id"].toDouble()));
            return {true, QJsonObject{}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "load_pack";
        def.displayName = "Load Pack";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            QString path = args["path"].toString();
            if (path.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Pack path is required"};
            harken::studio::bridge::EngineResult result = harken::studio::bridge::kEngineOk;
            bool success = engine->loadPack(path, &result);
            if (success)
                return {true, QJsonObject{{"path", path}, {"loaded", true}}};
            return {false, QJsonObject{{"runtime_result", static_cast<qint32>(result)}}, CommandError::kLoadPackFailed,
                    QString("Failed to load pack: %1").arg(path)};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "unload_pack";
        def.displayName = "Unload Pack";
        def.category = "system";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            QString path = args["path"].toString();
            if (path.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Pack path is required"};
            harken::studio::bridge::EngineResult result = harken::studio::bridge::kEngineOk;
            if (!engine->unloadPack(path, &result))
                return {false, QJsonObject{{"runtime_result", static_cast<qint32>(result)}}, CommandError::kUnloadPackFailed, QString("Failed to unload pack: %1").arg(path)};
            return {true, QJsonObject{{"path", path}, {"unloaded", true}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_pack_routing_priority";
        def.displayName = "Set Pack Routing Priority";
        def.category = "system";
        def.paramSchema = QJsonObject{{"pack_name", "string"}, {"priority", "int"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kEngineNotAvailable, "PackManager not available"};
            const QString packName = args["pack_name"].toString();
            if (packName.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "pack_name is required"};
            int priority = args["priority"].toInt(0);
            if (!engine->setPackRoutingPriority(packName, priority))
                return {false, {}, CommandError::kEngineNotAvailable, "PackManager not available"};
            return {true, QJsonObject{{"pack_name", packName}, {"priority", priority}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_cpu_budget_config";
        def.displayName = "Set CPU Budget Config";
        def.category = "system";
        def.paramSchema = QJsonObject{{"escalation_pct", "float"}, {"recovery_pct", "float"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kEngineNotInitialized, "Engine not initialized"};
            float escalation = static_cast<float>(args.value("escalation_pct").toDouble(80.0));
            float recovery = static_cast<float>(args.value("recovery_pct").toDouble(60.0));
            if (escalation <= recovery || escalation > 100.0f || recovery < 0.0f)
                return {false, {}, CommandError::kInvalidArguments, "escalation_pct must be > recovery_pct, both in [0,100]"};
            if (!engine->setCpuBudgetConfig(escalation, recovery))
                return {false, {}, CommandError::kNotAvailable, "MixerThread not available"};
            return {true, QJsonObject{
                {"escalation_pct", static_cast<double>(escalation)},
                {"recovery_pct", static_cast<double>(recovery)}
            }};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_memory_budget_limit";
        def.displayName = "Set Memory Budget Limit";
        def.category = "system";
        def.paramSchema = QJsonObject{{"category", "uint32"}, {"max_bytes", "uint64"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kEngineNotInitialized, "Engine not initialized"};
            uint32_t category = static_cast<uint32_t>(args.value("category").toInt(-1));
            double maxBytesD = args.value("max_bytes").toDouble(0.0);
            if (category >= 8)
                return {false, {}, CommandError::kInvalidArguments, "category must be 0-7"};
            uint64_t maxBytes = static_cast<uint64_t>(maxBytesD);
            if (engine->setMemoryBudgetLimit(category, maxBytes) != harken::studio::bridge::kEngineOk)
                return {false, {}, CommandError::kSetFailed, "Failed to set memory budget limit"};
            return {true, QJsonObject{
                {"category", static_cast<int>(category)},
                {"max_bytes", static_cast<double>(maxBytes)}
            }};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_listener_output_bus";
        def.displayName = "Set Listener Output Bus";
        def.category = "system";
        def.paramSchema = QJsonObject{{"listener_id", "uint32"}, {"bus_id", "string"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kEngineNotInitialized, "Engine not initialized"};
            uint32_t listenerId = static_cast<uint32_t>(args.value("listener_id").toInt(-1));
            const auto resolved = resolveObject(ProjectManager::instance().currentProject(), args.value(QStringLiteral("bus_id")).toString());
            if (!resolved.item || resolved.item->type != ProjectItem::Type::Bus)
                return {false, {}, resolved.item ? CommandError::kInvalidArguments : resolved.code,
                        resolved.item ? QStringLiteral("bus_id must identify a Bus") : resolved.message};
            if (engine->setListenerOutputBus(listenerId, resolved.item->runtimeId()) != harken::studio::bridge::kEngineOk)
                return {false, {}, CommandError::kSetFailed, "Failed to set listener output bus"};
            QJsonObject data = objectIdentity(ProjectManager::instance().currentProject(), resolved.item);
            data.insert(QStringLiteral("listener_id"), static_cast<int>(listenerId));
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_spatial_fallback_policy";
        def.displayName = "Set Spatial Fallback Policy";
        def.category = "system";
        def.paramSchema = QJsonObject{{"policy", "string"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!args.contains("policy"))
                return {false, {}, CommandError::kInvalidArguments, "Required: policy"};
            const QString policyStr = args["policy"].toString().toLower();
            uint8_t policy;
            if (policyStr == "retry") policy = 0;
            else if (policyStr == "channel_fallback") policy = 1;
            else if (policyStr == "silent") policy = 2;
            else return {false, {}, CommandError::kInvalidArguments, "Unknown policy: " + policyStr};
            if (!engine->setSpatialFallbackPolicy(policy))
                return {false, {}, CommandError::kObjectRouterUnavailable, "ObjectRouter not initialized"};
            static const char* policyNames[] = {"retry", "channel_fallback", "silent"};
            return {true, QJsonObject{{"policy", policyNames[policy]}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "open_remote_connect";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.requiresDesktop = true;
        def.displayName = "Open Remote Connect";
        def.category = "system";
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "watch_parameter";
        def.displayName = "Watch Parameter";
        def.category = "system";
        def.paramSchema = QJsonObject{{"runtime_object_id", "uint32"}, {"param_id", "uint32"}, {"watch_type", "uint8"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            uint32_t objectId = args["runtime_object_id"].toInt(0);
            uint32_t paramId = args["param_id"].toInt(0);
            uint8_t type = static_cast<uint8_t>(args["watch_type"].toInt(0));
            int32_t slot = engine->watchParameter(objectId, paramId, type);
            if (slot == INT32_MIN)
                return {false, {}, CommandError::kNotInit, "LiveParameterInspector not available"};
            if (slot < 0) return {false, {}, "FULL", "Watch list full (max 64)"};
            return {true, QJsonObject{{"slot", slot}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "unwatch_parameter";
        def.displayName = "Unwatch Parameter";
        def.category = "system";
        def.paramSchema = QJsonObject{{"runtime_object_id", "uint32"}, {"param_id", "uint32"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kNotInit, "LiveParameterInspector not available"};
            uint32_t objectId = args["runtime_object_id"].toInt(0);
            uint32_t paramId = args["param_id"].toInt(0);
            engine->unwatchParameter(objectId, paramId);
            return {true, QJsonObject{{"removed", true}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_monitor_filter";
        def.displayName = "Set Monitor Filter";
        def.category = "system";
        def.paramSchema = QJsonObject{{"mask", "uint64"}, {"mask_hex", "string"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kNotInit, "HarkenSystem not available"};
            uint64_t mask = 0;
            if (args.contains("mask_hex")) {
                bool ok = false;
                mask = args["mask_hex"].toString().toULongLong(&ok, 16);
                if (!ok) return {false, {}, CommandError::kInvalidArguments, "Invalid hex mask"};
            } else {
                mask = static_cast<uint64_t>(args["mask"].toDouble(0xFFFFFFFFFFFFFFFF));
            }
            engine->setMonitorFilterMask(mask);
            return {true, QJsonObject{{"mask", QString::number(mask, 16)}}};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_metering_interval";
        def.displayName = "Set Metering Interval";
        def.category = "system";
        def.paramSchema = QJsonObject{{"interval_ms", "uint32"}};
        def.undoable = false;
        def.handler = [engine](const QJsonObject& args) -> ActionResult {
            if (!engine) return engineNotAvailable();
            if (!engine->isInitialized() || engine->isSimulationMode())
                return {false, {}, CommandError::kNotInit, "HarkenSystem not available"};
            uint32_t intervalMs = static_cast<uint32_t>(args["interval_ms"].toInt(16));
            engine->setMeteringInterval(intervalMs);
            return {true, QJsonObject{{"interval_ms", static_cast<int>(intervalMs)}}};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "switch_layout";
        def.requiresDesktop = true;
        def.displayName = "Switch Layout";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "reset_layout";
        def.requiresDesktop = true;
        def.displayName = "Reset Layout";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "toggle_panel";
        def.requiresDesktop = true;
        def.displayName = "Toggle Panel";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "open_curve_editor";
        def.requiresDesktop = true;
        def.displayName = "Open Curve Editor";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "save_named_layout";
        def.requiresDesktop = true;
        def.displayName = "Save Named Layout";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "load_named_layout";
        def.requiresDesktop = true;
        def.displayName = "Load Named Layout";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "delete_named_layout";
        def.requiresDesktop = true;
        def.displayName = "Delete Named Layout";
        def.category = "ui_control";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }
}

}
