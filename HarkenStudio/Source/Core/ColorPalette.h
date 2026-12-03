#pragma once

#include "ThemeColorCatalog.h"

#include <QList>

namespace harken::studio {

struct ColorPaletteDescriptor
{
    QString id;
    QString displayName;
};

struct ColorPalette
{
    QString id;
    QString displayName;
    ThemeColorOverrides colors;
    ThemeSnapshotPtr snapshot;
};

void copyThemeColors(ThemeSnapshot& target, const ThemeSnapshot& source);
ThemeColorOverrides studioDefaultRoleColors(const ThemeSnapshot& theme);
QList<ColorPalette> createStudioDefaultPalettes();

}
