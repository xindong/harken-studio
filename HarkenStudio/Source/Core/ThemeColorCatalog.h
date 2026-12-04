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

struct ThemeColorBinding
{
    QString target;
    std::optional<int> alpha;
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

const QVector<ThemeColorRole>& studioDefaultColorRoles();
const ThemeColorRole* findThemeColorRole(const QVector<ThemeColorRole>& roles,
                                       const QString& key);

}
