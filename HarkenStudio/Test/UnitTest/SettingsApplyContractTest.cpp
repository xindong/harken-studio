#include "Core/AI/AIAgentConfig.h"
#include "Core/AppSettings.h"
#include "Core/ColorPalette.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/ThemeManager.h"
#include "Dialogs/ColorEditorDialog.h"
#include "Dialogs/Settings/PreferencesPanel.h"
#include "Dialogs/Settings/Pages/AppearancePage.h"
#include "Widgets/Common/LinearSliderPresenter.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/PreviewField.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSet>
#include <QScopeGuard>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <gtest/gtest.h>

#include <memory>

namespace {

void ensureApp()
{
    if (qApp)
        return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}


bool selectTheme(QComboBox& themes, const QString& id)
{
    const int index = themes.findData(id);
    if (index < 0) return false;
    themes.setCurrentIndex(index);
    return true;
}

bool applyColorPreset(QComboBox& presets, const QString& id)
{
    const int index = presets.findData(id);
    if (index < 0) return false;
    presets.setCurrentIndex(index);
    presets.activated(index);
    return true;
}

QTreeWidgetItem* colorRow(QTreeWidget& colors, const QString& key)
{
    for (QTreeWidgetItemIterator it(&colors, QTreeWidgetItemIterator::NoChildren); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toString() == key)
            return *it;
    return nullptr;
}

bool selectColor(QTreeWidget& colors, const QString& key)
{
    auto* row = colorRow(colors, key);
    if (!row) return false;
    colors.setCurrentItem(row);
    return true;
}

QColor shownColor(QTreeWidget& colors)
{
    auto* field = colors.currentItem() ? colors.itemWidget(colors.currentItem(), 1) : nullptr;
    return field ? QColor(field->accessibleDescription()) : QColor();
}

QMenu* openColorMenu(QTreeWidget& colors, const QString& key)
{
    auto* cell = colors.itemWidget(colorRow(colors, key), 1);
    auto* button = cell ? cell->findChild<QToolButton*>(QStringLiteral("appearanceColorMode")) : nullptr;
    if (!button) return nullptr;
    button->click();
    return qobject_cast<QMenu*>(QApplication::activePopupWidget());
}

void activateColorAction(QMenu* menu, QAction* action)
{
    menu->close();
    action->trigger();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

bool overrideColor(QTreeWidget& colors, const QString& key)
{
    QMenu* menu = openColorMenu(colors, key);
    auto* action = menu ? menu->findChild<QAction*>(QStringLiteral("appearanceColorOverride")) : nullptr;
    if (!action) return false;
    activateColorAction(menu, action);
    return true;
}

harken::studio::ColorEditorDialog* openColorEditor(QWidget& page, QTreeWidget& colors)
{
    auto* cell = colors.currentItem() ? colors.itemWidget(colors.currentItem(), 1) : nullptr;
    auto* field = cell ? cell->findChild<harken::studio::PreviewField*>() : nullptr;
    if (!field) return nullptr;
    emit field->clicked();
    return page.findChild<harken::studio::ColorEditorDialog*>(QStringLiteral("appearanceColorDialog"));
}

bool finishColorEdit(QWidget& page, QTreeWidget& colors, const QColor& color)
{
    auto* picker = openColorEditor(page, colors);
    if (!picker) return false;
    picker->setCurrentColor(color);
    picker->accept();
    QCoreApplication::sendPostedEvents(picker, QEvent::DeferredDelete);
    return true;
}

bool waitForPreview(harken::studio::ThemeManager& manager, const QColor& color)
{
    if (manager.snapshot()->ui.colors.textPrimary == color) return true;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&manager, &harken::studio::ThemeManager::appearanceChanged, &loop, [&] {
        if (manager.snapshot()->ui.colors.textPrimary == color) loop.quit();
    });
    timeout.start(1000);
    loop.exec();
    return manager.snapshot()->ui.colors.textPrimary == color;
}

void settlePreviewEvents()
{
    QEventLoop loop;
    QTimer::singleShot(50, &loop, &QEventLoop::quit);
    loop.exec();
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

namespace harken::studio {

class SettingsApplyContractTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        ASSERT_TRUE(root_.isValid());
        replaceAppSettingsStorage(std::make_unique<MemorySettingsStorage>());
        AIAgentConfigStore::setStorageOverrideForTesting(std::make_shared<MemorySettingsStorage>());
        originalConfig_.baseUrl = QStringLiteral("https://original.example/v1");
        originalConfig_.model = QStringLiteral("original-model");
        AIAgentConfigStore().save(originalConfig_);
        auto storage = std::make_unique<MemorySettingsStorage>();
        themeStorage_ = storage.get();
        theme_ = std::make_unique<ThemeManager>(root_.path(), std::move(storage));
    }

    void TearDown() override
    {
        theme_.reset();
        AIAgentConfigStore::setStorageOverrideForTesting(nullptr);
        AppSettings::instance().setStorage(SettingsStorageFactory::create(
            SettingsStorageFactory::StorageType::QSettings,
            QStringLiteral("HarkenSound"),
            QStringLiteral("HarkenStudio")));
    }

    PreferencesPanel::SecretStoreAccess secretStore()
    {
        return {
            [this](const QString&, const QString&) { return secret_; },
            [this](const QString&, const QString&, const QString& value) {
                if (failSecretWrite_) return false;
                secret_ = value;
                return true;
            },
            [this](const QString&, const QString&) {
                if (failSecretWrite_) return false;
                secret_.clear();
                return true;
            }
        };
    }

    void replaceAppSettingsStorage(std::unique_ptr<MemorySettingsStorage> storage)
    {
        appStorage_ = storage.get();
        AppSettings::instance().setStorage(std::move(storage));
    }

    QTemporaryDir root_;
    std::unique_ptr<ThemeManager> theme_;
    MemorySettingsStorage* themeStorage_ = nullptr;
    MemorySettingsStorage* appStorage_ = nullptr;
    AIAgentConfig originalConfig_;
    QString secret_ = QStringLiteral("original-key");
    bool failSecretWrite_ = false;
};

TEST_F(SettingsApplyContractTest, FailedConnectionCommitKeepsIndependentPreferences)
{
    PreferencesPanel panel(secretStore(), *theme_);
    auto* developer = panel.findChild<QCheckBox*>(QStringLiteral("developerModeCheck"));
    auto* language = panel.findChild<QComboBox*>(QStringLiteral("appearanceLanguageCombo"));
    auto* url = panel.findChild<QLineEdit*>(QStringLiteral("aiBaseUrlEdit"));
    auto* key = panel.findChild<QLineEdit*>(QStringLiteral("aiApiKeyEdit"));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("aiConnectionSaveButton"));
    ASSERT_NE(developer, nullptr);
    ASSERT_NE(language, nullptr);
    ASSERT_NE(url, nullptr);
    ASSERT_NE(key, nullptr);
    ASSERT_NE(save, nullptr);

    developer->setChecked(true);
    language->setCurrentIndex(language->findData(QStringLiteral("zh-CN")));
    url->setText(QStringLiteral("https://replacement.example/v1"));
    key->setText(QStringLiteral("replacement-key"));
    failSecretWrite_ = true;
    ASSERT_TRUE(save->isEnabled());
    save->click();

    EXPECT_TRUE(AppSettings::instance().developerMode());
    EXPECT_EQ(AppSettings::instance().language(), QStringLiteral("zh-CN"));
    EXPECT_TRUE(AIAgentConfigStore().effectiveSnapshot() == originalConfig_);
    EXPECT_EQ(secret_, QStringLiteral("original-key"));
    EXPECT_TRUE(panel.findChild<AIAgentPage*>()->hasPendingChanges());
}

TEST_F(SettingsApplyContractTest, OpenPreferencesFollowExternalCommittedValues)
{
    PreferencesPanel panel(secretStore(), *theme_);
    auto* developer = panel.findChild<QCheckBox*>(QStringLiteral("developerModeCheck"));
    auto* language = panel.findChild<QComboBox*>(QStringLiteral("appearanceLanguageCombo"));
    ASSERT_NE(developer, nullptr);
    ASSERT_NE(language, nullptr);

    AppSettings::instance().setDeveloperMode(true);
    AppSettings::instance().setLanguage(QStringLiteral("zh-CN"));
    EXPECT_TRUE(developer->isChecked());
    EXPECT_EQ(language->currentData().toString(), QStringLiteral("zh-CN"));

    AppSettings::instance().setDeveloperMode(false);
    AppSettings::instance().setLanguage(QStringLiteral("en"));
    EXPECT_FALSE(developer->isChecked());
    EXPECT_EQ(language->currentData().toString(), QStringLiteral("en"));
}

TEST_F(SettingsApplyContractTest, InterfaceScalePersistsIndependentlyAndRestoresBeforePageCreation)
{
    auto& settings = AppSettings::instance();
    const int originalZoomLevel = settings.globalUIZoomLevel();
    const int originalFontSize = settings.panelFontSize(PanelId::Inspector);
    const auto restoreSettings = qScopeGuard([&] {
        settings.setPanelFontSize(PanelId::Inspector, originalFontSize);
        settings.setGlobalUIZoomLevel(originalZoomLevel);
    });
    const auto appearance = theme_->appearance();
    const auto storedTheme = storedValues(*themeStorage_);
    const auto base = theme_->unscaledSnapshot();
    const int chosenZoomLevel = 3;
    const qreal chosenPercent = AppSettings::uiScaleForZoomLevel(chosenZoomLevel);
    settings.setPanelFontSize(PanelId::Inspector, 13);
    {
        AppearancePage page(*theme_);
        page.load();
        auto* scale = page.findChild<QComboBox*>(QStringLiteral("appearanceUIScaleCombo"));
        ASSERT_NE(scale, nullptr);
        EXPECT_FALSE(scale->isEditable());
        EXPECT_EQ(scale->currentData().toInt(), originalZoomLevel);

        const int chosenIndex = scale->findData(chosenZoomLevel);
        ASSERT_GE(chosenIndex, 0);
        scale->setCurrentIndex(chosenIndex);
        EXPECT_EQ(settings.globalUIZoomLevel(), chosenZoomLevel);
        EXPECT_DOUBLE_EQ(settings.globalUIScale(), chosenPercent);
        EXPECT_DOUBLE_EQ(theme_->snapshot()->uiScale, chosenPercent / 100.0);
        EXPECT_EQ(theme_->unscaledSnapshot(), base);
        EXPECT_EQ(theme_->appearance(), appearance);
        EXPECT_EQ(storedValues(*themeStorage_), storedTheme);
        EXPECT_EQ(settings.panelFontSize(PanelId::Inspector), 13);
        EXPECT_DOUBLE_EQ(appStorage_->value(QStringLiteral("Appearance/GlobalUIScale")).toDouble(), chosenPercent);
        EXPECT_EQ(appStorage_->value(QStringLiteral("Appearance/PanelFontSizePt_inspector")).toInt(), 13);
    }

    auto persisted = std::make_unique<MemorySettingsStorage>(*appStorage_);
    settings.setGlobalUIZoomLevel(originalZoomLevel);
    replaceAppSettingsStorage(std::move(persisted));
    ThemeManager restored(root_.path(), std::make_unique<MemorySettingsStorage>(*themeStorage_));
    AppearancePage page(restored);
    page.load();
    auto* scale = page.findChild<QComboBox*>(QStringLiteral("appearanceUIScaleCombo"));
    ASSERT_NE(scale, nullptr);
    EXPECT_EQ(settings.globalUIZoomLevel(), chosenZoomLevel);
    EXPECT_DOUBLE_EQ(settings.globalUIScale(), chosenPercent);
    EXPECT_EQ(scale->currentData().toInt(), chosenZoomLevel);
    EXPECT_EQ(settings.panelFontSize(PanelId::Inspector), 13);
    EXPECT_DOUBLE_EQ(restored.snapshot()->uiScale, chosenPercent / 100.0);
    EXPECT_EQ(restored.appearance(), appearance);
}

TEST_F(SettingsApplyContractTest, DiscardPendingConnectionPreservesImmediatePermission)
{
    PreferencesPanel panel(secretStore(), *theme_);
    auto* url = panel.findChild<QLineEdit*>(QStringLiteral("aiBaseUrlEdit"));
    auto* key = panel.findChild<QLineEdit*>(QStringLiteral("aiApiKeyEdit"));
    auto* permission = panel.findChild<QComboBox*>(QStringLiteral("aiPermissionModeCombo"));
    auto* page = panel.findChild<AIAgentPage*>();
    ASSERT_NE(url, nullptr);
    ASSERT_NE(key, nullptr);
    ASSERT_NE(permission, nullptr);
    ASSERT_NE(page, nullptr);

    url->setText(QStringLiteral("https://unsaved.example/v1"));
    key->setText(QStringLiteral("unsaved-key"));
    permission->setCurrentIndex(permission->findData(QStringLiteral("read_only")));
    ASSERT_TRUE(page->hasPendingChanges());
    panel.discardConnectionChanges();

    auto expected = originalConfig_;
    expected.permissionProfile = AIPermissionMode::ReadOnly;
    EXPECT_TRUE(AIAgentConfigStore().effectiveSnapshot() == expected);
    EXPECT_EQ(secret_, QStringLiteral("original-key"));
    EXPECT_EQ(url->text(), originalConfig_.baseUrl);
    EXPECT_EQ(key->text(), secret_);
    EXPECT_FALSE(page->hasPendingChanges());
}

TEST_F(SettingsApplyContractTest, ConnectionCommitPreservesLatestIndependentSettings)
{
    PreferencesPanel panel(secretStore(), *theme_);
    auto* url = panel.findChild<QLineEdit*>(QStringLiteral("aiBaseUrlEdit"));
    auto* model = panel.findChild<QLineEdit*>(QStringLiteral("aiModelEdit"));
    auto* key = panel.findChild<QLineEdit*>(QStringLiteral("aiApiKeyEdit"));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("aiConnectionSaveButton"));
    auto* permission = panel.findChild<QComboBox*>(QStringLiteral("aiPermissionModeCombo"));
    ASSERT_NE(url, nullptr);
    ASSERT_NE(model, nullptr);
    ASSERT_NE(key, nullptr);
    ASSERT_NE(save, nullptr);
    ASSERT_NE(permission, nullptr);

    url->setText(QStringLiteral("https://replacement.example/v1"));
    model->setText(QStringLiteral("replacement-model"));
    key->setText(QStringLiteral("replacement-key"));
    auto expected = originalConfig_;
    expected.permissionProfile = AIPermissionMode::ReadOnly;
    expected.maxTokens = 2048;
    AIAgentConfigStore().save(expected);
    ASSERT_TRUE(save->isEnabled());
    save->click();

    expected.baseUrl = url->text();
    expected.model = model->text();
    EXPECT_TRUE(AIAgentConfigStore().effectiveSnapshot() == expected);
    EXPECT_EQ(secret_, QStringLiteral("replacement-key"));
    EXPECT_EQ(permission->currentData().toString(), QStringLiteral("read_only"));
    EXPECT_FALSE(panel.findChild<AIAgentPage*>()->hasPendingChanges());
}

TEST_F(SettingsApplyContractTest, ThemePalettesAndRolesKeepEditsIsolatedAcrossSwitchResetAndRestart)
{
    const QString customId = QStringLiteral("theme.custom");
    const QDir package(root_.filePath(customId));
    ASSERT_TRUE(package.mkpath(QStringLiteral("visuals")));
    const QMap<QString, QByteArray> files{
        {QStringLiteral("manifest.json"), R"json({
            "schemaVersion":7,"id":"theme.custom","displayName":"Custom Theme","version":"1.0.0",
            "compatibility":{"harkenVersion":">=0.1.0 <1.0.0","capabilities":["curve-v1","meter-v1","waveform-v1"]},
            "entries":{"tokens":"tokens.json","colors":"colors.json","visuals":{"curve":"visuals/curve.json","meter":"visuals/meter.json","waveform":"visuals/waveform.json"},"assetMap":"assets.json"}
        })json"},
        {QStringLiteral("tokens.json"), R"json({
            "colors":{},"metrics":{"control.height":49},"fonts":{"body":{"pointSize":15}}
        })json"},
        {QStringLiteral("colors.json"), R"json({
            "defaultPalette":"dark",
            "roles":[
                {"key":"ink","group":"Surfaces","label":"Ink","description":"Reading text.","bindings":[{"target":"text.primary"}]},
                {"key":"grid","group":"Canvas","label":"Grid","description":"Independent curve grid.","bindings":[{"target":"curve.grid"}]}
            ],
            "palettes":[
                {"id":"dark","displayName":"Night","colorScheme":"dark","colors":{"ink":"#e0d0c0","grid":"#485868"}},
                {"id":"paper","displayName":"Paper","colorScheme":"light","colors":{"ink":"#203040","grid":"#98a8b8"}}
            ]
        })json"},
        {QStringLiteral("visuals/curve.json"), R"json({"colors":{}})json"},
        {QStringLiteral("visuals/meter.json"), R"json({"colors":{}})json"},
        {QStringLiteral("visuals/waveform.json"), R"json({"colors":{}})json"},
        {QStringLiteral("assets.json"), R"json({"assets":{}})json"}
    };
    for (auto entry = files.cbegin(); entry != files.cend(); ++entry) {
        QFile file(package.filePath(entry.key()));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(entry.value()), entry.value().size());
    }

    PreferencesPanel panel(secretStore(), *theme_);
    auto* themes = panel.findChild<QComboBox*>(QStringLiteral("appearanceThemeCombo"));
    auto* presets = panel.findChild<QComboBox*>(QStringLiteral("appearanceColorPresets"));
    auto* colors = panel.findChild<QTreeWidget*>(QStringLiteral("appearanceColorTree"));
    auto* resetAll = panel.findChild<QPushButton*>(QStringLiteral("appearanceColorsReset"));
    auto* resetSelected = panel.findChild<QPushButton*>(QStringLiteral("appearanceColorReset"));
    ASSERT_NE(themes, nullptr);
    ASSERT_NE(presets, nullptr);
    ASSERT_NE(colors, nullptr);
    ASSERT_NE(resetAll, nullptr);
    ASSERT_NE(resetSelected, nullptr);
    const QString builtinId = builtinThemeId();
    const QString darkId = QStringLiteral("dark");
    const QString lightId = QStringLiteral("light");
    const QString paperId = QStringLiteral("paper");
    const QString ink = QStringLiteral("ink");
    const QString grid = QStringLiteral("grid");
    const QColor editedInk(18, 52, 86, 128);
    const QColor editedGrid(135, 114, 89, 192);
    const auto builtin = theme_->snapshot();
    EXPECT_GE(presets->findData(darkId), 0);
    EXPECT_GE(presets->findData(lightId), 0);
    EXPECT_LT(presets->findData(paperId), 0);
    ASSERT_TRUE(selectTheme(*themes, customId));
    ASSERT_EQ(theme_->currentThemeId(), customId);
    EXPECT_EQ(theme_->currentPaletteId(), darkId);
    EXPECT_LT(presets->findData(lightId), 0);
    EXPECT_GE(presets->findData(paperId), 0);
    EXPECT_FALSE(selectColor(*colors, QStringLiteral("global.foreground.primary")));
    const auto defaults = theme_->snapshot();
    ASSERT_TRUE(selectColor(*colors, ink));
    ASSERT_TRUE(finishColorEdit(panel, *colors, editedInk));
    ASSERT_TRUE(selectColor(*colors, grid));
    ASSERT_TRUE(finishColorEdit(panel, *colors, editedGrid));
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, editedInk);
    EXPECT_EQ(theme_->snapshot()->domains.curve.colors.grid, editedGrid);
    EXPECT_EQ(theme_->snapshot()->ui.metrics.controlHeight, 49);
    EXPECT_EQ(theme_->snapshot()->ui.typography.body.pointSize, 15);

    ASSERT_TRUE(applyColorPreset(*presets, paperId));
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, QColor("#203040"));
    EXPECT_EQ(theme_->snapshot()->colorScheme, ThemeColorScheme::Light);
    ASSERT_TRUE(applyColorPreset(*presets, darkId));
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, editedInk);
    EXPECT_EQ(theme_->snapshot()->domains.curve.colors.grid, editedGrid);

    ASSERT_TRUE(selectTheme(*themes, builtinId));
    EXPECT_EQ(theme_->currentPaletteId(), darkId);
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, builtin->ui.colors.textPrimary);
    EXPECT_FALSE(selectColor(*colors, ink));
    ASSERT_TRUE(selectColor(*colors, QStringLiteral("global.foreground.primary")));
    const QColor builtinEdit(61, 83, 109);
    ASSERT_TRUE(finishColorEdit(panel, *colors, builtinEdit));
    ASSERT_TRUE(selectTheme(*themes, customId));
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, editedInk);
    EXPECT_EQ(theme_->snapshot()->domains.curve.colors.grid, editedGrid);
    ASSERT_TRUE(selectColor(*colors, ink));
    ASSERT_TRUE(resetSelected->isEnabled());
    resetSelected->click();
    EXPECT_FALSE(resetSelected->isEnabled());
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, defaults->ui.colors.textPrimary);
    EXPECT_EQ(theme_->snapshot()->domains.curve.colors.grid, editedGrid);
    ASSERT_TRUE(resetAll->isEnabled());
    resetAll->click();
    EXPECT_EQ(theme_->snapshot()->domains.curve.colors.grid, defaults->domains.curve.colors.grid);
    EXPECT_FALSE(theme_->appearance().colors.contains(customId));
    EXPECT_EQ(theme_->appearance().colors.value(builtinId).value(darkId)
                  .value(QStringLiteral("global.foreground.primary")), builtinEdit);
    ASSERT_TRUE(applyColorPreset(*presets, paperId));
    ThemeManager restored(root_.path(), std::make_unique<MemorySettingsStorage>(*themeStorage_));
    EXPECT_EQ(restored.appearance(), theme_->appearance());
    EXPECT_EQ(restored.currentThemeId(), customId);
    EXPECT_EQ(restored.currentPaletteId(), paperId);
    EXPECT_EQ(restored.snapshot()->ui.colors.textPrimary, QColor("#203040"));
    EXPECT_EQ(restored.snapshot()->ui.metrics.controlHeight, 49);
    ASSERT_TRUE(restored.selectTheme(builtinId).ok());
    EXPECT_EQ(restored.snapshot()->ui.colors.textPrimary, builtinEdit);
}

TEST_F(SettingsApplyContractTest, AppearanceFollowsExternalCommittedPaletteAndColors)
{
    PreferencesPanel panel(secretStore(), *theme_);
    auto* themes = panel.findChild<QComboBox*>(QStringLiteral("appearanceThemeCombo"));
    auto* presets = panel.findChild<QComboBox*>(QStringLiteral("appearanceColorPresets"));
    auto* colors = panel.findChild<QTreeWidget*>(QStringLiteral("appearanceColorTree"));
    ASSERT_NE(themes, nullptr);
    ASSERT_NE(presets, nullptr);
    ASSERT_NE(colors, nullptr);
    ASSERT_TRUE(selectColor(*colors, QStringLiteral("global.foreground.primary")));
    auto* picker = openColorEditor(panel, *colors);
    ASSERT_NE(picker, nullptr);
    picker->setCurrentColor(QColor(11, 47, 101, 192));

    auto appearance = theme_->appearance();
    appearance.paletteId = QStringLiteral("light");
    const QColor externalColor(63, 95, 127, 160);
    appearance.colors[appearance.themeId][appearance.paletteId].insert(QStringLiteral("global.foreground.primary"), externalColor);
    ASSERT_TRUE(theme_->applyAppearance(appearance).ok());
    settlePreviewEvents();

    EXPECT_EQ(theme_->appearance(), appearance);
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, externalColor);
    EXPECT_EQ(themes->currentData().toString(), appearance.themeId);
    EXPECT_EQ(presets->currentData().toString(), appearance.paletteId);
    EXPECT_EQ(shownColor(*colors), externalColor);
}

TEST_F(SettingsApplyContractTest, LocalColorSourcesFollowEditsAndResumeAfterClearingAnOverride)
{
    AppearancePage page(*theme_);
    page.load();
    auto* colors = page.findChild<QTreeWidget*>(QStringLiteral("appearanceColorTree"));
    auto* reset = page.findChild<QPushButton*>(QStringLiteral("appearanceColorReset"));
    ASSERT_TRUE(colors && reset);
    const auto initial = theme_->appearance();
    const auto palette = theme_->loadPalette(initial.paletteId);
    ASSERT_TRUE(palette.ok());
    const QString upstream = QStringLiteral("global.foreground.primary");
    const QString first = QStringLiteral("local.toolbar.stop");
    const QString second = QStringLiteral("local.toolbar.play");
    const QColor original = palette.palette->colors.value(upstream);
    const QColor edited(147, 82, 39);
    const auto sourceAction = [](QMenu* menu, const QString& source) -> QAction* {
        for (auto* group : menu->findChildren<QMenu*>())
            for (auto* action : group->actions())
                if (action->data().toString() == source)
                    return action;
        return nullptr;
    };
    const auto follow = [&](const QString& key, const QString& source) {
        QMenu* menu = openColorMenu(*colors, key);
        if (!menu) return false;
        auto* action = sourceAction(menu, source);
        if (!action || action->icon().isNull()) return false;
        activateColorAction(menu, action);
        return true;
    };
    ASSERT_TRUE(selectColor(*colors, upstream));
    ASSERT_TRUE(follow(first, upstream));
    ASSERT_TRUE(follow(second, upstream));
    ASSERT_TRUE(selectColor(*colors, second));
    EXPECT_EQ(shownColor(*colors), original);
    EXPECT_EQ(openColorEditor(page, *colors), nullptr);
    auto* inheritedCell = colors->itemWidget(colors->currentItem(), 1);
    auto* swatch = inheritedCell->findChild<PreviewField*>();
    EXPECT_TRUE(!swatch || swatch->isHidden());
    auto* menu = openColorMenu(*colors, first);
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(sourceAction(menu, second), nullptr);
    auto* fixed = menu->findChild<QAction*>(QStringLiteral("appearanceColorOverride"));
    ASSERT_NE(fixed, nullptr);
    ASSERT_GE(menu->actions().size(), 3);
    EXPECT_EQ(menu->actions().front(), fixed);
    EXPECT_EQ(fixed->text(), QStringLiteral("Override current color"));
    EXPECT_TRUE(fixed->icon().isNull());
    EXPECT_TRUE(menu->actions().at(1)->isSeparator());
    auto* selectedSource = sourceAction(menu, upstream);
    ASSERT_NE(selectedSource, nullptr);
    EXPECT_TRUE(selectedSource->isChecked());
    const auto* selectedGroup = qobject_cast<QMenu*>(selectedSource->parent());
    ASSERT_NE(selectedGroup, nullptr);
    EXPECT_TRUE(selectedGroup->menuAction()->isChecked());
    activateColorAction(menu, fixed);
    ASSERT_TRUE(selectColor(*colors, upstream));
    ASSERT_TRUE(finishColorEdit(page, *colors, edited));
    ASSERT_TRUE(selectColor(*colors, second));
    EXPECT_EQ(shownColor(*colors), edited);
    ASSERT_TRUE(selectColor(*colors, first));
    EXPECT_EQ(shownColor(*colors), original);
    menu = openColorMenu(*colors, first);
    ASSERT_NE(menu, nullptr);
    for (auto* action : menu->actions())
        ASSERT_NE(action->menu(), nullptr);
    auto* nextSource = sourceAction(menu, upstream);
    ASSERT_NE(nextSource, nullptr);
    activateColorAction(menu, nextSource);
    ASSERT_TRUE(selectColor(*colors, first));
    EXPECT_EQ(shownColor(*colors), edited);
    ASSERT_TRUE(selectColor(*colors, second));
    EXPECT_EQ(shownColor(*colors), edited);
    ASSERT_TRUE(overrideColor(*colors, second));
    auto* picker = openColorEditor(page, *colors);
    ASSERT_NE(picker, nullptr);
    picker->setCurrentColor(original);
    settlePreviewEvents();
    EXPECT_EQ(shownColor(*colors), original);
    picker->reject();
    QCoreApplication::sendPostedEvents(picker, QEvent::DeferredDelete);
    const auto restored = theme_->appearance();
    EXPECT_EQ(restored.colors.value(restored.themeId).value(restored.paletteId).value(second), edited);
    EXPECT_EQ(restored.colorSources.value(restored.themeId).value(restored.paletteId).value(second), upstream);
    EXPECT_EQ(shownColor(*colors), edited);
    reset->click();
    EXPECT_EQ(shownColor(*colors), palette.palette->colors.value(second));
    EXPECT_FALSE(reset->isEnabled());
}

TEST_F(SettingsApplyContractTest, ColorPickerPreviewRequiresAcceptance)
{
    const auto committed = theme_->appearance();
    const auto original = theme_->snapshot();
    const auto before = storedValues(*themeStorage_);
    const QColor previewColor(27, 81, 143, 176);
    {
        AppearancePage page(*theme_);
        page.load();
        auto* colors = page.findChild<QTreeWidget*>(QStringLiteral("appearanceColorTree"));
        ASSERT_NE(colors, nullptr);
        ASSERT_TRUE(selectColor(*colors, QStringLiteral("global.foreground.primary")));
        auto* picker = openColorEditor(page, *colors);
        ASSERT_NE(picker, nullptr);
        picker->setCurrentColor(QColor(17, 43, 89, 128));
        picker->setCurrentColor(previewColor);
        EXPECT_EQ(picker->currentColor(), previewColor);
        ASSERT_TRUE(waitForPreview(*theme_, previewColor));
        const auto preview = theme_->snapshot();
        settlePreviewEvents();
        EXPECT_EQ(theme_->snapshot(), preview);
        EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, previewColor);
        EXPECT_EQ(theme_->appearance(), committed);
        EXPECT_EQ(storedValues(*themeStorage_), before);

        auto* hue = picker->findChild<QSpinBox*>(QStringLiteral("colorHue"));
        auto* saturation = picker->findChild<QSpinBox*>(QStringLiteral("colorSaturation"));
        auto* value = picker->findChild<QSpinBox*>(QStringLiteral("colorValue"));
        auto* red = picker->findChild<QSpinBox*>(QStringLiteral("colorRed"));
        auto* green = picker->findChild<QSpinBox*>(QStringLiteral("colorGreen"));
        auto* blue = picker->findChild<QSpinBox*>(QStringLiteral("colorBlue"));
        auto* alphaControl = picker->findChild<LinearSliderPresenter*>(QStringLiteral("colorAlphaControl"));
        auto* alphaBinding = picker->findChild<ParameterBinding*>(QStringLiteral("colorAlphaBinding"));
        for (auto* field : {hue, saturation, value, red, green, blue})
            ASSERT_NE(field, nullptr);
        ASSERT_NE(alphaControl, nullptr);
        ASSERT_NE(alphaBinding, nullptr);
        auto* alpha = alphaControl->valueEditor();
        auto* alphaSlider = alphaControl->slider();
        ASSERT_NE(alpha, nullptr);
        ASSERT_NE(alphaSlider, nullptr);

        alpha->setValue(91);
        EXPECT_EQ(picker->currentColor(), QColor(27, 81, 143, 91));
        EXPECT_EQ(alphaSlider->value(), 91);
        alphaSlider->setValue(64);
        EXPECT_EQ(alpha->value(), 64);
        EXPECT_EQ(picker->currentColor(), QColor(27, 81, 143, 64));

        alphaSlider->setSliderDown(true);
        alphaSlider->setValue(120);
        EXPECT_TRUE(alphaBinding->isEditing());
        ASSERT_TRUE(waitForPreview(*theme_, QColor(27, 81, 143, 120)));
        alphaSlider->setValue(160);
        EXPECT_TRUE(alphaBinding->isEditing());
        EXPECT_EQ(picker->currentColor(), QColor(27, 81, 143, 160));
        alphaBinding->cancelEdit();
        alphaSlider->setSliderDown(false);
        EXPECT_EQ(alpha->value(), 64);
        EXPECT_EQ(picker->currentColor(), QColor(27, 81, 143, 64));
        ASSERT_TRUE(waitForPreview(*theme_, picker->currentColor()));
        EXPECT_EQ(storedValues(*themeStorage_), before);

        red->setValue(255);
        green->setValue(0);
        blue->setValue(0);
        EXPECT_EQ(hue->value(), 0);
        EXPECT_EQ(saturation->value(), 100);
        EXPECT_EQ(value->value(), 100);
        saturation->setValue(0);
        hue->setValue(240);
        EXPECT_EQ(picker->currentColor(), QColor(255, 255, 255, 64));
        saturation->setValue(100);
        EXPECT_EQ(picker->currentColor(), QColor(0, 0, 255, 64));
        EXPECT_EQ(red->value(), 0);
        EXPECT_EQ(green->value(), 0);
        EXPECT_EQ(blue->value(), 255);
        value->setValue(0);
        hue->setValue(120);
        EXPECT_EQ(picker->currentColor(), QColor(0, 0, 0, 64));
        value->setValue(100);
        EXPECT_EQ(picker->currentColor(), QColor(0, 255, 0, 64));
        ASSERT_TRUE(waitForPreview(*theme_, picker->currentColor()));
        EXPECT_EQ(theme_->appearance(), committed);
        EXPECT_EQ(storedValues(*themeStorage_), before);

        picker->setCurrentColor(QColor(59, 103, 149, 208));
        picker->reject();
        settlePreviewEvents();
        EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, original->ui.colors.textPrimary);
        EXPECT_EQ(theme_->appearance(), committed);
        EXPECT_EQ(storedValues(*themeStorage_), before);
        picker = openColorEditor(page, *colors);
        ASSERT_NE(picker, nullptr);
        picker->setCurrentColor(QColor(19, 61, 127, 160));
        picker->setCurrentColor(previewColor);
        picker->accept();
        settlePreviewEvents();
        EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, previewColor);
        EXPECT_EQ(theme_->appearance().colors.value(committed.themeId).value(committed.paletteId)
                      .value(QStringLiteral("global.foreground.primary")), previewColor);
        EXPECT_NE(storedValues(*themeStorage_), before);
    }
    EXPECT_EQ(theme_->snapshot()->ui.colors.textPrimary, previewColor);
    ThemeManager restored(root_.path(), std::make_unique<MemorySettingsStorage>(*themeStorage_));
    EXPECT_EQ(restored.appearance(), theme_->appearance());
    EXPECT_EQ(restored.snapshot()->ui.colors.textPrimary, previewColor);
}

TEST_F(SettingsApplyContractTest, FailedPickerCommitAndPageDestructionRestoreCommittedAppearance)
{
    auto storage = std::make_unique<WritableSettingsStorage>();
    auto* stored = storage.get();
    ThemeManager manager(root_.path(), std::move(storage));
    const auto committed = manager.appearance();
    const auto original = manager.snapshot();
    const auto before = storedValues(*stored);
    const QColor previewColor(41, 97, 151, 192);
    {
        AppearancePage page(manager);
        page.load();
        auto* colors = page.findChild<QTreeWidget*>(QStringLiteral("appearanceColorTree"));
        auto* error = page.findChild<QLabel*>(QStringLiteral("appearanceColorError"));
        ASSERT_NE(colors, nullptr);
        ASSERT_NE(error, nullptr);
        ASSERT_TRUE(selectColor(*colors, QStringLiteral("global.foreground.primary")));
        auto* picker = openColorEditor(page, *colors);
        ASSERT_NE(picker, nullptr);
        picker->setCurrentColor(previewColor);
        ASSERT_TRUE(waitForPreview(manager, previewColor));
        stored->writable = false;
        picker->accept();

        EXPECT_EQ(manager.appearance(), committed);
        EXPECT_EQ(manager.snapshot()->ui.colors.textPrimary, original->ui.colors.textPrimary);
        EXPECT_EQ(shownColor(*colors), original->ui.colors.textPrimary);
        EXPECT_EQ(storedValues(*stored), before);
        EXPECT_FALSE(error->text().isEmpty());
        QCoreApplication::sendPostedEvents(picker, QEvent::DeferredDelete);

        picker = openColorEditor(page, *colors);
        ASSERT_NE(picker, nullptr);
        picker->setCurrentColor(previewColor);
        ASSERT_TRUE(waitForPreview(manager, previewColor));
        picker->setCurrentColor(QColor(71, 113, 157, 224));
    }
    settlePreviewEvents();
    EXPECT_EQ(manager.appearance(), committed);
    EXPECT_EQ(manager.snapshot()->ui.colors.textPrimary, original->ui.colors.textPrimary);
    EXPECT_EQ(storedValues(*stored), before);
}

}
