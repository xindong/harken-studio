#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "FieldGroupProjectAdapter.h"
#include "../CommandErrors.h"

namespace harken::studio {

void IPCServer::registerSpatialHandlers()
{

    commandHandlers_["get_binaural_status"] = [this](const QJsonObject&) {
        if (!engine_) return errorResponse(CommandError::kEngineNotAvailable, "AudioEngine not available");
        auto status = engine_->getBinauralStatus();
        return successResponse(QJsonObject{
            {"hrtf_loaded", status.hrtfLoaded},
            {"measurements", static_cast<int>(status.measurements)},
            {"ir_length", static_cast<int>(status.irLength)},
            {"sample_rate", status.sampleRate}
        });
    };

    commandHandlers_["get_attenuation_distance_scaling"] = [this](const QJsonObject& args) {
        auto* project = ProjectManager::instance().currentProject();
        if (!project) return errorResponse(CommandError::kNoProjectOpen, "No project open");

        QString path = args["path"].toString();
        if (path.isEmpty()) return errorResponse(CommandError::kInvalidArguments, "path required");

        const auto resolved = resolveObject(project, path);
        auto* item = resolved.item;
        if (!item) return errorResponse(resolved.code, resolved.message);

        FieldGroupScope scope;
        if (args.contains("platform_id")) {
            const auto platform = ProjectPlatformSemantics::parseId(args.value("platform_id").toString());
            if (!platform || !ProjectPlatformSemantics::find(project->platforms, *platform))
                return errorResponse(CommandError::kInvalidArguments, "platform_id must identify a project platform");
            scope = toFieldGroupGuid(*platform);
        }
        const auto snapshot = buildFieldGroupEffectiveSnapshot(*project, scope);
        if (!snapshot.ok())
            return errorResponse(CommandError::kInvalidFieldGroups, snapshot.diagnostics.front().message);
        const auto definition = snapshot.definitions.find(toFieldGroupGuid(item->guid()));
        if (definition == snapshot.definitions.end())
            return errorResponse(CommandError::kNoComponent, "Item has no spatial field group");
        QJsonObject result{{"path", path},
            {"attenuation_distance_scaling", definition->second.spatialRating.spatialAttenuationDistanceScaling}};
        if (scope)
            result.insert("platform_id", args.value("platform_id"));
        else
            result.insert("scope", "Shared");
        return successResponse(result);
    };
}

}
