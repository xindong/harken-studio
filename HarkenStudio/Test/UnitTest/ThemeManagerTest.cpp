#include "Core/ColorPalette.h"
#include "Core/BuiltinTheme.h"
#include "Core/AppSettings.h"
#include "Core/FontManager.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/QSettingsStorage.h"
#include "Core/ThemeColorCatalog.h"
#include "Core/ThemeColorResolver.h"
#include "Core/ThemeManager.h"
#include "Core/ThemeScale.h"
#include "Core/WidgetAppearance.h"

#include <QCoreApplication>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWidget>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <thread>

namespace {

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        && file.write(bytes) == bytes.size();
}

bool writePackage(const QString& themesRoot,
                  const QString& directoryName,
                  const QString& id,
                  const QString& accent,
                  const QString& curveLine)
{
    const QString packageRoot = QDir(themesRoot).filePath(directoryName);
    const QByteArray manifest = QByteArray("{")
        + "\"schemaVersion\":7,\"id\":\"" + id.toUtf8()
        + "\",\"displayName\":\"Test " + id.toUtf8()
        + "\",\"version\":\"1.0.0\"" + ","
          "\"compatibility\":{\"harkenVersion\":\">=0.1.0 <1.0.0\","
          "\"capabilities\":[\"curve-v1\",\"meter-v1\",\"waveform-v1\"]},"
          "\"entries\":{\"tokens\":\"tokens.json\",\"visuals\":{"
          "\"curve\":\"visuals/curve.json\","
          "\"meter\":\"visuals/meter.json\","
          "\"waveform\":\"visuals/waveform.json\"},"
          "\"assetMap\":\"assets.json\"}}";
    const QByteArray tokens = QByteArray("{\"colors\":{\"state.activated\":\"")
        + accent.toUtf8() + "\"}}";
    const QByteArray curve = QByteArray("{\"colors\":{\"curve.attenuationVolume\":\"")
        + curveLine.toUtf8() + "\"}}";
    return writeFile(QDir(packageRoot).filePath(QStringLiteral("manifest.json")),
                     manifest)
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("tokens.json")),
                     tokens)
        && writeFile(QDir(packageRoot).filePath(
                         QStringLiteral("visuals/curve.json")), curve)
        && writeFile(QDir(packageRoot).filePath(
                         QStringLiteral("visuals/meter.json")),
                     R"json({"colors":{"meter.peakMeter.holdHalo":"#ff22aa44"}})json")
        && writeFile(QDir(packageRoot).filePath(
                         QStringLiteral("visuals/waveform.json")),
                     R"json({"colors":{"waveform.rawPeaks.centerLine":"#ff334455"}})json")
        && writeFile(QDir(packageRoot).filePath(QStringLiteral("assets.json")),
                     R"json({"assets":{}})json");
}

std::unique_ptr<harken::studio::ISettingsStorage> memoryStorage()
{
    return std::make_unique<harken::studio::MemorySettingsStorage>();
}

QVariantMap storedValues(const harken::studio::ISettingsStorage& storage)
{
    QVariantMap values;
    for (const QString& key : storage.allKeys())
        values.insert(key, storage.value(key));
    return values;
}

class WritableSettingsStorage : public harken::studio::MemorySettingsStorage
{
public:
    bool isWritable() const override { return writable; }
    bool writable = true;
};

}

TEST(ThemeManager, UserScaleIsDerivedFromTheThemeWithoutAccumulation)
{
    QTemporaryDir root;
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    manager.setUIScale(100);
    const auto restore = qScopeGuard([&] { manager.setUIScale(100); });
    const auto original = manager.snapshot();
    const auto base = manager.unscaledSnapshot();
    const auto appearance = manager.appearance();
    const auto& fonts = harken::studio::FontManager::instance();
    int publications = 0;
    QObject::connect(&manager, &harken::studio::ThemeManager::themeChanged,
                     &manager, [&] { ++publications; });
    QLineEdit editor(QStringLiteral("unfinished input"));
    editor.show();
    QCoreApplication::processEvents();
    editor.setSelection(2, 5);
    const qreal minimum = harken::studio::AppSettings::uiScaleForZoomLevel(harken::studio::AppSettings::MIN_GLOBAL_ZOOM_LEVEL);
    const qreal maximum = harken::studio::AppSettings::uiScaleForZoomLevel(harken::studio::AppSettings::MAX_GLOBAL_ZOOM_LEVEL);
    const QList<qreal> percentages{minimum, 125, 150, maximum, 175, 100, minimum, maximum, 100};
    QMap<qreal, harken::studio::ThemeSnapshot> snapshots;
    for (qreal percent : percentages) {
        manager.setUIScale(percent);
        QCoreApplication::processEvents();
        const auto active = manager.snapshot();
        const qreal scale = percent / 100.0;
        EXPECT_EQ(manager.unscaledSnapshot(), base);
        EXPECT_EQ(manager.appearance(), appearance);
        EXPECT_EQ(active->uiScale, scale);
        EXPECT_EQ(active->ui.typography, base->ui.typography);
        for (const auto role : {harken::studio::FontRole::Body, harken::studio::FontRole::Caption,
                               harken::studio::FontRole::Title, harken::studio::FontRole::Mono}) {
            EXPECT_EQ(fonts.getFont(active, role).pointSizeF(),
                      fonts.getFont(base, role).pointSizeF() * scale);
        }
        for (int overrideSize : {6, 24})
            EXPECT_EQ(fonts.getFont(harken::studio::FontRole::Body, overrideSize).pointSizeF(), overrideSize * scale);
        EXPECT_EQ(editor.font().pointSizeF(), fonts.getFont(active, harken::studio::FontRole::Body).pointSizeF());
        EXPECT_EQ(editor.selectedText(), QStringLiteral("finis"));
        EXPECT_EQ(active->ui.metrics.controlHeight, qRound(base->ui.metrics.controlHeight * scale));
        auto comparable = *active;
        comparable.generation = 0;
        if (snapshots.contains(percent)) EXPECT_EQ(comparable, snapshots.value(percent));
        else snapshots.insert(percent, comparable);
    }
    EXPECT_EQ(publications, percentages.size());
    EXPECT_EQ(original->uiScale, 1.0);
    auto restored = *manager.snapshot();
    restored.generation = original->generation;
    EXPECT_EQ(restored, *original);
    manager.setUIScale(100);
    EXPECT_EQ(publications, percentages.size());
}

TEST(ThemeManager, ScalingPreservesNonSpatialThemeValuesAndAutomaticRecipeBounds)
{
    auto base = harken::studio::createBuiltinDarkTheme();
    ASSERT_FALSE(base.ui.recipes.entries.isEmpty());
    auto& recipe = base.ui.recipes.entries.first();
    ASSERT_FALSE(recipe.items.isEmpty());
    recipe.items.first().minimum = -1;
    recipe.items.first().preferred = 17;
    recipe.items.first().maximum = -1;
    const auto scaled = harken::studio::scaledThemeSnapshot(base, 1.75);
    EXPECT_EQ(scaled.ui.colors, base.ui.colors);
    EXPECT_EQ(scaled.ui.typography, base.ui.typography);
    EXPECT_EQ(scaled.ui.parameterPresenters, base.ui.parameterPresenters);
    EXPECT_EQ(scaled.ui.metrics.form.labelColumnShare, base.ui.metrics.form.labelColumnShare);
    EXPECT_EQ(scaled.ui.metrics.form.valueColumnShare, base.ui.metrics.form.valueColumnShare);
    EXPECT_EQ(scaled.domains.curve.metrics.gridColumnCount, base.domains.curve.metrics.gridColumnCount);
    EXPECT_EQ(scaled.domains.curve.metrics.crosshairDashLength, base.domains.curve.metrics.crosshairDashLength);
    EXPECT_EQ(scaled.domains.curve.metrics.discreteGuideAlpha, base.domains.curve.metrics.discreteGuideAlpha);
    EXPECT_EQ(scaled.domains.meter.peakMeter.metrics.gradientErrorStop,
              base.domains.meter.peakMeter.metrics.gradientErrorStop);
    EXPECT_EQ(scaled.domains.waveform.amplitudeScale, base.domains.waveform.amplitudeScale);
    EXPECT_EQ(scaled.domains.waveform.staticMode, base.domains.waveform.staticMode);
    EXPECT_EQ(scaled.thirdParty.qtAds.dropOverlayOpacity, base.thirdParty.qtAds.dropOverlayOpacity);
    EXPECT_EQ(scaled.ui.recipes.entries.first().items.first().minimum, -1);
    EXPECT_EQ(scaled.ui.recipes.entries.first().items.first().maximum, -1);
    EXPECT_EQ(scaled.ui.recipes.entries.first().items.first().preferred, qRound(17 * 1.75));
    EXPECT_EQ(harken::studio::scaledThemeSnapshot(base, 1.0), base);
    base.ui.metrics.controlHeight = 5;
    base.ui.metrics.control.smallIconExtent = 5;
    base.ui.metrics.borderWidth = 1;
    base.ui.metrics.spacingXSmall = 0;
    auto boundedSlot = recipe.items.first();
    boundedSlot.minimum = 1;
    boundedSlot.preferred = 2;
    boundedSlot.maximum = 3;
    recipe.items.append(boundedSlot);
    for (int level = harken::studio::AppSettings::MIN_GLOBAL_ZOOM_LEVEL;
         level <= harken::studio::AppSettings::MAX_GLOBAL_ZOOM_LEVEL; ++level) {
        SCOPED_TRACE(level);
        const auto snapshot = harken::studio::scaledThemeSnapshot(base,
            harken::studio::AppSettings::uiScaleForZoomLevel(level) / 100.0);
        const auto& toggle = snapshot.ui.metrics.toggle;
        EXPECT_GT(toggle.height, toggle.thumbPadding * 2);
        EXPECT_GT(toggle.compactHeight, toggle.compactThumbPadding * 2);
        EXPECT_GE(toggle.width, toggle.height);
        EXPECT_GE(toggle.compactWidth, toggle.compactHeight);
        EXPECT_GT(snapshot.ui.metrics.borderWidth, 0);
        EXPECT_EQ(snapshot.ui.metrics.spacingXSmall, 0);
        const auto& items = snapshot.ui.recipes.entries.first().items;
        EXPECT_EQ(items.first().minimum, -1);
        EXPECT_EQ(items.first().maximum, -1);
        EXPECT_GT(items.last().minimum, 0);
        EXPECT_GE(items.last().preferred, items.last().minimum);
        EXPECT_GE(items.last().maximum, items.last().preferred);
    }
}

TEST(ThemeManager, UserScaleSurvivesThemeReloadAndColorPreviewTransactions)
{
    QTemporaryDir root;
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("scaled"),
        QStringLiteral("theme.scaled"), QStringLiteral("#ff118899"), QStringLiteral("#ff118899")));
    ASSERT_TRUE(writeFile(QDir(root.path()).filePath(QStringLiteral("scaled/tokens.json")),
        R"json({"fonts":{"body":{"pointSize":13}},"metrics":{"control.height":48}})json"));
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    const auto restore = qScopeGuard([&] { manager.setUIScale(100); manager.selectTheme(harken::studio::builtinThemeId()); });
    manager.setUIScale(150);
    for (const auto& id : {QStringLiteral("theme.scaled"), harken::studio::builtinThemeId(), QStringLiteral("theme.scaled")}) {
        ASSERT_TRUE(manager.selectTheme(id).ok());
        EXPECT_EQ(manager.snapshot()->uiScale, 1.5);
        EXPECT_EQ(manager.metrics().controlHeight, qRound(manager.unscaledSnapshot()->ui.metrics.controlHeight * 1.5));
        EXPECT_EQ(harken::studio::FontManager::instance().getFont(manager.snapshot(), harken::studio::FontRole::Body).pointSizeF(),
                  manager.unscaledSnapshot()->ui.typography.body.pointSize * 1.5);
        const auto before = manager.snapshot();
        ASSERT_TRUE(manager.reloadTheme().ok());
        auto reloaded = *manager.snapshot();
        reloaded.generation = before->generation;
        EXPECT_EQ(reloaded, *before);
    }
    const auto committed = manager.appearance();
    const QColor committedAccent = manager.snapshot()->ui.colors.activated;
    auto preview = committed;
    preview.colors[preview.themeId][preview.paletteId][QStringLiteral("global.state.activated")] = QColor("#ff123456");
    ASSERT_TRUE(manager.previewAppearance(preview).ok());
    manager.setUIScale(175);
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor("#ff123456"));
    EXPECT_EQ(manager.appearance(), committed);
    manager.cancelAppearancePreview();
    EXPECT_EQ(manager.snapshot()->uiScale, 1.75);
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, committedAccent);
    EXPECT_EQ(manager.metrics().controlHeight, qRound(manager.unscaledSnapshot()->ui.metrics.controlHeight * 1.75));
}

TEST(ThemeManager, ReloadDoesNotMutatePreviouslyPublishedSnapshot)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("mutable"),
                             QStringLiteral("theme.mutable"),
                             QStringLiteral("#ff111111"),
                             QStringLiteral("#ff222222")));
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    ASSERT_TRUE(manager.selectTheme(QStringLiteral("theme.mutable")).ok());
    const auto oldSnapshot = manager.snapshot();
    int fonts = 0;
    int structures = 0;
    QObject::connect(&harken::studio::FontManager::instance(), &harken::studio::FontManager::fontChanged,
                     &manager, [&] { ++fonts; });
    QObject::connect(&manager, &harken::studio::ThemeManager::themeChanged,
                     &manager, [&] { ++structures; });
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("mutable"),
                             QStringLiteral("theme.mutable"),
                             QStringLiteral("#ff333333"),
                             QStringLiteral("#ff444444")));
    const int pointSize = oldSnapshot->ui.typography.body.pointSize + 2;
    ASSERT_TRUE(writeFile(QDir(root.path()).filePath(QStringLiteral("mutable/tokens.json")),
        QStringLiteral("{\"colors\":{\"state.activated\":\"#ff333333\"},"
                       "\"fonts\":{\"body\":{\"pointSize\":%1}}}")
            .arg(pointSize).toUtf8()));

    ASSERT_TRUE(manager.reloadTheme().ok());

    EXPECT_EQ(oldSnapshot->ui.colors.activated,
              QColor(QStringLiteral("#ff111111")));
    EXPECT_EQ(manager.snapshot()->ui.colors.activated,
              QColor(QStringLiteral("#ff333333")));
    EXPECT_EQ(manager.snapshot()->ui.typography.body.pointSize, pointSize);
    EXPECT_NE(oldSnapshot->ui.typography.body.pointSize, pointSize);
    EXPECT_EQ(fonts, 1);
    EXPECT_EQ(structures, 1);
}

TEST(ThemeManager, TypographyInheritsSharedFamilyWeightAndBodySize)
{
    auto theme = harken::studio::createBuiltinDarkTheme();
    const auto& fonts = harken::studio::FontManager::instance();
    const auto installed = fonts.systemFamilies();
    ASSERT_FALSE(installed.isEmpty());
    const auto preferred = installed.front();
    theme.ui.typography.body = {QStringLiteral("Absent Font for Typography Test"), 13, 450,
                                harken::studio::ThemeFontSource::System, {preferred}};
    theme.ui.typography.title.weight = 650;
    const auto snapshot = std::make_shared<const harken::studio::ThemeSnapshot>(theme);
    const auto body = fonts.getFont(snapshot, harken::studio::FontRole::Body);
    EXPECT_EQ(body.family(), preferred);
    for (const auto role : {harken::studio::FontRole::Body, harken::studio::FontRole::Caption, harken::studio::FontRole::Title}) {
        const auto font = fonts.getFont(snapshot, role);
        EXPECT_EQ(font.family(), body.family());
        EXPECT_EQ(font.stretch(), QFont::Unstretched);
        EXPECT_EQ(font.letterSpacing(), 0);
        EXPECT_EQ(font.wordSpacing(), 0);
        EXPECT_EQ(fonts.getFont(snapshot, role, harken::studio::FontEmphasis::Strong).weight(),
                  theme.ui.typography.title.weight);
    }
    EXPECT_EQ(fonts.getFont(snapshot, harken::studio::FontRole::Caption).weight(), body.weight());
    EXPECT_EQ(fonts.getFont(snapshot, harken::studio::FontRole::Mono).weight(), body.weight());
    EXPECT_EQ(fonts.getFont(snapshot, harken::studio::FontRole::Mono).pointSizeF(), body.pointSizeF());
}

TEST(ThemeManager, ExistingWidgetsFollowThemeFontsAndKeepExplicitSizes)
{
    qobject_cast<QApplication*>(QCoreApplication::instance())->setStyleSheet({});
    QTemporaryDir root;
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("typography"),
        QStringLiteral("theme.typography"), QStringLiteral("#ff118899"), QStringLiteral("#ff118899")));
    ASSERT_TRUE(writeFile(QDir(root.path()).filePath(QStringLiteral("typography/tokens.json")),
        R"json({"fonts":{"body":{"source":"systemDefault","pointSize":13},"mono":{"source":"systemDefault"}}})json"));
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    QWidget panel;
    panel.setAttribute(Qt::WA_DontShowOnScreen);
    QWidget section(&panel);
    QLabel inherited(QStringLiteral("Inherited"), &section);
    QMenu menu(&panel);
    QMenuBar menuBar(&panel);
    QCheckBox checkbox(&section);
    QComboBox combo(&section);
    QLineEdit editor(&section);
    QPushButton button(&section);
    QMessageBox dialog(&panel);
    const QList<QWidget*> inheritedWidgets{
        &inherited, &menu, &menuBar, &checkbox, &combo, &editor, &button, &dialog};
    QLabel customized(QStringLiteral("Customized"), &section);
    QFont explicitSize;
    explicitSize.setPointSize(17);
    customized.setFont(explicitSize);
    panel.show();
    for (const auto& id : {harken::studio::builtinThemeId(), QStringLiteral("theme.typography"),
                          harken::studio::builtinThemeId(), QStringLiteral("theme.typography"),
                          harken::studio::builtinThemeId()}) {
        ASSERT_TRUE(manager.selectTheme(id).ok());
        QCoreApplication::processEvents();
        const auto expected = harken::studio::FontManager::instance().getFont(manager.snapshot(), harken::studio::FontRole::Body);
        if (id == QStringLiteral("theme.typography")) {
            EXPECT_EQ(expected.family(), QFontDatabase::systemFont(QFontDatabase::GeneralFont).family());
            EXPECT_EQ(harken::studio::FontManager::instance().getFont(manager.snapshot(), harken::studio::FontRole::Mono).family(),
                      QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
        }
        QMenu newMenu(&panel);
        auto widgets = inheritedWidgets;
        widgets.append(&newMenu);
        for (auto* widget : widgets) {
            SCOPED_TRACE(widget->metaObject()->className());
            widget->ensurePolished();
            EXPECT_EQ(QFontInfo(widget->font()).family(), QFontInfo(expected).family());
            EXPECT_EQ(widget->font().pointSizeF(), expected.pointSizeF());
            EXPECT_EQ(widget->font().weight(), expected.weight());
        }
        EXPECT_EQ(QFontInfo(customized.font()).family(), QFontInfo(expected).family());
        EXPECT_EQ(customized.font().pointSizeF(), explicitSize.pointSizeF());
    }
}

TEST(ThemeManager, StyleSheetsAndPaintedTextResolveTheSameTypography)
{
    auto theme = harken::studio::createBuiltinDarkTheme();
    theme.ui.typography.body.family = QStringLiteral("Arial");
    theme.ui.typography.body.pointSize = 13;
    theme.ui.typography.caption.pointSize = 11;
    const auto snapshot = std::make_shared<const harken::studio::ThemeSnapshot>(theme);
    const auto& fonts = harken::studio::FontManager::instance();
    for (const auto role : {harken::studio::FontRole::Body, harken::studio::FontRole::Caption,
                            harken::studio::FontRole::Title, harken::studio::FontRole::Mono}) {
        for (const auto emphasis : {harken::studio::FontEmphasis::Normal, harken::studio::FontEmphasis::Strong}) {
            QLabel label(QStringLiteral("Text 0123456789"));
            label.setStyleSheet(fonts.styleSheet(snapshot, role, emphasis));
            label.ensurePolished();
            const auto expected = fonts.getFont(snapshot, role, emphasis);
            EXPECT_EQ(QFontInfo(label.font()).family(), QFontInfo(expected).family());
            EXPECT_EQ(label.font().pointSizeF(), expected.pointSizeF());
            EXPECT_EQ(label.font().weight(), expected.weight());
            EXPECT_EQ(label.font().letterSpacing(), expected.letterSpacing());
        }
    }
}

TEST(ThemeManager, RejectsPublicationFromAnotherThread)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    ASSERT_TRUE(manager.reloadTheme().ok());
    const auto before = manager.snapshot();
    harken::studio::ThemeManagerOperationResult result;

    std::thread worker([&]() { result = manager.reloadTheme(); });
    worker.join();

    ASSERT_FALSE(result.ok());
    EXPECT_EQ(manager.snapshot(), before);
}

TEST(ThemeManager, PreviewCancellationKeepsCommittedStateWithoutReloadingFiles)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.preview");
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff112233"),
                             QStringLiteral("#ff334455")));
    auto storage = std::make_unique<harken::studio::MemorySettingsStorage>();
    auto* stored = storage.get();
    harken::studio::ThemeManager manager(root.path(), std::move(storage));
    ASSERT_TRUE(manager.selectTheme(packageId).ok());
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    const auto settings = storedValues(*stored);

    auto draft = committed;
    draft.themeId = harken::studio::builtinThemeId();
    draft.paletteId = QStringLiteral("dark");
    const QColor accent(QStringLiteral("#ffbc1234"));
    const QColor text(QStringLiteral("#ffc2d3e4"));
    draft.colors[draft.themeId][draft.paletteId].insert(QStringLiteral("global.state.activated"), accent);
    draft.colors[draft.themeId][draft.paletteId].insert(QStringLiteral("global.foreground.primary"), text);
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    const auto preview = manager.snapshot();
    EXPECT_EQ(manager.appearance(), committed);
    EXPECT_EQ(manager.currentThemeId(), packageId);
    EXPECT_EQ(storedValues(*stored), settings);
    EXPECT_EQ(preview->ui.colors.activated, accent);
    EXPECT_EQ(preview->qtPalette.accent, accent);
    EXPECT_EQ(preview->domains.curve.colors.pointBorder, accent);
    EXPECT_EQ(preview->domains.nodeGraphNode.contentLabel, text);
    EXPECT_EQ(original->ui.colors.activated, QColor(QStringLiteral("#ff112233")));

    ASSERT_TRUE(QDir(root.path()).rename(QStringLiteral("preview"),
                                         QStringLiteral("unavailable")));
    ASSERT_TRUE(QFile::remove(QDir(root.path()).filePath(
        QStringLiteral("unavailable/manifest.json"))));
    manager.cancelAppearancePreview();

    EXPECT_EQ(manager.appearance(), committed);
    EXPECT_EQ(manager.currentThemeId(), packageId);
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, original->ui.colors.activated);
    EXPECT_EQ(manager.snapshot()->domains.curve.colors.attenuationVolume,
              original->domains.curve.colors.attenuationVolume);
    EXPECT_EQ(preview->ui.colors.activated, accent);
    EXPECT_EQ(storedValues(*stored), settings);
}

TEST(ThemeManager, ContinuousPreviewRetainsBaseWithoutAccumulatingOverrides)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.preview");
    const QString accentKey = QStringLiteral("global.state.activated");
    const QString textKey = QStringLiteral("global.foreground.secondary");
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff112233"),
                             QStringLiteral("#ff334455")));
    auto storage = std::make_unique<harken::studio::MemorySettingsStorage>();
    auto* stored = storage.get();
    harken::studio::ThemeManager manager(root.path(), std::move(storage));
    ASSERT_TRUE(manager.selectTheme(packageId).ok());
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    const auto settings = storedValues(*stored);
    auto draft = committed;
    draft.colors[draft.themeId][QStringLiteral("dark")].insert(accentKey, QColor(QStringLiteral("#80abcdef")));
    draft.colors[draft.themeId][QStringLiteral("dark")].insert(textKey, QColor(QStringLiteral("#ffdefabc")));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    const auto firstPreview = manager.snapshot();

    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff445566"),
                             QStringLiteral("#ff778899")));
    ASSERT_TRUE(QFile::remove(QDir(root.path()).filePath(
        QStringLiteral("preview/manifest.json"))));
    draft.colors[draft.themeId].remove(QStringLiteral("dark"));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, original->ui.colors.activated);
    EXPECT_EQ(manager.snapshot()->ui.colors.textSecondary, original->ui.colors.textSecondary);
    EXPECT_EQ(manager.snapshot()->domains.curve.colors.attenuationVolume,
              original->domains.curve.colors.attenuationVolume);
    EXPECT_EQ(firstPreview->ui.colors.activated, QColor(QStringLiteral("#80abcdef")));
    EXPECT_EQ(manager.appearance(), committed);
    EXPECT_EQ(storedValues(*stored), settings);

    manager.cancelAppearancePreview();
    EXPECT_FALSE(manager.previewAppearance(draft).ok());
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff445566"),
                             QStringLiteral("#ff778899")));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff445566")));
    EXPECT_EQ(manager.snapshot()->domains.curve.colors.attenuationVolume,
              QColor(QStringLiteral("#ff778899")));

    draft.themeId = harken::studio::builtinThemeId();
    draft.paletteId = QStringLiteral("dark");
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff778899"),
                             QStringLiteral("#ff112233")));
    draft.themeId = packageId;
    draft.paletteId = QStringLiteral("dark");
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff778899")));
    manager.cancelAppearancePreview();
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, original->ui.colors.activated);
    EXPECT_EQ(storedValues(*stored), settings);
}

TEST(ThemeManager, CommitAndReloadStartNewPreviewSessions)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.preview");
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff112233"),
                             QStringLiteral("#ff334455")));
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    ASSERT_TRUE(manager.selectTheme(packageId).ok());
    auto draft = manager.appearance();
    const QColor text(QStringLiteral("#ffabcdef"));
    draft.colors[draft.themeId][QStringLiteral("dark")].insert(QStringLiteral("global.foreground.primary"), text);
    ASSERT_TRUE(manager.previewAppearance(draft).ok());

    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff223344"),
                             QStringLiteral("#ff334455")));
    ASSERT_TRUE(manager.applyAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff223344")));
    EXPECT_EQ(manager.snapshot()->ui.colors.textPrimary, text);

    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff334455"),
                             QStringLiteral("#ff334455")));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff334455")));

    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff445566"),
                             QStringLiteral("#ff334455")));
    ASSERT_TRUE(manager.reloadTheme().ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff445566")));
    EXPECT_EQ(manager.appearance(), draft);

    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("preview"), packageId,
                             QStringLiteral("#ff556677"),
                             QStringLiteral("#ff334455")));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff556677")));
    manager.cancelAppearancePreview();
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff445566")));
    EXPECT_EQ(manager.snapshot()->ui.colors.textPrimary, text);
}

TEST(ThemeManager, MigratesLegacyColorsToTheirOwningThemesAndRetiresAmber)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.custom");
    const QString key = QStringLiteral("global.state.activated");
    const QString dark = QStringLiteral("dark");
    const QString oldDefault = QStringLiteral("harken.builtin.dark");
    const QString oldAmber = QStringLiteral("harken.builtin.amber");
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("custom"), packageId,
                             QStringLiteral("#ff112233"), QStringLiteral("#ff334455")));
    const QColor packageOverride(QStringLiteral("#f1234567"));
    const QColor builtinOverride(QStringLiteral("#ff765432"));
    for (const bool global : {false, true})
    {
        const QString storagePath = QDir(root.path()).filePath(global
            ? QStringLiteral("global.ini") : QStringLiteral("legacy.ini"));
        const QString oldKey = global ? QStringLiteral("PaletteColors") : QStringLiteral("Colors");
        const QString prefix = global ? QStringLiteral("theme:") : QString();
        {
            harken::studio::QSettingsStorage storage(storagePath);
            storage.setValue(QStringLiteral("Appearance/ThemeId"), oldAmber);
            storage.setValue(QStringLiteral("Appearance/PaletteId"), QStringLiteral("harken.palette.amber"));
            storage.setValue(QStringLiteral("Appearance/") + oldKey, QVariantMap{
                {prefix + packageId, QVariantMap{{QStringLiteral("state.activated"), packageOverride.name(QColor::HexArgb)}}},
                {prefix + oldDefault, QVariantMap{
                    {QStringLiteral("state.activated"), builtinOverride.name(QColor::HexArgb)},
                    {QStringLiteral("global.background.border.zone"), QStringLiteral("#654321")},
                    {QStringLiteral("global.background.border.container"), QStringLiteral("#123456")}}},
                {global ? QStringLiteral("harken.palette.amber") : oldAmber,
                    QVariantMap{{key, QStringLiteral("#ff987654")}}}
            });
            storage.sync();
        }
        {
            harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
            EXPECT_EQ(manager.currentThemeId(), harken::studio::builtinThemeId());
            EXPECT_EQ(manager.currentPaletteId(), dark);
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, builtinOverride);
            EXPECT_EQ(manager.appearance().colors.size(), 2);
            EXPECT_EQ(manager.colors().borderPanel, QColor("#654321"));
            EXPECT_EQ(manager.colors().borderZone, QColor("#123456"));
            EXPECT_EQ(manager.appearance().colors.value(packageId).value(dark).value(key), packageOverride);
            ASSERT_TRUE(manager.selectTheme(packageId).ok());
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, packageOverride);
            auto reset = manager.appearance();
            reset.colors[packageId].remove(dark);
            ASSERT_TRUE(manager.applyAppearance(reset).ok());
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, QColor(QStringLiteral("#ff112233")));
            ASSERT_TRUE(manager.selectTheme(harken::studio::builtinThemeId()).ok());
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, builtinOverride);
            auto light = manager.appearance();
            light.paletteId = QStringLiteral("light");
            ASSERT_TRUE(manager.applyAppearance(light).ok());
        }
        harken::studio::ThemeManager restored(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(restored.currentThemeId(), harken::studio::builtinThemeId());
        EXPECT_EQ(restored.currentPaletteId(), QStringLiteral("light"));
        EXPECT_EQ(restored.snapshot()->colorScheme, harken::studio::ThemeColorScheme::Light);
        const auto restoredDark = restored.appearance().colors.value(restored.currentThemeId()).value(dark);
        EXPECT_EQ(restoredDark.value(QStringLiteral("global.background.border.panel")), QColor("#654321"));
        EXPECT_EQ(restoredDark.value(QStringLiteral("global.background.border.zone")), QColor("#123456"));
        harken::studio::QSettingsStorage stored(storagePath);
        EXPECT_TRUE(stored.contains(QStringLiteral("Appearance/ThemePaletteColors")));
        EXPECT_FALSE(stored.contains(QStringLiteral("Appearance/PaletteColors")));
        EXPECT_FALSE(stored.contains(QStringLiteral("Appearance/Colors")));
    }
}

TEST(ThemeManager, MissingThemePreservesPrivateColorsUntilPackageReturns)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.returning");
    const QString storagePath = QDir(root.path()).filePath(QStringLiteral("settings.ini"));
    const QString manifestPath = QDir(root.path()).filePath(
        QStringLiteral("returning/manifest.json"));
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("returning"), packageId,
                             QStringLiteral("#ff112233"),
                             QStringLiteral("#ff334455")));
    const QColor packageOverride(QStringLiteral("#ff345678"));
    const QColor builtinOverride(QStringLiteral("#ff876543"));
    const QString playRole = QStringLiteral("local.toolbar.play");
    const QString accentRole = QStringLiteral("global.state.activated");
    QMap<QString, harken::studio::ColorPaletteCustomizations> expected;
    expected[packageId][QStringLiteral("dark")].insert(QStringLiteral("global.state.activated"), packageOverride);
    expected[harken::studio::builtinThemeId()][QStringLiteral("dark")].insert(
        QStringLiteral("global.state.activated"), builtinOverride);
    {
        harken::studio::ThemeManager manager(root.path(),
            std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        auto draft = manager.appearance();
        draft.themeId = packageId;
        draft.colors = expected;
        draft.colorSources[packageId][QStringLiteral("dark")].insert(playRole, accentRole);
        ASSERT_TRUE(manager.applyAppearance(draft).ok());
    }
    ASSERT_TRUE(QFile::remove(manifestPath));
    {
        harken::studio::ThemeManager manager(root.path(),
            std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(manager.currentThemeId(), harken::studio::builtinThemeId());
        EXPECT_EQ(manager.snapshot()->ui.colors.activated, builtinOverride);
        EXPECT_EQ(manager.appearance().colors, expected);
        ASSERT_TRUE(manager.applyAppearance(manager.appearance()).ok());
    }
    harken::studio::ThemeManager restored(root.path(),
        std::make_unique<harken::studio::QSettingsStorage>(storagePath));
    EXPECT_EQ(restored.appearance().colors, expected);
    EXPECT_EQ(restored.snapshot()->ui.colors.activated, builtinOverride);
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("returning"), packageId,
                             QStringLiteral("#ffabcdef"),
                             QStringLiteral("#ff556677")));
    restored.refreshThemes();
    ASSERT_TRUE(restored.selectTheme(packageId).ok());
    EXPECT_EQ(restored.snapshot()->ui.colors.activated, packageOverride);
    EXPECT_EQ(restored.colors().toolPlay, packageOverride);
    EXPECT_EQ(restored.appearance().colors, expected);
}

TEST(ThemeManager, FailedStoredCustomizationPreservesOtherThemeAndPaletteEdits)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString packageId = QStringLiteral("theme.updated");
    const QString builtinId = harken::studio::builtinThemeId();
    const QString dark = QStringLiteral("dark");
    const QString light = QStringLiteral("light");
    const QString key = QStringLiteral("global.state.activated");
    const QString removedKey = QStringLiteral("removed.role");
    const QString storagePath = root.filePath(QStringLiteral("settings.ini"));
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("updated"), packageId,
                             QStringLiteral("#112233"), QStringLiteral("#334455")));
    const QColor retiredColor("#c08040");
    const QColor inactiveColor("#3579bd");
    const QColor builtinColor("#4286ca");
    QMap<QString, harken::studio::ColorPaletteCustomizations> expected;
    expected[packageId][dark].insert(removedKey, retiredColor);
    expected[packageId][light].insert(key, inactiveColor);
    expected[builtinId][dark].insert(key, builtinColor);
    {
        harken::studio::QSettingsStorage storage(storagePath);
        storage.setValue(QStringLiteral("Appearance/ThemeId"), packageId);
        storage.setValue(QStringLiteral("Appearance/PaletteId"), dark);
        storage.setValue(QStringLiteral("Appearance/ThemePaletteColors"), QVariantMap{
            {packageId, QVariantMap{
                {dark, QVariantMap{{removedKey, retiredColor.name(QColor::HexArgb)}}},
                {light, QVariantMap{{key, inactiveColor.name(QColor::HexArgb)}}}}},
            {builtinId, QVariantMap{{dark, QVariantMap{{key, builtinColor.name(QColor::HexArgb)}}}}}
        });
        storage.sync();
    }
    {
        harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(manager.currentThemeId(), builtinId);
        EXPECT_EQ(manager.snapshot()->ui.colors.activated, builtinColor);
        EXPECT_EQ(manager.appearance().colors, expected);
        auto edited = manager.appearance();
        const QString textKey = QStringLiteral("global.foreground.secondary");
        const QColor textColor("#6789ab");
        edited.colors[builtinId][dark].insert(textKey, textColor);
        expected[builtinId][dark].insert(textKey, textColor);
        ASSERT_TRUE(manager.applyAppearance(edited).ok());
    }
    harken::studio::ThemeManager restored(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
    EXPECT_EQ(restored.appearance().colors, expected);
    EXPECT_EQ(restored.snapshot()->ui.colors.activated, builtinColor);
}

TEST(ThemeManager, RetiredAndMalformedStoredColorsDoNotBlockValidEditsAcrossThemesAndRestarts)
{
    const QString packageId = QStringLiteral("theme.custom");
    const QString missingId = QStringLiteral("theme.missing");
    const QString builtinId = harken::studio::builtinThemeId();
    const QString dark = QStringLiteral("dark");
    const QString light = QStringLiteral("light");
    const QString key = QStringLiteral("global.state.activated");
    const QString privateKey = QStringLiteral("private.color");
    const QString mutedKey = QStringLiteral("text.muted");
    const QString secondaryKey = QStringLiteral("global.foreground.secondary");
    const QString viewKey = QStringLiteral("border.view");
    const QString tickKey = QStringLiteral("global.component.grid");
    const QString infoKey = QStringLiteral("status.info");
    const QString secondaryAccentKey = QStringLiteral("global.state.marked");
    const QString backgroundKey = QStringLiteral("global.background.workspace");
    const QString contentKey = QStringLiteral("global.background.container.content");
    const QString fieldsKey = QStringLiteral("global.background.container.fields");
    const QString stopKey = QStringLiteral("global.state.stop");
    const QString oldHeaderKey = QStringLiteral("header.background");
    const QString tertiaryKey = QStringLiteral("header.tertiary");
    const QString tableHeaderKey = QStringLiteral("tableHeader.background");
    const QString shellKey = QStringLiteral("global.component.table.background.shell");
    const QString rulerKey = QStringLiteral("ruler.background");
    const QStringList retiredKeys{QStringLiteral("meter.lufsMomentary"),
        QStringLiteral("meter.lufsShortTerm"), QStringLiteral("meter.lufsIntegrated"),
        QStringLiteral("knob.indicator"), QStringLiteral("bus.background"),
        QStringLiteral("timeline.clipBorder"), QStringLiteral("timeline.clipSelectedBorder"),
        QStringLiteral("accent.hover"), QStringLiteral("background.hover"), QStringLiteral("slider.track"),
        QStringLiteral("local.waveform.handle.loop"), QStringLiteral("local.waveform.multiband.low"),
        QStringLiteral("local.waveform.multiband.mid"), QStringLiteral("local.waveform.multiband.high"),
        QStringLiteral("local.timeline.track.background.alternate"), QStringLiteral("local.curve.parameter.binding"),
        QStringLiteral("local.meter.shell.background"), QStringLiteral("local.waveform.canvas.background"),
        QStringLiteral("local.timeline.shell.background"), QStringLiteral("local.waveform.border"),
        QStringLiteral("local.timeline.border"), QStringLiteral("local.timeline.grid"),
        QStringLiteral("timeline.grid"), QStringLiteral("local.waveform.grid"),
        QStringLiteral("waveform.grid"), QStringLiteral("waveform.dbScale.grid")};
    const QColor packageColor(QStringLiteral("#80123456"));
    const QColor builtinColor(QStringLiteral("#9000ffff"));
    const QColor privateColor(QStringLiteral("#a0ff00ff"));
    const QColor mutedColor(QStringLiteral("#b07890ab"));
    const QColor secondaryColor(QStringLiteral("#c0456789"));
    for (const auto& format : {QStringLiteral("ThemePaletteColors"),
                              QStringLiteral("PaletteColors"), QStringLiteral("Colors")})
    {
        SCOPED_TRACE(format.toStdString());
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        ASSERT_TRUE(writePackage(root.path(), QStringLiteral("custom"), packageId,
                                 QStringLiteral("#112233"), QStringLiteral("#334455")));
        const QString storagePath = root.filePath(QStringLiteral("settings.ini"));
        QVariantMap owners{
            {packageId, QVariantMap{{key, packageColor.name(QColor::HexArgb)},
                                   {QStringLiteral("accent.hover"), privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("background.hover"), privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("slider.track"), privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("global.foreground.primary"), QStringLiteral("invalid")}}},
            {builtinId, QVariantMap{{key, builtinColor.name(QColor::HexArgb)},
                                   {QStringLiteral("content.background"), mutedColor.name(QColor::HexArgb)},
                                   {fieldsKey, privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("status.stop"), mutedColor.name(QColor::HexArgb)},
                                   {QStringLiteral("tool.stop"), secondaryColor.name(QColor::HexArgb)},
                                   {QStringLiteral("component.switchTargetBackground"), privateColor.name(QColor::HexArgb)},
                                   {oldHeaderKey, mutedColor.name(QColor::HexArgb)},
                                   {tertiaryKey, privateColor.name(QColor::HexArgb)},
                                   {rulerKey, mutedColor.name(QColor::HexArgb)},
                                   {QStringLiteral("local.curve.ruler.background"), privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("local.meter.ruler.background"), secondaryColor.name(QColor::HexArgb)},
                                   {QStringLiteral("track.background"), mutedColor.name(QColor::HexArgb)},
                                   {QStringLiteral("track.backgroundAlternate"), privateColor.name(QColor::HexArgb)},
                                   {infoKey, privateColor.name(QColor::HexArgb)},
                                   {backgroundKey, QStringLiteral("#00ff00")},
                                   {mutedKey, mutedColor.name(QColor::HexArgb)},
                                   {viewKey, mutedColor.name(QColor::HexArgb)},
                                   {QStringLiteral("global.foreground.primary"), QStringLiteral("#xyz")}}},
            {missingId, QVariantMap{{privateKey, privateColor.name(QColor::HexArgb)},
                                   {infoKey, privateColor.name(QColor::HexArgb)},
                                   {mutedKey, privateColor.name(QColor::HexArgb)},
                                   {viewKey, privateColor.name(QColor::HexArgb)},
                                   {QStringLiteral("private.invalid"), QString()}}}
        };
        QVariantMap storedColors;
        QMap<QString, harken::studio::ColorPaletteCustomizations> expected;
        expected[packageId][dark].insert(key, packageColor);
        expected[builtinId][dark].insert(key, builtinColor);
        expected[builtinId][dark].insert(contentKey, mutedColor);
        expected[builtinId][dark].insert(fieldsKey, privateColor);
        expected[builtinId][dark].insert(stopKey, secondaryColor);
        expected[builtinId][dark].insert(secondaryKey, mutedColor);
        expected[builtinId][dark].insert(tickKey, mutedColor);
        expected[builtinId][dark].insert(backgroundKey, QColor(Qt::green));
        expected[builtinId][dark].insert(shellKey, privateColor);
        expected[builtinId][dark].insert(QStringLiteral("local.timeline.track.background.body"), mutedColor);
        expected[builtinId][dark].insert(secondaryAccentKey, QColor(160, 95, 160));
        expected[missingId][format == QStringLiteral("ThemePaletteColors") ? dark : QString()]
            .insert(infoKey, privateColor);
        expected[missingId][format == QStringLiteral("ThemePaletteColors") ? dark : QString()]
            .insert(privateKey, privateColor);
        expected[missingId][format == QStringLiteral("ThemePaletteColors") ? dark : QString()]
            .insert(mutedKey, privateColor);
        expected[missingId][format == QStringLiteral("ThemePaletteColors") ? dark : QString()]
            .insert(viewKey, privateColor);
        for (const auto& retiredKey : retiredKeys) {
            for (const auto& owner : {builtinId, missingId}) {
                auto colors = owners.value(owner).toMap();
                colors.insert(retiredKey, privateColor.name(QColor::HexArgb));
                owners.insert(owner, colors);
            }
            expected[missingId][format == QStringLiteral("ThemePaletteColors") ? dark : QString()]
                .insert(retiredKey, privateColor);
        }
        for (auto owner = owners.cbegin(); owner != owners.cend(); ++owner)
        {
            if (format == QStringLiteral("ThemePaletteColors"))
                storedColors.insert(owner.key(), QVariantMap{{dark, owner.value()}});
            else
                storedColors.insert(format == QStringLiteral("PaletteColors")
                    ? QStringLiteral("theme:") + owner.key() : owner.key(), owner.value());
        }
        if (format == QStringLiteral("ThemePaletteColors"))
        {
            auto palettes = storedColors.value(packageId).toMap();
            palettes.insert(light, QVariantMap{{key, builtinColor.name(QColor::HexArgb)},
                {QStringLiteral("global.foreground.primary"), QStringLiteral("invalid")}});
            storedColors.insert(packageId, palettes);
            expected[packageId][light].insert(key, builtinColor);
            auto builtinPalettes = storedColors.value(builtinId).toMap();
            builtinPalettes.insert(light, QVariantMap{
                {oldHeaderKey, privateColor.name(QColor::HexArgb)},
                {tertiaryKey, mutedColor.name(QColor::HexArgb)},
                {tableHeaderKey, secondaryColor.name(QColor::HexArgb)},
                {infoKey, privateColor.name(QColor::HexArgb)},
                {secondaryAccentKey, builtinColor.name(QColor::HexArgb)},
                {backgroundKey, QStringLiteral("#ff0000")},
                {mutedKey, mutedColor.name(QColor::HexArgb)},
                {viewKey, mutedColor.name(QColor::HexArgb)},
                {tickKey, secondaryColor.name(QColor::HexArgb)},
                {retiredKeys.front(), privateColor.name(QColor::HexArgb)},
                {secondaryKey, secondaryColor.name(QColor::HexArgb)}});
            storedColors.insert(builtinId, builtinPalettes);
            expected[builtinId][light].insert(secondaryKey, secondaryColor);
            expected[builtinId][light].insert(shellKey, secondaryColor);
            expected[builtinId][light].insert(tickKey, secondaryColor);
            expected[builtinId][light].insert(backgroundKey, QColor(Qt::red));
            expected[builtinId][light].insert(secondaryAccentKey, QColor(111, 144, 144));
        }
        {
            harken::studio::QSettingsStorage storage(storagePath);
            storage.setValue(QStringLiteral("Appearance/ThemeId"), packageId);
            storage.setValue(QStringLiteral("Appearance/PaletteId"), dark);
            storage.setValue(QStringLiteral("Appearance/") + format, storedColors);
            storage.sync();
        }
        {
            harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
            EXPECT_EQ(manager.currentThemeId(), packageId);
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, packageColor);
            EXPECT_EQ(manager.appearance().colors, expected);
            auto edited = manager.appearance();
            edited.paletteId = light;
            edited.colors[packageId][light].insert(key, privateColor);
            ASSERT_TRUE(manager.previewAppearance(edited).ok());
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, privateColor);
            manager.cancelAppearancePreview();
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, packageColor);
            ASSERT_TRUE(manager.applyAppearance(edited).ok());
            expected[packageId][light].insert(key, privateColor);
            ASSERT_TRUE(manager.selectTheme(builtinId).ok());
            EXPECT_EQ(manager.snapshot()->ui.colors.activated, builtinColor);
            EXPECT_EQ(manager.snapshot()->ui.colors.textSecondary, mutedColor);
            EXPECT_EQ(manager.snapshot()->ui.colors.borderTick, mutedColor);
            auto reset = manager.appearance();
            reset.colors[builtinId][dark].remove(shellKey);
            expected[builtinId][dark].remove(shellKey);
            ASSERT_TRUE(manager.applyAppearance(reset).ok());
        }
        harken::studio::ThemeManager restored(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(restored.appearance().colors, expected);
        EXPECT_EQ(restored.currentThemeId(), builtinId);
        EXPECT_EQ(restored.snapshot()->ui.colors.activated, builtinColor);
        EXPECT_EQ(restored.snapshot()->ui.colors.textSecondary, mutedColor);
        EXPECT_EQ(restored.snapshot()->ui.colors.borderTick, mutedColor);
        ASSERT_TRUE(restored.selectTheme(packageId).ok());
        EXPECT_EQ(restored.snapshot()->ui.colors.activated, packageColor);
    }
}

TEST(ThemeManager, LegacyColorsFollowOwningThemeDefaultWhenInstalledOrRestoredLater)
{
    const QString packageId = QStringLiteral("theme.paper");
    const QString paper = QStringLiteral("paper");
    const QString key = QStringLiteral("slider.track");
    const QColor editedColor("#4b7ca9");
    for (const bool initiallyInstalled : {true, false})
    {
        SCOPED_TRACE(initiallyInstalled);
        QTemporaryDir root;
        ASSERT_TRUE(root.isValid());
        const auto install = [&] {
            if (!writePackage(root.path(), QStringLiteral("paper"), packageId,
                              QStringLiteral("#112233"), QStringLiteral("#334455")))
                return false;
            const QDir package(root.filePath(QStringLiteral("paper")));
            QFile file(package.filePath(QStringLiteral("manifest.json")));
            if (!file.open(QIODevice::ReadOnly)) return false;
            QByteArray manifest = file.readAll();
            file.close();
            manifest.replace("\"entries\":{", "\"entries\":{\"colors\":\"colors.json\",");
            return writeFile(file.fileName(), manifest)
                && writeFile(package.filePath(QStringLiteral("tokens.json")),
                             R"json({"colors":{}})json")
                && writeFile(package.filePath(QStringLiteral("colors.json")), R"json({
                    "defaultPalette":"paper",
                    "roles":[{"key":"slider.track","group":"Controls","label":"Track",
                        "description":"Unfilled slider track.","bindings":[{"target":"component.sliderTrack"}]}],
                    "palettes":[{"id":"paper","displayName":"Paper","colorScheme":"light",
                        "colors":{"slider.track":"#135b79"}}]
                })json");
        };
        if (initiallyInstalled)
        {
            ASSERT_TRUE(install());
        }
        const QString storagePath = root.filePath(QStringLiteral("settings.ini"));
        {
            harken::studio::QSettingsStorage storage(storagePath);
            storage.setValue(QStringLiteral("Appearance/ThemeId"), packageId);
            storage.setValue(QStringLiteral("Appearance/PaletteId"), QStringLiteral("theme:") + packageId);
            storage.setValue(QStringLiteral("Appearance/PaletteColors"), QVariantMap{
                {QStringLiteral("theme:") + packageId,
                    QVariantMap{{key, editedColor.name(QColor::HexArgb)}}}
            });
            storage.sync();
        }
        {
            harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
            if (initiallyInstalled)
            {
                EXPECT_EQ(manager.currentThemeId(), packageId);
                EXPECT_EQ(manager.currentPaletteId(), paper);
                EXPECT_EQ(manager.snapshot()->ui.colors.sliderTrack, editedColor);
                ASSERT_TRUE(manager.selectTheme(harken::studio::builtinThemeId()).ok());
            }
            auto appearance = manager.appearance();
            appearance.paletteId = QStringLiteral("light");
            ASSERT_TRUE(manager.applyAppearance(appearance).ok());
        }
        if (!initiallyInstalled)
        {
            ASSERT_TRUE(install());
        }
        harken::studio::ThemeManager restored(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        ASSERT_TRUE(restored.selectTheme(packageId).ok());
        EXPECT_EQ(restored.currentPaletteId(), paper);
        EXPECT_EQ(restored.snapshot()->ui.colors.sliderTrack, editedColor);
        EXPECT_EQ(restored.appearance().colors.value(packageId).value(paper).value(key), editedColor);
        EXPECT_EQ(restored.appearance().colors.value(packageId).size(), 1);
        harken::studio::ThemeManager restarted(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(restarted.appearance(), restored.appearance());
        EXPECT_EQ(restarted.snapshot()->ui.colors.sliderTrack, editedColor);
    }
}

TEST(ThemeManager, ThemePalettesKeepIndependentEditsAcrossPreviewResetAndRestart)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString storagePath = QDir(root.path()).filePath(QStringLiteral("settings.ini"));
    const QString themeId = harken::studio::builtinThemeId();
    const QString defaultId = QStringLiteral("dark");
    const QString alternateId = QStringLiteral("light");
    const QColor defaultOverride(QStringLiteral("#80123456"));
    const QColor alternateOverride(QStringLiteral("#90765432"));
    const QString key = QStringLiteral("global.state.activated");
    QMap<QString, harken::studio::ColorPaletteCustomizations> overrides;
    overrides[themeId][defaultId].insert(key, defaultOverride);
    overrides[themeId][alternateId].insert(key, alternateOverride);
    {
        auto storage = std::make_unique<harken::studio::QSettingsStorage>(storagePath);
        auto* stored = storage.get();
        harken::studio::ThemeManager manager(root.path(), std::move(storage));
        ASSERT_EQ(manager.availableThemes().size(), 1);
        QSet<QString> paletteIds;
        for (const auto& palette : manager.availablePalettes()) {
            EXPECT_FALSE(paletteIds.contains(palette.id));
            paletteIds.insert(palette.id);
            const auto loaded = manager.loadPalette(palette.id);
            ASSERT_TRUE(loaded.ok());
            for (const auto& role : manager.colorRoles())
                EXPECT_TRUE(loaded.palette->colors.value(role.key).isValid());
        }
        EXPECT_TRUE(paletteIds.contains(defaultId));
        EXPECT_TRUE(paletteIds.contains(alternateId));
        auto committed = manager.appearance();
        committed.colors = overrides;
        ASSERT_TRUE(manager.applyAppearance(committed).ok());
        const auto settings = storedValues(*stored);
        const auto original = manager.snapshot();
        EXPECT_EQ(original->ui.colors.activated, defaultOverride);

        auto preview = committed;
        preview.paletteId = alternateId;
        ASSERT_TRUE(manager.previewAppearance(preview).ok());
        const auto previewed = manager.snapshot();
        EXPECT_EQ(previewed->ui.colors.activated, alternateOverride);
        EXPECT_EQ(manager.appearance(), committed);
        EXPECT_EQ(storedValues(*stored), settings);
        manager.cancelAppearancePreview();
        EXPECT_EQ(manager.currentThemeId(), themeId);
        EXPECT_EQ(manager.currentPaletteId(), defaultId);
        EXPECT_EQ(manager.snapshot()->ui.colors.activated, defaultOverride);
        EXPECT_EQ(previewed->ui.colors.activated, alternateOverride);
        ASSERT_TRUE(manager.applyAppearance(preview).ok());
    }
    {
        harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
        EXPECT_EQ(manager.currentThemeId(), themeId);
        EXPECT_EQ(manager.currentPaletteId(), alternateId);
        EXPECT_EQ(manager.snapshot()->ui.colors.activated, alternateOverride);
        EXPECT_EQ(manager.appearance().colors, overrides);
        const auto base = manager.loadPalette(alternateId);
        ASSERT_TRUE(base.ok());
        auto reset = manager.appearance();
        reset.colors[themeId].remove(alternateId);
        ASSERT_TRUE(manager.applyAppearance(reset).ok());
        for (const auto& role : manager.colorRoles()) {
            SCOPED_TRACE(role.key.toStdString());
            EXPECT_EQ(harken::studio::readThemeColor(*manager.snapshot(), role.bindings.first().target), base.palette->colors.value(role.key));
        }
        EXPECT_EQ(manager.appearance().colors.value(themeId).value(defaultId), overrides.value(themeId).value(defaultId));
    }
    harken::studio::ThemeManager restored(root.path(), std::make_unique<harken::studio::QSettingsStorage>(storagePath));
    EXPECT_EQ(restored.currentThemeId(), themeId);
    EXPECT_EQ(restored.currentPaletteId(), alternateId);
    EXPECT_FALSE(restored.appearance().colors.value(themeId).contains(alternateId));
    const auto alternateBase = restored.loadPalette(alternateId);
    ASSERT_TRUE(alternateBase.ok());
    EXPECT_EQ(restored.snapshot()->ui.colors.activated, alternateBase.palette->colors.value(key));
    auto selectDefault = restored.appearance();
    selectDefault.paletteId = defaultId;
    ASSERT_TRUE(restored.applyAppearance(selectDefault).ok());
    EXPECT_EQ(restored.snapshot()->ui.colors.activated, defaultOverride);
}

TEST(ThemeManager, InvalidCustomizationsDoNotChangePublishedOrPersistedState)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    auto storage = std::make_unique<harken::studio::MemorySettingsStorage>();
    auto* stored = storage.get();
    harken::studio::ThemeManager manager(root.path(), std::move(storage));
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    const auto settings = storedValues(*stored);

    QList<harken::studio::ThemeAppearance> invalid;
    auto unknown = committed;
    unknown.colors[unknown.themeId][unknown.paletteId].insert(
        QStringLiteral("unknown.color"), QColor(QStringLiteral("#123456")));
    auto invalidColor = committed;
    invalidColor.colors[invalidColor.themeId][invalidColor.paletteId].insert(
        QStringLiteral("global.state.activated"), QColor());
    invalid.append(invalidColor);
    const QString first = QStringLiteral("local.toolbar.play");
    const QString second = QStringLiteral("local.toolbar.stop");
    auto unknownSource = committed;
    unknownSource.colorSources[committed.themeId][committed.paletteId][first] = QStringLiteral("missing.role");
    auto localSource = committed;
    localSource.colorSources[committed.themeId][committed.paletteId][first] = second;
    localSource.colors[committed.themeId][committed.paletteId].insert(first, QColor(Qt::red));
    invalid.append(localSource);
    auto inactiveLocalSource = localSource;
    inactiveLocalSource.paletteId = QStringLiteral("light");
    invalid.append(inactiveLocalSource);
    auto invalidFont = committed;
    invalidFont.fonts[committed.themeId][QStringLiteral("body")].pointSize = -1;
    invalid.append(invalidFont);
    auto invalidMetric = committed;
    invalidMetric.metrics[committed.themeId][QStringLiteral("icon.small")] = 0;
    invalid.append(invalidMetric);
    auto missingTheme = committed;
    missingTheme.themeId = QStringLiteral("theme.missing");
    invalid.append(missingTheme);
    auto missingPalette = committed;
    missingPalette.paletteId = QStringLiteral("palette.missing");
    invalid.append(missingPalette);
    auto invalidInactive = committed;
    invalidInactive.colors[QStringLiteral("theme.inactive")][QStringLiteral("dark")].insert(
        QStringLiteral("private.color"), QColor());
    invalid.append(invalidInactive);

    for (const auto& draft : invalid)
    {
        EXPECT_FALSE(manager.previewAppearance(draft).ok());
        EXPECT_FALSE(manager.applyAppearance(draft).ok());
        EXPECT_EQ(manager.snapshot(), original);
        EXPECT_EQ(manager.appearance(), committed);
        EXPECT_EQ(storedValues(*stored), settings);
    }

    for (const auto& draft : {unknown, unknownSource})
    {
        ASSERT_TRUE(manager.previewAppearance(draft).ok());
        EXPECT_EQ(manager.snapshot()->ui.colors.activated, original->ui.colors.activated);
        EXPECT_EQ(manager.snapshot()->ui.colors.toolPlay, original->ui.colors.toolPlay);
        manager.cancelAppearancePreview();
    }
}

TEST(ThemeManager, LocalColorOverridesSuspendAndResumeGlobalSourcesAcrossRestart)
{
    using namespace harken::studio;
    QTemporaryDir root;
    const QString file = root.filePath(QStringLiteral("settings.ini"));
    const QString source = QStringLiteral("global.foreground.primary");
    const QString middle = QStringLiteral("local.toolbar.play");
    const QString leaf = QStringLiteral("local.toolbar.stop");
    const QColor fixed(QStringLiteral("#804080c0"));
    const QColor changed(QStringLiteral("#f0203040"));
    {
        auto storage = std::make_unique<QSettingsStorage>(file);
        auto* stored = storage.get();
        ThemeManager manager(root.path(), std::move(storage));
        auto values = manager.appearance();
        auto& sources = values.colorSources[values.themeId][values.paletteId];
        sources.insert(middle, source);
        sources.insert(leaf, source);
        values.colors[values.themeId][values.paletteId].insert(source, fixed);
        ASSERT_TRUE(manager.applyAppearance(values).ok());
        EXPECT_EQ(manager.colors().toolStop, fixed);
        values.colors[values.themeId][values.paletteId].insert(middle, fixed);
        ASSERT_TRUE(manager.applyAppearance(values).ok());
        const auto settings = storedValues(*stored);
        auto draft = values;
        draft.colors[draft.themeId][draft.paletteId].insert(source, changed);
        ASSERT_TRUE(manager.previewAppearance(draft).ok());
        EXPECT_EQ(manager.colors().textPrimary, changed);
        EXPECT_EQ(manager.colors().toolStop, changed);
        EXPECT_EQ(manager.colors().toolPlay, fixed);
        EXPECT_EQ(storedValues(*stored), settings);
        manager.cancelAppearancePreview();
        EXPECT_EQ(manager.colors().textPrimary, fixed);
        ASSERT_TRUE(manager.applyAppearance(draft).ok());
    }
    ThemeManager manager(root.path(), std::make_unique<QSettingsStorage>(file));
    auto restored = manager.appearance();
    EXPECT_EQ(restored.colorSources.value(restored.themeId).value(restored.paletteId).value(leaf), source);
    EXPECT_EQ(manager.colors().textPrimary, changed);
    EXPECT_EQ(manager.colors().toolPlay, fixed);
    EXPECT_EQ(manager.colors().toolStop, changed);
    restored.colors[restored.themeId][restored.paletteId].remove(middle);
    ASSERT_TRUE(manager.applyAppearance(restored).ok());
    EXPECT_EQ(manager.colors().toolPlay, changed);
    EXPECT_EQ(manager.colors().toolStop, changed);
    restored.colorSources[restored.themeId][restored.paletteId][middle] = QString();
    ASSERT_TRUE(manager.applyAppearance(restored).ok());
    ThemeManager detached(root.path(), std::make_unique<QSettingsStorage>(file));
    const auto palette = detached.loadPalette(restored.paletteId);
    ASSERT_TRUE(palette.ok());
    EXPECT_EQ(detached.appearance().colorSources, restored.colorSources);
    EXPECT_EQ(detached.colors().toolPlay, palette.palette->colors.value(middle));
    EXPECT_EQ(detached.colors().toolStop, changed);

    const QString reset = QStringLiteral("local.toolbar.reset");
    const QString capture = QStringLiteral("local.toolbar.capture");
    {
        QSettingsStorage storage(file);
        storage.setValue(QStringLiteral("Appearance/ThemePaletteColorSources"), QVariantMap{
            {restored.themeId, QVariantMap{{restored.paletteId, QVariantMap{
                {QStringLiteral("local.tools.play"), source},
                {QStringLiteral("local.tools.stop"), QStringLiteral("local.tools.play")},
                {reset, capture}, {QStringLiteral("local.startup.wave.low"), source}}}}}});
        storage.sync();
    }
    ThemeManager migrated(root.path(), std::make_unique<QSettingsStorage>(file));
    EXPECT_FALSE(migrated.appearance().colorSources.value(restored.themeId).value(restored.paletteId)
                     .contains(QStringLiteral("local.startup.wave.low")));
    EXPECT_EQ(migrated.appearance().colorSources.value(restored.themeId).value(restored.paletteId).value(leaf), source);
    EXPECT_EQ(migrated.colors().toolStop, changed);
    EXPECT_EQ(migrated.appearance().colors.value(restored.themeId).value(restored.paletteId).value(reset),
              palette.palette->colors.value(capture));
}

TEST(ThemeManager, StructuralOverridesFollowTheirThemeAcrossPaletteChangesScaleAndRestart)
{
    using namespace harken::studio;
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString file = root.filePath(QStringLiteral("preferences.ini"));
    const QString first = builtinThemeId();
    const QString second = QStringLiteral("theme.second");
    ASSERT_TRUE(writePackage(root.path(), QStringLiteral("second"), second,
                             QStringLiteral("#ff445566"), QStringLiteral("#ff778899")));
    const QString spacing = QStringLiteral("spacing.small");
    const QString body = QStringLiteral("body");
    {
        ThemeManager manager(root.path(), std::make_unique<QSettingsStorage>(file));
        auto desired = manager.appearance();
        desired.metrics[first][spacing] = 10;
        desired.fonts[first][body].pointSize = 13;
        ASSERT_TRUE(manager.applyAppearance(desired).ok());
        desired.paletteId = QStringLiteral("light");
        ASSERT_TRUE(manager.applyAppearance(desired).ok());
        manager.setUIScale(150);
        EXPECT_EQ(manager.metrics().layout.panelPadding, 15);
        EXPECT_EQ(FontManager::instance().getFont(FontRole::Mono).pointSizeF(), 19.5);
        auto preview = desired;
        preview.fonts[first][body].pointSize = 14;
        preview.metrics[first][spacing] = 12;
        ASSERT_TRUE(manager.previewAppearance(preview).ok());
        EXPECT_EQ(manager.metrics().layout.panelPadding, 18);
        manager.cancelAppearancePreview();
        EXPECT_EQ(manager.metrics().layout.panelPadding, 15);
        EXPECT_EQ(manager.appearance(), desired);
        ASSERT_TRUE(manager.selectTheme(second).ok());
        const auto base = manager.loadBaseTheme(second);
        ASSERT_TRUE(base.ok());
        EXPECT_EQ(manager.unscaledSnapshot()->ui.metrics, base.candidate->snapshot->ui.metrics);
        EXPECT_EQ(manager.unscaledSnapshot()->ui.typography, base.candidate->snapshot->ui.typography);
    }
    ThemeManager restarted(root.path(), std::make_unique<QSettingsStorage>(file));
    ASSERT_EQ(restarted.currentThemeId(), second);
    ASSERT_TRUE(restarted.selectTheme(first).ok());
    EXPECT_EQ(restarted.unscaledSnapshot()->ui.metrics.layout.panelPadding, 10);
    EXPECT_EQ(restarted.unscaledSnapshot()->ui.typography.body.pointSize, 13);
    auto reset = restarted.appearance();
    reset.metrics.remove(first);
    ASSERT_TRUE(restarted.applyAppearance(reset).ok());
    const auto base = restarted.loadBaseTheme(first);
    ASSERT_TRUE(base.ok());
    EXPECT_EQ(restarted.unscaledSnapshot()->ui.metrics, base.candidate->snapshot->ui.metrics);
    EXPECT_EQ(restarted.unscaledSnapshot()->ui.typography.body.pointSize, 13);
}

TEST(ThemeManager, UnwritableCommitPreservesPreviewAndCommittedSettings)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    auto storage = std::make_unique<WritableSettingsStorage>();
    auto* stored = storage.get();
    harken::studio::ThemeManager manager(root.path(), std::move(storage));
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    auto draft = committed;
    draft.colors[draft.themeId][draft.paletteId].insert(
        QStringLiteral("global.state.activated"), QColor(QStringLiteral("#ff123456")));
    ASSERT_TRUE(manager.previewAppearance(draft).ok());
    const auto preview = manager.snapshot();
    const auto settings = storedValues(*stored);

    stored->writable = false;
    const auto result = manager.applyAppearance(draft);

    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.diagnostics.first().code,
              harken::studio::ThemePackageErrorCode::PersistenceUnavailable);
    EXPECT_EQ(manager.snapshot(), preview);
    EXPECT_EQ(manager.appearance(), committed);
    EXPECT_EQ(storedValues(*stored), settings);
    manager.cancelAppearancePreview();
    EXPECT_EQ(manager.snapshot()->ui.colors.activated, original->ui.colors.activated);
}

TEST(ThemeManager, RejectsAppearanceChangesFromAnotherThread)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    auto draft = committed;
    draft.colors[draft.themeId][draft.paletteId].insert(
        QStringLiteral("global.state.activated"), QColor(QStringLiteral("#ff123456")));
    harken::studio::ThemeManagerOperationResult preview;
    harken::studio::ThemeManagerOperationResult applied;
    std::thread worker([&]() {
        preview = manager.previewAppearance(draft);
        applied = manager.applyAppearance(draft);
    });
    worker.join();

    EXPECT_FALSE(preview.ok());
    EXPECT_FALSE(applied.ok());
    EXPECT_EQ(manager.snapshot(), original);
    EXPECT_EQ(manager.appearance(), committed);
}

TEST(ThemeManager, ThemeColorEditsAndPaletteSwitchesPreserveStructureAndFonts)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    const auto original = manager.snapshot();
    const auto roles = manager.colorRoles();
    const QColor probe(QStringLiteral("#cc123456"));
    int appearances = 0;
    int structures = 0;
    int fonts = 0;
    QObject::connect(&manager, &harken::studio::ThemeManager::appearanceChanged, &manager,
                     [&] { ++appearances; });
    QObject::connect(&manager, &harken::studio::ThemeManager::themeChanged, &manager,
                     [&] { ++structures; });
    QObject::connect(&harken::studio::FontManager::instance(), &harken::studio::FontManager::fontChanged,
                     &manager, [&] { ++fonts; });
    for (const auto& role : roles)
    {
        SCOPED_TRACE(role.key.toStdString());
        auto preview = manager.appearance();
        preview.colors[preview.themeId][preview.paletteId].insert(role.key, probe);
        ASSERT_TRUE(manager.previewAppearance(preview).ok());
        manager.cancelAppearancePreview();
        EXPECT_EQ(manager.snapshot()->ui.colors, original->ui.colors);
    }
    EXPECT_EQ(appearances, roles.size() * 2);
    EXPECT_EQ(structures, 0);
    EXPECT_EQ(fonts, 0);

    auto alternate = manager.appearance();
    alternate.paletteId = QStringLiteral("light");
    ASSERT_TRUE(manager.previewAppearance(alternate).ok());
    ASSERT_TRUE(manager.applyAppearance(alternate).ok());
    EXPECT_EQ(manager.snapshot()->colorScheme, harken::studio::ThemeColorScheme::Light);
    EXPECT_EQ(structures, 0);
    EXPECT_EQ(fonts, 0);
    EXPECT_EQ(appearances, roles.size() * 2 + 2);
    ASSERT_TRUE(manager.reloadTheme().ok());
    EXPECT_EQ(structures, 1);
    EXPECT_EQ(fonts, 0);
}

TEST(ThemeManager, PaletteRolesRespectAlphaAcrossColorBindings)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    harken::studio::ThemeManager manager(root.path(), memoryStorage());
    const auto committed = manager.appearance();
    for (const auto& palette : manager.availablePalettes()) {
        auto preview = committed;
        preview.paletteId = palette.id;
        for (const auto& role : manager.colorRoles())
            preview.colors[preview.themeId][preview.paletteId][role.key] = QColor(48, 112, 160);
        preview.colors[preview.themeId][preview.paletteId][QStringLiteral("global.background.workspace")] = QColor(12, 34, 56);
        preview.colors[preview.themeId][preview.paletteId][QStringLiteral("global.component.input.background")] = QColor(67, 89, 102);
        ASSERT_TRUE(manager.previewAppearance(preview).ok());
        const auto opaque = manager.snapshot();
        for (int alpha : {0, 64, 128, 255}) {
            for (auto& color : preview.colors[preview.themeId][preview.paletteId])
                color.setAlpha(alpha);
            ASSERT_TRUE(manager.previewAppearance(preview).ok());
            for (const auto& role : manager.colorRoles()) {
                for (const auto& binding : role.bindings) {
                    SCOPED_TRACE(binding.target.toStdString());
                    const auto before = harken::studio::readThemeColor(*opaque, binding.target);
                    const auto after = harken::studio::readThemeColor(*manager.snapshot(), binding.target);
                    EXPECT_EQ(after.rgb(), before.rgb());
                    const auto roleAlpha = role.opaque ? 255 : alpha;
                    EXPECT_NEAR(after.alphaF(), before.alphaF() * roleAlpha / 255.0, 1.0 / 65535.0);
                }
            }
        }
    }
    manager.cancelAppearancePreview();
    EXPECT_EQ(manager.appearance(), committed);
}

TEST(WidgetAppearance, CascadesStructuralSelectorsAndInvalidatesDescendants)
{
    QWidget root;
    root.setObjectName(QStringLiteral("surface"));
    root.setProperty("active", true);
    QWidget container(&root);
    QToolButton button(&container);
    button.setObjectName(QStringLiteral("action"));
    harken::studio::WidgetAppearance appearance;
    appearance.updateStyleSheet(QStringLiteral(R"qss(
        QWidget { color: #111111; background: #222222; }
        #surface[active="true"] QToolButton { color: #333333; }
        #surface > QToolButton { color: #444444; }
        #action { background: #555555; }
        QToolButton { background: #666666; }
        QToolButton { border: 1px solid #777777; }
        QToolButton { border-color: #888888; }
        .QWidget { selection-color: #999999; }
    )qss"));
    auto visual = appearance.visual(&button, QStyle::State_Enabled);
    EXPECT_EQ(visual.foreground, QColor(QStringLiteral("#333333")));
    EXPECT_EQ(visual.background, QColor(QStringLiteral("#555555")));
    EXPECT_EQ(visual.borderColors[0], QColor(QStringLiteral("#888888")));
    EXPECT_FALSE(visual.selectionForeground.isValid());
    EXPECT_EQ(appearance.visual(&container, QStyle::State_Enabled).selectionForeground,
              QColor(QStringLiteral("#999999")));

    root.setProperty("active", false);
    appearance.invalidate(&root);
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#111111")));

    button.setParent(&root);
    appearance.invalidate(&button);
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#444444")));
}

TEST(WidgetAppearance, CachedResolutionMatchesFreshResolutionAcrossWidgetLifecycles)
{
    QWidget root;
    root.setObjectName(QStringLiteral("surface"));
    root.setProperty("active", true);
    QWidget otherRoot;
    otherRoot.setObjectName(QStringLiteral("other"));
    QWidget container(&root);
    std::optional<QToolButton> button(std::in_place, &container);
    button->setObjectName(QStringLiteral("action"));
    const QString source = QStringLiteral(R"qss(
        QToolButton { color: #111111; background: #222222; border: 1px solid #333333; padding: 2px; }
        #surface[active="true"] QToolButton { color: #445566; }
        #renamed QToolButton { color: #778899; }
        #other QToolButton { background: #aabbcc; }
        #surface > QToolButton { border: 3px solid #6699aa; }
        QToolButton[autoRaise="true"] { border: 4px solid #abcdef; margin: 4px; }
        #action { background: #334455; }
    )qss");
    harken::studio::WidgetAppearance cached;
    cached.updateStyleSheet(source);
    const auto compare = [&](const char* stage) {
        SCOPED_TRACE(stage);
        const auto actual = cached.visual(&*button, QStyle::State_Enabled);
        harken::studio::WidgetAppearance fresh;
        fresh.updateStyleSheet(source);
        const auto expected = fresh.visual(&*button, QStyle::State_Enabled);
        EXPECT_EQ(actual.foreground, expected.foreground);
        EXPECT_EQ(actual.background, expected.background);
        EXPECT_EQ(actual.borderSpecified, expected.borderSpecified);
        EXPECT_EQ(actual.borders, expected.borders);
        EXPECT_EQ(actual.borderColors, expected.borderColors);
        EXPECT_EQ(actual.radii, expected.radii);
        EXPECT_EQ(actual.padding, expected.padding);
        EXPECT_EQ(actual.margin, expected.margin);
        EXPECT_EQ(actual.size, expected.size);
        EXPECT_EQ(actual.minimum, expected.minimum);
        EXPECT_EQ(actual.maximum, expected.maximum);
        EXPECT_EQ(actual.font, expected.font);
        return actual;
    };

    EXPECT_FALSE(button->testAttribute(Qt::WA_WState_Polished));
    EXPECT_EQ(compare("before polish").foreground, QColor(QStringLiteral("#445566")));
    button->ensurePolished();
    compare("after polish");

    root.setProperty("active", false);
    EXPECT_EQ(compare("ancestor property").foreground, QColor(QStringLiteral("#111111")));
    root.setObjectName(QStringLiteral("renamed"));
    EXPECT_EQ(compare("ancestor name").foreground, QColor(QStringLiteral("#778899")));
    root.setObjectName(QStringLiteral("surface"));
    root.setProperty("active", true);
    compare("restored ancestor selectors");

    container.setParent(&otherRoot);
    EXPECT_EQ(compare("reparented subtree").background, QColor(QStringLiteral("#aabbcc")));
    button->setParent(&root);
    EXPECT_EQ(compare("direct parent selector").borders, QMargins(3, 3, 3, 3));

    root.setStyleSheet(QStringLiteral("QToolButton { color: #aa1122; border: 2px solid #bb2233; }"));
    EXPECT_EQ(compare("new local scope").foreground, QColor(QStringLiteral("#aa1122")));
    root.setStyleSheet(QStringLiteral("#missing { color: #cc3344; }"));
    EXPECT_EQ(compare("local selector removed").foreground, QColor(QStringLiteral("#445566")));
    root.setStyleSheet(QStringLiteral("#action { color: #dd4455; padding: 6px; }"));
    EXPECT_EQ(compare("local selector replaced").padding, QMargins(6, 6, 6, 6));
    button->setStyleSheet(QStringLiteral("background: #ee5566;"));
    EXPECT_EQ(compare("nested local scope").background, QColor(QStringLiteral("#ee5566")));
    button->setStyleSheet(QString());
    root.setStyleSheet(QString());
    EXPECT_EQ(compare("local scopes cleared").foreground, QColor(QStringLiteral("#445566")));

    button->setAutoRaise(true);
    QEvent styleChanged(QEvent::StyleChange);
    QCoreApplication::sendEvent(&*button, &styleChanged);
    EXPECT_EQ(compare("native property after style change").margin, QMargins(4, 4, 4, 4));
    button->setAutoRaise(false);
    QCoreApplication::sendEvent(&*button, &styleChanged);
    EXPECT_EQ(compare("native property restored").margin, QMargins());

    button->setStyleSheet(QStringLiteral("QToolButton { color: #c0ffee; background: #decade; }"));
    compare("local scope before destruction");
    const auto* previousAddress = &*button;
    button.reset();
    button.emplace(&otherRoot);
    EXPECT_EQ(&*button, previousAddress);
    button->setObjectName(QStringLiteral("replacement"));
    const auto replacement = compare("new widget at reused address");
    EXPECT_EQ(replacement.foreground, QColor(QStringLiteral("#111111")));
    EXPECT_EQ(replacement.background, QColor(QStringLiteral("#aabbcc")));
}

TEST(WidgetAppearance, CachedSelectorsFollowPreviouslyUnmatchedInputsAndAncestorPaths)
{
    QWidget root;
    QWidget container(&root);
    QToolButton button(&container);
    const QString source = QStringLiteral(R"qss(
        QToolButton { color: #112233; }
        QWidget[scopeMode="active"] QToolButton[controlRole="action"] { color: #445566; }
        QWidget[windowTitle="Native scope"] QToolButton { color: #778899; }
        QWidget[armed="true"][mode="active"] QToolButton { selection-color: #abcdef; }
    )qss");
    harken::studio::WidgetAppearance cached;
    cached.updateStyleSheet(source);
    const auto check = [&](const char* stage, const QColor& expected) {
        SCOPED_TRACE(stage);
        const auto actual = cached.visual(&button, QStyle::State_Enabled);
        harken::studio::WidgetAppearance fresh;
        fresh.updateStyleSheet(source);
        const auto uncached = fresh.visual(&button, QStyle::State_Enabled);
        EXPECT_EQ(actual.foreground, uncached.foreground);
        EXPECT_EQ(actual.selectionForeground, uncached.selectionForeground);
        EXPECT_EQ(actual.foreground, expected);
        return actual;
    };

    check("unmatched inputs", QColor(QStringLiteral("#112233")));
    button.setProperty("controlRole", QStringLiteral("action"));
    check("matching target only", QColor(QStringLiteral("#112233")));
    container.setProperty("scopeMode", QStringLiteral("active"));
    check("new matching ancestor", QColor(QStringLiteral("#445566")));
    root.setProperty("scopeMode", QStringLiteral("active"));
    check("both ancestors match", QColor(QStringLiteral("#445566")));
    container.setProperty("scopeMode", QStringLiteral("inactive"));
    check("outer ancestor still matches", QColor(QStringLiteral("#445566")));
    root.setProperty("scopeMode", QVariant());
    check("matching ancestor removed", QColor(QStringLiteral("#112233")));
    container.setProperty("scopeMode", QStringLiteral("active"));
    button.setProperty("controlRole", QVariant());
    check("matching target removed", QColor(QStringLiteral("#112233")));

    root.setWindowTitle(QStringLiteral("Native scope"));
    QEvent styleChanged(QEvent::StyleChange);
    QCoreApplication::sendEvent(&root, &styleChanged);
    check("native ancestor property", QColor(QStringLiteral("#778899")));
    root.setWindowTitle(QString());
    QCoreApplication::sendEvent(&root, &styleChanged);
    check("native ancestor restored", QColor(QStringLiteral("#112233")));

    root.setProperty("mode", QStringLiteral("active"));
    EXPECT_FALSE(check("compound selector still unmatched", QColor(QStringLiteral("#112233")))
                     .selectionForeground.isValid());
    root.setProperty("armed", true);
    EXPECT_EQ(check("compound selector begins matching", QColor(QStringLiteral("#112233")))
                  .selectionForeground, QColor(QStringLiteral("#abcdef")));
    root.setProperty("mode", QVariant());
    EXPECT_FALSE(check("newly observed input removed", QColor(QStringLiteral("#112233")))
                     .selectionForeground.isValid());
    root.setProperty("armed", false);
    root.setProperty("mode", QStringLiteral("active"));
    EXPECT_FALSE(check("compound selector changes together", QColor(QStringLiteral("#112233")))
                     .selectionForeground.isValid());
    root.setProperty("armed", true);
    EXPECT_EQ(check("compound selector restored", QColor(QStringLiteral("#112233")))
                  .selectionForeground, QColor(QStringLiteral("#abcdef")));
}

TEST(WidgetAppearance, ReplacedGlobalAndManagedSelectorsTrackTheirNewInputs)
{
    QWidget root;
    QWidget container(&root);
    QToolButton button(&container);
    QString source = QStringLiteral("QToolButton { color: #112233; background: #223344; }");
    QString localSource = QStringLiteral(
        "QWidget[scopeMode=\"active\"] QToolButton { color: #445566; }");
    harken::studio::WidgetAppearance cached;
    cached.updateStyleSheet(source);
    cached.updateWidgetStyle(&root, localSource);
    const auto check = [&](const char* stage, const QColor& expected) {
        SCOPED_TRACE(stage);
        const auto actual = cached.visual(&button, QStyle::State_Enabled);
        harken::studio::WidgetAppearance fresh;
        fresh.updateStyleSheet(source);
        fresh.updateWidgetStyle(&root, localSource);
        const auto uncached = fresh.visual(&button, QStyle::State_Enabled);
        EXPECT_EQ(actual.foreground, uncached.foreground);
        EXPECT_EQ(actual.background, uncached.background);
        EXPECT_EQ(actual.foreground, expected);
    };

    check("unmatched managed selector", QColor(QStringLiteral("#112233")));
    root.setProperty("scopeMode", QStringLiteral("active"));
    check("managed ancestor input", QColor(QStringLiteral("#445566")));
    localSource = QStringLiteral(
        "QToolButton[replacementRole=\"selected\"] { color: #778899; }");
    cached.updateWidgetStyle(&root, localSource);
    check("managed selector replaced", QColor(QStringLiteral("#112233")));
    button.setProperty("replacementRole", QStringLiteral("selected"));
    check("new managed input", QColor(QStringLiteral("#778899")));
    button.setProperty("replacementRole", QVariant());
    check("new managed input removed", QColor(QStringLiteral("#112233")));
    localSource.clear();
    cached.updateWidgetStyle(&root, localSource);
    check("managed scope cleared", QColor(QStringLiteral("#112233")));

    source += QStringLiteral(
        "QWidget[replacementScope=\"active\"] QToolButton { color: #99aabb; }");
    cached.updateStyleSheet(source);
    check("global selector replaced", QColor(QStringLiteral("#112233")));
    container.setProperty("replacementScope", QStringLiteral("active"));
    check("new global input", QColor(QStringLiteral("#99aabb")));
    container.setProperty("replacementScope", QVariant());
    check("new global input removed", QColor(QStringLiteral("#112233")));
}

TEST(WidgetAppearance, ResolvesSubcontrolStatesWithoutLeakingWidgetPaint)
{
    QWidget widget;
    harken::studio::WidgetAppearance appearance;
    appearance.updateStyleSheet(QStringLiteral(R"qss(
        QWidget { background: #111111; color: #222222; }
        QWidget::handle { width: 12px; height: 20px; margin: 1px 2px 3px 4px; }
        QWidget::handle:horizontal { background: rgba(20, 30, 40, 1); }
        QWidget::handle:vertical { background: #333333; }
        QWidget::handle:horizontal:!selected { border: 2px solid rgba(50, 60, 70, 0.5); }
        QWidget::handle:horizontal:selected { background: transparent; image: none; }
        QWidget::handle:horizontal:disabled { color: #444444; }
    )qss"));
    auto visual = appearance.visual(&widget, QStyle::State_Enabled, u"handle",
                                     {QStringLiteral("horizontal")});
    EXPECT_EQ(visual.background, QColor(20, 30, 40));
    EXPECT_FALSE(visual.foreground.isValid());
    EXPECT_EQ(visual.borderColors[0], QColor(50, 60, 70, 127));
    EXPECT_EQ(visual.size, QSize(12, 20));
    EXPECT_EQ(visual.minimum, QSize(-1, -1));
    EXPECT_EQ(visual.margin, QMargins(4, 1, 2, 3));
    EXPECT_TRUE(visual.image.isNull());

    visual = appearance.visual(&widget, QStyle::State_Selected, u"handle",
                                {QStringLiteral("horizontal")});
    EXPECT_EQ(visual.background, QColor(Qt::transparent));
    EXPECT_EQ(visual.foreground, QColor(QStringLiteral("#444444")));
    EXPECT_EQ(visual.borders, QMargins());
    EXPECT_TRUE(visual.image.isEmpty());
    EXPECT_FALSE(visual.image.isNull());
    EXPECT_EQ(appearance.visual(&widget, QStyle::State_Enabled | QStyle::State_Horizontal,
                                u"handle", {QStringLiteral("vertical")}).background,
              QColor(QStringLiteral("#333333")));
}

TEST(WidgetAppearance, ColorChangesKeepNativeLayoutAndUpdateCachedRules)
{
    QWidget widget;
    widget.setObjectName(QStringLiteral("panel"));
    harken::studio::WidgetAppearance appearance;
    QString source = QStringLiteral(R"qss(
        #panel {
            background: #112233;
            border: 1px solid #445566;
            border-bottom: 3px solid #778899;
            border-radius: 8px;
            border-top-left-radius: 2px;
            padding: 3px 5px;
            min-width: 40px;
            max-height: 80px;
            text-align: right;
            font-size: 12pt;
        }
    )qss");
    appearance.updateStyleSheet(source);
    const auto before = appearance.visual(&widget, QStyle::State_Enabled);
    const auto native = appearance.nativeStyleSheet();
    EXPECT_FALSE(native.contains(QStringLiteral("#112233")));
    EXPECT_FALSE(native.contains(QStringLiteral("border-radius")));
    EXPECT_TRUE(native.contains(QStringLiteral("text-align: right")));
    EXPECT_TRUE(native.contains(QStringLiteral("font-size: 12pt")));
    EXPECT_TRUE(native.contains(QStringLiteral("border-bottom-width: 3px")));

    source.replace(QStringLiteral("#112233"), QStringLiteral("#abcdef"));
    source.replace(QStringLiteral("#445566"), QStringLiteral("#fedcba"));
    appearance.updateStyleSheet(source);
    const auto after = appearance.visual(&widget, QStyle::State_Enabled);
    EXPECT_EQ(appearance.nativeStyleSheet(), native);
    EXPECT_EQ(after.background, QColor(QStringLiteral("#abcdef")));
    EXPECT_EQ(after.borderColors[0], QColor(QStringLiteral("#fedcba")));
    EXPECT_EQ(after.borderColors[3], QColor(QStringLiteral("#778899")));
    EXPECT_EQ(after.borders, QMargins(1, 1, 1, 3));
    EXPECT_EQ(after.borders, before.borders);
    EXPECT_EQ(after.padding, QMargins(5, 3, 5, 3));
    EXPECT_EQ(after.radii, (std::array<QSizeF, 4>{QSizeF(2, 2), QSizeF(8, 8), QSizeF(8, 8), QSizeF(8, 8)}));
    EXPECT_EQ(after.minimum, QSize(40, -1));
    EXPECT_EQ(after.maximum, QSize(-1, 80));
    EXPECT_EQ(after.textAlignment, Qt::AlignRight | Qt::AlignVCenter);

    source.replace(QStringLiteral("border: 1px"), QStringLiteral("border: 4px"));
    appearance.updateStyleSheet(source);
    EXPECT_NE(appearance.nativeStyleSheet(), native);
    EXPECT_EQ(appearance.visual(&widget, QStyle::State_Enabled).borders, QMargins(4, 4, 4, 3));

    source.replace(QStringLiteral("#panel"), QStringLiteral("#otherPanel"));
    appearance.updateStyleSheet(source);
    EXPECT_FALSE(appearance.visual(&widget, QStyle::State_Enabled).background.isValid());
}

TEST(WidgetAppearance, LocalScopesOverrideGlobalRulesWithoutLosingUndeclaredColors)
{
    QWidget root;
    QWidget container(&root);
    QToolButton button(&container);
    button.setObjectName(QStringLiteral("action"));
    root.setStyleSheet(QStringLiteral("#action { color: #112233; background: #223344; font-family: 'Arial'; }"));
    container.setStyleSheet(QStringLiteral("QToolButton { color: #334455; font-weight: normal; }"));
    button.setStyleSheet(QStringLiteral("padding: 3px;"));
    harken::studio::WidgetAppearance appearance;
    appearance.updateStyleSheet(QStringLiteral(
        "#action { color: #445566; border: 2px solid #556677; }"
        "QHeaderView::section, QToolButton { font-size: 13px; font-weight: bold; padding: 1px;"
        "letter-spacing: 2px; text-transform: uppercase; }"));
    auto visual = appearance.visual(&button, QStyle::State_Enabled);
    EXPECT_EQ(visual.foreground, QColor(QStringLiteral("#334455")));
    EXPECT_EQ(visual.background, QColor(QStringLiteral("#223344")));
    EXPECT_EQ(visual.borderColors[0], QColor(QStringLiteral("#556677")));
    EXPECT_EQ(visual.padding, QMargins(3, 3, 3, 3));
    QFont inherited;
    inherited.setItalic(true);
    const auto resolved = visual.font.resolve(inherited);
    EXPECT_EQ(resolved.families(), QStringList{QStringLiteral("Arial")});
    EXPECT_EQ(resolved.pixelSize(), 13);
    EXPECT_EQ(resolved.weight(), QFont::Normal);
    EXPECT_EQ(resolved.letterSpacing(), 2);
    EXPECT_EQ(resolved.capitalization(), QFont::AllUppercase);
    EXPECT_TRUE(resolved.italic());
    const auto& native = appearance.nativeStyleSheet();
    const int section = native.indexOf(QStringLiteral("QHeaderView::section"));
    ASSERT_GE(section, 0);
    EXPECT_FALSE(native.mid(section, native.indexOf(QLatin1Char('}'), section) - section)
                     .contains(QStringLiteral("font-")));
    EXPECT_FALSE(native.mid(section, native.indexOf(QLatin1Char('}'), section) - section)
                     .contains(QStringLiteral("letter-spacing")));
    EXPECT_TRUE(native.contains(QStringLiteral("QToolButton {\n    font-size: 13px")));

    button.setStyleSheet(QStringLiteral("color: #667788;"));
    appearance.invalidate(&button);
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#667788")));
    appearance.updateStyleSheet(QStringLiteral("#action { color: #778899; border: 2px solid #8899aa; }"));
    visual = appearance.visual(&button, QStyle::State_Enabled);
    EXPECT_EQ(visual.foreground, QColor(QStringLiteral("#667788")));
    EXPECT_EQ(visual.borderColors[0], QColor(QStringLiteral("#8899aa")));

    button.setStyleSheet(QString());
    container.setStyleSheet(QStringLiteral("QToolButton { color: #99aabb; }"));
    appearance.invalidate(&container);
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#99aabb")));
}

TEST(WidgetAppearance, ManagedLocalColorsUpdateWithoutChangingNativeLayout)
{
    QWidget root;
    QToolButton button(&root);
    harken::studio::WidgetAppearance appearance;
    appearance.updateStyleSheet(QStringLiteral("QToolButton { color: #112233; background: #223344; }"));
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#112233")));
    EXPECT_TRUE(appearance.updateWidgetStyle(&root,
        QStringLiteral("QToolButton { color: #334455; }")).isEmpty());
    EXPECT_TRUE(root.styleSheet().isEmpty());
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).foreground,
              QColor(QStringLiteral("#334455")));

    QString source = QStringLiteral("QToolButton { background: #445566; padding: 4px; font-size: 12px; }"
                                    "QToolButton:hover { background: #556677; }");
    const QString native = appearance.updateWidgetStyle(&button, source);
    button.setStyleSheet(native);
    appearance.invalidate(&button);
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled).background,
              QColor(QStringLiteral("#445566")));
    EXPECT_EQ(appearance.visual(&button, QStyle::State_Enabled | QStyle::State_MouseOver).background,
              QColor(QStringLiteral("#556677")));

    source.replace(QStringLiteral("#445566"), QStringLiteral("#667788"));
    EXPECT_EQ(appearance.updateWidgetStyle(&button, source), native);
    EXPECT_EQ(button.styleSheet(), native);
    const auto visual = appearance.visual(&button, QStyle::State_Enabled);
    EXPECT_EQ(visual.background, QColor(QStringLiteral("#667788")));
    EXPECT_EQ(visual.foreground, QColor(QStringLiteral("#334455")));
    EXPECT_EQ(visual.padding, QMargins(4, 4, 4, 4));
    EXPECT_EQ(visual.font.pixelSize(), 12);
}
