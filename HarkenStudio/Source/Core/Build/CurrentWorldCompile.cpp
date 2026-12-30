#include "Core/Build/CurrentWorldCompile.h"
#include "Core/Build/PackagingBridge.h"

#include <harken_project_schema/FrontEnd.h>
#include <harken_studio_build/WorldCodec.h>
#include <harken_studio_build/MediaContentRevision.h>
#include <harken_bus_compiler/BusCompiler.h>

#include <QDateTime>
#include <QFileInfo>

#include <algorithm>
#include <cmath>

namespace harken::studio::build {
namespace {

// The engine takes the whole project as one partition, in the same format as a content Pack.
void encodeForPreview(const CurrentWorldSyncRequest& request, CurrentWorldCompileResult& result)
{
    result.projection = harken::studio::bus_compiler::BuildPublishedBusProjectionV1(
        *request.busResult,
        harken::studio::bus_compiler::BusPublicationCapabilityVintageV1::
            TopologyVolumeSendAndEffectsNeutralOtherProperties);
    if (result.world->AttachMusic(*request.music, &result.relatedStableId)
        && EncodeCurrentWorldPartitionBody(result.world->View(), result.body))
        return;
    result.status = bridge::CurrentWorldSyncStatus::CompileFailed;
    result.world.reset();
}

}

CurrentWorldSyncRequestPtr CurrentWorldRequestCache::update(
    CurrentWorldSyncRequestPtr replacement,
    const std::vector<CurrentWorldScalarUpdate>& updates,
    bridge::CurrentWorldSyncToken token)
{
    if (replacement) {
        request_ = std::move(replacement);
        nodes_.clear();
        for (std::size_t index = 0; index < request_->project.nodes.size(); ++index)
            nodes_.emplace(request_->project.nodes[index].guid, index);
    } else if (!request_ || token.projectSessionId != token_.projectSessionId
               || token.runtimeEpoch != token_.runtimeEpoch) {
        return {};
    }
    auto candidate = std::make_shared<CurrentWorldSyncRequest>(*request_);
    if (candidate->busResult
        && candidate->busResult->projectGeneration != token.authoringRevision) {
        auto buses = std::make_shared<harken::studio::bus_compiler::CompiledBusResultV1>(
            *candidate->busResult);
        buses->projectGeneration = token.authoringRevision;
        buses->deterministicBytes = harken::studio::bus_compiler::SerializeCompiledBusResultV1(*buses);
        candidate->busResult = std::move(buses);
    }
    using Property = harkenplayableproperties::PlayablePropertyIdV1;
    for (const auto& update : updates) {
        const auto* claim = candidate->identityIndex
            ? candidate->identityIndex->find(update.stableId) : nullptr;
        if (!claim || claim->authoringGuid != update.guid
            || !std::isfinite(update.value))
            return {};
        const auto property = static_cast<Property>(update.propertyId);
        if (property != Property::Volume && property != Property::Pitch)
            return {};
        const auto found = nodes_.find(update.guid);
        if (found == nodes_.end())
            continue;
        auto& node = candidate->project.nodes[found->second];
        if (update.present) node.presence.Set(property);
        else node.presence.Clear(property);
        switch (property) {
        case Property::Volume: node.volume = update.value; break;
        case Property::Pitch: node.pitch = update.value; break;
        default: return {};
        }
    }
    request_ = candidate;
    token_ = token;
    return candidate;
}

void CurrentWorldRequestCache::acknowledgePublication(bridge::CurrentWorldSyncToken token)
{
    if (!request_ || !(token == token_) || !request_->soundPreparation)
        return;
    const auto& current = *request_->soundPreparation;
    if (std::none_of(current.sounds.begin(), current.sounds.end(),
                     [](const auto& sound) { return !sound.samples.empty(); }))
        return;
    auto preparation = std::make_shared<bridge::CurrentWorldSoundPreparation>();
    preparation->sources = current.sources;
    preparation->contentRevisions = current.contentRevisions;
    preparation->sounds.reserve(current.sounds.size());
    for (const auto& sound : current.sounds) {
        preparation->sounds.push_back({sound.binding, sound.sourcePath, {},
            sound.channels, sound.sampleRate, sound.loopStartFrame, sound.loopEndFrame});
    }
    auto request = std::make_shared<CurrentWorldSyncRequest>(*request_);
    request->soundPreparation = std::move(preparation);
    request_ = std::move(request);
}

CurrentWorldCompileResult compileCurrentWorldRequest(
    CurrentWorldSyncRequest& request, bool prepareForInstall)
{
    CurrentWorldCompileResult result;
    result.identityIndex = request.identityIndex;
    result.compileTargetProfile = request.compileTargetProfile;
    result.busResult = request.busResult;
    result.compileTargetProfileFingerprint = request.compileTargetProfile
        ? harken::studio::project_schema::compileTargetProfileFingerprintV1(
              *request.compileTargetProfile)
        : 0;
    if (!result.identityIndex || !result.compileTargetProfile
        || !request.busResult
        || request.busResult->identityIndex.get() != result.identityIndex.get()
        || request.busResult->compileTargetProfile.get()
            != result.compileTargetProfile.get())
        return result;
    if (prepareForInstall && request.soundPreparation) {
        for (const auto& source : request.soundPreparation->sources) {
            const QFileInfo file(source.path);
            if (file.isFile() != source.fileExists || file.size() != source.size
                || file.lastModified().toMSecsSinceEpoch() != source.lastModifiedMs) {
                result.requiresFullRefresh = true;
                return result;
            }
        }
    }
    const auto frontEnd = harken::studio::project_schema::CompileFrontEnd(request.project);
    if (!frontEnd.ok() || !frontEnd.project)
        return result;

    for (auto& row : request.materializations) {
        if (row.kind != harkenplayableproperties::ContentPropertyKindV1::Sound)
            continue;
        const auto suppliedRevision = request.soundContentRevisions.find(
            row.stableId);
        if (suppliedRevision != request.soundContentRevisions.end()) {
            if (suppliedRevision->second == 0) {
                result.status = bridge::CurrentWorldSyncStatus::MediaUnavailable;
                result.relatedStableId = row.stableId;
                return result;
            }
            row.contentRevision = suppliedRevision->second;
            continue;
        }
        if (prepareForInstall) {
            result.status = bridge::CurrentWorldSyncStatus::MediaUnavailable;
            result.relatedStableId = row.stableId;
            return result;
        }
        const auto source = std::find_if(
            request.soundSources.begin(), request.soundSources.end(),
            [&](const auto& candidate) {
                return candidate.stableId == row.stableId;
            });
        if (source == request.soundSources.end() || source->sourceId == 0) {
            result.status = bridge::CurrentWorldSyncStatus::MediaUnavailable;
            result.relatedStableId = row.stableId;
            return result;
        }
        const QString path = bridge::mediaRegistryFindPath(source->sourceId);
        std::vector<float> interleaved;
        int channelCount = 0;
        int sampleRate = 0;
        if (path.isEmpty()
            || !bridge::decodeAudioFileInterleaved(path, interleaved, channelCount,
                                           sampleRate)
            || channelCount <= 0 || sampleRate <= 0
            || interleaved.empty()
            || interleaved.size() % static_cast<std::size_t>(channelCount)
                != 0) {
            result.status = bridge::CurrentWorldSyncStatus::MediaUnavailable;
            result.relatedStableId = row.stableId;
            return result;
        }
        const std::uint64_t frameCount = interleaved.size()
            / static_cast<std::size_t>(channelCount);
        std::vector<const float*> channels(
            static_cast<std::size_t>(channelCount));
        for (int channel = 0; channel < channelCount; ++channel) {
            channels[static_cast<std::size_t>(channel)] =
                interleaved.data() + channel;
        }
        if (!harken::studio::build::ComputeMediaPcmContentRevisionV1(
                static_cast<std::uint32_t>(sampleRate),
                static_cast<std::uint32_t>(channelCount), frameCount,
                channels.data(), static_cast<std::uint32_t>(channelCount),
                &row.contentRevision)) {
            result.status = bridge::CurrentWorldSyncStatus::MediaUnavailable;
            result.relatedStableId = row.stableId;
            return result;
        }
    }

    auto compiled = harkencurrentworldcompiler::CompileCurrentWorldV1(
        *frontEnd.project, request.variables, request.materializations,
        request.containers, {}, request.transitions, request.actions,
        &request.busResult->idSet,
        harkencurrentworldcompiler::CompileCapacityModeV1::AuthoredContent,
        request.propertyAuthoredOrders, request.reservedPropertyAuthoredOrders, request.duckingSends, request.emitEmptySignalTables,
        request.music ? harkencurrentworldcompiler::CompileProgramsV1::Pack
                      : harkencurrentworldcompiler::CompileProgramsV1::Preview);
    if (!compiled.ok() || !compiled.world) {
        result.status = bridge::CurrentWorldSyncStatus::CompileFailed;
        result.relatedStableId = compiled.relatedStableId;
        return result;
    }
    result.status = bridge::CurrentWorldSyncStatus::Ok;
    result.world = std::move(compiled.world);
    if (prepareForInstall) encodeForPreview(request, result);
    return result;
}

bridge::CurrentWorldArtifactResult makeCurrentWorldArtifact(
    const CurrentWorldSyncRequest& request, CurrentWorldCompileResult compiled)
{
    bridge::CurrentWorldArtifactResult result;
    if (compiled.ok() && compiled.body.empty()) encodeForPreview(request, compiled);
    result.status = compiled.status;
    result.relatedStableId = compiled.relatedStableId;
    if (!compiled.ok())
        return result;
    auto& artifact = result.artifact;
    const auto& projection = compiled.projection;
    artifact.body = std::move(compiled.body);
    artifact.bodyVintage = compiled.world->View().sourceBodyVintage;
    VoiceLimitTable voiceLimits{request.voiceLimits.platformId, request.voiceLimits.globalLimit, {}};
    const auto& world = compiled.world->View();
    for (std::uint32_t i = 0; i < world.playablePropertyCount; ++i) {
        const auto rules = request.voiceLimits.sounds.find(world.playableProperties[i].stableId);
        if (rules != request.voiceLimits.sounds.end()) voiceLimits.sounds.insert(*rules);
    }
    artifact.voiceLimits = EncodeVoiceLimits(voiceLimits);
    artifact.voiceLimitVintage = HK_PACK_VOICE_LIMITS_VINTAGE;
    for (const auto& bus : projection.buses)
        artifact.buses.push_back({bus.busId, bus.parentId, bus.faderDb, bus.outputBusVolumeDb,
            bus.faderAfterSlot});
    for (const auto& send : projection.sends)
        artifact.sends.push_back({send.sourceBusId, send.targetBusId, send.sendLevelDb});
    for (const auto& effect : projection.effects) {
        const auto compiledEffect = std::find_if(request.busResult->effects.begin(),
            request.busResult->effects.end(),
            [&](const auto& candidate) { return candidate.effectId == effect.effectId; });
        artifact.effects.push_back({effect.busId, effect.effectId,
            compiledEffect == request.busResult->effects.end()
                ? harken::studio::types::ObjectId{} : compiledEffect->definitionGuid,
            effect.slot, effect.effectType, effect.descriptorVintage, effect.flags,
            effect.parameterFirst, effect.parameterCount});
    }
    for (const auto& parameter : projection.effectParameters)
        artifact.effectParameters.push_back({parameter.index, parameter.value});
    artifact.voiceEffects = request.previewEffects;
    artifact.publishedBusFingerprint = projection.fingerprint;
    artifact.compileTargetProfileFingerprint = request.compileTargetProfile
        ? harken::studio::project_schema::compileTargetProfileFingerprintV1(*request.compileTargetProfile)
        : 0;
    if (projection.compileTargetProfile) {
        const auto& profile = *projection.compileTargetProfile;
        artifact.profile = bridge::CurrentWorldArtifact::Profile{profile.vintage, profile.sampleRate,
            profile.mixLayout, profile.deviceLayout, profile.capabilityMask};
    }
    artifact.ownerBaseRevision = request.ownerBaseRevision;
    artifact.soundPreparation = request.soundPreparation;
    return result;
}

bridge::CurrentWorldSyncResult syncCurrentWorld(CurrentWorldSyncRequestPtr request,
                                        bridge::CurrentWorldSyncToken token)
{
    if (!request) {
        bridge::CurrentWorldSyncResult result;
        result.token = token;
        result.status = bridge::CurrentWorldSyncStatus::InvalidProject;
        return result;
    }
    return submitCurrentWorld(token, [&request] {
        return makeCurrentWorldArtifact(*request, compileCurrentWorldRequest(*request));
    });
}

bridge::CurrentWorldSyncResult installCompiledCurrentWorld(
    CurrentWorldSyncRequestPtr request, CurrentWorldCompileResult compiled,
    bridge::CurrentWorldSyncToken token)
{
    if (!request) {
        bridge::CurrentWorldSyncResult result;
        result.token = token;
        result.status = compiled.status;
        result.relatedStableId = compiled.relatedStableId;
        return result;
    }
    return submitCompiledCurrentWorld(makeCurrentWorldArtifact(*request, std::move(compiled)), token);
}

bridge::CurrentWorldSyncResult clearCurrentWorld(bridge::CurrentWorldSyncToken token)
{
    return closeCurrentWorld(token, [] {
        CurrentWorldSyncRequest request;
        request.busResult = std::make_shared<const harken::studio::bus_compiler::CompiledBusResultV1>();
        request.music.emplace();
        CurrentWorldCompileResult compiled;
        auto world = harkencurrentworldcompiler::CompileCurrentWorldV1(
            harken::studio::project_schema::CanonicalProject{}, {}, {}, {}, {}, {}, {}, nullptr,
            harkencurrentworldcompiler::CompileCapacityModeV1::ExplicitBudget, {}, {}, {}, false,
            harkencurrentworldcompiler::CompileProgramsV1::Pack);
        if (!world.ok() || !world.world) {
            bridge::CurrentWorldArtifactResult failed;
            failed.status = bridge::CurrentWorldSyncStatus::CompileFailed;
            return failed;
        }
        compiled.status = bridge::CurrentWorldSyncStatus::Ok;
        compiled.world = std::move(world.world);
        return makeCurrentWorldArtifact(request, std::move(compiled));
    });
}

}
