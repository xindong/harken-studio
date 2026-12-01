#include "harken/media/ExternalMediaFile.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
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
    auto row = *it;
    const auto* payload = bytes.data() + row.blobOffset;
    row.blobOffset = harken::kExternalMediaHeaderBytes;
    if (row.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR &&
        (row.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) && row.loopEndFrame == 0)
        row.loopEndFrame = row.frameCount;
    std::array<std::uint8_t, harken::kExternalMediaHeaderBytes> header{};
    std::memcpy(header.data(), harken::kExternalMediaMagic, sizeof(harken::kExternalMediaMagic) - 1);
    harken::SerializePackRow<HkPackMedia>(row, header.data() + 8);
    harken::StoreLE64(header.data() + 88, harken::Fnv1a64(header.data(), 88));

#ifdef _WIN32
    std::FILE* dest = nullptr;
    _wfopen_s(&dest, output.c_str(), L"wbx");
#else
    auto* dest = std::fopen(output.c_str(), "wbx");
#endif
    if (!dest) throw std::runtime_error("Cannot create output file (target must not exist)");
    const bool wrote = std::fwrite(header.data(), 1, header.size(), dest) == header.size() &&
        std::fwrite(payload, 1, static_cast<std::size_t>(row.blobBytes), dest) == row.blobBytes;
    if (std::fclose(dest) != 0 || !wrote) {
        fs::remove(output);
        throw std::runtime_error("Cannot write external media file");
    }
    std::cout << harken::ObjectIdString(id) << ' '
              << (row.sampleFormat == HK_PACK_SAMPLE_FORMAT_F32_PLANAR ? "PCM" : "Vorbis")
              << ' ' << row.frameCount << " frames, " << row.blobBytes << " payload bytes\n";
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 4) {
        std::cerr << "Usage: harken_extract_media <content.pack> <sound-uuid> <new-output.vcm>\n";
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
