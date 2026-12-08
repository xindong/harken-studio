#ifndef HARKEN_TESTS_TESTSUPPORT_STREAM_BUILDER_H
#define HARKEN_TESTS_TESTSUPPORT_STREAM_BUILDER_H

#include <harken_pack/RuntimeMediaImage.h>
#include "Common/ObjectIdTestSupport.h"
#include "HarkenApiInternal.h"
#include "Engine.h"
#include "RuntimeMediaFixture.h"
#include "Common/PackFoundationFixture.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/media/PackMediaRange.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace harkentest {

struct StreamSpec {
    VnSoundId soundId{};
    std::uint32_t sampleRate = 48000;
    std::uint16_t channelCount = 1;
    bool loopable = false;
    std::uint64_t loopStartFrame = 0;
    std::uint64_t loopEndFrame = 0;
};

inline std::vector<std::uint8_t> BuildRuntimeMediaBytes(const StreamSpec& spec,
                                               const std::vector<float>& planar) {
    const auto frames = planar.size() / spec.channelCount;
    const harken::RuntimeMediaInfo info{spec.sampleRate, spec.channelCount, HK_PACK_SAMPLE_FORMAT_F32_PLANAR,
        frames, spec.loopable ? spec.loopStartFrame : 0,
        spec.loopable ? (spec.loopEndFrame ? spec.loopEndFrame : frames) : 0};
    std::vector<std::uint8_t> bytes;
    EXPECT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(planar.data()),
        planar.size() * sizeof(float)}, bytes));
    return bytes;
}

inline void AddSoundRuntimeMedia(packfoundation::ImageBuilder& builder, VnSoundId id, bool streamed,
                        std::vector<std::uint8_t> bytes) {
    std::vector<std::uint8_t> reference(sizeof(HkPackSoundMediaReference));
    harken::StoreObjectId(reference.data(), id);
    harken::StoreLE32(reference.data() + offsetof(HkPackSoundMediaReference, loadMode),
        streamed ? HK_PACK_MEDIA_LOAD_STREAM : HK_PACK_MEDIA_LOAD_RESIDENT);
    builder.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, id, std::move(reference));
    const auto hash = harken::LoadLE64(bytes.data() + offsetof(HkRuntimeMediaHeader, metadataHash));
    builder.AddEmbeddedRuntimeMedia(id, std::move(bytes), hash);
}

inline VnResult OpenRuntimeMediaRange(const std::shared_ptr<const harken::StreamByteSource>& source,
                             std::shared_ptr<const harken::PackMediaRange>& range) {
    if (!source) return VN_BAD_PACK;
    harken::RuntimeMedia media;
    const auto result = harken::OpenRuntimeMedia(source, 0, source->ByteCount(), SIZE_MAX, media);
    if (result != VN_OK) return result;
    return harken::PrepareRuntimeMediaRange(nullptr, media, SIZE_MAX, range);
}

inline VnResult PublishRuntimeMediaRange(VnSoundId id, const char* path) {
    return harkenhost::InstallRuntimeMediaRange(harken::detail::g_engine->registry,
        id, harken::OpenStreamByteSource(path), SIZE_MAX);
}

inline bool RuntimeMediaFacts(VnSoundId id, harken::StreamManager::StreamFacts* facts) {
    auto& engine = *harken::detail::g_engine;
    const auto reference = engine.registry.ReferenceOf(id, engine.registry.CookieOf(id));
    return engine.streams.ResolvePackSource(reference.Range(), facts) == VN_OK;
}

inline void WriteFileBytes(const std::string& path,
                           const std::vector<std::uint8_t>& bytes) {
    std::filesystem::create_directories(
        std::filesystem::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good()) << "cannot open " << path;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good()) << "cannot write " << path;
}

} // namespace harkentest

#endif // HARKEN_TESTS_TESTSUPPORT_STREAM_BUILDER_H
