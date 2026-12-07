#include "harken/media/RuntimeMedia.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;

void Extract(const fs::path& input, VnSoundId id, const fs::path& output) {
    std::ifstream source(input, std::ios::binary | std::ios::ate);
    const auto length = source.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > std::vector<std::uint8_t>().max_size())
        throw std::runtime_error("Cannot read input pack");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    source.seekg(0);
    if (!source.read(reinterpret_cast<char*>(bytes.data()), length))
        throw std::runtime_error("Incomplete input pack");

    harken::PackCanonicalImage image;
    const auto result = harken::ParsePackCanonicalImage(bytes.data(), bytes.size(), &image);
    if (result != VN_OK)
        throw std::runtime_error("Invalid Studio pack (VnResult " + std::to_string(result) + ")");
    const auto it = std::find_if(image.media.begin(), image.media.end(),
        [&](const auto& row) { return row.soundId == id; });
    if (it == image.media.end()) throw std::runtime_error("Sound id has no media in this pack");
    const auto& row = *it;
    if (row.explicitMediaReference && !row.blobBytes)
        throw std::runtime_error("This Sound already refers to an external media file");
    const auto payload = std::span<const std::uint8_t>(bytes).subspan(
        static_cast<std::size_t>(row.blobOffset), static_cast<std::size_t>(row.blobBytes));
    std::vector<std::uint8_t> converted;
    auto runtimeMedia = payload;
    if (row.explicitMediaReference) {
        harken::RuntimeMedia media;
        if (harken::OpenRuntimeMedia(harken::MakePackSpanSource(payload), 0, payload.size(), SIZE_MAX, media) != VN_OK ||
            media.metadataHash != row.blobChecksum)
            throw std::runtime_error("Invalid embedded runtime media metadata");
        std::array<std::uint8_t, HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES> block;
        auto hash = harken::kFnv1a64OffsetBasis;
        const auto length = media.payload->ByteCount();
        for (std::uint64_t offset = 0; offset < length;) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), length - offset));
            if (harken::ReadStreamBytes(*media.payload, offset, block.data(), count, {}) != harken::StreamReadStatus::Ok)
                throw std::runtime_error("Invalid embedded runtime media block");
            hash = harken::Fnv1a64(block.data(), count, hash);
            offset += count;
        }
        if (hash != media.payloadChecksum) throw std::runtime_error("Invalid embedded runtime media checksum");
    } else {
        const auto loop = harken::CanonicalPcmLoop(row);
        const harken::RuntimeMediaInfo info{row.sampleRate, row.channelCount, row.sampleFormat,
            row.frameCount, loop.startFrame, loop.endFrame};
        if (harken::BuildRuntimeMedia(info, payload, converted) != VN_OK)
            throw std::runtime_error("Cannot convert the media payload to the runtime media format");
        runtimeMedia = converted;
    }

#ifdef _WIN32
    std::FILE* dest = nullptr;
    _wfopen_s(&dest, output.c_str(), L"wbx");
#else
    auto* dest = std::fopen(output.c_str(), "wbx");
#endif
    if (!dest) throw std::runtime_error("Cannot create output file (target must not exist)");
    const bool wrote = std::fwrite(runtimeMedia.data(), 1, runtimeMedia.size(), dest) == runtimeMedia.size();
    if (std::fclose(dest) != 0 || !wrote) {
        fs::remove(output);
        throw std::runtime_error("Cannot write external media file");
    }
    std::cout << harken::ObjectIdString(id) << " " << runtimeMedia.size() << " runtime media bytes\n";
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 4) {
        std::cerr << "Usage: harken_extract_media <content.pack> <sound-uuid> <output-path>\n";
        return 2;
    }
    try {
        VnSoundId id{};
        if (!harken::ParseObjectId(std::filesystem::path(argv[2]).string(), &id) || harken::IsNull(id))
            throw std::runtime_error("Expected a nonzero sound UUID");
        Extract(argv[1], id, argv[3]);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
