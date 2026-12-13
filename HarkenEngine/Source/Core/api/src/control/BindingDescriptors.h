#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

bool UnpackBindingDesc(const VnBindingDesc* desc,
                       harken::UnpackedBindingCurve* out);

} // namespace harken_api
