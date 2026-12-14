#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/HarkenStyle.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Dialogs/Settings/PreferencesPanel.h"
#include "Dialogs/Settings/ProjectSettingsPanel.h"
#include "Widgets/Blueprint/BlueprintPanel.h"
#include "Widgets/Blueprint/ConnectionPath.h"
#include "Widgets/Blueprint/NodeItem.h"
#include "Widgets/Common/InspectorTabContainer.h"
#include "Widgets/Common/SegmentedControl.h"
#include "Widgets/Inspector/Providers/EffectsSectionProvider.h"
#include "Widgets/Inspector/Providers/SourcesSectionProvider.h"
#include "Widgets/Shared/PlatformLocalMarker.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QComboBox>
#include <QGraphicsScene>
#include <QGraphicsSceneHoverEvent>
#include <QListWidget>
#include <QImage>
#include <QScrollArea>
#include <QStackedWidget>
#include <QPainter>
#include <QScopeGuard>
#include <QStyleOptionGraphicsItem>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtMath>
#include <QLineEdit>
#include <QIntValidator>
#include <QStyleFactory>
#include <QTemporaryDir>

#include <algorithm>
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

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        && file.write(bytes) == bytes.size();
}

bool writeMetricsPackage(const QString& themesRoot, const QString& id, const QByteArray& tokens)
{
    const QString root = QDir(themesRoot).filePath(id);
    const QByteArray manifest = QByteArray("{")
        + "\"schemaVersion\":7,\"id\":\"" + id.toUtf8()
        + "\",\"displayName\":\"" + id.toUtf8()
        + "\",\"version\":\"1.0.0\",\"baseThemeId\":\""
        + harken::studio::builtinThemeId().toUtf8() + "\""
        + ",\"compatibility\":{\"harkenVersion\":\">=0.1.0 <1.0.0\","
          "\"capabilities\":[\"curve-v1\",\"meter-v1\",\"waveform-v1\"]},"
          "\"entries\":{\"tokens\":\"tokens.json\",\"visuals\":{"
          "\"curve\":\"visuals/curve.json\","
          "\"meter\":\"visuals/meter.json\","
          "\"waveform\":\"visuals/waveform.json\"},"
          "\"assetMap\":\"assets.json\"}}";

    return writeFile(QDir(root).filePath(QStringLiteral("manifest.json")),
                     manifest)
        && writeFile(QDir(root).filePath(QStringLiteral("tokens.json")), tokens)
        && writeFile(QDir(root).filePath(QStringLiteral("visuals/curve.json")),
                     R"json({"metrics":{"curve.discreteGuideAlpha":90}})json")
        && writeFile(QDir(root).filePath(QStringLiteral("visuals/meter.json")),
                     R"json({"colors":{"meter.peakMeter.holdHalo":"#ff22aa44"}})json")
        && writeFile(QDir(root).filePath(QStringLiteral("visuals/waveform.json")),
                     R"json({"colors":{"waveform.rawPeaks.centerLine":"#ff334455"}})json")
        && writeFile(QDir(root).filePath(QStringLiteral("assets.json")),
                     R"json({"assets":{}})json");
}

std::unique_ptr<harken::studio::ThemeManager> makeManager(const QString& root)
{
    return std::make_unique<harken::studio::ThemeManager>(
        root, std::make_unique<harken::studio::MemorySettingsStorage>());
}

QImage renderWidget(QWidget& widget)
{
    QImage image(widget.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    widget.render(&image);
    return image;
}

}

TEST(ThemeControlValidation, UnconstrainedEditorsPreserveDomainValidation)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QLineEdit editor;
    QObject::connect(&editor, &QLineEdit::textChanged, &editor, [&] {
        harken::studio::QtControlSkin::setSemanticProperty(&editor, "inputInvalid", editor.text().isEmpty());
    });
    editor.setText(QStringLiteral("valid"));
    editor.setStyle(&style);
    editor.ensurePolished();
    editor.clear();
    EXPECT_TRUE(editor.property("inputInvalid").toBool());

    QFocusEvent focusIn(QEvent::FocusIn);
    QCoreApplication::sendEvent(&editor, &focusIn);
    EXPECT_TRUE(editor.property("inputInvalid").toBool());
    style.unpolish(&editor);
    style.polish(&editor);
    EXPECT_TRUE(editor.property("inputInvalid").toBool());

    editor.setText(QStringLiteral("valid again"));
    EXPECT_FALSE(editor.property("inputInvalid").toBool());
}

TEST(ThemeControlValidation, ValidatorsAndMasksInstalledAfterPolishKeepAutomaticValidation)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QLineEdit validated;
    validated.setStyle(&style);
    validated.ensurePolished();
    validated.setValidator(new QIntValidator(10, 99, &validated));
    validated.setText(QStringLiteral("1"));
    EXPECT_TRUE(validated.property("inputInvalid").toBool());
    validated.setText(QStringLiteral("42"));
    EXPECT_FALSE(validated.property("inputInvalid").toBool());

    QLineEdit masked;
    masked.setStyle(&style);
    masked.ensurePolished();
    masked.setInputMask(QStringLiteral("99;_"));
    masked.setText(QStringLiteral("1"));
    EXPECT_TRUE(masked.property("inputInvalid").toBool());
    masked.setText(QStringLiteral("42"));
    EXPECT_FALSE(masked.property("inputInvalid").toBool());
}

TEST(ThemeMetricsMigration, SegmentedControlsFollowSelectionAndButtonColorsAcrossPalettes)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    harken::studio::SegmentedControl segments;
    segments.setAttribute(Qt::WA_DontShowOnScreen);
    segments.setOptions({{QStringLiteral("First"), 1}, {QStringLiteral("Second"), 2}});
    auto* selected = segments.button(0);
    auto* ordinary = segments.button(1);
    selected->setStyle(&style);
    ordinary->setStyle(&style);
    selected->setChecked(true);
    segments.resize(220, 36);
    segments.show();
    QCoreApplication::processEvents();

    const QColor selectionColor("#9A467C");
    const QColor buttonColor("#486C3D");
    for (const auto& palette : manager->availablePalettes()) {
        SCOPED_TRACE(palette.id.toStdString());
        auto preview = manager->appearance();
        preview.paletteId = palette.id;
        auto& edits = preview.colors[preview.themeId][palette.id];
        edits.insert(QStringLiteral("global.component.selected"), selectionColor);
        edits.insert(QStringLiteral("global.component.button.background"), buttonColor);
        ASSERT_TRUE(manager->previewAppearance(preview).ok());
        QCoreApplication::processEvents();
        const auto selectedImage = renderWidget(*selected);
        const auto ordinaryImage = renderWidget(*ordinary);
        EXPECT_EQ(selectedImage.pixelColor(selectedImage.width() - 6, selectedImage.height() / 2), selectionColor);
        EXPECT_EQ(ordinaryImage.pixelColor(6, ordinaryImage.height() / 2), buttonColor);
    }
    manager->cancelAppearancePreview();
}

TEST(ThemeMetricsMigration, CategorySurfacesStayJoinedAndFieldEditorsKeepTheirOwnBackground)
{
    ensureApp();
    using namespace harken::studio;
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QFrame inspector;
    auto* layout = new QVBoxLayout(&inspector);
    auto* inspectorTabs = new InspectorTabContainer(&inspector);
    inspectorTabs->addTab(new QWidget, QStringLiteral("Basic"), QStringLiteral("basic"));
    inspectorTabs->addTab(new QWidget, QStringLiteral("Advanced"), QStringLiteral("advanced"));
    layout->addWidget(inspectorTabs);
    ProjectSettingsPanel settings;
    PreferencesPanel preferences(PreferencesPanel::SecretStoreAccess{}, *manager);
    ASSERT_TRUE(preferences.showPage(QStringLiteral("appearance")));
    for (auto* panel : QList<QWidget*>{&inspector, &settings, &preferences}) {
        panel->setAttribute(Qt::WA_DontShowOnScreen);
        panel->setStyle(&style);
        for (auto* child : panel->findChildren<QWidget*>()) child->setStyle(&style);
        panel->resize(900, 600);
        panel->show();
    }
    QCoreApplication::processEvents();
    auto* preferencesTabs = preferences.findChild<InspectorTabContainer*>();
    ASSERT_NE(preferencesTabs, nullptr);

    const QColor contentBackground("#283e55");
    const QColor fields("#394e39");
    const QColor zone("#b8875a");
    auto preview = manager->appearance();
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    colors.insert(QStringLiteral("global.background.container.content"), contentBackground);
    colors.insert(QStringLiteral("global.background.container.fields"), fields);
    colors.insert(QStringLiteral("global.background.border.zone"), zone);
    const auto checkTabs = [&](InspectorTabContainer& tabs, QWidget& panel, const QImage& image, const QColor& background) {
        auto* bar = tabs.findChild<QWidget*>(QStringLiteral("inspectorTabBar"));
        auto* content = tabs.findChild<QWidget*>(QStringLiteral("inspectorTabContent"));
        ASSERT_TRUE(bar && content);
        const auto buttons = bar->findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
        const auto active = std::find_if(buttons.cbegin(), buttons.cend(), [](auto* button) { return button->isChecked(); });
        ASSERT_NE(active, buttons.cend());
        EXPECT_EQ(image.pixelColor((*active)->mapTo(&panel, QPoint(5, (*active)->height() - 2))), background);
        EXPECT_EQ(image.pixelColor(content->mapTo(&panel, QPoint(2, 2))), background);
    };
    for (const QColor shell : {QColor("#782742"), QColor("#2a4269")}) {
        colors.insert(QStringLiteral("global.background.panel"), shell);
        ASSERT_TRUE(manager->previewAppearance(preview).ok());
        QCoreApplication::processEvents();
        const auto inspectorImage = renderWidget(inspector);
        EXPECT_EQ(inspectorImage.pixelColor(QPoint(2, 2)), shell);
        checkTabs(*inspectorTabs, inspector, inspectorImage, contentBackground);
        auto* page = inspectorTabs->tabWidget(0);
        EXPECT_EQ(inspectorImage.pixelColor(page->mapTo(&inspector, page->rect().center())), fields);
        for (auto* panel : QList<SettingsPanel*>{&settings, &preferences}) {
            SCOPED_TRACE(panel->objectName().toStdString());
            auto* categories = panel->findChild<QListWidget*>(QStringLiteral("settingsCategoryList"));
            auto* searchBar = panel->findChild<QWidget*>(QStringLiteral("settingsSearchBar"));
            auto* stack = panel->findChild<QStackedWidget*>(QStringLiteral("settingsContentStack"));
            ASSERT_TRUE(categories && categories->currentItem() && searchBar && stack);
            const auto image = renderWidget(*panel);
            const QRect category = categories->visualItemRect(categories->currentItem());
            EXPECT_EQ(image.pixelColor(categories->viewport()->mapTo(panel,
                QPoint(category.right() - 6, category.center().y()))), contentBackground);
            EXPECT_EQ(image.pixelColor(stack->mapTo(panel, QPoint(2, 2))), contentBackground);
            if (panel == &settings) {
                auto* scroll = stack->currentWidget()->findChild<QScrollArea*>(QString(), Qt::FindDirectChildrenOnly);
                auto* languageEditor = panel->findChild<QWidget*>(QStringLiteral("targetLanguageEditor"));
                ASSERT_TRUE(scroll && scroll->widget() && languageEditor);
                EXPECT_EQ(image.pixelColor(scroll->widget()->mapTo(panel, QPoint(2, 2))), contentBackground);
                EXPECT_EQ(manager->widgetAppearance().visual(languageEditor, QStyle::State_Enabled).background, fields);
            }
            EXPECT_EQ(image.pixelColor(searchBar->mapTo(panel, QPoint(2, 2))), shell);
            if (panel == &preferences) {
                auto* appearanceField = panel->findChild<QComboBox*>(QStringLiteral("appearanceThemeCombo"));
                auto* shortcuts = panel->findChild<QWidget*>(QStringLiteral("settingsPage_shortcuts"));
                ASSERT_TRUE(appearanceField && shortcuts);
                auto* appearance = appearanceField->parentWidget();
                EXPECT_EQ(image.pixelColor(appearance->mapTo(panel, QPoint(appearance->width() - 4, 2))), contentBackground);
                EXPECT_EQ(manager->widgetAppearance().visual(shortcuts, QStyle::State_Enabled).background,
                          contentBackground);
                for (int index = 0; index < preferencesTabs->tabCount(); ++index) {
                    preferencesTabs->setCurrentTab(index);
                    QCoreApplication::processEvents();
                    const auto tabImage = renderWidget(*panel);
                    checkTabs(*preferencesTabs, *panel, tabImage, fields);
                    const QPoint edge(0, preferencesTabs->rect().center().y());
                    EXPECT_EQ(tabImage.pixelColor(preferencesTabs->mapTo(panel, edge)), zone);
                }
                preferencesTabs->setCurrentTab(0);
            }
        }
    }
    manager->cancelAppearancePreview();
}

TEST(ThemeMetricsMigration, BlueprintInteractionOutlinesFollowSharedThemeColors)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& edits = preview.colors[preview.themeId][preview.paletteId];
    const QColor hover("#ad485c");
    const QColor selected("#427bb8");
    const QColor border("#704394");
    const QColor playingColor("#54ce63");
    const QColor header("#304e61");
    const QColor body("#302b42");
    edits.insert(QStringLiteral("global.overlay.hover"), hover);
    edits.insert(QStringLiteral("global.component.selected"), selected);
    edits.insert(QStringLiteral("global.background.border.zone"), border);
    edits.insert(QStringLiteral("global.state.playing"), playingColor);
    edits.insert(QStringLiteral("local.blueprint.node.header.background"), header);
    edits.insert(QStringLiteral("local.blueprint.node.body.background"), body);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());

    QGraphicsScene scene;
    auto* node = new NodeItem(QStringLiteral("Node"), nullptr);
    scene.addItem(node);
    const auto render = [&](qreal zoom = 1.0) {
        const QSize contentSize = (node->shape().boundingRect().size() * zoom).toSize();
        QImage image(contentSize + QSize(16, 16), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QStyleOptionGraphicsItem option;
        QPainter painter(&image);
        painter.translate(8.5, 8.5);
        painter.scale(zoom, zoom);
        node->paint(&painter, &option, nullptr);
        painter.end();
        return image;
    };
    const QImage idle = render();
    EXPECT_EQ(idle.pixelColor(8, 16), border);
    QGraphicsSceneHoverEvent enter(QEvent::GraphicsSceneHoverEnter);
    scene.sendEvent(node, &enter);
    EXPECT_TRUE(render() == idle);
    node->setPlaybackActive(true);
    const QImage playing = render();
    EXPECT_EQ(playing.pixelColor(8, 16), playingColor);
    int playbackStrokePixels = 0;
    for (int x = 0; x < 16; ++x)
        if (playing.pixelColor(x, 16) == playingColor) ++playbackStrokePixels;
    EXPECT_EQ(playbackStrokePixels, theme.metrics().accentBorderWidth);
    node->setPlaybackActive(false);
    node->setSelected(true);
    const QImage selection = render();
    EXPECT_NE(selection.pixelColor(3, 16), idle.pixelColor(3, 16));
    EXPECT_NE(selection.pixelColor(6, 16), idle.pixelColor(6, 16));
    EXPECT_EQ(selection.pixelColor(7, 16), idle.pixelColor(7, 16));
    EXPECT_EQ(selection.pixelColor(8, 16), idle.pixelColor(8, 16));

    node->setSelected(false);
    node->setDetailLevel(BlueprintDetailLevel::Overview);
    const QImage overview = render(0.35);
    const int midY = overview.height() / 2;
    EXPECT_EQ(overview.pixelColor(8, midY), border);
    EXPECT_EQ(overview.pixelColor(overview.width() - 12, midY), header);
    node->setPlaybackActive(true);
    EXPECT_EQ(render(0.35).pixelColor(8, midY), playingColor);
    node->setPlaybackActive(false);
    node->setSelected(true);
    const QImage overviewSelection = render(0.35);
    EXPECT_NE(overviewSelection.pixelColor(6, midY), overview.pixelColor(6, midY));
    EXPECT_EQ(overviewSelection.pixelColor(7, midY), overview.pixelColor(7, midY));
    EXPECT_EQ(overviewSelection.pixelColor(8, midY), overview.pixelColor(8, midY));

    const QColor localBorder("#836951");
    edits.insert(QStringLiteral("local.blueprint.node.border"), localBorder);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    EXPECT_EQ(render(0.35).pixelColor(8, midY), localBorder);
    EXPECT_EQ(theme.colors().borderZone, border);

    auto* edge = new ConnectionPath(nullptr, nullptr);
    scene.addItem(edge);
    EXPECT_EQ(edge->displayColor(), theme.snapshot()->domains.blueprint.connection);
    edge->setSelected(true);
    edge->setPlaybackActive(true);
    EXPECT_EQ(edge->displayColor(), selected);

    const QColor localSelected("#b74f85");
    edits.insert(QStringLiteral("local.blueprint.connection.selected"), localSelected);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    EXPECT_EQ(edge->displayColor(), localSelected);
    EXPECT_EQ(theme.colors().selectedBackground, selected);
}

TEST(ThemeMetricsMigration, BlueprintSelectionOutlineKeepsConnectionsVisible)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    const QColor wire("#39cc59");
    const QColor selected("#b13978");
    colors.insert(QStringLiteral("local.blueprint.shadow"), Qt::transparent);
    colors.insert(QStringLiteral("local.blueprint.connection"), wire);
    colors.insert(QStringLiteral("global.component.selected"), selected);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());

    QGraphicsScene scene;
    auto* node = new NodeItem(QStringLiteral("Node"));
    scene.addItem(node);
    auto* connection = new ConnectionPath(nullptr, nullptr);
    QPainterPath path(QPointF(-25, 20));
    path.lineTo(20, 20);
    connection->setPath(path);
    scene.addItem(connection);

    const QRectF source(-16, -12, 64, 80);
    const auto render = [&](qreal zoom) {
        QImage image((source.size() * zoom).toSize(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        QPainter painter(&image);
        painter.scale(zoom, zoom);
        scene.render(&painter, QRectF(QPointF(), source.size()), source, Qt::IgnoreAspectRatio);
        painter.end();
        return image;
    };
    for (const qreal zoom : {1.0, 0.35}) {
        SCOPED_TRACE(zoom);
        const auto detail = zoom < 1.0 ? BlueprintDetailLevel::Overview : BlueprintDetailLevel::Full;
        node->setDetailLevel(detail);
        connection->setDetailLevel(detail);
        const int borderX = int(-source.left() * zoom - 3.0);
        const int wireY = int((20.0 - source.top()) * zoom);
        node->setSelected(false);
        const QImage idle = render(zoom);
        const QColor wirePixel = idle.pixelColor(borderX, wireY);
        EXPECT_GT(wirePixel.green(), wirePixel.red());

        node->setSelected(true);
        const QImage selection = render(zoom);
        EXPECT_EQ(selection.pixelColor(borderX, wireY), wirePixel);
        EXPECT_NE(selection.pixelColor(borderX, wireY - 3), idle.pixelColor(borderX, wireY - 3));
        EXPECT_EQ(selection.pixelColor(borderX + 8, wireY), idle.pixelColor(borderX + 8, wireY));
    }
}

TEST(ThemeMetricsMigration, BlueprintPortForegroundOnlyColorsToggleSymbols)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    const QColor foreground("#f22232");
    preview.colors[preview.themeId][preview.paletteId]
        .insert(QStringLiteral("local.blueprint.node.port.foreground"), foreground);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());

    NodePin pin(NodePin::Output);
    ConnectionPath edge(&pin, nullptr);
    const QColor surface("#253e53");
    const auto render = [&] {
        QImage image(32, 32, QImage::Format_ARGB32_Premultiplied);
        image.fill(surface);
        QPainter painter(&image);
        painter.translate(16.5, 16.5);
        QStyleOptionGraphicsItem option;
        pin.paint(&painter, &option, nullptr);
        painter.end();
        return image;
    };
    const QImage socket = render();
    EXPECT_EQ(socket.pixelColor(14, 14), surface);
    EXPECT_EQ(socket.pixelColor(14, 16), edge.displayColor());
    edge.setPlaybackActive(true);
    EXPECT_EQ(edge.displayColor(), theme.colors().play);
    const QImage playingSocket = render();
    EXPECT_EQ(playingSocket.pixelColor(14, 16), edge.displayColor());
    EXPECT_EQ(playingSocket.pixelColor(14, 13), socket.pixelColor(14, 13));
    edge.setPlaybackActive(false);
    EXPECT_EQ(render(), socket);

    pin.setChainVisibility(Qt::Unchecked);
    const QImage toggle = render();
    EXPECT_EQ(toggle.pixelColor(14, 16), foreground);
    edge.setPlaybackActive(true);
    EXPECT_EQ(render(), toggle);
}

TEST(ThemeMetricsMigration, BlueprintPortsFollowShellEdgesWithoutMovingTheirRows)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    const QColor shell("#154354");
    const QColor border("#b37448");
    colors.insert(QStringLiteral("local.blueprint.node.shell.background"), shell);
    colors.insert(QStringLiteral("local.blueprint.node.border"), border);
    colors.insert(QStringLiteral("local.blueprint.shadow"), Qt::transparent);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());

    QGraphicsScene scene;
    auto* source = new NodeItem(QStringLiteral("Source"));
    source->addOutputPin();
    source->setPos(-400, -200);
    scene.addItem(source);
    auto* target = new NodeItem(QStringLiteral("Target"));
    target->addInputPin();
    target->addInputPin();
    scene.addItem(target);
    auto* wire = new ConnectionPath(source->outputPin(), target->inputPin(1));
    scene.addItem(wire);

    const qreal thickness = theme.metrics().node.portShellThickness;
    for (const auto direction : {CanvasFlowDirection::RL, CanvasFlowDirection::TB,
                                 CanvasFlowDirection::BT, CanvasFlowDirection::LR}) {
        source->setCanvasFlowDirection(direction);
        target->setCanvasFlowDirection(direction);
        wire->setBlueprintFlowDirection(direction);
        target->moveBy(2.0, 3.0);
        const QSizeF body = target->sceneBodySize() / target->scale();
        const bool vertical = direction == CanvasFlowDirection::TB || direction == CanvasFlowDirection::BT;
        const bool reverse = direction == CanvasFlowDirection::RL || direction == CanvasFlowDirection::BT;
        const QRectF bounds = target->shape().boundingRect();
        EXPECT_NEAR(vertical ? bounds.height() : bounds.width(),
                    (vertical ? body.height() : body.width()) + thickness, 0.001);
        EXPECT_NEAR(vertical ? bounds.width() : bounds.height(),
                    vertical ? body.width() : body.height(), 0.001);
        for (int row = 0; row < target->inputCount(); ++row) {
            const auto* pin = target->inputPin(row);
            const QPointF nominal = NodeItem::pinCenter(NodePin::Input, row, target->inputCount(), body, direction);
            EXPECT_NEAR(pin->pos().x(), nominal.x() + (vertical ? 0.0 : (reverse ? thickness : -thickness)), 0.001);
            EXPECT_NEAR(pin->pos().y(), nominal.y() + (vertical ? (reverse ? thickness : -thickness) : 0.0), 0.001);
            EXPECT_EQ(scene.itemAt(pin->scenePos(), QTransform()), pin);
        }
        EXPECT_EQ(wire->path().pointAtPercent(0), source->outputPin()->scenePos());
        EXPECT_EQ(wire->path().currentPosition(), target->inputPin(1)->scenePos());
    }

    const int left = qCeil(thickness) + 8;
    QImage image(left + 8, 32, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.translate(left + 0.5, 0.5);
    QStyleOptionGraphicsItem option;
    target->paint(&painter, &option, nullptr);
    painter.end();
    EXPECT_EQ(image.pixelColor(left - qRound(thickness * 0.5), 16), shell);
    EXPECT_EQ(image.pixelColor(left, 16), border);
    EXPECT_EQ(image.pixelColor(left - qCeil(thickness) - 1, 16).alpha(), 0);
}

TEST(ThemeMetricsMigration, BlueprintWaveformPreviewsFollowSharedColors)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    auto data = std::make_shared<WaveformPeakData>();
    data->numPeaks = 2;
    data->samplesPerPeak = 24000;
    data->numChannels = 1;
    data->sampleRate = 48000;
    data->durationSec = 1.0;
    data->peaks = {-0.1f, 0.1f, -1.0f, 1.0f};

    NodeItem node(QStringLiteral("Sound"), nullptr);
    node.setContentFields(NodeContentField::Waveform);
    node.setBlueprintWaveformMode(true);
    const auto render = [&] {
        QImage image(node.sceneBodySize().toSize(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QStyleOptionGraphicsItem option;
        QPainter painter(&image);
        node.paint(&painter, &option, nullptr);
        painter.end();
        return image;
    };

    node.setWaveformPeakData(data);
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    const auto quiet = QStringLiteral("local.waveform.level.quiet");
    const auto peak = QStringLiteral("local.waveform.level.peak");
    const QColor background("#2d687a");
    colors.insert(quiet, QColor("#6a5181"));
    colors.insert(peak, QColor("#6cb712"));
    colors.insert(QStringLiteral("global.component.input.background"), background);
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    const auto initial = render();
    bool backgroundVisible = false;
    for (int y = 0; y < initial.height() && !backgroundVisible; ++y) {
        const auto* pixels = reinterpret_cast<const QRgb*>(initial.constScanLine(y));
        const auto* end = pixels + initial.width();
        backgroundVisible = std::find(pixels, end, background.rgb()) != end;
    }
    EXPECT_TRUE(backgroundVisible);
    colors.insert(quiet, QColor("#ae4270"));
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    const auto quietChanged = render();
    EXPECT_NE(quietChanged, initial);
    colors.insert(peak, QColor("#8a141a"));
    ASSERT_TRUE(theme.previewAppearance(preview).ok());
    EXPECT_NE(render(), quietChanged);
}

TEST(ThemeMetricsMigration, BlueprintPanelUsesTheHostOutlineAndKeepsItsInternalSeparator)
{
    ensureApp();
    using namespace harken::studio;
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    BlueprintPanel panel;
    panel.setStyle(&style);
    panel.setAttribute(Qt::WA_DontShowOnScreen);
    for (auto* child : panel.findChildren<QWidget*>()) child->setStyle(&style);
    panel.resize(800, 480);
    panel.show();
    const QColor zone("#bc4082");
    auto preview = manager->appearance();
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.border.zone"), zone);
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    QCoreApplication::processEvents();

    auto* status = panel.findChild<QWidget*>(QStringLiteral("BlueprintStatusBar"));
    ASSERT_NE(status, nullptr);
    EXPECT_EQ(status->geometry().bottomLeft(), panel.rect().bottomLeft());
    EXPECT_EQ(status->geometry().bottomRight(), panel.rect().bottomRight());
    const auto image = renderWidget(panel);
    const int x = status->geometry().center().x();
    EXPECT_EQ(image.pixelColor(x, status->geometry().top()), zone);
    EXPECT_NE(image.pixelColor(x, panel.rect().bottom()), zone);
    manager->cancelAppearancePreview();
}

TEST(ThemeMetricsMigration, InspectorTableMarkersUseInputBackgroundDuringColorPreview)
{
    ensureApp();
    using namespace harken::studio;
    auto& theme = ThemeManager::instance();
    const auto restore = qScopeGuard([&] { theme.cancelAppearancePreview(); });
    HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), &theme);
    QWidget panel;
    panel.setAttribute(Qt::WA_DontShowOnScreen);
    panel.setStyle(&style);
    auto* layout = new QVBoxLayout(&panel);
    auto* source = SourcesSectionProvider().build(&panel);
    auto* effects = EffectsSectionProvider().build(&panel);
    layout->addWidget(source);
    layout->addWidget(effects);
    for (auto* widget : panel.findChildren<QWidget*>())
        widget->setStyle(&style);
    panel.resize(480, 240);
    panel.show();
    QCoreApplication::processEvents();
    auto* sourceMarker = source->findChild<PlatformLocalMarker*>();
    auto* effectMarker = effects->findChild<PlatformLocalMarker*>();
    ASSERT_TRUE(sourceMarker && sourceMarker->isVisible());
    ASSERT_TRUE(effectMarker && effectMarker->isVisible());

    const QColor input("#85303b");
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    colors.insert(QStringLiteral("global.component.input.background"), input);
    colors.insert(QStringLiteral("global.component.input.border"), QColor("#187ce0"));
    colors.insert(QStringLiteral("global.component.table.background.shell"), QColor("#28374a"));
    for (const QColor border : {QColor("#b8875a"), QColor("#548c66")}) {
        colors.insert(QStringLiteral("global.component.table.border"), border);
        ASSERT_TRUE(theme.previewAppearance(preview).ok());
        QCoreApplication::processEvents();
        const auto image = renderWidget(panel);
        const auto sourceRect = sourceMarker->rect();
        const auto effectRect = effectMarker->rect();
        const int sourceMidY = sourceRect.center().y();
        const int effectMidY = effectRect.center().y();
        EXPECT_EQ(image.pixelColor(sourceMarker->mapTo(&panel, sourceRect.center())), input);
        EXPECT_EQ(image.pixelColor(sourceMarker->mapTo(&panel, QPoint(0, sourceMidY))), border);
        EXPECT_EQ(image.pixelColor(effectMarker->mapTo(&panel, effectRect.center())), input);
        EXPECT_EQ(image.pixelColor(effectMarker->mapTo(&panel, QPoint(effectRect.right(), effectMidY))), border);
    }
}

TEST(ThemeMetricsMigration, InvalidTokenMetricsCannotReplaceTheActiveTheme)
{
    ensureApp();
    QTemporaryDir directory;
    const QList<QByteArray> variants{
        R"json({"metrics":{"control.height":0}})json",
        R"json({"metrics":{"control.compactHeight":0}})json",
        R"json({"metrics":{"icon.regular":0}})json",
        R"json({"metrics":{"icon.small":0}})json",
        R"json({"metrics":{"spacing.small":-4}})json",
        R"json({"metrics":{"border.width":-1}})json"
    };
    for (int index = 0; index < variants.size(); ++index)
        ASSERT_TRUE(writeMetricsPackage(directory.path(), QStringLiteral("invalid-%1").arg(index), variants[index]));
    auto manager = makeManager(directory.path());
    const auto original = manager->snapshot();
    const auto appearance = manager->appearance();
    for (int index = 0; index < variants.size(); ++index) {
        SCOPED_TRACE(index);
        const auto result = manager->selectTheme(QStringLiteral("invalid-%1").arg(index));
        EXPECT_FALSE(result.ok());
        ASSERT_FALSE(result.diagnostics.isEmpty());
        EXPECT_EQ(result.diagnostics.first().code, harken::studio::ThemePackageErrorCode::MetricOutOfRange);
        EXPECT_EQ(manager->snapshot(), original);
        EXPECT_EQ(manager->appearance(), appearance);
    }
}
