#pragma once

#include "ThemeSnapshot.h"

namespace harken::studio {

const ThemeTypography& builtinThemeTypography();
ThemeSnapshot createBuiltinDarkTheme();
ThemeSnapshot createBuiltinLightTheme();
ThemeSnapshot createBuiltinHarkenTheme();
ThemeSnapshot createBuiltinHarken2Theme();
ThemeSnapshot createBuiltinHarken3Theme();

}
