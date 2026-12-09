#include "Core/ColorPalette.h"
#include "Core/ThemeColorCatalog.h"
#include "Core/ThemePackageLoader.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>

namespace {

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool writeColorPackage(const QString& themesRoot,
                       const QString& id,
                       const QString& baseId,
                       const QJsonObject& colors, int schemaVersion = 7)
{
    const QString packageRoot = QDir(themesRoot).filePath(id);
    const QJsonObject manifest{
        {QStringLiteral("schemaVersion"), schemaVersion},
        {QStringLiteral("id"), id},
        {QStringLiteral("displayName"), id},
        {QStringLiteral("version"), QStringLiteral("1.0.0")},
        {QStringLiteral("baseThemeId"), baseId},
        {QStringLiteral("compatibility"), QJsonObject{
            {QStringLiteral("harkenVersion"), QStringLiteral(">=0.1.0 <1.0.0")},
            {QStringLiteral("capabilities"), QJsonArray{
                QStringLiteral("curve-v1"), QStringLiteral("meter-v1"),
                QStringLiteral("waveform-v1")}}}},
        {QStringLiteral("entries"), QJsonObject{
            {QStringLiteral("tokens"), QStringLiteral("tokens.json")},
            {QStringLiteral("visuals"), QJsonObject{
                {QStringLiteral("curve"), QStringLiteral("visuals/curve.json")},
                {QStringLiteral("meter"), QStringLiteral("visuals/meter.json")},
                {QStringLiteral("waveform"), QStringLiteral("visuals/waveform.json")},
                {QStringLiteral("nodeGraph"), QStringLiteral("visuals/nodeGraph.json")}}},
            {QStringLiteral("assetMap"), QStringLiteral("assets.json")}}}
    };
    return writeFile(QDir(packageRoot).filePath(QStringLiteral("manifest.json")),
                     QJsonDocument(manifest).toJson(QJsonDocument::Compact))
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("tokens.json")),
                     QJsonDocument(QJsonObject{{QStringLiteral("colors"), colors}})
                         .toJson(QJsonDocument::Compact))
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/curve.json")),
                     R"json({"colors":{}})json")
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/meter.json")),
                     R"json({"colors":{}})json")
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/waveform.json")),
                     R"json({"colors":{}})json")
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/nodeGraph.json")),
                     R"json({"colors":{}})json")
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("assets.json")),
                     R"json({"assets":{}})json");
}

QJsonObject colorDefinition(const QString& roleKey, const QJsonArray& bindings)
{
    return {
        {QStringLiteral("roles"), QJsonArray{QJsonObject{
            {QStringLiteral("key"), roleKey},
            {QStringLiteral("group"), QStringLiteral("Surfaces")},
            {QStringLiteral("label"), QStringLiteral("Canvas")},
            {QStringLiteral("description"), QStringLiteral("The theme's canvas color.")},
            {QStringLiteral("bindings"), bindings}}}},
        {QStringLiteral("palettes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("night")},
                        {QStringLiteral("displayName"), QStringLiteral("Night")},
                        {QStringLiteral("colorScheme"), QStringLiteral("dark")},
                        {QStringLiteral("colors"), QJsonObject{{roleKey, QStringLiteral("#182432")}}}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("day")},
                        {QStringLiteral("displayName"), QStringLiteral("Day")},
                        {QStringLiteral("colorScheme"), QStringLiteral("light")},
                        {QStringLiteral("colors"), QJsonObject{{roleKey, QStringLiteral("#e6e9f0")}}}}}},
        {QStringLiteral("defaultPalette"), QStringLiteral("night")}};
}

bool writeColorDefinition(const QString& root, const QString& id, const QJsonObject& definition)
{
    const QString packageRoot = QDir(root).filePath(id);
    QFile manifestFile(QDir(packageRoot).filePath(QStringLiteral("manifest.json")));
    if (!manifestFile.open(QIODevice::ReadOnly))
        return false;
    QJsonObject manifest = QJsonDocument::fromJson(manifestFile.readAll()).object();
    manifestFile.close();
    QJsonObject entries = manifest.value(QStringLiteral("entries")).toObject();
    entries.insert(QStringLiteral("colors"), QStringLiteral("colors.json"));
    manifest.insert(QStringLiteral("entries"), entries);
    return writeFile(manifestFile.fileName(), QJsonDocument(manifest).toJson())
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("colors.json")),
                     QJsonDocument(definition).toJson());
}

}

TEST(ThemePackageLoader, BuiltinThemeLoadsWithoutExternalPackages)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString missingRoot = QDir(root.path()).filePath(QStringLiteral("missing"));
    const auto discovered = harken::studio::discoverThemePackages(missingRoot);
    ASSERT_TRUE(discovered.diagnostics.isEmpty());
    ASSERT_EQ(discovered.themes.size(), 1);
    QSet<QString> ids;
    for (const auto& preset : discovered.themes) {
        SCOPED_TRACE(preset.id.toStdString());
        EXPECT_TRUE(preset.builtin);
        EXPECT_FALSE(preset.id.isEmpty());
        EXPECT_FALSE(preset.displayName.isEmpty());
        EXPECT_FALSE(ids.contains(preset.id));
        ids.insert(preset.id);
        const auto loaded = harken::studio::loadThemePackageCandidate(missingRoot, preset.id);
        ASSERT_TRUE(loaded.ok());
        EXPECT_EQ(loaded.candidate->manifest.id, preset.id);
        EXPECT_EQ(loaded.candidate->manifest.displayName, preset.displayName);
        EXPECT_EQ(loaded.candidate->inheritanceOrder, QStringList{preset.id});
        ASSERT_EQ(loaded.candidate->palettes.size(), 2);
        QSet<QString> paletteIds;
        for (const auto& palette : loaded.candidate->palettes) {
            SCOPED_TRACE(palette.id.toStdString());
            EXPECT_FALSE(palette.id.isEmpty());
            EXPECT_FALSE(palette.displayName.isEmpty());
            EXPECT_FALSE(paletteIds.contains(palette.id));
            paletteIds.insert(palette.id);
            for (const auto& role : loaded.candidate->colorRoles) {
                SCOPED_TRACE(role.key.toStdString());
                EXPECT_TRUE(palette.colors.value(role.key).isValid());
                for (const auto& binding : role.bindings)
                    EXPECT_TRUE(harken::studio::readThemeColor(*palette.snapshot, binding.target).isValid());
            }
        }
        EXPECT_TRUE(paletteIds.contains(loaded.candidate->defaultPaletteId));
    }
    EXPECT_TRUE(ids.contains(harken::studio::builtinThemeId()));
    EXPECT_FALSE(QDir(missingRoot).exists());
}

TEST(ThemePackageLoader, BuiltinThemeIdentityCannotBeReplacedByExternalPackages)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const auto builtins = harken::studio::discoverThemePackages(root.path());
    ASSERT_FALSE(builtins.themes.isEmpty());
    for (const auto& preset : builtins.themes) {
        SCOPED_TRACE(preset.id.toStdString());
        QTemporaryDir packages;
        ASSERT_TRUE(packages.isValid());
        const auto original = harken::studio::loadThemePackageCandidate(root.path(), preset.id);
        ASSERT_TRUE(original.ok());
        ASSERT_TRUE(writeColorPackage(packages.path(), preset.id, harken::studio::builtinThemeId(), {
            {QStringLiteral("state.activated"), QStringLiteral("#80123456")}}));

        const auto discovered = harken::studio::discoverThemePackages(packages.path());
        EXPECT_TRUE(std::any_of(discovered.diagnostics.cbegin(), discovered.diagnostics.cend(),
            [](const harken::studio::ThemePackageDiagnostic& diagnostic) {
                return diagnostic.code == harken::studio::ThemePackageErrorCode::DuplicateThemeId;
            }));
        EXPECT_EQ(std::count_if(discovered.themes.cbegin(), discovered.themes.cend(),
            [&preset](const harken::studio::ThemePackageDescriptor& theme) {
                return theme.id == preset.id && theme.builtin;
            }), 1);
        const auto loaded = harken::studio::loadThemePackageCandidate(packages.path(), preset.id);
        ASSERT_TRUE(loaded.ok());
        EXPECT_EQ(*loaded.candidate->snapshot, *original.candidate->snapshot);
    }
}

TEST(ThemePackageLoader, ColorPalettesCannotReplaceThemeInheritance)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString paletteId = QStringLiteral("light");
    const QString childId = QStringLiteral("theme.child");
    EXPECT_FALSE(harken::studio::loadThemePackageCandidate(root.path(), paletteId).ok());
    ASSERT_TRUE(writeColorPackage(root.path(), childId, paletteId, {
        {QStringLiteral("state.activated"), QStringLiteral("#80123456")}}));
    EXPECT_FALSE(harken::studio::loadThemePackageCandidate(root.path(), childId).ok());
}

TEST(ThemePackageLoader, ResolvesSharedColorsAfterInheritanceWithoutMutatingSnapshots)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString parentId = QStringLiteral("theme.parent");
    const QString childId = QStringLiteral("theme.child");
    const QColor parentText(QStringLiteral("#c4d5e6"));
    const QColor inheritedLabel(QStringLiteral("#8a9bac"));
    const QColor childText(QStringLiteral("#e6d5c4"));
    const QColor childAccent(QStringLiteral("#cc88ee"));
    const QColor childOpposite(QStringLiteral("#272634"));
    const QColor childPort(QStringLiteral("#5a88b4"));
    const QColor meterGrid(QStringLiteral("#7f6348b2"));
    const QColor track(QStringLiteral("#798091"));
    ASSERT_TRUE(writeColorPackage(root.path(), parentId, harken::studio::builtinThemeId(), {
        {QStringLiteral("text.primary"), parentText.name()},
        {QStringLiteral("text.secondary"), inheritedLabel.name()},
        {QStringLiteral("component.background"), QStringLiteral("#202530")},
        {QStringLiteral("component.sliderTrack"), track.name()},
        {QStringLiteral("local.tools.remote"), QJsonObject{{QStringLiteral("source"), QStringLiteral("global.state.activated")}}},
        {QStringLiteral("content.background"), QStringLiteral("#303942")},
        {QStringLiteral("global.background.container.canvas"), QStringLiteral("#405872")},
        {QStringLiteral("status.stop"), QStringLiteral("#b73325")},
        {QStringLiteral("tool.stop"), QStringLiteral("#d84932")},
        {QStringLiteral("global.background.border.container"), QStringLiteral("#697987")},
        {QStringLiteral("global.component.grid"), QStringLiteral("#98765e")},
        {QStringLiteral("global.component.header.primary.background"), QStringLiteral("#865c44")},
        {QStringLiteral("global.component.header.secondary.background"), QStringLiteral("#496842")},
        {QStringLiteral("global.background.border.zone"), QStringLiteral("#784536")},
        {QStringLiteral("local.toolbar.control.border"), QJsonObject{{QStringLiteral("source"), QStringLiteral("global.background.border.zone")}}},
        {QStringLiteral("state.activated"), QStringLiteral("#1abc9c")}}));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId, {
        {QStringLiteral("global.foreground.primary"), childText.name()},
        {QStringLiteral("global.foreground.opposite"), childOpposite.name()},
        {QStringLiteral("local.waveform.canvas.background"), QStringLiteral("#986451")},
        {QStringLiteral("local.timeline.shell.background"), QStringLiteral("#6789ab")},
        {QStringLiteral("local.timeline.grid"), QStringLiteral("#573b98")},
        {QStringLiteral("local.waveform.grid"), QStringLiteral("#432791")},
        {QStringLiteral("local.blueprint.grid.dot"), QStringLiteral("#745792")},
        {QStringLiteral("local.blueprint.node.waveform"), QStringLiteral("#544924")},
        {QStringLiteral("local.blueprint.node.header.background"), QStringLiteral("#25436b")},
        {QStringLiteral("local.blueprint.node.port"), childPort.name()},
        {QStringLiteral("local.blueprint.connection.containment"), QStringLiteral("#536d84")},
        {QStringLiteral("nodeGraph.node.shadow"), QStringLiteral("#605c3847")},
        {QStringLiteral("local.meter.grid"), meterGrid.name(QColor::HexArgb)},
        {QStringLiteral("status.stop"), QStringLiteral("#e74943")},
        {QStringLiteral("border.layout"), QStringLiteral("#685a48")},
        {QStringLiteral("component.background"), QStringLiteral("#404650")},
        {QStringLiteral("state.activated"), childAccent.name()}}, 8));
    ASSERT_TRUE(writeFile(QDir(root.path()).filePath(childId + QStringLiteral("/visuals/waveform.json")),
        R"json({"colors":{"waveform.grid":"#456789","waveform.dbScale.grid":"#456789","waveform.rawPeaks.background":"#334455"}})json"));
    ASSERT_TRUE(writeFile(QDir(root.path()).filePath(childId + QStringLiteral("/visuals/nodeGraph.json")),
        R"json({"colors":{"nodeGraph.node.borderNormal":"#bd4c6b","nodeGraph.node.waveformCenter":"#829baf"}})json"));

    const auto parent = harken::studio::loadThemePackageCandidate(root.path(), parentId);
    const auto child = harken::studio::loadThemePackageCandidate(root.path(), childId);
    ASSERT_TRUE(parent.ok());
    ASSERT_TRUE(child.ok());
    const auto parentSnapshot = parent.candidate->snapshot;
    const auto childSnapshot = child.candidate->snapshot;
    EXPECT_EQ(parentSnapshot->ui.colors.inputBackground, QColor("#202530"));
    EXPECT_EQ(childSnapshot->ui.colors.inputBackground, QColor("#404650"));
    EXPECT_EQ(childSnapshot->ui.colors.dropdownBackground, QColor("#404650"));
    EXPECT_EQ(childSnapshot->ui.colors.toolbarControlBackground, childSnapshot->ui.colors.buttonBackground);
    EXPECT_EQ(childSnapshot->ui.colors.toolRemote, childAccent);
    EXPECT_EQ(parentSnapshot->ui.colors.toolLockAudition, parentSnapshot->ui.colors.activated);
    EXPECT_EQ(childSnapshot->ui.colors.toolLockAudition, childAccent);
    EXPECT_EQ(parentSnapshot->ui.colors.sliderTrack, track);
    EXPECT_EQ(childSnapshot->ui.colors.sliderTrack, track);
    EXPECT_EQ(parentSnapshot->ui.colors.stop, QColor("#d84932"));
    EXPECT_EQ(childSnapshot->ui.colors.toolStop, QColor("#e74943"));
    EXPECT_EQ(childSnapshot->ui.colors.fieldsBackground, QColor("#303942"));
    EXPECT_EQ(childSnapshot->domains.timeline.trackHeaderBackground, childSnapshot->ui.colors.fieldsBackground);
    EXPECT_EQ(childSnapshot->domains.timeline.trackBackground, QColor("#405872"));
    EXPECT_EQ(childSnapshot->domains.blueprint.canvasBackground, QColor("#405872"));
    EXPECT_EQ(parentSnapshot->domains.blueprint.gridDot, QColor("#98765e"));
    EXPECT_EQ(childSnapshot->domains.blueprint.gridDot, QColor("#745792"));
    EXPECT_EQ(parentSnapshot->ui.colors.primaryHeaderBackground, QColor("#865c44"));
    EXPECT_EQ(parentSnapshot->domains.nodeGraphNode.headerBackground, QColor("#1B2130"));
    EXPECT_EQ(childSnapshot->domains.nodeGraphNode.headerBackground, QColor("#25436b"));
    EXPECT_EQ(childSnapshot->domains.nodeGraphNode.bodyNormal, QColor("#222836"));
    EXPECT_EQ(childSnapshot->domains.blueprint.nodeBorder, childSnapshot->ui.colors.borderZone);
    EXPECT_EQ(parentSnapshot->domains.blueprint.nodePortBackground, parentSnapshot->ui.colors.activated);
    EXPECT_EQ(childSnapshot->domains.blueprint.nodePortBackground, childPort);
    EXPECT_EQ(childSnapshot->domains.blueprint.nodePortForeground, childOpposite);
    EXPECT_EQ(parentSnapshot->domains.blueprint.connection, QColor("#646464"));
    EXPECT_EQ(childSnapshot->domains.blueprint.connection, QColor("#536d84"));
    EXPECT_EQ(childSnapshot->domains.blueprint.shadow, QColor("#605c3847"));
    EXPECT_EQ(parentSnapshot->domains.waveform.canvasBackground, QColor("#405872"));
    EXPECT_EQ(childSnapshot->domains.waveform.canvasBackground, childSnapshot->ui.colors.canvasBackground);
    EXPECT_EQ(childSnapshot->ui.colors.borderZone, QColor("#697987"));
    EXPECT_EQ(parentSnapshot->ui.colors.borderPanel, QColor("#784536"));
    EXPECT_EQ(childSnapshot->ui.colors.toolbarControlBorder, QColor("#685a48"));
    EXPECT_EQ(childSnapshot->domains.timeline.rulerBackground, parentSnapshot->ui.colors.tableShellBackground);
    EXPECT_EQ(childSnapshot->ui.colors.tableShellBackground, parentSnapshot->ui.colors.tableShellBackground);
    EXPECT_EQ(parentSnapshot->domains.timeline.grid, QColor("#98765e"));
    EXPECT_EQ(childSnapshot->domains.timeline.grid, parentSnapshot->domains.timeline.grid);
    EXPECT_EQ(childSnapshot->domains.waveform.grid, QColor("#98765e"));
    const auto checkMeterGrid = [](const harken::studio::MeterStyle& meter, const QColor& expected) {
        EXPECT_EQ(meter.peakMeter.colors.grid, expected);
        EXPECT_EQ(meter.spectrumMeter.colors.horizontalGrid, expected);
        EXPECT_EQ(meter.spectrumMeter.colors.verticalGrid, expected);
        EXPECT_EQ(meter.spectrogramMeter.colors.grid, expected);
    };
    checkMeterGrid(parentSnapshot->domains.meter, QColor("#98765e"));
    checkMeterGrid(childSnapshot->domains.meter, meterGrid);
    EXPECT_EQ(parentSnapshot->domains.nodeGraphNode.contentValue, parentText);
    EXPECT_EQ(childSnapshot->domains.nodeGraphNode.contentValue, childText);
    EXPECT_EQ(childSnapshot->qtPalette.text, childText);
    EXPECT_EQ(childSnapshot->domains.meter.spectrumMeter.colors.axisText, inheritedLabel);
    EXPECT_EQ(childSnapshot->domains.curve.colors.handleActiveFill, childAccent);

    const QColor reloadedText(QStringLiteral("#abcdef"));
    const QColor reloadedAccent(QStringLiteral("#fedcba"));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId, {
        {QStringLiteral("text.primary"), reloadedText.name()},
        {QStringLiteral("global.state.stop"), QStringLiteral("#344599")},
        {QStringLiteral("local.toolbar.stop"), QStringLiteral("#653789")},
        {QStringLiteral("local.toolbar.lockAudition"), QStringLiteral("#446677")},
        {QStringLiteral("state.activated"), reloadedAccent.name()}}));
    const auto reloaded = harken::studio::loadThemePackageCandidate(root.path(), childId);
    ASSERT_TRUE(reloaded.ok());
    EXPECT_EQ(reloaded.candidate->snapshot->ui.colors.stop, QColor("#344599"));
    EXPECT_EQ(reloaded.candidate->snapshot->ui.colors.toolStop, QColor("#653789"));
    EXPECT_EQ(reloaded.candidate->snapshot->ui.colors.toolLockAudition, QColor("#446677"));
    EXPECT_EQ(reloaded.candidate->snapshot->domains.nodeGraphNode.contentValue,
              reloadedText);
    EXPECT_EQ(reloaded.candidate->snapshot->domains.curve.colors.handleActiveFill,
              reloadedAccent);
    EXPECT_EQ(childSnapshot->domains.nodeGraphNode.contentValue, childText);
    EXPECT_EQ(childSnapshot->domains.curve.colors.handleActiveFill, childAccent);
    EXPECT_EQ(parentSnapshot->domains.nodeGraphNode.contentValue, parentText);
}

TEST(ThemePackageLoader, RejectsUnknownColorOverrides)
{
    struct Override {
        const char* file;
        const char* key;
    };
    const std::array<Override, 26> overrides{{
        {"tokens.json", "slider.fill"},
        {"visuals/waveform.json", "waveform.previewPlayhead"},
        {"visuals/waveform.json", "waveform.previewGradientTop"},
        {"visuals/waveform.json", "waveform.previewGradientMid"},
        {"visuals/waveform.json", "waveform.previewLoopFill"},
        {"visuals/waveform.json", "waveform.previewLoopBorder"},
        {"visuals/waveform.json", "waveform.previewPeakClip"},
        {"visuals/waveform.json", "waveform.previewPeakSafe"},
        {"visuals/nodeGraph.json", "nodeGraph.sound"},
        {"visuals/nodeGraph.json", "nodeGraph.audioLayer"},
        {"visuals/nodeGraph.json", "nodeGraph.bus"},
        {"visuals/nodeGraph.json", "nodeGraph.receiveBus"},
        {"visuals/nodeGraph.json", "nodeGraph.attenuation"},
        {"visuals/nodeGraph.json", "nodeGraph.action"},
        {"visuals/nodeGraph.json", "nodeGraph.fallback"},
        {"visuals/nodeGraph.json", "nodeGraph.header.sound"},
        {"visuals/nodeGraph.json", "nodeGraph.header.audioLayer"},
        {"visuals/nodeGraph.json", "nodeGraph.header.bus"},
        {"visuals/nodeGraph.json", "nodeGraph.header.receiveBus"},
        {"visuals/nodeGraph.json", "nodeGraph.header.attenuation"},
        {"visuals/nodeGraph.json", "nodeGraph.header.action"},
        {"visuals/nodeGraph.json", "nodeGraph.header.fallback"},
        {"visuals/nodeGraph.json", "nodeGraph.role.source"},
        {"visuals/nodeGraph.json", "nodeGraph.role.parent"},
        {"visuals/nodeGraph.json", "nodeGraph.role.bus"},
        {"visuals/nodeGraph.json", "nodeGraph.role.receiveBus"},
    }};
    for (const auto& override : overrides) {
        SCOPED_TRACE(override.key);
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        const QString id = QStringLiteral("theme.override");
        ASSERT_TRUE(writeColorPackage(root.path(), id, harken::studio::builtinThemeId(), {}));
        const QString key = QString::fromLatin1(override.key);
        const QJsonObject document{{QStringLiteral("colors"), QJsonObject{
            {key, QStringLiteral("#123456")}}}};
        ASSERT_TRUE(writeFile(QDir(QDir(root.path()).filePath(id)).filePath(
                                  QString::fromLatin1(override.file)),
                              QJsonDocument(document).toJson(QJsonDocument::Compact)));

        const auto result = harken::studio::loadThemePackageCandidate(root.path(), id);
        EXPECT_FALSE(result.ok());
        EXPECT_FALSE(result.candidate.has_value());
        EXPECT_TRUE(std::any_of(result.diagnostics.cbegin(), result.diagnostics.cend(),
            [&key](const harken::studio::ThemePackageDiagnostic& diagnostic) {
                return diagnostic.code == harken::studio::ThemePackageErrorCode::UnknownSemanticKey
                    && diagnostic.path.endsWith(key);
            }));
    }
}

TEST(ThemePackageLoader, RejectsSymbolicLinkEscapeWhenSupported)
{
    QTemporaryDir root;
    QTemporaryDir outside;
    const QString packageRoot = QDir(root.path()).filePath(QStringLiteral("linked"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("manifest.json")),
        R"json({
            "schemaVersion":7,"id":"theme.linked","displayName":"Test theme.linked","version":"1.0.0",
            "compatibility":{"harkenVersion":">=0.1.0 <1.0.0","capabilities":["curve-v1","meter-v1","waveform-v1"]},
            "entries":{"tokens":"tokens.json","visuals":{"curve":"visuals/curve.json","meter":"visuals/meter.json","waveform":"visuals/waveform.json"},"assetMap":"assets.json"}
        })json"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("tokens.json")),
        R"json({"colors":{"state.activated":"#ff00f0ff"},"metrics":{"spacing.medium":12}})json"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/curve.json")),
        R"json({"colors":{"curve.attenuationVolume":"#ff112233"},"metrics":{"curve.discreteGuideAlpha":90}})json"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/meter.json")),
        R"json({"colors":{"meter.peakMeter.holdHalo":"#ff22aa44","meter.spectrogram.emptyHistory":"#ff102030"},"metrics":{"meter.spectrum.fillTopStop":0.1}})json"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("visuals/waveform.json")),
        R"json({"colors":{"waveform.rawPeaks.centerLine":"#ff334455"}})json"));
    ASSERT_TRUE(writeFile(QDir(packageRoot).filePath(QStringLiteral("assets.json")),
        R"json({"assets":{}})json"));
    const QString outsideTokens = QDir(outside.path()).filePath(
        QStringLiteral("tokens.json"));
    ASSERT_TRUE(writeFile(outsideTokens,
                          R"json({"colors":{"state.activated":"#ffffffff"}})json"));
    const QString linkedDirectory = QDir(root.path()).filePath(
        QStringLiteral("linked/escape"));
    std::error_code linkError;
    std::filesystem::create_directory_symlink(
        std::filesystem::path(outside.path().toStdString()),
        std::filesystem::path(linkedDirectory.toStdString()), linkError);
    if (linkError)
        GTEST_SKIP() << "Symbolic links are unavailable in this environment.";
    const QString manifest = QDir(root.path()).filePath(
        QStringLiteral("linked/manifest.json"));
    QFile manifestFile(manifest);
    ASSERT_TRUE(manifestFile.open(QIODevice::ReadOnly));
    QByteArray manifestBytes = manifestFile.readAll();
    manifestFile.close();
    manifestBytes.replace("\"tokens\":\"tokens.json\"",
                          "\"tokens\":\"escape/tokens.json\"");
    ASSERT_TRUE(writeFile(manifest, manifestBytes));

    const auto result = harken::studio::loadThemePackageCandidate(
        root.path(), QStringLiteral("theme.linked"));
    std::error_code removeError;
    std::filesystem::remove(
        std::filesystem::path(linkedDirectory.toStdString()), removeError);

    EXPECT_FALSE(result.ok());
    EXPECT_FALSE(result.candidate.has_value());
}

TEST(ThemePackageLoader, ColorDefinitionsAreScopedToThemesAndReplaceInheritedRoles)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString parentId = QStringLiteral("theme.parent");
    const QString childId = QStringLiteral("theme.child");
    ASSERT_TRUE(writeColorPackage(root.path(), parentId, harken::studio::builtinThemeId(), {}));
    ASSERT_TRUE(writeColorDefinition(root.path(), parentId, colorDefinition(
        QStringLiteral("surface"), QJsonArray{
            QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("accent.hover")}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("background.hover")}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.canvasBackground")}}})));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId, {}));
    ASSERT_TRUE(writeColorDefinition(root.path(), childId, colorDefinition(
        QStringLiteral("outline"), QJsonArray{
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.grid")},
                        {QStringLiteral("alpha"), 96}}})));

    const auto parent = harken::studio::loadThemePackageCandidate(root.path(), parentId);
    const auto child = harken::studio::loadThemePackageCandidate(root.path(), childId);
    ASSERT_TRUE(parent.ok());
    ASSERT_TRUE(child.ok());
    ASSERT_EQ(parent.candidate->colorRoles.size(), 1);
    ASSERT_EQ(child.candidate->colorRoles.size(), 1);
    EXPECT_NE(parent.candidate->colorRoles.front().key, child.candidate->colorRoles.front().key);
    ASSERT_EQ(child.candidate->palettes.size(), 2);
    EXPECT_EQ(parent.candidate->defaultPaletteId, child.candidate->defaultPaletteId);
    EXPECT_FALSE(child.candidate->palettes.front().colors.contains(QStringLiteral("surface")));
    EXPECT_EQ(child.candidate->snapshot->domains.curve.colors.grid.alpha(), 96);
    EXPECT_EQ(child.candidate->palettes.back().snapshot->colorScheme, harken::studio::ThemeColorScheme::Light);
    EXPECT_EQ(parent.candidate->snapshot->domains.curve.colors.canvasBackground, QColor("#182432"));
}

TEST(ThemePackageLoader, InheritedPalettesReceiveRoleAndFixedColorOverridesIndependently)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString parentId = QStringLiteral("theme.parent");
    const QString childId = QStringLiteral("theme.child");
    ASSERT_TRUE(writeColorPackage(root.path(), parentId, harken::studio::builtinThemeId(), {}));
    ASSERT_TRUE(writeColorDefinition(root.path(), parentId, colorDefinition(
        QStringLiteral("surface"), QJsonArray{
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.grid")},
                        {QStringLiteral("alpha"), 96}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.canvasBackground")}}})));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId, {
        {QStringLiteral("panel.background"), QStringLiteral("#445566")},
        {QStringLiteral("text.primary"), QStringLiteral("#ddeeff")}}));
    const auto parent = harken::studio::loadThemePackageCandidate(root.path(), parentId);
    const auto child = harken::studio::loadThemePackageCandidate(root.path(), childId);
    ASSERT_TRUE(parent.ok());
    ASSERT_TRUE(child.ok());
    ASSERT_EQ(child.candidate->palettes.size(), parent.candidate->palettes.size());
    for (const auto& palette : child.candidate->palettes) {
        EXPECT_EQ(palette.colors.value(QStringLiteral("surface")), QColor("#445566"));
        EXPECT_EQ(palette.snapshot->domains.curve.colors.canvasBackground, QColor("#445566"));
        EXPECT_EQ(palette.snapshot->ui.colors.textPrimary, QColor("#ddeeff"));
        EXPECT_EQ(palette.snapshot->domains.curve.colors.grid.alpha(), 96);
    }
    EXPECT_NE(parent.candidate->palettes.front().colors.value(QStringLiteral("surface")),
              parent.candidate->palettes.back().colors.value(QStringLiteral("surface")));
    EXPECT_NE(parent.candidate->snapshot->ui.colors.textPrimary, QColor("#ddeeff"));
}

TEST(ThemePackageLoader, PaletteReferencesPropagateAcrossPackagesUntilLocallyOverridden)
{
    using namespace harken::studio;
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const auto definition = QJsonDocument::fromJson(R"json({
        "roles": [
            {"key":"local.leaf","description":"Leaf","bindings":[{"target":"dropdown.background"}]},
            {"key":"local.middle","description":"Middle","bindings":[{"target":"shell.footerBackground"}]},
            {"key":"global.root","description":"Root","bindings":[{"target":"panel.background"}]},
            {"key":"global.other","description":"Other","bindings":[{"target":"text.primary"}]}
        ],
        "palettes": [{"id":"night","displayName":"Night","colorScheme":"dark","colors":{
            "local.leaf":{"source":"global.root"},"local.middle":{"source":"global.root"},
            "global.root":"#81235589","global.other":"#456789"
        }}],
        "defaultPalette":"night"
    })json").object();
    const QString parentId = QStringLiteral("theme.parent");
    const QString childId = QStringLiteral("theme.child");
    const QString grandchildId = QStringLiteral("theme.grandchild");
    ASSERT_TRUE(writeColorPackage(root.path(), parentId, builtinThemeId(), {}));
    ASSERT_TRUE(writeColorDefinition(root.path(), parentId, definition));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId,
        {{QStringLiteral("panel.background"), QStringLiteral("#4589AB")}}));
    ASSERT_TRUE(writeColorPackage(root.path(), grandchildId, childId,
        {{QStringLiteral("local.middle"), QStringLiteral("#40332211")}}));
    const auto parent = loadThemePackageCandidate(root.path(), parentId);
    const auto child = loadThemePackageCandidate(root.path(), childId);
    const auto grandchild = loadThemePackageCandidate(root.path(), grandchildId);
    ASSERT_TRUE(parent.ok());
    ASSERT_TRUE(child.ok());
    ASSERT_TRUE(grandchild.ok());
    EXPECT_EQ(parent.candidate->snapshot->ui.colors.dropdownBackground, QColor("#81235589"));
    EXPECT_EQ(child.candidate->snapshot->ui.colors.dropdownBackground, QColor("#4589AB"));
    const auto& palette = grandchild.candidate->palettes.front();
    EXPECT_EQ(palette.snapshot->ui.colors.panelBackground, QColor("#4589AB"));
    EXPECT_EQ(palette.snapshot->ui.colors.shellFooterBackground, QColor("#40332211"));
    EXPECT_EQ(palette.snapshot->ui.colors.dropdownBackground, QColor("#4589AB"));
    EXPECT_EQ(palette.sources.value(QStringLiteral("local.leaf")), QStringLiteral("global.root"));
    EXPECT_FALSE(palette.sources.contains(QStringLiteral("local.middle")));

    const QString overrideId = QStringLiteral("theme.override");
    const QJsonObject rootSource{{QStringLiteral("source"), QStringLiteral("global.root")}};
    const QJsonObject otherSource{{QStringLiteral("source"), QStringLiteral("global.other")}};
    const QJsonObject leafSource{{QStringLiteral("source"), QStringLiteral("local.leaf")}};
    ASSERT_TRUE(writeColorPackage(root.path(), overrideId, grandchildId,
        {{QStringLiteral("local.leaf"), otherSource}, {QStringLiteral("local.middle"), rootSource}}));
    const auto retargeted = loadThemePackageCandidate(root.path(), overrideId);
    ASSERT_TRUE(retargeted.ok());
    EXPECT_EQ(retargeted.candidate->snapshot->ui.colors.shellFooterBackground, QColor("#4589AB"));
    EXPECT_EQ(retargeted.candidate->snapshot->ui.colors.dropdownBackground, QColor("#456789"));

    ASSERT_TRUE(writeColorPackage(root.path(), overrideId, childId, {{QStringLiteral("local.middle"), leafSource}}));
    EXPECT_FALSE(loadThemePackageCandidate(root.path(), overrideId).ok());
    auto retiredDefinition = definition;
    auto retiredRoles = definition.value(QStringLiteral("roles")).toArray();
    auto leafRole = retiredRoles.first().toObject();
    leafRole.insert(QStringLiteral("bindings"), QJsonArray{QJsonObject{
        {QStringLiteral("target"), QStringLiteral("startup.wave.low")}}});
    retiredRoles[0] = leafRole;
    retiredDefinition.insert(QStringLiteral("roles"), retiredRoles);
    ASSERT_TRUE(writeColorDefinition(root.path(), parentId, retiredDefinition));
    const auto retired = loadThemePackageCandidate(root.path(), parentId);
    ASSERT_TRUE(retired.ok());
    EXPECT_FALSE(findThemeColorRole(retired.candidate->colorRoles, QStringLiteral("local.leaf")));
    EXPECT_FALSE(retired.candidate->palettes.first().sources.contains(QStringLiteral("local.leaf")));
    EXPECT_TRUE(findThemeColorRole(retired.candidate->colorRoles, QStringLiteral("local.middle")));
    ASSERT_TRUE(writeColorPackage(root.path(), overrideId, childId,
        {{QStringLiteral("local.middle"), rootSource}, {QStringLiteral("shell.footerBackground"), QStringLiteral("#123456")}}));
    EXPECT_FALSE(loadThemePackageCandidate(root.path(), overrideId).ok());
}

TEST(ThemePackageLoader, RejectsUnknownAndDuplicateBindingTargets)
{
    const QList<QJsonArray> bindings{
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("custom.missing")}}},
        QJsonArray{QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.attenuationVolume")}},
                   QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.attenuationVolume")}}}};
    for (const auto& targets : bindings) {
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        const QString id = QStringLiteral("theme.invalid");
        ASSERT_TRUE(writeColorPackage(root.path(), id, harken::studio::builtinThemeId(), {}));
        ASSERT_TRUE(writeColorDefinition(root.path(), id, colorDefinition(QStringLiteral("custom"), targets)));
        const auto loaded = harken::studio::loadThemePackageCandidate(root.path(), id);
        EXPECT_FALSE(loaded.ok());
        ASSERT_FALSE(loaded.diagnostics.isEmpty());
        EXPECT_TRUE(loaded.diagnostics.front().path.startsWith(QStringLiteral("$.roles[0].bindings[")));
    }
}

TEST(ThemePackageLoader, OlderColorTokensAndBindingsRespectExplicitDomainValues)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString inherited = QStringLiteral("theme.inherited");
    const QString custom = QStringLiteral("theme.custom");
    ASSERT_TRUE(writeColorPackage(root.path(), inherited, harken::studio::builtinThemeId(), {
        {QStringLiteral("header.background"), QStringLiteral("#553344")},
        {QStringLiteral("ruler.background"), QStringLiteral("#536677")},
        {QStringLiteral("local.timeline.track.background.header"), QStringLiteral("#605080")},
        {QStringLiteral("track.background"), QStringLiteral("#ff0000")},
        {QStringLiteral("track.backgroundAlternate"), QStringLiteral("#00ff00")}}));
    ASSERT_TRUE(writeFile(QDir(root.filePath(inherited)).filePath(QStringLiteral("visuals/curve.json")),
        R"json({"colors":{"curve.rulerBackground":"#124568"}})json"));
    const auto base = harken::studio::loadThemePackageCandidate(root.path(), inherited);
    ASSERT_TRUE(base.ok());
    for (const auto& palette : base.candidate->palettes) {
        EXPECT_EQ(palette.snapshot->ui.colors.tableShellBackground, QColor("#553344"));
        EXPECT_EQ(palette.snapshot->domains.curve.colors.rulerBackground, palette.snapshot->ui.colors.tableShellBackground);
        EXPECT_EQ(palette.snapshot->domains.waveform.rulerBackground, palette.snapshot->ui.colors.tableShellBackground);
        EXPECT_EQ(palette.snapshot->domains.meter.rulerBackground, palette.snapshot->ui.colors.tableShellBackground);
        EXPECT_EQ(palette.snapshot->domains.timeline.rulerBackground, palette.snapshot->ui.colors.tableShellBackground);
        EXPECT_EQ(palette.snapshot->domains.timeline.trackBackground, QColor(Qt::red));
        EXPECT_EQ(palette.snapshot->domains.timeline.trackHeaderBackground, QColor("#605080"));
        EXPECT_FALSE(palette.colors.contains(QStringLiteral("local.timeline.track.background.alternate")));
        EXPECT_FALSE(palette.colors.contains(QStringLiteral("track.background")));
        EXPECT_FALSE(palette.colors.contains(QStringLiteral("track.backgroundAlternate")));
    }

    ASSERT_TRUE(writeColorPackage(root.path(), custom, inherited, {}));
    const QString role = QStringLiteral("custom.surface");
    QJsonArray bindings{QJsonObject{{QStringLiteral("target"), QStringLiteral("track.background")}}};
    ASSERT_TRUE(writeColorDefinition(root.path(), custom, colorDefinition(role, bindings)));
    const auto retired = harken::studio::loadThemePackageCandidate(root.path(), custom);
    ASSERT_TRUE(retired.ok());
    ASSERT_EQ(retired.candidate->colorRoles.size(), 1);
    for (const auto& palette : retired.candidate->palettes)
        EXPECT_EQ(palette.snapshot->domains.timeline.trackBackground, palette.colors.value(role));

    bindings.append(QJsonObject{{QStringLiteral("target"), QStringLiteral("header.background")}});
    bindings.append(QJsonObject{{QStringLiteral("target"), QStringLiteral("ruler.background")},
                                {QStringLiteral("alpha"), 128}});
    bindings.append(QJsonObject{{QStringLiteral("target"), QStringLiteral("meter.rulerBackground")}});
    ASSERT_TRUE(writeColorDefinition(root.path(), custom, colorDefinition(role, bindings)));
    const auto mixed = harken::studio::loadThemePackageCandidate(root.path(), custom);
    ASSERT_TRUE(mixed.ok());
    ASSERT_EQ(mixed.candidate->colorRoles.size(), 1);
    for (const auto& palette : mixed.candidate->palettes) {
        const QColor value = palette.colors.value(role);
        EXPECT_EQ(palette.snapshot->ui.colors.tableShellBackground, value);
        EXPECT_EQ(palette.snapshot->domains.meter.rulerBackground, value);
        QColor translucent = value;
        translucent.setAlpha(128);
        EXPECT_EQ(palette.snapshot->domains.curve.colors.rulerBackground, translucent);
        EXPECT_EQ(palette.snapshot->domains.timeline.rulerBackground, translucent);
        EXPECT_EQ(palette.snapshot->domains.waveform.rulerBackground, translucent);
    }
}

TEST(ThemePackageLoader, ExplicitPalettesRejectDirectAssignmentsToTheirBoundTargets)
{
    const QList<std::pair<QString, QString>> assignments{
        {QStringLiteral("tokens.json"), QStringLiteral("panel.background")},
        {QStringLiteral("visuals/curve.json"), QStringLiteral("curve.canvasBackground")}};
    for (const auto& [file, target] : assignments) {
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        const QString id = QStringLiteral("theme.conflict");
        ASSERT_TRUE(writeColorPackage(root.path(), id, harken::studio::builtinThemeId(), {}));
        ASSERT_TRUE(writeColorDefinition(root.path(), id, colorDefinition(
            QStringLiteral("surface"), QJsonArray{
                QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")}},
                QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.canvasBackground")}}})));
        const QJsonObject document{{QStringLiteral("colors"), QJsonObject{
            {target, QStringLiteral("#182432")}}}};
        ASSERT_TRUE(writeFile(QDir(QDir(root.path()).filePath(id)).filePath(file),
                              QJsonDocument(document).toJson()));
        const auto loaded = harken::studio::loadThemePackageCandidate(root.path(), id);
        EXPECT_FALSE(loaded.ok());
        ASSERT_FALSE(loaded.diagnostics.isEmpty());
        EXPECT_EQ(loaded.diagnostics.front().code, harken::studio::ThemePackageErrorCode::InvalidValue);
        EXPECT_EQ(loaded.diagnostics.front().path, QStringLiteral("$.colors.") + target);
    }
}

TEST(ThemePackageLoader, InheritedRoleOverridesRequireConsistentValuesWithoutAlphaLoss)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString parentId = QStringLiteral("theme.parent");
    const QString childId = QStringLiteral("theme.child");
    ASSERT_TRUE(writeColorPackage(root.path(), parentId, harken::studio::builtinThemeId(), {}));
    ASSERT_TRUE(writeColorDefinition(root.path(), parentId, colorDefinition(
        QStringLiteral("surface"), QJsonArray{
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.grid")},
                        {QStringLiteral("alpha"), 96}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("panel.background")}},
            QJsonObject{{QStringLiteral("target"), QStringLiteral("curve.canvasBackground")}}})));
    ASSERT_TRUE(writeColorPackage(root.path(), childId, parentId, {
        {QStringLiteral("panel.background"), QStringLiteral("#445566")}}));
    const QString visualFile = QDir(QDir(root.path()).filePath(childId))
        .filePath(QStringLiteral("visuals/curve.json"));
    ASSERT_TRUE(writeFile(visualFile, R"json({"colors":{"curve.grid":"#445566"}})json"));
    const auto alphaConflict = harken::studio::loadThemePackageCandidate(root.path(), childId);
    EXPECT_FALSE(alphaConflict.ok());
    ASSERT_FALSE(alphaConflict.diagnostics.isEmpty());
    EXPECT_EQ(alphaConflict.diagnostics.front().code, harken::studio::ThemePackageErrorCode::InvalidValue);

    ASSERT_TRUE(writeFile(visualFile, R"json({"colors":{"curve.canvasBackground":"#abcdef"}})json"));
    const auto valueConflict = harken::studio::loadThemePackageCandidate(root.path(), childId);
    EXPECT_FALSE(valueConflict.ok());
    ASSERT_FALSE(valueConflict.diagnostics.isEmpty());
    EXPECT_EQ(valueConflict.diagnostics.front().code, harken::studio::ThemePackageErrorCode::InvalidValue);

    ASSERT_TRUE(writeFile(visualFile, R"json({"colors":{"curve.canvasBackground":"#445566"}})json"));
    const auto consistent = harken::studio::loadThemePackageCandidate(root.path(), childId);
    ASSERT_TRUE(consistent.ok());
    for (const auto& palette : consistent.candidate->palettes) {
        EXPECT_EQ(palette.colors.value(QStringLiteral("surface")), QColor("#445566"));
        EXPECT_EQ(palette.snapshot->ui.colors.panelBackground, QColor("#445566"));
        EXPECT_EQ(palette.snapshot->domains.curve.colors.canvasBackground, QColor("#445566"));
        EXPECT_EQ(palette.snapshot->domains.curve.colors.grid.alpha(), 96);
    }
}
