#include "Core/ParameterPresenterRegistry.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/ComponentRecipeHost.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/ParameterControlHost.h"
#include "Widgets/Common/ParameterPresenter.h"
#include "Widgets/Common/ParameterValueEditor.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFile>
#include <QLayout>
#include <QPointer>
#include <QSlider>
#include <QTemporaryDir>

#include <memory>

namespace {

void ensureApp()
{
    if (qApp) return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}

}

TEST(ParameterControlHost, IndependentValueEditorSurvivesBindingDestruction)
{
    ensureApp();
    auto host = std::make_unique<harken::studio::ParameterControlHost>(
        QStringLiteral("Mode"), harken::studio::ParameterPresenterContext::InspectorFloat,
        harken::studio::ParameterPresenterId::HorizontalSlider);
    auto* binding = host->binding();
    binding->setRange(2, 5);
    binding->setDecimals(2);
    harken::studio::ParameterValueEditor editor(binding, &harken::studio::ThemeManager::instance());
    int commits = 0;
    QObject::connect(binding, &harken::studio::ParameterBinding::valueCommitted,
                     [&commits](double) { ++commits; });
    auto* spin = editor.valueEditor();
    ASSERT_NE(spin, nullptr);
    spin->setValue(3.25);
    EXPECT_DOUBLE_EQ(binding->value(), 3.25);
    ASSERT_GT(commits, 0);
    const int before = commits;
    host.reset();
    editor.cancelPendingInput();
    spin->setValue(4.5);
    EXPECT_EQ(commits, before);
}

TEST(ParameterControlHost, SliderFillReachesTheGrooveEdgeItStartsFrom)
{
    ensureApp();
    using namespace harken::studio;
    const auto track = ThemeManager::instance().colors().sliderTrack.rgb();
    for (const auto presenter : {ParameterPresenterId::HorizontalSlider, ParameterPresenterId::VerticalFader}) {
        const bool horizontal = presenter == ParameterPresenterId::HorizontalSlider;
        const auto ends = [&](double minimum, double maximum, double value) {
            ParameterControlHost host(QStringLiteral("Level"), ParameterPresenterContext::InspectorFloat, presenter);
            host.binding()->setRange(minimum, maximum);
            host.binding()->setValue(value);
            auto* slider = host.findChild<QSlider*>();
            slider->resize(horizontal ? QSize(120, 24) : QSize(24, 120));
            const auto image = slider->grab().toImage();
            const auto low = horizontal ? image.pixel(0, image.height() / 2)
                                        : image.pixel(image.width() / 2, image.height() - 1);
            const auto high = horizontal ? image.pixel(image.width() - 1, image.height() / 2)
                                         : image.pixel(image.width() / 2, 0);
            return std::pair{low != track, high != track};
        };
        EXPECT_EQ(ends(0, 100, 50), (std::pair{true, false}));
        EXPECT_EQ(ends(1, 1000, 500), (std::pair{true, false}));
        EXPECT_EQ(ends(-100, 0, -50), (std::pair{false, true}));
        EXPECT_EQ(ends(-1, 1, 0.5), (std::pair{false, false}));
    }
}

TEST(ParameterControlHost, ValueEditorsCanConfirmClampedValuesWithoutChangingThem)
{
    ensureApp();
    for (const bool discrete : {false, true}) {
        harken::studio::ParameterBinding binding;
        binding.setRange(0.0, 0.0);
        binding.setDiscreteSelection(discrete);
        binding.setValue(100.0);
        harken::studio::ParameterValueEditor editor(&binding, &harken::studio::ThemeManager::instance());
        int commits = 0;
        QObject::connect(&binding, &harken::studio::ParameterBinding::valueCommitted,
            [&](double value) { ++commits; EXPECT_DOUBLE_EQ(value, 0.0); });
        EXPECT_EQ(commits, 0);
        if (discrete) {
            auto* combo = editor.choiceEditor();
            ASSERT_NE(combo, nullptr);
            ASSERT_TRUE(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, combo->currentIndex())));
        } else {
            ASSERT_TRUE(QMetaObject::invokeMethod(editor.valueEditor(), "editingFinished"));
        }
        EXPECT_EQ(commits, 1);
    }
}

TEST(ParameterControlHost, AppearanceChangesPreserveActiveEditingAndComponentStructure)
{
    ensureApp();
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const auto package = QDir(root.path()).filePath(QStringLiteral("structural"));
    ASSERT_TRUE(QDir().mkpath(package));
    const QList<QPair<QString, QByteArray>> files{
        {QStringLiteral("manifest.json"), R"json({
            "schemaVersion": 7, "id": "theme.structural", "displayName": "Structural",
            "version": "1.0.0", "baseThemeId": "harken.studio.default",
            "compatibility": {"harkenVersion": ">=0.1.0 <1.0.0",
                "capabilities": ["curve-v1", "meter-v1", "waveform-v1"]},
            "entries": {"tokens": "tokens.json", "assetMap": "assets.json",
                "visuals": {"curve": "visuals.json", "meter": "visuals.json", "waveform": "visuals.json"},
                "presenters": "presenters.json", "recipes": "recipes.json"}
        })json"},
        {QStringLiteral("tokens.json"), R"json({"colors":{}})json"},
        {QStringLiteral("visuals.json"), R"json({"colors":{}})json"},
        {QStringLiteral("assets.json"), R"json({"assets":{}})json"},
        {QStringLiteral("presenters.json"), R"json({"contexts":{"inspector.float":"vertical-fader"}})json"},
        {QStringLiteral("recipes.json"), R"json({"recipes":[{
            "host":"track.header", "variant":"track.expanded", "slots":[{"id":"identity"}]
        }]})json"}
    };
    for (const auto& [name, bytes] : files) {
        QFile file(QDir(package).filePath(name));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(bytes), bytes.size());
    }

    harken::studio::ThemeManager manager(root.path(), std::make_unique<harken::studio::MemorySettingsStorage>());
    harken::studio::ParameterControlHost parameter(QStringLiteral("Level"),
        harken::studio::ParameterPresenterContext::InspectorFloat, nullptr, &manager);
    harken::studio::ComponentRecipeHost recipe(harken::studio::ComponentRecipeHostId::TrackHeader, nullptr, &manager);
    auto* identity = new QWidget;
    ASSERT_TRUE(recipe.registerSlot(harken::studio::ComponentRecipeSlotId::Identity, identity));
    auto* controls = new QWidget;
    ASSERT_TRUE(recipe.registerSlot(harken::studio::ComponentRecipeSlotId::Controls, controls));
    QPointer<harken::studio::ParameterPresenter> presenter(parameter.presenter());
    QPointer<QLayout> layout(recipe.layout());
    ASSERT_NE(presenter, nullptr);
    ASSERT_NE(layout, nullptr);
    auto* slider = presenter->slider();
    ASSERT_NE(slider, nullptr);
    auto* binding = parameter.binding();
    binding->setValue(0.25);
    int ended = 0;
    QObject::connect(binding, &harken::studio::ParameterBinding::editEnded,
                     [&ended] { ++ended; });
    slider->setSliderDown(true);
    binding->previewEdit(0.75);
    ASSERT_TRUE(binding->isEditing());

    auto appearance = manager.appearance();
    const QColor accent(QStringLiteral("#e45a9d"));
    appearance.colors[appearance.themeId][appearance.paletteId].insert(QStringLiteral("global.state.activated"), accent);
    ASSERT_TRUE(manager.previewAppearance(appearance).ok());
    QApplication::processEvents();
    ASSERT_FALSE(presenter.isNull());
    ASSERT_FALSE(layout.isNull());
    EXPECT_EQ(manager.colors().activated, accent);
    EXPECT_EQ(parameter.presenter(), presenter.data());
    EXPECT_EQ(recipe.layout(), layout.data());
    EXPECT_EQ(recipe.slotWidget(harken::studio::ComponentRecipeSlotId::Identity), identity);
    EXPECT_TRUE(binding->isEditing());
    EXPECT_TRUE(slider->isSliderDown());
    EXPECT_DOUBLE_EQ(binding->value(), 0.75);
    EXPECT_EQ(ended, 0);

    for (int percent : {50, 125, 200, 300, 100}) {
        manager.setUIScale(percent);
        QApplication::processEvents();
        ASSERT_FALSE(presenter.isNull());
        EXPECT_EQ(parameter.presenter(), presenter.data());
        EXPECT_TRUE(binding->isEditing());
        EXPECT_TRUE(slider->isSliderDown());
        EXPECT_DOUBLE_EQ(binding->value(), 0.75);
        EXPECT_EQ(ended, 0);
    }

    manager.cancelAppearancePreview();
    QApplication::processEvents();
    ASSERT_FALSE(presenter.isNull());
    ASSERT_FALSE(layout.isNull());
    EXPECT_EQ(parameter.presenter(), presenter.data());
    EXPECT_EQ(recipe.layout(), layout.data());
    EXPECT_TRUE(binding->isEditing());
    EXPECT_EQ(ended, 0);
    slider->setSliderDown(false);
    EXPECT_EQ(ended, 1);
    EXPECT_DOUBLE_EQ(binding->value(), 0.75);

    ASSERT_TRUE(manager.selectTheme(QStringLiteral("theme.structural")).ok());
    EXPECT_EQ(parameter.presenterId(), harken::studio::ParameterPresenterId::VerticalFader);
    EXPECT_EQ(recipe.appliedVariant(), harken::studio::ComponentRecipeVariant::TrackExpanded);
    EXPECT_EQ(recipe.orderedSlotNames(), QStringList{QStringLiteral("identity")});
    EXPECT_EQ(recipe.slotWidget(harken::studio::ComponentRecipeSlotId::Identity), identity);
    EXPECT_TRUE(presenter.isNull());
    EXPECT_TRUE(layout.isNull());
    EXPECT_DOUBLE_EQ(binding->value(), 0.75);
}
