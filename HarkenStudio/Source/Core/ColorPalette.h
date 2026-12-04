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
    ThemeColorSources sources;
};

void copyThemeColors(ThemeSnapshot& target, const ThemeSnapshot& source);
std::optional<ThemeColorOverrides> resolvePaletteRoleColors(const QVector<ThemeColorRole>& roles,
    const ColorPalette& palette, const ThemeColorSources& sourceOverrides,
    const ThemeColorOverrides& colorOverrides);
ThemeColorOverrides studioDefaultRoleColors(const ThemeSnapshot& theme);
QList<ColorPalette> createStudioDefaultPalettes();

}
