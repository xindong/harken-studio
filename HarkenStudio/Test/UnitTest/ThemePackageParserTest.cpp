#include "Core/ThemePackageParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <gtest/gtest.h>

TEST(ThemePackageParser, RejectsRecipeSizeOutsideIntegerRange)
{
    const auto result = harken::studio::parseThemeRecipes(R"json({
        "recipes": [{
            "host": "track.header",
            "variant": "track.compact",
            "slots": [{"id": "identity", "preferred": 1e30}]
        }]
    })json");

    ASSERT_FALSE(result.ok());
}

namespace {

QJsonObject validColorDefinition()
{
    return QJsonDocument::fromJson(R"json({
        "roles": [{
            "key": "custom.surface",
            "description": "The theme's canvas color.",
            "bindings": [{"target": "panel.background"}]
        }],
        "palettes": [{
            "id": "night", "displayName": "Night", "colorScheme": "dark",
            "colors": {"custom.surface": "#80123456"}
        }],
        "defaultPalette": "night"
    })json").object();
}

}

TEST(ThemePackageParser, RequiresUniqueRolesAndPaletteIdentities)
{
    const QJsonObject valid = validColorDefinition();
    ASSERT_TRUE(harken::studio::parseThemeColorDefinition(QJsonDocument(valid).toJson()).ok());
    for (const QString& collection : {QStringLiteral("roles"), QStringLiteral("palettes")}) {
        QJsonObject document = valid;
        QJsonArray entries = document.value(collection).toArray();
        entries.append(entries.first());
        document.insert(collection, entries);
        EXPECT_FALSE(harken::studio::parseThemeColorDefinition(QJsonDocument(document).toJson()).ok());
    }
    QJsonObject document = valid;
    document.insert(QStringLiteral("defaultPalette"), QStringLiteral("missing"));
    EXPECT_FALSE(harken::studio::parseThemeColorDefinition(QJsonDocument(document).toJson()).ok());
}

TEST(ThemePackageParser, RequiresUsableUnambiguousColorBindings)
{
    const QJsonObject target{{QStringLiteral("target"), QStringLiteral("panel.background")}};
    const QList<QJsonArray> invalidBindings{
        QJsonArray{}, QJsonArray{target, target},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("")}}},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")},
                              {QStringLiteral("alpha"), -1}}},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")},
                              {QStringLiteral("alpha"), 256}}},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")},
                              {QStringLiteral("alpha"), 0.5}}},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")},
                              {QStringLiteral("alpha"), QStringLiteral("100")}}}};
    for (const auto& bindings : invalidBindings) {
        QJsonObject document = validColorDefinition();
        QJsonObject role = document.value(QStringLiteral("roles")).toArray().first().toObject();
        role.insert(QStringLiteral("bindings"), bindings);
        document.insert(QStringLiteral("roles"), QJsonArray{role});
        EXPECT_FALSE(harken::studio::parseThemeColorDefinition(QJsonDocument(document).toJson()).ok());
    }
}

TEST(ThemePackageParser, PaletteValuesMustExactlyCoverTheirThemeRoles)
{
    const QList<QJsonObject> invalidColors{
        QJsonObject{},
        QJsonObject{{QStringLiteral("custom.surface"), QStringLiteral("#123456")},
                    {QStringLiteral("unrelated.role"), QStringLiteral("#abcdef")}},
        QJsonObject{{QStringLiteral("custom.surface"), QStringLiteral("red")}},
        QJsonObject{{QStringLiteral("custom.surface"), QStringLiteral("#12345")}},
        QJsonObject{{QStringLiteral("custom.surface"), 123456}},
        QJsonObject{{QStringLiteral("custom.surface"), QJsonObject{{QStringLiteral("source"), QStringLiteral("custom.surface")}}}}};
    for (const auto& colors : invalidColors) {
        QJsonObject document = validColorDefinition();
        QJsonObject palette = document.value(QStringLiteral("palettes")).toArray().first().toObject();
        palette.insert(QStringLiteral("colors"), colors);
        document.insert(QStringLiteral("palettes"), QJsonArray{palette});
        EXPECT_FALSE(harken::studio::parseThemeColorDefinition(QJsonDocument(document).toJson()).ok());
    }
    QJsonObject fixedTheme = validColorDefinition();
    fixedTheme.insert(QStringLiteral("roles"), QJsonArray{});
    QJsonObject palette = fixedTheme.value(QStringLiteral("palettes")).toArray().first().toObject();
    palette.insert(QStringLiteral("colors"), QJsonObject{});
    fixedTheme.insert(QStringLiteral("palettes"), QJsonArray{palette});
    EXPECT_TRUE(harken::studio::parseThemeColorDefinition(QJsonDocument(fixedTheme).toJson()).ok());
}

TEST(ThemePackageParser, LocalColorSourcesMustBeDeclaredGlobalRoles)
{
    const auto valid = QJsonDocument::fromJson(R"json({
        "roles": [
            {"key":"local.a","description":"A","bindings":[{"target":"panel.background"}]},
            {"key":"local.b","description":"B","bindings":[{"target":"toolbar.control.background"}]},
            {"key":"private.root","description":"Private","bindings":[{"target":"component.background"}]},
            {"key":"global.b","description":"Global","bindings":[{"target":"workspace.background"}]}
        ],
        "palettes":[{"id":"day","displayName":"Day","colorScheme":"light",
            "colors":{"local.a":{"source":"global.b"},"local.b":"#112233","private.root":"#998877","global.b":"#80234567"}}],
        "defaultPalette":"day"
    })json").object();
    ASSERT_TRUE(harken::studio::parseThemeColorDefinition(QJsonDocument(valid).toJson()).ok());
    for (const auto& source : {QStringLiteral("local.a"), QStringLiteral("local.b"), QStringLiteral("private.root"),
                               QStringLiteral("global.missing")}) {
        QJsonObject document = valid;
        QJsonObject palette = document.value(QStringLiteral("palettes")).toArray().first().toObject();
        QJsonObject colors = palette.value(QStringLiteral("colors")).toObject();
        colors.insert(QStringLiteral("local.b"), QJsonObject{{QStringLiteral("source"), source}});
        palette.insert(QStringLiteral("colors"), colors);
        document.insert(QStringLiteral("palettes"), QJsonArray{palette});
        EXPECT_FALSE(harken::studio::parseThemeColorDefinition(QJsonDocument(document).toJson()).ok());
    }
}
