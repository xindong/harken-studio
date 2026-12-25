#pragma once

#include "ProjectPlatform.h"
#include "ProjectTypes.h"

#include <harken_studio_build/MusicProgram.h>

#include <QString>

#include <optional>
#include <unordered_set>

namespace harken::studio::bridge {
struct CanonicalRuntimeProjectSourceIndexV1;
}

namespace harken::studio::MusicDefinition {

struct Source
{
    const bridge::CanonicalRuntimeProjectSourceIndexV1& index;
    const std::unordered_set<ProjectItem*>& included;
    PlatformScope scope;
};

// What the engine cannot play yet. It is reported on the object instead of being written as
// something that sounds different.
std::optional<QString> limitation(const ProjectItem& item, const Source& source);
std::optional<QString> quantizeLimitation(const ProjectItem& reference, QuantizeTiming timing);

// The engine takes a project as a whole, so whatever it would refuse has to be left out: content it
// cannot play, and parts without the Segment and the Containers that play them.
bool isSupported(ProjectItem& item, const Source& source);
bool isConnected(const ProjectItem& item, const Source& source);

// The Pack program of one Container, Track or Segment.
std::optional<build::MusicProgram> define(ProjectItem& item, const Source& source, QString* error);

}
