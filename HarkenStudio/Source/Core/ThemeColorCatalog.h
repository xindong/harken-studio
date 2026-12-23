#pragma once

#include "ThemeSnapshot.h"

#include <QColor>
#include <QMap>
#include <QString>
#include <QVector>

#include <optional>

namespace harken::studio {

using ThemeColorOverrides = QMap<QString, QColor>;
using ThemeColorSources = QMap<QString, QString>;
using ColorPaletteCustomizations = QMap<QString, ThemeColorOverrides>;

template<class Color>
void migrateV7StudioBorders(QMap<QString, Color>& colors, ThemeColorSources& sources)
{
    const QString panel = QStringLiteral("global.background.border.panel");
    const QString zone = QStringLiteral("global.background.border.zone");
    const QString container = QStringLiteral("global.background.border.container");
    if (colors.contains(zone))
        colors.insert(panel, colors.take(zone));
    if (colors.contains(container))
        colors.insert(zone, colors.take(container));
    for (QString& source : sources) {
        if (source == zone) source = panel;
        else if (source == container) source = zone;
    }
}

struct ThemeColorBinding
{
    QString target;
    std::optional<int> alpha;
    std::optional<int> lightAlpha;
    bool operator==(const ThemeColorBinding&) const = default;
};

struct ThemeColorRole
{
    QString key;
    QString description;
    QVector<ThemeColorBinding> bindings;
    bool opaque = false;
    bool operator==(const ThemeColorRole&) const = default;
};

struct ThemeColorPreviewItem
{
    QString role;
    int weight = 1;
    bool operator==(const ThemeColorPreviewItem&) const = default;
};

const QVector<ThemeColorRole>& studioDefaultColorRoles();
const QVector<ThemeColorPreviewItem>& studioDefaultColorPreview();
const ThemeColorRole* findThemeColorRole(const QVector<ThemeColorRole>& roles,
                                       const QString& key);

}
