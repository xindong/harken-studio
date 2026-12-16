#pragma once

#include <harken/Harken.h>

#include <cstdint>

namespace harken_api::MediaControl {
VnResult RegisterPCM(VnSoundId soundId, const VnPCMDesc* desc);
VnResult UnregisterPCM(VnSoundId soundId);
VnResult LoadCurrentWorld(const VnCurrentWorldLoadDesc* desc,
                             VnCurrentWorldLoadReport* outReport);
VnResult UnloadPack(VnPackHandle handle);
VnResult UnloadPackEx(VnPackHandle handle, std::uint32_t flags);
VnResult ActivateCanonicalPackSetV1(
    const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport);
VnResult UnloadCanonicalPackSetV1(
    const VnCanonicalPackSetUnloadDescV1* desc);
VnResult ActivateCanonicalPackSetV2(
    const VnCanonicalPackSetActivationDescV2* desc,
    VnCanonicalPackSetActivationReportV1* outReport);
VnResult ReplacePCM(VnSoundId soundId, const VnPCMDesc* desc);
VnResult ReplacePack(VnPackHandle handle, const VnPackDesc* desc);
VnResult SetMediaSourceResolverV1(const VnMediaSourceResolverV1* resolver);
VnResult SetMediaRoot(const char* utf8MediaDirectory);
VnResult LoadPack(const VnPackDesc* desc, VnPackHandle* outHandle);
} // namespace harken_api::MediaControl
