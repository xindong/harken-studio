#pragma once
#include <harken/Harken.h>
#include <array>
#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace harken::training {
inline void Require(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(operation);
}

inline uint64_t Number(std::string_view value) {
    uint64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    Require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size(), "invalid numeric ID");
    return result;
}

inline VnCanonicalPackSetActivationReportV1 Activate(char** args) {
    std::array<VnCanonicalPackSetMemberV2, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> results{};
    for (unsigned i = 0; i < members.size(); ++i) {
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        member.source.structSize = sizeof(member.source);
        member.source.utf8Path = args[i * 2];
        member.source.packStableId = Number(args[i * 2 + 1]);
        member.source.packKind = i == 0 ? VN_CANONICAL_PACK_SET_MEMBER_INIT : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
        results[i].structSize = sizeof(results[i]);
    }
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.setRevision = 1;
    desc.memberCount = desc.outputMemberCapacity = static_cast<uint32_t>(members.size());
    desc.members = members.data();
    desc.memberStructSize = sizeof(members[0]);
    desc.outputMembers = results.data();
    desc.outputMemberStructSize = sizeof(results[0]);
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    Require(Vn_ActivateCanonicalPackSetV2(&desc, &report) == VN_OK, "activate pack");
    return report;
}

inline void Unload(const VnCanonicalPackSetActivationReportV1& report) {
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = 1;
    unload.unloadRevision = 2;
    Require(Vn_UnloadCanonicalPackSetV1(&unload) == VN_OK, "unload pack");
}
}
