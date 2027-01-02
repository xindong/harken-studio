#ifndef HARKEN_HOST_AUDIO_ALLOCATION_REPORT_H
#define HARKEN_HOST_AUDIO_ALLOCATION_REPORT_H

#include "Engine.h"
#include "harken/core/AllocGuard.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace harkenhost {

// No work on the render thread. These tools run a single backend per session.
// A completed block proves the driver ran, but says nothing about which
// workers claimed jobs or whether the test-only C++ probe was enabled.
struct AudioAllocationReport {
    harken::memguard::GuardSnapshot begin;
    harken::memguard::GuardSnapshot end;
    std::uint64_t firstBlock;
    std::uint64_t lastBlock;
    bool complete;

    bool SameHook() const {
        return begin.supported && end.supported && begin.installed && end.installed &&
               begin.installation == end.installation && end.hits >= begin.hits;
    }

    bool Hit() const { return SameHook() && end.hits > begin.hits; }
    bool Covered() const { return SameHook() && complete && lastBlock > firstBlock; }

    // Only internal, fixed action names are used as JSON labels.
    std::string Fields(const char* action, const harken::EngineConfig& config) const {
        const auto workers = config.renderWorkerCount;
        const char* driver = config.hostDevice ? "host_pull" :
                             config.nullDevice ? "null_pump" : "device_callback";
        const auto flag = [](bool value) { return value ? "true" : "false"; };
        const char* status = Hit() ? "hit" : Covered() ? "observed_zero" : "not_covered";
        const auto hits = Hit() || Covered() ? std::to_string(end.hits - begin.hits) : "null";
        return "\"audio_alloc_hits\":" + hits +
            ",\"audio_alloc_status\":\"" + status +
            "\",\"audio_alloc\":{\"probe\":\"msvc_debug_crt\",\"supported\":" +
            flag(begin.supported) + ",\"installed_begin\":" + flag(begin.installed) +
            ",\"installed_end\":" + flag(end.installed) +
            ",\"same_installation\":" + flag(SameHook()) +
            ",\"thread\":\"" + driver +
            "\",\"window\":\"" + action + "\",\"complete\":" + flag(complete) +
            ",\"blocks_begin\":" + std::to_string(firstBlock) +
            ",\"blocks_end\":" + std::to_string(lastBlock) +
            ",\"workers_configured\":" + std::to_string(workers) +
            ",\"worker_coverage\":\"not_covered\",\"worker_execution\":\"" +
            (workers == 0 ? "disabled" : "unverified") +
            "\",\"tagged_event_types\":[\"alloc\",\"realloc\"],\"free\":\"not_covered\","
            "\"cpp_tls_probe\":\"not_linked\",\"cpp_new\":\"not_covered\","
            "\"delete\":\"not_covered\"}";
    }
};

class AudioAllocationWindow {
public:
    explicit AudioAllocationWindow(const harken::Engine* engine)
        : engine_(engine), begin_(harken::memguard::ReadGuard()),
          firstBlock_(engine->mixer.BlocksRendered()) {}

    AudioAllocationReport Finish(bool complete) const {
        const auto lastBlock = engine_->mixer.BlocksRendered();
        return {begin_, harken::memguard::ReadGuard(), firstBlock_, lastBlock, complete};
    }

    bool PrintAndCheckForHit(const char* action, bool complete) const {
        const auto result = Finish(complete);
        std::printf("memguard {%s}\n",
                    result.Fields(action, engine_->config).c_str());
        return result.Hit();
    }

private:
    const harken::Engine* engine_;
    harken::memguard::GuardSnapshot begin_;
    std::uint64_t firstBlock_;
};

} // namespace harkenhost

#endif // HARKEN_HOST_AUDIO_ALLOCATION_REPORT_H
