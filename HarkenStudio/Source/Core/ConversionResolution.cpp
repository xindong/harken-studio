#include "ConversionResolution.h"

#include "FieldGroupProjectAdapter.h"
#include "ReferenceSlotResolution.h"

#include <algorithm>

namespace harken::studio {

std::optional<ConversionSnapshot> captureConversion(
    const ReferenceSlotResolution::ResolutionScope& scope, QString* error)
{
    if (error) error->clear();
    if (!scope.subject || scope.subject->type != ProjectItem::Type::Sound) {
        if (error) *error = QStringLiteral("Conversion resolution requires a Sound");
        return std::nullopt;
    }
    const auto resolved = ReferenceSlotResolution::resolveEffectiveConversion(scope);
    if (!resolved.valid) {
        if (error) *error = resolved.error;
        return std::nullopt;
    }
    if (!resolved.target) return ConversionSnapshot{};
    const auto* conversion = resolved.target->comp<VConversion>();
    if (resolved.target->type != ProjectItem::Type::Conversion || !conversion) {
        if (error) *error = QStringLiteral("Conversion reference does not target a Conversion object");
        return std::nullopt;
    }
    if (!validateConversionConfig(conversion->config, error)) return std::nullopt;
    return ConversionSnapshot{resolved.target->guid(), conversion->config};
}

std::optional<ResolvedConversion> resolveConversion(
    const ConversionSnapshot& snapshot, const AssetInfo& source, QString* error)
{
    if (error) error->clear();
    if (snapshot.conversionGuid.isNull()) return std::nullopt;
    if (!validateConversionConfig(snapshot.config, error)) return std::nullopt;
    if (source.metadata.sampleRate == 0 || source.metadata.fileSize == 0) {
        if (error) *error = QStringLiteral("Conversion resolution requires source sample rate and file size");
        return std::nullopt;
    }
    const auto& rules = snapshot.config.rules;
    const auto rule = std::find_if(rules.begin(), rules.end(),
        [&](const auto& value) { return !value.maxBytes || source.metadata.fileSize <= *value.maxBytes; });
    const auto sampleRate = rule->sampleRate < source.metadata.sampleRate ? rule->sampleRate : 0u;
    return ResolvedConversion{rule->format, rule->vorbisQuality, sampleRate, snapshot.conversionGuid};
}

std::optional<ResolvedConversion> resolveConversion(
    const ProjectData& project, const ProjectItem& sound,
    ProjectPlatformId platform, const AssetInfo& source, QString* error)
{
    if (error) error->clear();
    if (!ProjectPlatformSemantics::find(project.platforms, platform)) {
        if (error) *error = QStringLiteral("Conversion platform does not belong to the project");
        return std::nullopt;
    }
    const auto snapshot = captureConversion(ReferenceSlotResolution::buildResolutionScope(
        project, &sound, toFieldGroupGuid(platform)), error);
    if (!snapshot) return std::nullopt;
    return resolveConversion(*snapshot, source, error);
}

}
