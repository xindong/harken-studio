#pragma once

#include "ObjectId.h"
#include <string>

namespace harken::studio {

enum class PackMediaLocation { Embedded, SeparateMediaFile };
enum class PackMediaReadMode { Resident, Stream };

struct PackSoundMediaReference {
    types::ObjectId soundId{};
    types::ObjectId mediaId{};
    std::string language;
    PackMediaLocation location = PackMediaLocation::Embedded;
    PackMediaReadMode readMode = PackMediaReadMode::Resident;
};

}
