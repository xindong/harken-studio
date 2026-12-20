
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../ObjectRegistry.h"
#include "../BindingEditing.h"
#include "../CurveSemantics.h"
#include "../ProjectManager.h"
#include "../Components/VMixNode.h"
#include "../CommandErrors.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QUuid>

#include <cmath>

namespace harken::studio {

namespace {

bool finiteNumber(const QJsonValue& value)
{
    return value.isDouble() && std::isfinite(value.toDouble());
}

bool validCurveTupleArray(const QJsonValue& value, int tupleSize, int maxSize)
{
    if (!value.isArray()) return false;
    const QJsonArray tuples = value.toArray();
    if (tuples.size() > maxSize) return false;
    for (const QJsonValue& tupleValue : tuples) {
        if (!tupleValue.isArray()) return false;
        const QJsonArray tuple = tupleValue.toArray();
        if (tuple.size() < tupleSize) return false;
        for (int i = 0; i < tupleSize; ++i)
            if (!finiteNumber(tuple.at(i))) return false;
    }
    return true;
}

bool isBindableAddress(const BindingAddress& address)
{
    return BindingContractSemantics::isBindable(
        BindingContractSemantics::derive(address));
}

bool validBindingJson(ProjectManager* projectManager, const QJsonValue& value)
{
    if (!value.isObject()) return false;
    const QJsonObject binding = value.toObject();
    const auto address = BindingSemantics::parseAddress(binding);
    if (!address || !isBindableAddress(*address)) return false;
    if (!binding.value(QStringLiteral("variable")).isString()) return false;
    const QUuid variableId = QUuid::fromString(
        binding.value(QStringLiteral("variable")).toString());
    const ProjectItem* variable = projectManager->findItemByGuid(variableId);
    if (variableId.isNull() || !variable
        || variable->type != ProjectItem::Type::Variable) return false;
    const QJsonArray range = binding.value(QStringLiteral("range")).toArray();
    if (range.size() != 2 || !finiteNumber(range.at(0)) || !finiteNumber(range.at(1)))
        return false;
    const QJsonValue curveValue = binding.value(QStringLiteral("curve"));
    if (!curveValue.isObject()) return false;
    const QJsonObject curve = curveValue.toObject();
    const QJsonValue points = curve.value(QStringLiteral("points"));
    if (!validCurveTupleArray(points, 2, kCurveMaxPoints)
        || points.toArray().size() < 2) return false;
    const QJsonValue handles = curve.value(QStringLiteral("handles"));
    return validCurveTupleArray(handles, 4, kCurveMaxPoints - 1)
        && handles.toArray().size() == points.toArray().size() - 1;
}

ActionResult resolveBindingHost(const QJsonObject& args, ProjectItem*& item)
{
    auto* project = ProjectManager::instance().currentProject();
    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    if (!resolved.item)
        return {false, {}, resolved.code, resolved.message};
    item = resolved.item;
    return {true, {}};
}

QJsonObject hostData(const ProjectItem* item)
{
    return objectIdentity(ProjectManager::instance().currentProject(), item);
}

ActionResult snapshotResult(ProjectItem* item, const BindingLedger& oldLedger,
                            const QString& undoText)
{
    const QJsonArray oldValue = oldLedger.toJson();
    const QJsonArray newValue = item->comp<VMixNode>()->bindings.toJson();
    ActionResult result;
    result.success = true;
    result.data = hostData(item);
    result.data[QStringLiteral("count")] = newValue.size();
    if (oldValue == newValue)
        return result;
    const QUuid guid = item->guid();
    auto apply = [guid](const QJsonArray& value) {
        ProjectItem* target = ProjectManager::instance().findItemByGuid(guid);
        BindingEditing::apply(target, BindingLedger::fromJson(value));
    };
    result.undoFn = [apply, oldValue]() { apply(oldValue); };
    result.redoFn = [apply, newValue]() { apply(newValue); };
    result.undoText = undoText;
    result.mergeId = 0;
    result.authoringWriteSet = QSet<QUuid>{item->guid()};
    return result;
}

QString undoTextOf(const QJsonObject& args, const QString& fallback)
{
    const QString text = args.value(QStringLiteral("undo_text")).toString();
    return text.isEmpty() ? fallback : text;
}

ActionResult replaceLedger(ProjectItem* item, const QJsonArray& input, const QString& undoText)
{
    auto* mix = BindingEditing::ledgerHost(item, BindingEditing::hostClassOf(item));
    if (!mix) return {false, {}, CommandError::kNoComponent, "No MixNode on binding host"};
    auto* projectManager = &ProjectManager::instance();
    for (const QJsonValue& binding : input)
        if (!validBindingJson(projectManager, binding))
            return {false, {}, CommandError::kInvalidArguments, "Invalid binding ledger"};
    const BindingLedger oldLedger = mix->bindings;
    BindingLedger replacement = BindingLedger::fromJson(input);
    QList<QUuid> bindingIds;
    for (const auto& binding : replacement.entries()) bindingIds.append(binding.guid);
    if (!projectManager->currentProject()->registry().subobjectIdsAvailable(bindingIds, item->guid(), ObjectKind::Binding))
        return {false, {}, CommandError::kIdInUse, "Binding guid is already in use"};
    if (!BindingEditing::apply(
            item, replacement, ActionManager::instance().executeOriginator()))
        return {false, {}, CommandError::kInvalidArguments, "Invalid binding ledger"};
    return snapshotResult(item, oldLedger, undoText);
}

}

void registerBindingActions(ActionManager& mgr)
{
    {
        ActionDef def;
        def.id = "set_binding";
        def.displayName = "Set Binding";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* item = nullptr;
            const auto host = resolveBindingHost(args, item);
            if (!host.success) return host;
            auto* mix = BindingEditing::ledgerHost(item, BindingEditing::hostClassOf(item));
            if (!mix) return {false, {}, CommandError::kNoComponent, "No MixNode on binding host"};
            ParameterBindingDef binding = ParameterBindingDef::fromJson(
                args.value(QStringLiteral("binding")));
            if (!binding.typed || !isBindableAddress(binding.address))
                return {false, {}, CommandError::kInvalidArguments, "Invalid binding"};
            if (!ProjectManager::instance().currentProject()->registry().subobjectIdsAvailable(
                    {binding.guid}, item->guid(), ObjectKind::Binding))
                return {false, {}, CommandError::kIdInUse, "Binding guid is already in use"};
            const BindingLedger oldLedger = mix->bindings;
            if (!BindingEditing::upsert(
                    item, std::move(binding),
                    ActionManager::instance().executeOriginator()))
                return {false, {}, CommandError::kInvalidArguments, "Invalid binding"};
            return snapshotResult(item, oldLedger, undoTextOf(args, QStringLiteral("Set Binding")));
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_binding";
        def.displayName = "Remove Binding";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* item = nullptr;
            const auto host = resolveBindingHost(args, item);
            if (!host.success) return host;
            auto* mix = BindingEditing::ledgerHost(item, BindingEditing::hostClassOf(item));
            if (!mix) return {false, {}, CommandError::kNoComponent, "No MixNode on binding host"};
            auto* project = ProjectManager::instance().currentProject();
            const auto bindingRef = resolveChild(project, args.value(QStringLiteral("binding_id")).toString(), ObjectKind::Binding, item);
            if (bindingRef.guid.isNull())
                return {false, {}, bindingRef.code, bindingRef.message};
            harken::studio::types::ObjectId runtimeStableId = runtimeObjectId(bindingRef.guid);
            const BindingLedger oldLedger = mix->bindings;
            if (!BindingEditing::remove(
                    item, runtimeStableId,
                    ActionManager::instance().executeOriginator()))
                return {false, {}, CommandError::kObjectNotFound, "Binding not found"};
            return snapshotResult(item, oldLedger, undoTextOf(args, QStringLiteral("Remove Binding")));
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "clear_bindings";
        def.displayName = "Clear Bindings";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* item = nullptr;
            const auto host = resolveBindingHost(args, item);
            if (!host.success) return host;
            const auto address = BindingSemantics::parseAddress(args);
            if (!address)
                return {false, {}, CommandError::kInvalidArguments, "address is required"};
            auto* mix = BindingEditing::ledgerHost(item, *address);
            if (!mix) return {false, {}, CommandError::kNoComponent, "No MixNode on binding host"};
            const BindingLedger oldLedger = mix->bindings;
            if (!BindingEditing::removeAll(
                    item, *address,
                    ActionManager::instance().executeOriginator()))
                return {false, {}, CommandError::kNotFound, "No bindings at address"};
            return snapshotResult(item, oldLedger, undoTextOf(args, QStringLiteral("Clear Bindings")));
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "reorder_bindings";
        def.displayName = "Reorder Bindings";
        def.category = "project";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* item = nullptr;
            const auto host = resolveBindingHost(args, item);
            if (!host.success) return host;
            const auto address = BindingSemantics::parseAddress(args);
            if (!address)
                return {false, {}, CommandError::kInvalidArguments, "address is required"};
            auto* mix = BindingEditing::ledgerHost(item, *address);
            if (!mix) return {false, {}, CommandError::kNoComponent, "No MixNode on binding host"};
            const int fromLocal = args.value(QStringLiteral("from")).toInt(-1);
            const int toLocal = args.value(QStringLiteral("to")).toInt(-1);
            const BindingLedger oldLedger = mix->bindings;
            if (!BindingEditing::reorder(
                    item, *address, fromLocal, toLocal,
                    ActionManager::instance().executeOriginator()))
                return {false, {}, CommandError::kInvalidArguments, "Invalid binding reorder"};
            return snapshotResult(item, oldLedger, undoTextOf(args, QStringLiteral("Reorder Bindings")));
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_modulator_binding";
        def.displayName = "Set Modulator Binding";
        def.category = "advanced";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* item = nullptr;
            const auto host = resolveBindingHost(args, item);
            if (!host.success) return host;
            const QJsonArray input = args.contains(QStringLiteral("bindings"))
                ? args.value(QStringLiteral("bindings")).toArray()
                : args.value(QStringLiteral("modulators")).toArray();
            return replaceLedger(
                item, input, undoTextOf(args, QStringLiteral("Set Modulator Binding")));
        };
        mgr.registerAction(def);
    }
}

}
