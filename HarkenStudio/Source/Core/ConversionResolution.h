#pragma once

#include "Components/VConversion.h"
#include "ProjectPlatform.h"

namespace harken::studio {

struct ProjectData;
struct ProjectItem;

namespace ReferenceSlotResolution {
struct ResolutionScope;
}

struct ResolvedConversion
{
    ConversionFormat format = ConversionFormat::PCM;
    std::optional<int> vorbisQuality = defaultConversionQuality(format);
    std::uint32_t sampleRate = 0;
    QUuid conversionGuid;

    bool operator==(const ResolvedConversion&) const = default;
};

struct ConversionSnapshot
{
    QUuid conversionGuid;
    ConversionConfig config;
};

std::optional<ConversionSnapshot> captureConversion(
    const ReferenceSlotResolution::ResolutionScope& scope, QString* error = nullptr);

std::optional<ResolvedConversion> resolveConversion(
    const ConversionSnapshot& snapshot, const AssetInfo& source, QString* error = nullptr);

std::optional<ResolvedConversion> resolveConversion(
    const ProjectData& project, const ProjectItem& sound,
    ProjectPlatformId platform, const AssetInfo& source, QString* error = nullptr);

}
