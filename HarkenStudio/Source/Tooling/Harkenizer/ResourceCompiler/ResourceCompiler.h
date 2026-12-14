#pragma once

#include <harken_studio/PackMediaReference.h>

#include <QByteArray>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ResidentVorbis.h"

namespace harkenizer::resourcecompiler {

using harken::studio::VorbisEncoder::ResidentVorbisBlob;

class MediaCache {
public:
    std::shared_ptr<const std::vector<float>> intern(
        const std::uint8_t* data, std::size_t bytes, std::uint64_t checksum);

private:
    std::mutex mutex_;
    std::unordered_multimap<std::uint64_t,
        std::shared_ptr<const std::vector<float>>> blobs_;
};

struct CompiledEntry {
    std::uint32_t kind = 0;
    std::uint32_t vintage = 1;
    harken::studio::types::ObjectId id{};
    std::uint64_t relationOrdinal = 0;
    std::vector<std::uint8_t> payload;
    QByteArray embeddedBytes;
};

bool compileEntries(const std::string& logicSections, bool resident,
                    const std::vector<harken::studio::PackSoundMediaReference>& references,
                    const std::map<harken::studio::types::ObjectId, QByteArray>& embeddedMedia,
                    std::vector<CompiledEntry>* entries, std::string* error);

}
