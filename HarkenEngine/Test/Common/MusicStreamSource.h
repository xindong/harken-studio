#pragma once

#include "Common/MusicHost.h"

#include <atomic>
#include <cstring>

namespace harkentest::musichost {

// Delay one selected header or payload read after Pack activation.
struct PackBytes {
    const std::vector<std::uint8_t>& data;
    const std::thread::id owner = std::this_thread::get_id();
    std::uint64_t first = 0, last = 0, seek = 0;
    std::atomic<bool> hold{false}, entered{false}, cancelled{false}, failed{false};
    std::atomic<bool> holdHeader{false}, enteredHeader{false}, failHeader{false};
    std::atomic<bool> holdSeek{false}, enteredSeek{false};
    std::atomic<bool> failPayload{false}, rejected{false}, readOnCaller{false};
    std::atomic<unsigned> releases{0}, heads{0}, seekReads{0};

    unsigned chunkFrames{};

    void Locate(const std::vector<float>& target) {
        std::vector<std::uint8_t> bytes;
        const RuntimeMediaInfo info{rate, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, target.size() / 2};
        ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(target.data()),
                                                 target.size() * sizeof(float)}, bytes));
        const auto p = std::search(data.begin(), data.end(), bytes.begin(), bytes.end());
        ASSERT_NE(data.end(), p);
        first = p - data.begin() + LoadLE64(bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        last = p - data.begin() + bytes.size();
        ASSERT_LT(first, last);
        const auto chunk = LoadLE32(bytes.data() + offsetof(HkRuntimeMediaHeader, pcmChunkFrames));
        ASSERT_GT(chunk, 0u);
        chunkFrames = chunk;
        seek = first + (rate / chunk) * chunk * 2 * sizeof(float);
    }

    static std::int32_t Read(void* context, std::uint64_t offset, void* destination, std::uint32_t count,
                             std::uint32_t* read, const VnReadCancellationViewV1* cancel) {
        auto& file = *static_cast<PackBytes*>(context);
        *read = 0;
        if (std::this_thread::get_id() == file.owner) file.readOnCaller.store(true);
        if (offset > file.data.size() || count > file.data.size() - offset) return VN_BYTE_READ_IO_ERROR;
        const bool header = offset == 0 && count <= file.first;
        const bool payload = offset < file.last && offset + count > file.first;
        const bool seeking = offset <= file.seek && offset + count > file.seek;
        if (seeking && payload) ++file.seekReads;
        auto& barrier = header ? file.holdHeader : seeking ? file.holdSeek : file.hold;
        if ((header || payload) && barrier.load()) {
            (header ? file.enteredHeader : seeking ? file.enteredSeek : file.entered).store(true);
            const harkentest::ParkedRead parked([&] {
                return barrier.load() && !(cancel && cancel->isCancelled(cancel->context));
            });
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (barrier.load()) {
                if (cancel && cancel->isCancelled(cancel->context)) {
                    file.cancelled.store(true);
                    return VN_BYTE_READ_CANCELLED;
                }
                if (std::this_thread::get_id() == file.owner || std::chrono::steady_clock::now() >= limit) {
                    file.failed.store(true);
                    return VN_BYTE_READ_IO_ERROR;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if ((header && file.failHeader.exchange(false)) || (payload && file.failPayload.exchange(false))) {
            file.rejected.store(true);
            return VN_BYTE_READ_IO_ERROR;
        }
        if (offset <= file.first && offset + count > file.first) ++file.heads;
        std::memcpy(destination, file.data.data() + offset, count);
        *read = count;
        return VN_BYTE_READ_OK;
    }

    VnByteSourceDescV1 Source() {
        VnByteSourceDescV1 out{};
        out.structSize = sizeof(out);
        out.byteLength = data.size();
        out.userData = this;
        out.readAt = &Read;
        out.release = [](void* ctx) { ++static_cast<PackBytes*>(ctx)->releases; };
        return out;
    }
};

inline void ActivateMusicBytes(Host& host, PackBytes& init, PackBytes& content) {
    auto& f = host.pack;
    VnByteSourceDescV1 providers[]{init.Source(), content.Source()};
    VnCanonicalPackSetMemberV2 members[2]{};
    VnCanonicalPackSetMemberResultV1 outputs[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        auto& pack = member.source;
        pack.structSize = sizeof(pack);
        pack.packStableId = i ? f.contentId : f.initId;
        pack.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
        pack.flags = VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE;
        pack.providerUserData = &providers[i];
        outputs[i].structSize = sizeof(outputs[i]);
    }
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.setRevision = 1;
    desc.memberCount = desc.outputMemberCapacity = 2;
    desc.memberStructSize = sizeof(members[0]);
    desc.members = members;
    desc.outputMemberStructSize = sizeof(outputs[0]);
    desc.outputMembers = outputs;
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    ASSERT_EQ(VN_OK, Vn_ActivateCanonicalPackSetV2(&desc, &report));
}

inline void ActivateFromBytes(Host& host, PackBytes& init, PackBytes& content,
                              PackBytes* delayed = nullptr, bool secondChunk = false) {
    ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, content));
    auto& f = host.pack;
    if (delayed) {
        delayed->readOnCaller.store(false);
        delayed->heads.store(0);
        if (secondChunk) {
            delayed->seek = delayed->first + delayed->chunkFrames * 2 * sizeof(float);
            delayed->holdSeek.store(true);
        } else delayed->hold.store(true);
    }
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = f.actionId;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
}

} // namespace harkentest::musichost
