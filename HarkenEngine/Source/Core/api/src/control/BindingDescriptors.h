#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

bool UnpackBindingDesc(const VnBindingDesc* desc,
                       harken::UnpackedBindingCurve* out);

} // namespace harken_api
