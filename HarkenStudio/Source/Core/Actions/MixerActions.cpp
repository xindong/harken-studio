
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../IPC/LegacySessionHandles.h"
#include "../ActionManager.h"
#include "../AudioEngine.h"
#include "../BusRouteGraph.h"
#include "../PlayablePropertyAuthoringV1.h"
#include "../ProjectManager.h"
#include "../NameValidator.h"
#include "../UndoCommands.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../Components/VBus.h"
#include "ActionSelectors.h"
#include "MixerActions.h"

#include <QJsonArray>
#include <QSet>
#include <cmath>
#include <functional>
#include <optional>

namespace harken::studio {

namespace {

std::optional<float> readSendLevel(const QJsonObject& args)
{
    const auto value = args.value("level");
    if (value.isUndefined()) return 1.0f;
    if (!value.isDouble() || value.toDouble() < 0.0) return std::nullopt;
    const auto level = static_cast<float>(value.toDouble());
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

ProjectItem* findBusByLegacyHandle(ProjectManager& pm, uint32_t handle)
{
    return LegacySessionHandles::findBus(pm.currentProject(), handle);
}

void restoreSendState(const BusSendState& state)
{
    auto& manager = ProjectManager::instance();
    auto* item = manager.findItemByGuid(state.bus);
    if (!item || !restoreBusSendState(*item, state)) return;
    item->markDirty();
    ProjectManager::syncPlayablePropertyToRuntime(item, static_cast<uint8_t>(
        harkenplayableproperties::PlayablePropertyIdV1::Sends));
    emit manager.busChanged(item->guid(), QStringLiteral("send"));
}

}

QString unsupportedBusPropertiesKey(const QJsonObject& args)
{
    static const QSet<QString> supported{
        QStringLiteral("bus_id"), QStringLiteral("preview"), QStringLiteral("volume"),
        QStringLiteral("pitch"), QStringLiteral("pan"),
        QStringLiteral("mute"), QStringLiteral("solo"),
        QStringLiteral("outputBusVolume")};
    for (auto it = args.constBegin(); it != args.constEnd(); ++it)
        if (!supported.contains(it.key())) return it.key();
    return {};
}

ActionResult applyBusPropertiesArgs(const QJsonObject& args, const QObject* originator)
{
    auto& pm = ProjectManager::instance();
    if (!pm.currentProject())
        return {false, {}, "NO_PROJECT", "No project open"};
    const QString unsupportedKey = unsupportedBusPropertiesKey(args);
    if (!unsupportedKey.isEmpty())
        return {false, {}, "PROPERTY_NOT_SUPPORTED",
                QString("Bus property '%1' is not supported by set_bus_properties")
                    .arg(unsupportedKey)};

    const auto busIdValue = args.value("bus_id");
    const double busIdNumber = busIdValue.toDouble();
    if (!busIdValue.isDouble() || busIdNumber < 1.0 || busIdNumber > 4294967295.0
        || std::trunc(busIdNumber) != busIdNumber)
        return {false, {}, "INVALID_ARGS", "bus_id must be a positive uint32 integer"};
    const auto busId = static_cast<uint32_t>(busIdNumber);
    auto* busItem = findBusByLegacyHandle(pm, busId);
    auto* bus = busItem ? busItem->comp<VBus>() : nullptr;
    auto* mix = busItem ? busItem->comp<VMixNode>() : nullptr;
    if (!bus || !mix)
        return {false, {}, "BUS_NOT_FOUND", QString("Bus ID %1 not found").arg(busId)};

    const bool hasVolume = args.contains("volume");
    const bool hasPitch  = args.contains("pitch");
    const bool hasPan    = args.contains("pan");
    const bool hasMute   = args.contains("mute");
    const bool hasSolo   = args.contains("solo");
    const bool hasObv    = args.contains("outputBusVolume");
    if (!hasVolume && !hasPitch && !hasPan
        && !hasMute && !hasSolo && !hasObv)
        return {false, {}, "INVALID_ARGS",
                "At least one of volume/pitch/pan/mute/solo/outputBusVolume is required"};

    for (const auto* name : {"volume", "pitch", "pan", "outputBusVolume"}) {
        const auto value = args.value(QLatin1String(name));
        if (!value.isUndefined() && (!value.isDouble()
            || !std::isfinite(static_cast<float>(value.toDouble()))))
            return {false, {}, "INVALID_ARGS", QString("%1 must be a finite number").arg(QLatin1String(name))};
    }
    for (const auto* name : {"mute", "solo"}) {
        const auto value = args.value(QLatin1String(name));
        if (!value.isUndefined() && !value.isBool())
            return {false, {}, "INVALID_ARGS", QString("%1 must be a boolean").arg(QLatin1String(name))};
    }

    const float oldPan = bus->pan;
    const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*busItem);
    auto snapshot = [&](const QString& propertyName)
        -> std::optional<PlayablePropertyStateV1> {
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
        if (!locator || !field) return std::nullopt;
        return PlayablePropertyAuthoringV1::readProperty(
            *busItem, *locator, field->id, std::nullopt);
    };
    const auto oldVolume = hasVolume ? snapshot(QStringLiteral("volume")) : std::nullopt;
    const auto oldPitch = hasPitch ? snapshot(QStringLiteral("pitch")) : std::nullopt;
    const auto oldObv = hasObv
        ? snapshot(QStringLiteral("outputBusVolume")) : std::nullopt;
    if ((hasVolume && !oldVolume) || (hasPitch && !oldPitch) || (hasObv && !oldObv))
        return {false, {}, "INVALID_STATE", "Cannot capture the bus properties before editing"};
    const bool oldMute = pm.auditionOverlay().isMuted(busItem->runtimeId());
    const bool oldSolo = pm.auditionOverlay().isSoloed(busItem->runtimeId());

    const float newVolume = hasVolume ? static_cast<float>(args["volume"].toDouble()) : 0.0f;
    const float newPitch = hasPitch ? static_cast<float>(args["pitch"].toDouble()) : 0.0f;
    const float newPan = hasPan ? static_cast<float>(args["pan"].toDouble()) : oldPan;
    const float newObv = hasObv ? static_cast<float>(args["outputBusVolume"].toDouble()) : 0.0f;

    ActionResult r;
    r.success = true;
    r.data = QJsonObject{
        {"bus_id", static_cast<qint64>(busId)},
        {"message", "Properties updated"}
    };

    int changedCount = (hasVolume ? 1 : 0) + (hasPitch ? 1 : 0)
        + (hasPan ? 1 : 0) + (hasObv ? 1 : 0);
    QString propKey;
    if (changedCount == 1) {
        if (hasVolume) propKey = "volume";
        else if (hasPitch) propKey = "pitch";
        else if (hasPan) propKey = "pan";
        else if (hasObv) propKey = "outputBusVolume";
    }

    const QUuid busGuid = busItem->guid();
    auto restorePlayable = [busGuid](const QString& propertyName,
                                     const std::optional<PlayablePropertyStateV1>& state) {
        ProjectItem* item = ProjectManager::instance().findItemByGuid(busGuid);
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
        const auto locator = item
            ? PlayablePropertyAuthoringV1::definitionLocator(*item) : std::nullopt;
        if (!item || !field || !locator || !state) return false;
        return PlayablePropertyAuthoringV1::restoreProperty(
            *item, *locator, field->id, *state, std::nullopt);
    };

    auto undoFn = [busGuid,
                   hasVolume, hasPitch, hasPan, hasObv,
                   oldVolume, oldPitch, oldPan, oldObv,
                   restorePlayable]() {
        auto& pmm = ProjectManager::instance();
        auto live = [&](const QString& propertyName) {
            if (ProjectItem* item = pmm.findItemByGuid(busGuid)) {
                pmm.pushBusPropertyLive(item, propertyName);
                emit pmm.busChanged(item->guid(), propertyName);
            }
        };
        if (hasVolume) {
            if (!restorePlayable(QStringLiteral("volume"), oldVolume))
                pmm.setBusVolumeInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("volume"));
        }
        if (hasPitch) {
            if (!restorePlayable(QStringLiteral("pitch"), oldPitch))
                pmm.setBusPitchInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("pitch"));
        }
        if (hasPan) pmm.setBusPanInternal(busGuid, oldPan);
        if (hasObv) {
            if (!restorePlayable(QStringLiteral("outputBusVolume"), oldObv))
                pmm.setBusOutputBusVolumeInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("outputBusVolume"));
        }
    };
    auto redoFn = [busGuid,
                   hasVolume, hasPitch, hasPan, hasObv,
                   newVolume, newPitch, newPan, newObv]() {
        auto& pmm = ProjectManager::instance();
        if (hasVolume) pmm.setBusVolumeInternal(busGuid, newVolume);
        if (hasPitch) pmm.setBusPitchInternal(busGuid, newPitch);
        if (hasPan) pmm.setBusPanInternal(busGuid, newPan);
        if (hasObv) pmm.setBusOutputBusVolumeInternal(busGuid, newObv);
    };

    const bool applied = (!hasVolume || pm.setBusVolumeInternal(busGuid, newVolume, originator))
        && (!hasPitch || pm.setBusPitchInternal(busGuid, newPitch, originator))
        && (!hasPan || pm.setBusPanInternal(busGuid, newPan, originator))
        && (!hasMute || pm.setBusMuteInternal(busGuid, args["mute"].toBool(), originator))
        && (!hasSolo || pm.setBusSoloInternal(busGuid, args["solo"].toBool(), originator))
        && (!hasObv || pm.setBusOutputBusVolumeInternal(busGuid, newObv, originator));
    if (!applied) {
        undoFn();
        if (hasMute) pm.setBusMuteInternal(busGuid, oldMute, originator);
        if (hasSolo) pm.setBusSoloInternal(busGuid, oldSolo, originator);
        return {false, {}, "SET_PROPERTY_FAILED", "Bus property update failed; previous values were restored"};
    }
    if (changedCount == 0) return r;

    r.undoFn = std::move(undoFn);
    r.redoFn = std::move(redoFn);
    r.undoText = changedCount == 1
        ? QObject::tr("Set Bus %1").arg(propKey)
        : QObject::tr("Set Bus Properties");
    r.authoringWriteSet = QSet<QUuid>{busGuid};
    return r;
}

void registerMixerActions(ActionManager& mgr,
                          AudioEngine* engine,
                          ProjectManager* projectManager,
                          MainWindow* mainWindow)
{

    {
        ActionDef def;
        def.id = "set_bus_mute";
        def.displayName = "Set Bus Mute";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(), args["bus_name"].toString(), ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            if (!args["mute"].isBool())
                return {false, {}, "INVALID_ARGS", "mute is required and must be a boolean"};
            bool mute = args["mute"].toBool();
            const QUuid busGuid = selected.item->guid();

            if (!ProjectManager::instance().setBusMuteInternal(busGuid, mute))
                return {false, {}, "SET_PROPERTY_FAILED", "Failed to write bus mute"};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"bus", selected.name}, {"bus_guid", selected.item->guid().toString(QUuid::WithoutBraces)},
                                 {"mute", mute}, {"success", true}};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_solo";
        def.displayName = "Set Bus Solo";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(), args["bus_name"].toString(), ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            if (!args["solo"].isBool())
                return {false, {}, "INVALID_ARGS", "solo is required and must be a boolean"};
            bool solo = args["solo"].toBool();
            const QUuid busGuid = selected.item->guid();

            if (!ProjectManager::instance().setBusSoloInternal(busGuid, solo))
                return {false, {}, "SET_PROPERTY_FAILED", "Failed to write bus solo"};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"bus", selected.name}, {"bus_guid", selected.item->guid().toString(QUuid::WithoutBraces)},
                                 {"solo", solo}, {"success", true}};
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "create_bus";
        def.displayName = "Create Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};

            QString name = args["name"].toString("New Bus");
            uint32_t parentBusId = static_cast<uint32_t>(args["parent_bus_id"].toInteger(
                static_cast<qint64>(LegacySessionHandles::kMasterBusAlias)));

            ProjectItem* parent = findBusByLegacyHandle(pm, parentBusId);
            if (!parent)
                return {false, {}, "CREATE_FAILED",
                        QString("Parent bus ID %1 not found").arg(parentBusId)};

            // Surface the specific validation reason (e.g. ASCII-only) in the
            // result so an AI caller can correct the name; createItem otherwise
            // reports it only via errorOccurred, which never reaches the caller.
            NameValidator::Result vr;
            if (!NameValidator::validateItemName(name, ProjectItem::Type::Bus, &vr))
                return {false, {}, "INVALID_NAME", NameValidator::resultMessage(vr)};

            ProjectItem* busItem = pm.createItem(parent, name, ProjectItem::Type::Bus);
            if (!busItem)
                return {false, {}, "CREATE_FAILED",
                        QString("Failed to create bus '%1'").arg(name)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"bus_id", static_cast<qint64>(LegacySessionHandles::handleFor(pm.currentProject(), busItem))},
                {"name", busItem->name()},
                {"parent_bus_id", static_cast<qint64>(parentBusId)}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "delete_bus";
        def.displayName = "Delete Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};

            uint32_t busId = static_cast<uint32_t>(args["bus_id"].toInteger());
            ProjectItem* busItem = findBusByLegacyHandle(pm, busId);
            if (!busItem)
                return {false, {}, "DELETE_FAILED", QString("Bus ID %1 not found").arg(busId)};

            if (!pm.deleteItem(busItem))
                return {false, {}, "DELETE_FAILED", QString("Failed to delete bus ID %1").arg(busId)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"bus_id", static_cast<qint64>(busId)}, {"message", "Bus deleted"}};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "move_bus";
        def.displayName = "Move Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};

            uint32_t busId = static_cast<uint32_t>(args["bus_id"].toInteger());
            uint32_t newParentId = static_cast<uint32_t>(args["new_parent_bus_id"].toInteger());

            auto* busItem = findBusByLegacyHandle(pm, busId);
            if (!busItem) return {false, {}, "BUS_NOT_FOUND", QString("Bus ID %1 not found").arg(busId)};
            auto* newParent = findBusByLegacyHandle(pm, newParentId);
            if (!newParent) return {false, {}, "BUS_NOT_FOUND", QString("Parent bus ID %1 not found").arg(newParentId)};

            if (!pm.moveItem(busItem, newParent))
                return {false, {}, "MOVE_FAILED", QString("Failed to move bus ID %1").arg(busId)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"bus_id", static_cast<qint64>(busId)},
                {"new_parent_bus_id", static_cast<qint64>(newParentId)}
            };
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "rename_bus";
        def.displayName = "Rename Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};

            uint32_t busId = static_cast<uint32_t>(args["bus_id"].toInteger());
            QString newName = args["new_name"].toString();

            auto* busItem = findBusByLegacyHandle(pm, busId);
            if (!busItem) return {false, {}, "BUS_NOT_FOUND", QString("Bus ID %1 not found").arg(busId)};

            NameValidator::Result vr;
            if (!NameValidator::validateItemName(newName, ProjectItem::Type::Bus, &vr))
                return {false, {}, "INVALID_NAME", NameValidator::resultMessage(vr)};

            if (!pm.renameItem(busItem, newName))
                return {false, {}, "RENAME_FAILED",
                        QString("Failed to rename bus ID %1 to '%2'").arg(busId).arg(newName)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{{"bus_id", static_cast<qint64>(busId)}, {"new_name", busItem->name()}};
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_send";
        def.displayName = "Set Send";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(), args.value("src_bus").toString());
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            const QString srcBusName = selected.name;
            if (!args.contains("target_bus_id"))
                return {false, {}, "INVALID_ARGS", "target_bus_id is required"};

            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, "BUS_NOT_FOUND", QString("Send source '%1' not found").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, "FIELD_GROUP_COMMAND_REQUIRED",
                        "Use field group commands to edit Send"};

            const uint32_t targetBusId = static_cast<uint32_t>(args.value("target_bus_id").toInteger());
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, "INVALID_ARGS", "Invalid send type or duckTarget"};
            auto& pm = ProjectManager::instance();
            auto* targetBusItem = findBusByLegacyHandle(pm, targetBusId);
            if (!targetBusItem || !targetBusItem->comp<VBus>())
                return {false, {}, "BUS_NOT_FOUND", QString("Send target bus %1 not found").arg(targetBusId)};
            if (srcBusItem->guid() == targetBusItem->guid())
                return {false, {}, "INVALID_ARGS", "src_bus and target_bus_id cannot be the same bus"};

            const auto level = readSendLevel(args);
            if (!level)
                return {false, {}, "INVALID_ARGS", "level must be a finite, non-negative linear gain"};
            const uint32_t srcBusId = LegacySessionHandles::handleFor(pm.currentProject(), srcBusItem);
            const auto before = captureBusSendState(*srcBusItem);
            if (!before)
                return {false, {}, "INVALID_SEND_STATE", "Unable to read Send configuration"};

            if (!pm.upsertSendInternal(srcBusItem->guid(), targetBusItem->guid(), *level, type, duckTarget))
                return {false, {}, "SEND_REJECTED",
                        QString("Send %1 -> %2 rejected: invalid volume, target, output conflict, or routing cycle")
                            .arg(srcBusName).arg(targetBusId)};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"src_bus", srcBusName},
                {"src_bus_guid", srcBusItem->guid().toString(QUuid::WithoutBraces)},
                {"type", sendTypeName(type)}, {"duckTarget", duckTarget},
                {"src_bus_id", static_cast<qint64>(srcBusId)},
                {"target_bus_id", static_cast<qint64>(targetBusId)},
                {"level", *level}
            };
            r.undoFn = [state = *before]() { restoreSendState(state); };
            r.redoFn = [state = *captureBusSendState(*srcBusItem)]() { restoreSendState(state); };
            r.undoText = QObject::tr("Add Send");
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_send";
        def.displayName = "Remove Send";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(), args.value("src_bus").toString());
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            const QString srcBusName = selected.name;
            if (!args.contains("target_bus_id"))
                return {false, {}, "INVALID_ARGS", "target_bus_id is required"};

            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, "BUS_NOT_FOUND", QString("Send source '%1' not found").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, "FIELD_GROUP_COMMAND_REQUIRED",
                        "Use field group commands to edit Send"};

            const uint32_t targetBusId = static_cast<uint32_t>(args.value("target_bus_id").toInteger());
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, "INVALID_ARGS", "Invalid send type or duckTarget"};

            auto& pm = ProjectManager::instance();
            auto* targetBusItem = findBusByLegacyHandle(pm, targetBusId);
            const QUuid targetBusGuid = targetBusItem ? targetBusItem->guid() : QUuid();
            const uint32_t srcBusId = LegacySessionHandles::handleFor(pm.currentProject(), srcBusItem);
            const auto before = captureBusSendState(*srcBusItem);
            if (!before)
                return {false, {}, "INVALID_SEND_STATE", "Unable to read Send configuration"};
            if (targetBusGuid.isNull() || !findBusRoute(*before, targetBusGuid, type, duckTarget))
                return {false, {}, "SEND_NOT_FOUND",
                        QString("Send %1 -> %2 not found").arg(srcBusName).arg(targetBusId)};
            if (!pm.removeSendInternal(srcBusItem->guid(), targetBusGuid, type, duckTarget))
                return {false, {}, "SEND_REJECTED", "Unable to remove Send"};

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"src_bus", srcBusName},
                {"src_bus_guid", srcBusItem->guid().toString(QUuid::WithoutBraces)},
                {"type", sendTypeName(type)}, {"duckTarget", duckTarget},
                {"src_bus_id", static_cast<qint64>(srcBusId)},
                {"target_bus_id", static_cast<qint64>(targetBusId)},
                {"removed", true}
            };
            r.undoFn = [state = *before]() { restoreSendState(state); };
            r.redoFn = [state = *captureBusSendState(*srcBusItem)]() { restoreSendState(state); };
            r.undoText = QObject::tr("Remove Send");
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_send_level";
        def.displayName = "Set Send Level";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(), args.value("src_bus").toString());
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            const QString srcBusName = selected.name;
            if (!args.contains("target_bus_id"))
                return {false, {}, "INVALID_ARGS", "target_bus_id is required"};

            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, "BUS_NOT_FOUND", QString("Send source '%1' not found").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, "FIELD_GROUP_COMMAND_REQUIRED",
                        "Use field group commands to edit Send"};

            const uint32_t targetBusId = static_cast<uint32_t>(args.value("target_bus_id").toInteger());
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, "INVALID_ARGS", "Invalid send type or duckTarget"};
            const auto level = readSendLevel(args);
            if (!level)
                return {false, {}, "INVALID_ARGS", "level must be a finite, non-negative linear gain"};

            auto& pm = ProjectManager::instance();
            auto* targetBusItem = findBusByLegacyHandle(pm, targetBusId);
            const QUuid targetBusGuid = targetBusItem ? targetBusItem->guid() : QUuid();
            const auto state = captureBusSendState(*srcBusItem);
            const auto route = (state && !targetBusGuid.isNull())
                ? findBusRoute(*state, targetBusGuid, type, duckTarget) : std::nullopt;
            if (!route)
                return {false, {}, "SEND_NOT_FOUND",
                        QString("Send %1 -> %2 not found").arg(srcBusName).arg(targetBusId)};
            const float oldLevel = VMixNode::dbToLinear(route->sendLevelDb);

            const uint32_t srcBusId = LegacySessionHandles::handleFor(pm.currentProject(), srcBusItem);
            const QUuid srcBusGuid = srcBusItem->guid();
            if (!pm.upsertSendInternal(srcBusGuid, targetBusGuid, *level, type, duckTarget))
                return {false, {}, "SEND_REJECTED", "Unable to update Send"};

            UndoRedoManager::instance().push(
                new BusPropertyChangeCommand(srcBusGuid,
                    QString("sendLevel_%1_%2_%3").arg(targetBusGuid.toString(QUuid::WithoutBraces))
                        .arg(sendTypeName(type)).arg(duckTarget),
                    static_cast<double>(oldLevel), static_cast<double>(*level),
                    [targetBusGuid, type, duckTarget](const QUuid& bGuid, const QVariant& val) {
                        float lvl = val.toFloat();
                        ProjectManager::instance().upsertSendInternal(bGuid, targetBusGuid, lvl, type, duckTarget);
                    },
                    QObject::tr("Set Send Level")));

            ActionResult r;
            r.success = true;
            r.data = QJsonObject{
                {"src_bus", srcBusName},
                {"src_bus_guid", srcBusItem->guid().toString(QUuid::WithoutBraces)},
                {"type", sendTypeName(type)}, {"duckTarget", duckTarget},
                {"src_bus_id", static_cast<qint64>(srcBusId)},
                {"target_bus_id", static_cast<qint64>(targetBusId)},
                {"level", *level}
            };
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_bus_properties";
        def.displayName = "Set Bus Properties";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            return applyBusPropertiesArgs(args, ActionManager::instance().executeOriginator());
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_pitch";
        def.displayName = "Set Bus Pitch";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};
            const QJsonValue centsValue = args.value("cents");
            const float cents = static_cast<float>(centsValue.toDouble());
            if (!centsValue.isDouble() || !std::isfinite(cents))
                return {false, {}, "INVALID_ARGS",
                        "cents is required and must be a finite number"};
            const auto selected = resolveProjectSelector(
                pm.currentProject(), args["bus_name"].toString(), ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            auto* busItem = selected.item;
            QJsonObject busArgs;
            busArgs.insert("bus_id", static_cast<qint64>(LegacySessionHandles::handleFor(pm.currentProject(), busItem)));
            busArgs.insert("pitch", cents);
            ActionResult r = applyBusPropertiesArgs(
                busArgs, ActionManager::instance().executeOriginator());
            if (r.success)
                r.data = QJsonObject{{"bus", busItem->name()}, {"bus_guid", busItem->guid().toString(QUuid::WithoutBraces)},
                                     {"cents", cents}};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_volume_db";
        def.displayName = "Set Bus Volume (dB)";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, "NO_PROJECT", "No project open"};
            const auto selected = resolveProjectSelector(
                pm.currentProject(), args["bus_name"].toString(), ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            auto* busItem = selected.item;
            const auto dbValue = args.value("db");
            const float db = static_cast<float>(dbValue.toDouble());
            if (!dbValue.isDouble() || !std::isfinite(db))
                return {false, {}, "INVALID_ARGS", "db is required and must be a finite number"};
            ActionResult r = applyBusPropertiesArgs(
                {{"bus_id", static_cast<qint64>(LegacySessionHandles::handleFor(pm.currentProject(), busItem))}, {"volume", db}},
                ActionManager::instance().executeOriginator());
            if (!r.success) return r;
            r.data = QJsonObject{{"bus", busItem->name()}, {"bus_guid", busItem->guid().toString(QUuid::WithoutBraces)},
                                 {"bus_volume_db", busItem->comp<VMixNode>()->volume}};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_send_filter";
        def.displayName = "Set Send Filter";
        def.category = "mixer";
        def.paramSchema = QJsonObject{{"src_bus", "string"}, {"slot", "int"}, {"lpf_hz", "float"}, {"hpf_hz", "float"}};
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const QString srcBus = args.value("src_bus").toString().trimmed();
            if (srcBus.isEmpty())
                return {false, {}, "INVALID_ARGS", "src_bus is required"};
            const auto selected = resolveProjectSelector(
                ProjectManager::instance().currentProject(),
                srcBus, ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            if (!args.contains("slot"))
                return {false, {}, "INVALID_ARGS", "slot (0-3) is required"};

            const int32_t slot = args.value("slot").toInt(-1);
            if (slot < 0 || slot > 3)
                return {false, {}, "INVALID_ARGS", "slot must be 0-3"};

            for (const auto& field : {"lpf_hz", "hpf_hz"}) {
                const QJsonValue value = args.value(QLatin1String(field));
                if (!value.isUndefined() && (!value.isDouble()
                    || !std::isfinite(value.toDouble()) || value.toDouble() <= 0.0))
                    return {false, {}, "INVALID_ARGS",
                        QString("%1 must be a positive finite number").arg(QLatin1String(field))};
            }
            return {false, {}, "PROPERTY_NOT_SUPPORTED",
                    QString("Send Filter on Bus '%1' (%2), slot %3 is not supported")
                        .arg(selected.name,
                             selected.item->guid().toString(QUuid::WithoutBraces))
                        .arg(slot)};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "select_bus";
        def.requiresDesktop = true;
        def.displayName = "Select Bus";
        def.category = "mixer";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_output_bus_gain";
        def.displayName = "Set Output Bus Gain";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            for (auto it = args.begin(); it != args.end(); ++it)
                if (it.key() != QLatin1String("bus_name") && it.key() != QLatin1String("db"))
                    return {false, {}, "INVALID_ARGS", QString("Unknown parameter: %1").arg(it.key())};
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, "NO_PROJECT_OPEN", "No project is currently open"};

            const QString busName = args.value("bus_name").toString();
            if (busName.isEmpty())
                return {false, {}, "INVALID_ARGS", "bus_name is required (bus GUID, path, or name)"};
            const auto volumeValue = args.value("db");
            const float volume = static_cast<float>(volumeValue.toDouble());
            if (!volumeValue.isDouble() || !std::isfinite(volume))
                return {false, {}, "INVALID_ARGS", "db is required and must be a finite number"};

            ProjectData* project = projectManager->currentProject();
            const auto selected = resolveProjectSelector(project, busName, ProjectItem::Type::Bus);
            if (!selected.ok) return {false, {{"candidates", selected.candidates}}, selected.errorCode, selected.errorMessage};
            ProjectItem* item = selected.item;
            auto* mcomp = item->comp<VMixNode>();
            if (!mcomp)
                return {false, {}, "NO_AUDIO_COMPONENT", "Item has no VMixNode"};

            ActionResult r = applyBusPropertiesArgs(
                {{"bus_id", static_cast<qint64>(LegacySessionHandles::handleFor(project, item))}, {"outputBusVolume", volume}},
                ActionManager::instance().executeOriginator());
            if (!r.success) return r;

            QJsonObject result;
            result["bus_name"] = item->name();
            result["bus_guid"] = item->guid().toString(QUuid::WithoutBraces);
            result["db"] = mcomp->outputBusVolume;
            r.data = result;
            return r;
        };
        mgr.registerAction(def);
    }
}


}
