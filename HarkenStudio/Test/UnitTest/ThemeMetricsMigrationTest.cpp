#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/HarkenStyle.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Core/ThemeLayout.h"
#include "Core/FontManager.h"
#include "Dialogs/StartupLoadingWindow.h"
#include "Dialogs/Settings/PreferencesPanel.h"
#include "Dialogs/Settings/ProjectSettingsPanel.h"
#include "Widgets/Assistant/AssistantPanel.h"
#include "Widgets/Blueprint/BlueprintPanel.h"
#include "Widgets/Blueprint/ConnectionPath.h"
#include "Widgets/Blueprint/NodeItem.h"
#include "Widgets/Common/InspectorTabContainer.h"
#include "Widgets/Common/LinearSliderPresenter.h"
#include "Widgets/Common/VerticalFaderPresenter.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/SegmentedControl.h"
#include "Widgets/Common/TimeAxis.h"
#include "Widgets/Timeline/TimelineRenderer.h"
#include "Widgets/Common/ProportionalTreeWidget.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Common/ToolBarComboBox.h"
#include "Widgets/Common/MatrixTableWidget.h"
#include "Widgets/ControlPanel/ControlPanel.h"
#include "Widgets/Inspector/Providers/EffectsSectionProvider.h"
#include "Widgets/Inspector/Providers/SourcesSectionProvider.h"
#include "Widgets/Shared/PlatformLocalMarker.h"
#include "Widgets/Shared/TreeExpansionWidget.h"
#include "Widgets/TitleBar/DialogTitleBar.h"
#include "Widgets/TitleBar/FloatingTitleBar.h"
#include "Widgets/TitleBar/TitleBarWidget.h"

#include <gtest/gtest.h>

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QGraphicsScene>
#include <QGraphicsSceneHoverEvent>
#include <QLabel>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QIntValidator>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QImage>
#include <QProgressBar>
#include <QPointer>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextDocument>
#include <QTextCursor>
#include <QSlider>
#include <QStackedWidget>
#include <QPainter>
#include <QPushButton>
#include <QTableWidget>
#include <QScopeGuard>
#include <QStandardItemModel>
#include <QStyleFactory>
#include <QStyledItemDelegate>
#include <QStyleOptionButton>
#include <QStyleOptionGraphicsItem>
#include <QStyleOptionMenuItem>
#include <QStylePainter>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QTreeWidget>
#include <QtMath>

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

bool writeDenseMetricsPackage(const QString& themesRoot, const QString& id)
{
    return writeMetricsPackage(themesRoot, id, R"json({
        "metrics": {
            "control.height": 43,
            "control.largeHeight": 49,
            "spacing.xSmall": 11,
            "spacing.compact": 5
        }
    })json");
}

std::unique_ptr<harken::studio::ThemeManager> makeManager(const QString& root)
{
    return std::make_unique<harken::studio::ThemeManager>(
        root, std::make_unique<harken::studio::MemorySettingsStorage>());
}

class StatefulMenuBar final : public QMenuBar
{
public:
    QStyle::State itemState;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QStylePainter painter(this);
        QStyleOption panel;
        panel.initFrom(this);
        painter.drawControl(QStyle::CE_MenuBarEmptyArea, panel);
        for (auto* action : actions()) {
            QStyleOptionMenuItem item;
            initStyleOption(&item, action);
            item.rect = actionGeometry(action);
            item.state |= itemState;
            painter.drawControl(QStyle::CE_MenuBarItem, item);
        }
    }
};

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

TEST(ThemeControlValidation, CollapsedTreesPreserveAccessibleIdentityAcrossPolishCycles)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    static QTreeView* observedTree = nullptr;
    static int resetCount = 0;
    const auto previousHandler = QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
        if (event->type() != QAccessible::TableModelChanged) return;
        auto* change = static_cast<QAccessibleTableModelChangeEvent*>(event);
        if (event->object() == observedTree
            && change->modelChangeType() == QAccessibleTableModelChangeEvent::ModelReset)
            ++resetCount;
        if (!QAccessible::isActive()) {
            auto* interface = event->accessibleInterface();
            if (auto* table = interface ? interface->tableInterface() : nullptr)
                table->modelChange(change);
        }
    });
    const auto restoreHandler = qScopeGuard([previousHandler] {
        observedTree = nullptr;
        QAccessible::installUpdateHandler(previousHandler);
    });
    for (int kind = 0; kind < 4; ++kind) {
        SCOPED_TRACE(kind);
        QStandardItemModel model;
        std::unique_ptr<QTreeView> tree;
        switch (kind) {
        case 0: tree = std::make_unique<QTreeWidget>(); break;
        case 1: tree = std::make_unique<harken::studio::ProportionalTreeWidget>(QList<int>{1, 1}, nullptr, manager.get()); break;
        case 2: tree = std::make_unique<harken::studio::TreeExpansionWidget>(); break;
        case 3: tree = std::make_unique<QTreeView>(); break;
        }
        if (auto* items = qobject_cast<QTreeWidget*>(tree.get())) {
            items->setHeaderLabels({QStringLiteral("Name"), QStringLiteral("Value")});
            auto* group = new QTreeWidgetItem(items, {QStringLiteral("Group"), QStringLiteral("group")});
            new QTreeWidgetItem(group, {QStringLiteral("Child"), QStringLiteral("child")});
            new QTreeWidgetItem(items, {QStringLiteral("Following"), QStringLiteral("following")});
            new QTreeWidgetItem(items, {QStringLiteral("Last"), QStringLiteral("last")});
        } else {
            model.setHorizontalHeaderLabels({QStringLiteral("Name"), QStringLiteral("Value")});
            auto* group = new QStandardItem(QStringLiteral("Group"));
            group->appendRow({new QStandardItem(QStringLiteral("Child")), new QStandardItem(QStringLiteral("child"))});
            model.appendRow({group, new QStandardItem(QStringLiteral("group"))});
            model.appendRow({new QStandardItem(QStringLiteral("Following")), new QStandardItem(QStringLiteral("following"))});
            model.appendRow({new QStandardItem(QStringLiteral("Last")), new QStandardItem(QStringLiteral("last"))});
            tree->setModel(&model);
        }
        tree->setStyle(&style);
        tree->resize(400, 300);
        tree->show();
        QCoreApplication::processEvents();
        observedTree = tree.get();
        auto* interface = QAccessible::queryAccessibleInterface(tree.get());
        ASSERT_NE(interface, nullptr);
        ASSERT_NE(interface->tableInterface(), nullptr);
        const auto verifyChildren = [&] {
            QSet<QAccessible::Id> identities;
            for (int index = 0; index < interface->childCount(); ++index) {
                auto* child = interface->child(index);
                ASSERT_NE(child, nullptr);
                ASSERT_TRUE(child->isValid());
                EXPECT_EQ(child->parent(), interface);
                EXPECT_EQ(interface->indexOfChild(child), index);
                const auto identity = QAccessible::uniqueId(child);
                EXPECT_FALSE(identities.contains(identity));
                identities.insert(identity);
                if (index + 1 < interface->childCount())
                    EXPECT_NE(interface->child(interface->indexOfChild(child) + 1), child);
            }
        };
        const QModelIndex group = tree->model()->index(0, 0);
        for (int cycle = 0; cycle < 3; ++cycle) {
            SCOPED_TRACE(cycle);
            if (cycle > 0) {
                style.unpolish(tree.get());
                style.polish(tree.get());
            }
            tree->expand(group);
            tree->doItemsLayout();
            QAccessibleTableModelChangeEvent reset(tree.get(), QAccessibleTableModelChangeEvent::ModelReset);
            interface->tableInterface()->modelChange(&reset);
            ASSERT_EQ(interface->tableInterface()->rowCount(), 4);
            verifyChildren();
            resetCount = 0;
            tree->collapse(group);
            ASSERT_FALSE(tree->isExpanded(group));
            EXPECT_EQ(resetCount, 1);
            EXPECT_EQ(interface->tableInterface()->rowCount(), 3);
            verifyChildren();
        }
        observedTree = nullptr;
    }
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

TEST(ThemeMetricsMigration, ColorPreviewPreservesMetricsAndSynchronizesNativePalette)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QWidget panel;
    panel.setStyle(&style);
    auto* layout = new QVBoxLayout(&panel);
    auto* label = new QLabel(QStringLiteral("Parameter"), &panel);
    label->setProperty("textRole", QStringLiteral("primary"));
    label->setStyle(&style);
    auto* header = new QWidget(&panel);
    header->setObjectName(QStringLiteral("listHead"));
    header->setStyle(&style);
    auto* headerLayout = new QVBoxLayout(header);
    auto* headerLabel = new QLabel(QStringLiteral("Column"), header);
    headerLabel->setProperty("textRole", QStringLiteral("primary"));
    headerLabel->setStyle(&style);
    headerLayout->addWidget(headerLabel);
    auto* editor = new QLineEdit(QStringLiteral("unfinished input"), &panel);
    editor->setStyle(&style);
    auto* localLabel = new QLabel(QStringLiteral("Local appearance"), &panel);
    localLabel->setStyle(&style);
    localLabel->setProperty("textRole", QStringLiteral("primary"));
    localLabel->setStyleSheet(QStringLiteral("color: #ccee77; padding-left: 3px;"));
    auto* fixedCombo = new QComboBox(&panel);
    fixedCombo->setStyle(&style);
    fixedCombo->addItems({QStringLiteral("First"), QStringLiteral("Second")});
    fixedCombo->setCurrentIndex(1);
    fixedCombo->ensurePolished();
    fixedCombo->setFixedSize(173, 37);
    layout->addWidget(label);
    layout->addWidget(header);
    layout->addWidget(editor);
    layout->addWidget(localLabel);
    layout->addWidget(fixedCombo);
    panel.resize(400, 200);
    panel.show();
    QCoreApplication::processEvents();
    editor->setSelection(2, 6);
    layout->activate();
    const auto original = manager->snapshot();
    const auto originalPalette = qApp->palette();
    const auto geometry = editor->geometry();
    const auto font = editor->font();
    const auto comboGeometry = fixedCombo->geometry();
    const auto comboMinimum = fixedCombo->minimumSize();
    const auto comboMaximum = fixedCombo->maximumSize();
    const QColor primary(QStringLiteral("#ffc8a0e0"));
    const QColor secondary(QStringLiteral("#ffb0c9df"));
    const QColor title(QStringLiteral("#ff73b493"));
    const QColor panelBackground(QStringLiteral("#ff263040"));
    const QColor contentBackground(QStringLiteral("#ff413550"));
    const QColor buttonBackground(QStringLiteral("#ff533224"));
    const QColor inputBackground(QStringLiteral("#ff354152"));
    const QColor dropdownBackground(QStringLiteral("#ff315249"));
    const QColor raisedBackground(QStringLiteral("#ff465668"));
    const QColor inputBorder(QStringLiteral("#ff5a6b7c"));
    auto preview = manager->appearance();
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.foreground.primary"), primary);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.foreground.secondary"), secondary);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.foreground.title"), title);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.panel"), panelBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.container.content"), contentBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.button.background"), buttonBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.input.background"), inputBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.dropdown.background"), dropdownBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.raised"), raisedBackground);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.input.border"), inputBorder);
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    QCoreApplication::processEvents();
    EXPECT_EQ(label->palette().color(QPalette::WindowText), primary);
    EXPECT_EQ(headerLabel->palette().color(QPalette::WindowText), secondary);
    EXPECT_EQ(localLabel->palette().color(QPalette::WindowText), QColor(QStringLiteral("#ccee77")));
    EXPECT_EQ(qApp->palette().color(QPalette::Window), panelBackground);
    EXPECT_EQ(qApp->palette().color(QPalette::Base), contentBackground);
    EXPECT_EQ(qApp->palette().color(QPalette::ToolTipBase), raisedBackground);
    EXPECT_EQ(qApp->palette().color(QPalette::AlternateBase), contentBackground);
    EXPECT_EQ(qApp->palette().color(QPalette::Button), buttonBackground);
    EXPECT_EQ(manager->widgetAppearance().visual(editor, QStyle::State_Enabled).background, inputBackground);
    EXPECT_EQ(manager->widgetAppearance().visual(fixedCombo, QStyle::State_Enabled).background, dropdownBackground);
    EXPECT_EQ(qApp->palette().color(QPalette::Text), primary);
    EXPECT_EQ(qApp->palette().color(QPalette::PlaceholderText), secondary);
    EXPECT_EQ(editor->palette().color(QPalette::PlaceholderText), secondary);
    EXPECT_EQ(qApp->palette().color(QPalette::ToolTipText), primary);
    EXPECT_EQ(qApp->palette().color(QPalette::Mid), inputBorder);
    EXPECT_EQ(qApp->palette().color(QPalette::Dark), inputBorder);
    EXPECT_EQ(editor->geometry(), geometry);
    EXPECT_EQ(editor->font(), font);
    EXPECT_EQ(editor->selectedText(), QStringLiteral("finish"));
    EXPECT_EQ(fixedCombo->geometry(), comboGeometry);
    EXPECT_EQ(fixedCombo->minimumSize(), comboMinimum);
    EXPECT_EQ(fixedCombo->maximumSize(), comboMaximum);
    EXPECT_EQ(fixedCombo->currentText(), QStringLiteral("Second"));
    harken::studio::QtControlSkin::setSemanticProperty(label, "textRole", QStringLiteral("title"));
    EXPECT_EQ(label->palette().color(QPalette::WindowText), title);
    manager->cancelAppearancePreview();
    EXPECT_EQ(qApp->palette(), originalPalette);
    EXPECT_EQ(label->palette().color(QPalette::WindowText), original->ui.colors.textTitle);
    EXPECT_EQ(headerLabel->palette().color(QPalette::WindowText), original->ui.colors.textSecondary);
    EXPECT_EQ(editor->palette().color(QPalette::PlaceholderText), original->qtPalette.placeholderText);
    EXPECT_EQ(localLabel->palette().color(QPalette::WindowText), QColor(QStringLiteral("#ccee77")));
    EXPECT_EQ(editor->text(), QStringLiteral("unfinished input"));
    EXPECT_EQ(editor->selectedText(), QStringLiteral("finish"));
    EXPECT_EQ(fixedCombo->geometry(), comboGeometry);
    EXPECT_EQ(fixedCombo->minimumSize(), comboMinimum);
    EXPECT_EQ(fixedCombo->maximumSize(), comboMaximum);
    EXPECT_EQ(fixedCombo->currentText(), QStringLiteral("Second"));
}

TEST(ThemeMetricsMigration, MessagePresentationChangesPreserveReadingAndPendingInput)
{
    ensureApp();
    auto& theme = harken::studio::ThemeManager::instance();
    const qreal originalScale = theme.snapshot()->uiScale * 100.0;
    const auto restore = qScopeGuard([&] { theme.setUIScale(originalScale); });
    theme.setUIScale(100);
    const auto settle = [] {
        QEventLoop loop;
        QTimer::singleShot(80, &loop, &QEventLoop::quit);
        loop.exec();
    };
    harken::studio::AssistantPanel panel;
    panel.resize(640, 640);
    panel.show();
    const QString message = QStringLiteral("Response **with emphasis** and `inline_code`. ").repeated(20);
    QJsonArray history;
    for (int index = 0; index < 24; ++index)
        history.append(QJsonObject{
            {QStringLiteral("role"), index % 2 != 0 ? QStringLiteral("user") : QStringLiteral("assistant")},
            {QStringLiteral("content"), message}});
    panel.onConversationRestored(history);
    panel.onConfirmationRequired(QStringLiteral("pending"), QJsonObject{
        {QStringLiteral("cmd"), QStringLiteral("inspect")},
        {QStringLiteral("args"), QJsonObject{}}});
    settle();
    auto* list = panel.findChild<QListWidget*>(QStringLiteral("aiChatList"));
    auto* input = panel.findChild<QLineEdit*>(QStringLiteral("assistantInput"));
    ASSERT_NE(list, nullptr);
    ASSERT_NE(input, nullptr);
    input->setFocus();
    QCoreApplication::processEvents();
    auto* anchor = list->item(8);
    QPointer<QWidget> messageWidget = list->itemWidget(anchor);
    QPointer<QLabel> label = messageWidget->findChild<QLabel*>(QStringLiteral("aiMessageContent"));
    QPointer<QWidget> confirmation = list->itemWidget(list->item(24));
    ASSERT_NE(label, nullptr);
    list->scrollToItem(anchor, QAbstractItemView::PositionAtTop);
    label->setSelection(3, 11);
    const QString selected = label->selectedText();
    input->setText(QStringLiteral("unfinished input"));
    input->setSelection(2, 6);
    for (int percent : {150, 70, 300, 100}) {
        SCOPED_TRACE(percent);
        theme.setUIScale(percent);
        settle();
        ASSERT_FALSE(messageWidget.isNull());
        ASSERT_FALSE(label.isNull());
        EXPECT_EQ(list->itemWidget(anchor), messageWidget);
        EXPECT_EQ(list->count(), 25);
        EXPECT_EQ(list->itemWidget(list->item(24)), confirmation);
        EXPECT_EQ(label->selectedText(), selected);
        EXPECT_EQ(input->selectedText(), QStringLiteral("finish"));
        EXPECT_LE(qAbs(list->visualItemRect(anchor).top()), 2);
        QTextDocument document;
        document.setDefaultFont(label->font());
        document.setHtml(label->text());
        const auto code = document.find(QStringLiteral("inline_code"));
        ASSERT_FALSE(code.isNull());
        EXPECT_NEAR(code.charFormat().fontPointSize(),
            harken::studio::FontManager::instance().getFont(harken::studio::FontRole::Mono).pointSizeF(), 0.01);
    }
    list->verticalScrollBar()->setValue(list->verticalScrollBar()->value()
        + list->visualItemRect(anchor).height() / 3);
    const auto before = list->visualItemRect(anchor);
    theme.setUIScale(150);
    settle();
    const auto after = list->visualItemRect(anchor);
    EXPECT_NEAR(-qreal(after.top()) / after.height(), -qreal(before.top()) / before.height(), 0.02);
    list->scrollToBottom();
    theme.setUIScale(125);
    settle();
    EXPECT_EQ(list->verticalScrollBar()->value(), list->verticalScrollBar()->maximum());
}

TEST(ThemeMetricsMigration, StartupPresentationKeepsControlsInsideAvailableScreen)
{
    ensureApp();
    auto& theme = harken::studio::ThemeManager::instance();
    const qreal originalScale = theme.snapshot()->uiScale * 100.0;
    const auto restore = qScopeGuard([&] { theme.setUIScale(originalScale); });
    for (int percent : harken::studio::AppSettings::GLOBAL_SCALE_PRESETS) {
        SCOPED_TRACE(percent);
        theme.setUIScale(percent);
        harken::studio::StartupLoadingWindow window;
        window.setProjectName(QStringLiteral("A project with a long name ").repeated(12));
        window.show();
        QEventLoop loop;
        QTimer::singleShot(30, &loop, &QEventLoop::quit);
        loop.exec();
        ASSERT_NE(window.screen(), nullptr);
        EXPECT_TRUE(window.screen()->availableGeometry().contains(window.frameGeometry()));
        for (const auto* name : {"startupLoadingProject", "startupLoadingStatus",
                                "startupLoadingPercent", "startupLoadingProgress",
                                "startupLoadingCloseButton"}) {
            auto* control = window.findChild<QWidget*>(QLatin1String(name));
            ASSERT_NE(control, nullptr);
            EXPECT_TRUE(control->isVisible());
            EXPECT_TRUE(window.rect().contains(QRect(control->mapTo(&window, QPoint()), control->size())));
        }
        window.dismiss();
    }
}

TEST(ThemeMetricsMigration, DisabledAndDimmedLabelsFollowColorPreviewAndRestore)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QWidget panel;
    panel.setStyle(&style);
    auto* layout = new QVBoxLayout(&panel);
    const auto addLabel = [&](const QString& text) {
        auto* label = new QLabel(text, &panel);
        label->setStyle(&style);
        layout->addWidget(label);
        return label;
    };
    auto* plain = addLabel(QStringLiteral("Plain"));
    auto* primary = addLabel(QStringLiteral("Primary"));
    primary->setProperty("textRole", QStringLiteral("primary"));
    auto* readOnly = addLabel(QStringLiteral("Read only"));
    readOnly->setProperty("roValue", true);
    auto* decibels = addLabel(QStringLiteral("dB"));
    decibels->setProperty("bindingUnit", QStringLiteral("dB"));
    auto* cents = addLabel(QStringLiteral("cent"));
    cents->setProperty("bindingUnit", QStringLiteral("cent"));
    auto* dimmed = addLabel(QStringLiteral("Navigable"));
    dimmed->setProperty("textRole", QStringLiteral("primary"));
    dimmed->setProperty("dimmed", true);
    auto* table = new harken::studio::TableWidget(&panel, manager.get());
    table->setStyle(&style);
    table->setColumns(QStringLiteral("DisabledLabelTable"), {
        {QStringLiteral("index"), QStringLiteral("#"), 1}
    });
    auto* row = new QWidget(table->rowsWidget());
    auto* cells = new QHBoxLayout(row);
    auto* number = table->createRowNumber(row, 0);
    number->setStyle(&style);
    cells->addWidget(number);
    table->registerRow(row, {number});
    table->rowsLayout()->addWidget(row);
    auto* header = table->headerCell(0);
    header->setStyle(&style);
    layout->addWidget(table);
    const QList<QLabel*> disabled{plain, primary, readOnly, decibels, cents, number, header};
    for (auto* label : disabled) label->setEnabled(false);
    panel.resize(400, 300);
    panel.show();
    QCoreApplication::processEvents();
    const auto original = manager->snapshot();
    const QList<const QLabel*> secondary{decibels, cents, header};
    const auto verify = [&] {
        QCoreApplication::processEvents();
        const auto& colors = manager->snapshot()->ui.colors;
        for (const auto* label : disabled) {
            SCOPED_TRACE(label->text().toStdString());
            EXPECT_FALSE(label->isEnabled());
            const QColor normal = secondary.contains(label) ? colors.textSecondary : colors.textPrimary;
            EXPECT_EQ(label->palette().color(QPalette::Disabled, QPalette::WindowText), colors.disabled(normal));
        }
        EXPECT_TRUE(dimmed->isEnabled());
        EXPECT_EQ(dimmed->palette().color(QPalette::WindowText), colors.disabled(colors.textPrimary));
        EXPECT_EQ(qApp->palette().color(QPalette::Disabled, QPalette::WindowText),
                  colors.disabled(manager->snapshot()->qtPalette.windowText));
    };
    verify();
    for (const QColor color : {QColor(QStringLiteral("#807c618f")), QColor(QStringLiteral("#4052796f"))}) {
        auto preview = manager->appearance();
        preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.overlay.disabled"), color);
        ASSERT_TRUE(manager->previewAppearance(preview).ok());
        EXPECT_EQ(manager->snapshot()->ui.colors.disabledOverlay, color);
        verify();
    }
    manager->cancelAppearancePreview();
    verify();
    for (auto* label : disabled) label->setEnabled(true);
    harken::studio::QtControlSkin::setSemanticProperty(dimmed, "dimmed", false);
    QCoreApplication::processEvents();
    for (const auto* label : {plain, primary, readOnly, number, dimmed})
        EXPECT_EQ(label->palette().color(QPalette::WindowText), original->ui.colors.textPrimary);
    for (const auto* label : {decibels, cents})
        EXPECT_EQ(label->palette().color(QPalette::WindowText), original->ui.colors.textSecondary);
    EXPECT_EQ(header->palette().color(QPalette::WindowText), original->ui.colors.textSecondary);
}

TEST(ThemeMetricsMigration, BorderPreviewRepaintsOpaqueDescendantsWithoutRepolish)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QWidget window;
    window.setStyle(&style);
    auto* layout = new QVBoxLayout(&window);
    auto* panel = new QFrame(&window);
    panel->setProperty("surfaceRole", QStringLiteral("panel"));
    panel->setStyle(&style);
    layout->addWidget(panel);
    auto* fields = new QVBoxLayout(panel);
    auto* editor = new QLineEdit(QStringLiteral("unfinished input"), panel);
    editor->setStyle(&style);
    fields->addWidget(editor);
    panel->setAttribute(Qt::WA_OpaquePaintEvent);
    editor->setAttribute(Qt::WA_OpaquePaintEvent);
    class AppearanceEvents final : public QObject {
    public:
        QHash<QObject*, int> paints;
        int styleChanges = 0;
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (event->type() == QEvent::Paint) ++paints[watched];
            if (event->type() == QEvent::StyleChange) ++styleChanges;
            return false;
        }
    } events;
    panel->installEventFilter(&events);
    editor->installEventFilter(&events);
    const auto settle = [] {
        QEventLoop loop;
        QTimer::singleShot(30, &loop, &QEventLoop::quit);
        loop.exec();
    };
    window.resize(400, 200);
    window.show();
    editor->setFocus();
    editor->setSelection(2, 6);
    settle();
    ASSERT_GT(events.paints.value(panel), 0);
    ASSERT_GT(events.paints.value(editor), 0);
    const auto geometry = editor->geometry();
    const auto palette = editor->palette();
    const auto nativeStyle = qApp->styleSheet();
    const auto committed = manager->appearance();
    const auto check = [&] {
        settle();
        EXPECT_GT(events.paints.value(panel), 0);
        EXPECT_GT(events.paints.value(editor), 0);
        EXPECT_EQ(events.styleChanges, 0);
        EXPECT_EQ(qApp->styleSheet(), nativeStyle);
        EXPECT_EQ(editor->palette(), palette);
        EXPECT_EQ(editor->geometry(), geometry);
        EXPECT_EQ(editor->selectedText(), QStringLiteral("finish"));
        EXPECT_EQ(editor->text(), QStringLiteral("unfinished input"));
        EXPECT_EQ(manager->appearance(), committed);
    };
    for (const QString role : {QStringLiteral("global.background.border.panel"), QStringLiteral("global.component.input.border"),
                               QStringLiteral("global.component.grid")}) {
        SCOPED_TRACE(role.toStdString());
        for (const QColor color : {QColor("#e74f31"), QColor("#358bd4")}) {
            events.paints.clear();
            events.styleChanges = 0;
            auto preview = committed;
            preview.colors[preview.themeId][preview.paletteId].insert(role, color);
            ASSERT_TRUE(manager->previewAppearance(preview).ok());
            check();
        }
    }
    events.paints.clear();
    events.styleChanges = 0;
    manager->cancelAppearancePreview();
    check();
}

TEST(ThemeMetricsMigration, PolishedDescendantsFollowAncestorChangesAcrossMoveDestroyAndShow)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    manager->widgetAppearance().updateStyleSheet(QStringLiteral(R"qss(
        QLabel { color: #111111; }
        #surface QLabel { color: #224466; }
        #surface[active="true"] QLabel { color: #446688; }
        #renamed QLabel { color: #6688aa; }
        #destination[active="false"] QLabel { color: #aaccee; }
        #destination[active="true"] QLabel { color: #88aacc; }
        #destination[windowTitle="Native scope"] QLabel { color: #cc8844; }
    )qss"));
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    auto ancestor = std::make_unique<QWidget>();
    ancestor->setObjectName(QStringLiteral("surface"));
    ancestor->setProperty("active", true);
    ancestor->setStyle(&style);
    ancestor->ensurePolished();
    QWidget destination;
    destination.setObjectName(QStringLiteral("destination"));
    destination.setProperty("active", false);
    destination.setStyle(&style);
    destination.ensurePolished();
    QLabel child(QStringLiteral("Surviving descendant"), ancestor.get());
    child.setStyle(&style);
    child.ensurePolished();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#446688")));

    ancestor->setProperty("active", false);
    QCoreApplication::processEvents();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#224466")));
    ancestor->setObjectName(QStringLiteral("renamed"));
    QCoreApplication::processEvents();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#6688aa")));

    ancestor->setObjectName(QStringLiteral("surface"));
    child.setParent(&destination);
    ancestor.reset();
    QCoreApplication::processEvents();
    EXPECT_EQ(child.parentWidget(), &destination);
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#aaccee")));

    child.hide();
    destination.show();
    QCoreApplication::processEvents();
    ASSERT_FALSE(child.isVisible());
    destination.setProperty("active", true);
    child.show();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#88aacc")));
    QCoreApplication::processEvents();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#88aacc")));

    destination.setWindowTitle(QStringLiteral("Native scope"));
    QEvent styleChanged(QEvent::StyleChange);
    QCoreApplication::sendEvent(&destination, &styleChanged);
    QCoreApplication::processEvents();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#cc8844")));
    destination.setWindowTitle(QString());
    QCoreApplication::sendEvent(&destination, &styleChanged);
    QCoreApplication::processEvents();
    EXPECT_EQ(child.palette().color(QPalette::WindowText), QColor(QStringLiteral("#88aacc")));
}

TEST(ThemeMetricsMigration, CheckedIndicatorsRemainDistinguishableAcrossPalettesAndEnabledStates)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QCheckBox check(QStringLiteral("Enabled setting"));
    check.setStyle(&style);
    check.resize(180, 28);
    check.show();
    for (const auto& palette : manager->availablePalettes())
    {
        SCOPED_TRACE(palette.id.toStdString());
        auto appearance = manager->appearance();
        appearance.paletteId = palette.id;
        ASSERT_TRUE(manager->applyAppearance(appearance).ok());
        for (const bool enabled : {true, false})
        {
            SCOPED_TRACE(enabled);
            check.setEnabled(enabled);
            check.setChecked(false);
            QCoreApplication::processEvents();
            const auto unchecked = renderWidget(check);
            QStyleOptionButton option;
            option.initFrom(&check);
            option.text = check.text();
            const QRect indicator = check.style()->subElementRect(
                QStyle::SE_CheckBoxIndicator, &option, &check).intersected(unchecked.rect());
            ASSERT_FALSE(indicator.isEmpty());
            check.setChecked(true);
            QCoreApplication::processEvents();
            const auto checked = renderWidget(check);
            int visiblePixels = 0;
            for (int y = indicator.top(); y <= indicator.bottom(); ++y)
            {
                for (int x = indicator.left(); x <= indicator.right(); ++x)
                {
                    const QColor before = unchecked.pixelColor(x, y);
                    const QColor after = checked.pixelColor(x, y);
                    const int difference = qMax(qAbs(after.red() - before.red()),
                        qMax(qAbs(after.green() - before.green()), qAbs(after.blue() - before.blue())));
                    if (difference >= 24) ++visiblePixels;
                }
            }
            EXPECT_GE(visiblePixels, 8);
        }
    }
}

TEST(ThemeMetricsMigration, MenuStateColorsCoverPaddingWithoutChangingGeometry)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    StatefulMenuBar bar;
    bar.setObjectName(QStringLiteral("titleBarMenuBar"));
    bar.setStyle(&style);
    bar.setStyleSheet(QStringLiteral(
        "#titleBarMenuBar::item { padding-top: 11px; padding-bottom: 11px; }"));
    auto* action = bar.addAction(QStringLiteral("Menu action"));
    bar.resize(400, bar.sizeHint().height());
    bar.show();
    QCoreApplication::processEvents();
    const QRect actionRect = bar.actionGeometry(action);
    const QSize sizeHint = bar.sizeHint();
    ASSERT_FALSE(actionRect.isEmpty());
    const auto checkStates = [&] {
        bar.itemState = QStyle::State_None;
        const QImage normal = renderWidget(bar);
        for (const bool pressed : {false, true}) {
            bar.itemState = QStyle::State_Selected;
            if (pressed) bar.itemState |= QStyle::State_Sunken;
            const auto image = renderWidget(bar);
            QImage expected = normal;
            QPainter painter(&expected);
            painter.fillRect(actionRect, pressed ? manager->colors().selectedBackground : manager->colors().hoverOverlay);
            painter.end();
            for (const QPoint point : {QPoint(actionRect.left() + 1, actionRect.center().y()),
                                       QPoint(actionRect.center().x(), actionRect.top() + 1),
                                       QPoint(actionRect.center().x(), actionRect.bottom() - 1)})
                EXPECT_EQ(image.pixelColor(point), expected.pixelColor(point));
        }
    };
    checkStates();
    auto preview = manager->appearance();
    const QColor hover(QStringLiteral("#806d3a91"));
    const QColor selected(QStringLiteral("#ff217d9b"));
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.overlay.hover"), hover);
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.selected"), selected);
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    QCoreApplication::processEvents();
    EXPECT_EQ(manager->colors().hoverOverlay, hover);
    EXPECT_EQ(manager->colors().selectedBackground, selected);
    EXPECT_EQ(bar.actionGeometry(action), actionRect);
    EXPECT_EQ(bar.sizeHint(), sizeHint);
    checkStates();
    manager->cancelAppearancePreview();
    EXPECT_EQ(bar.actionGeometry(action), actionRect);
    EXPECT_EQ(bar.sizeHint(), sizeHint);
    checkStates();
}

TEST(ThemeMetricsMigration, MenuChecksIconsAndLabelsRemainIndependentAcrossDirectionsAndStates)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QMenu menu;
    menu.setStyle(&style);
    QPixmap glyph(manager->metrics().iconExtent, manager->metrics().iconExtent);
    glyph.fill(Qt::white);
    const QIcon icon(glyph);
    const auto differenceBounds = [](const QImage& a, const QImage& b) {
        QRect bounds;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x)
                if (a.pixel(x, y) != b.pixel(x, y)) bounds |= QRect(x, y, 1, 1);
        return bounds;
    };
    const QStyle::State states[]{QStyle::State_Enabled,
                                QStyle::State_Enabled | QStyle::State_Selected,
                                QStyle::State_None, QStyle::State_Selected};
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
        SCOPED_TRACE(direction);
        QSize expectedSize;
        QRect expectedIconBounds;
        QRect expectedCheckBounds;
        QRect expectedTextBounds;
        for (const auto state : states) {
            SCOPED_TRACE(static_cast<int>(state));
            QStyleOptionMenuItem item;
            item.initFrom(&menu);
            item.state = state;
            item.direction = direction;
            item.text = QStringLiteral("Action label");
            item.menuItemType = QStyleOptionMenuItem::Normal;
            item.menuHasCheckableItems = true;
            item.checkType = QStyleOptionMenuItem::NonExclusive;
            item.maxIconWidth = glyph.width();
            const QSize contents = item.fontMetrics.size(Qt::TextSingleLine, item.text);
            const QSize size = style.sizeFromContents(QStyle::CT_MenuItem, &item, contents, &menu);
            item.rect = QRect(QPoint(), size);
            const auto render = [&](bool checked, bool withIcon, bool withText) {
                auto option = item;
                option.checked = checked;
                option.icon = withIcon ? icon : QIcon();
                if (!withText) option.text.clear();
                QImage image(size, QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                style.drawControl(QStyle::CE_MenuItem, &option, &painter, &menu);
                return image;
            };
            const auto label = render(false, false, true);
            const auto withIcon = render(false, true, true);
            const auto withCheck = render(true, false, true);
            const auto both = render(true, true, true);
            const QRect iconBounds = differenceBounds(withIcon, label);
            const QRect checkBounds = differenceBounds(withCheck, label);
            const QRect textBounds = differenceBounds(label, render(false, false, false));
            ASSERT_FALSE(iconBounds.isEmpty());
            ASSERT_FALSE(checkBounds.isEmpty());
            ASSERT_FALSE(textBounds.isEmpty());
            EXPECT_FALSE(iconBounds.intersects(checkBounds));
            EXPECT_FALSE(iconBounds.intersects(textBounds));
            EXPECT_FALSE(checkBounds.intersects(textBounds));
            EXPECT_EQ(differenceBounds(both, withIcon), checkBounds);
            EXPECT_EQ(differenceBounds(both, withCheck), iconBounds);
            if (direction == Qt::LeftToRight) {
                EXPECT_LT(checkBounds.right(), iconBounds.left());
                EXPECT_LT(iconBounds.right(), textBounds.left());
            } else {
                EXPECT_GT(checkBounds.left(), iconBounds.right());
                EXPECT_GT(iconBounds.left(), textBounds.right());
            }
            if (expectedSize.isEmpty()) {
                expectedSize = size;
                expectedIconBounds = iconBounds;
                expectedCheckBounds = checkBounds;
                expectedTextBounds = textBounds;
            } else {
                EXPECT_EQ(size, expectedSize);
                EXPECT_EQ(iconBounds, expectedIconBounds);
                EXPECT_EQ(checkBounds, expectedCheckBounds);
                EXPECT_EQ(textBounds, expectedTextBounds);
            }
        }
    }
}

TEST(ThemeMetricsMigration, ButtonTextAlignmentMatchesNativeStyleWrapping)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    std::unique_ptr<QStyle> nativeStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QPushButton reference(QStringLiteral("Action label"));
    reference.setStyle(nativeStyle.get());
    reference.setObjectName(QStringLiteral("alignmentButton"));
    reference.resize(280, 36);
    QPushButton actual(reference.text());
    actual.setStyle(&style);
    actual.setObjectName(reference.objectName());
    actual.resize(reference.size());
    const auto textBounds = [](const QImage& image) {
        QRect result;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const auto pixel = image.pixelColor(x, y);
                if (pixel.red() > 180 && pixel.green() > 180 && pixel.blue() > 180)
                    result = result.united(QRect(x, y, 1, 1));
            }
        return result;
    };
    for (const auto& alignment : {QStringLiteral("left"), QStringLiteral("center"), QStringLiteral("right")}) {
        SCOPED_TRACE(alignment.toStdString());
        const QString source = QStringLiteral(
            "#alignmentButton { color: #ffffff; background: #112233; border: 0px;"
            "padding: 4px 8px; text-align: %1; }").arg(alignment);
        reference.setStyleSheet(source);
        actual.setStyleSheet(manager->widgetAppearance().updateWidgetStyle(&actual, source));
        reference.ensurePolished();
        actual.ensurePolished();
        const auto expected = textBounds(renderWidget(reference));
        ASSERT_FALSE(expected.isEmpty());
        EXPECT_EQ(textBounds(renderWidget(actual)), expected);
    }
}

TEST(ThemeMetricsMigration, ToolbarSurfaceAndBorderSurviveNativeStyleWrapping)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    for (const bool floating : {false, true}) {
        SCOPED_TRACE(floating ? "floating" : "docked");
        QMainWindow window;
        window.setStyle(&style);
        QToolBar toolbar;
        toolbar.setStyle(&style);
        toolbar.addAction(QStringLiteral("Action"));
        if (floating) {
            toolbar.resize(400, toolbar.sizeHint().height());
            toolbar.show();
        } else {
            window.addToolBar(&toolbar);
            window.resize(400, 120);
            window.show();
        }
        QCoreApplication::processEvents();
        const auto image = renderWidget(toolbar);
        const int x = toolbar.width() - toolbar.contentsMargins().right() - 1;
        EXPECT_EQ(image.pixelColor(x, toolbar.height() / 2), manager->snapshot()->qtPalette.window);
        EXPECT_EQ(image.pixelColor(x, 0), manager->colors().borderPanel);
    }

    harken::studio::ToolBarComboBox selector;
    QToolBar toolbar;
    QComboBox field;
    const QColor panelBackground("#312535");
    const QColor toolbarBackground("#284958");
    const QColor buttonBackground("#344862");
    const QColor buttonBorder("#576c83");
    const QColor toolbarBorder("#396a96");
    auto preview = manager->appearance();
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    EXPECT_EQ(manager->colors().buttonBackground, QColor("#242A3A"));
    EXPECT_EQ(manager->colors().buttonBorder, QColor("#3D4554"));
    colors.insert(QStringLiteral("global.background.panel"), panelBackground);
    colors.insert(QStringLiteral("global.component.button.background"), buttonBackground);
    colors.insert(QStringLiteral("global.component.button.border"), buttonBorder);
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    const auto toolbarVisual = [&] {
        return manager->widgetAppearance().visual(&selector, QStyle::State_Enabled);
    };
    EXPECT_EQ(toolbarVisual().background, buttonBackground);
    EXPECT_EQ(toolbarVisual().borderColors[0], buttonBorder);
    EXPECT_EQ(manager->widgetAppearance().visual(&toolbar, QStyle::State_Enabled).background, panelBackground);
    colors.insert(QStringLiteral("local.toolbar.background"), toolbarBackground);
    colors.insert(QStringLiteral("local.toolbar.control.border"), toolbarBorder);
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    EXPECT_EQ(toolbarVisual().borderColors[0], toolbarBorder);
    EXPECT_EQ(manager->widgetAppearance().visual(&toolbar, QStyle::State_Enabled).background, toolbarBackground);
    EXPECT_EQ(manager->colors().panelBackground, panelBackground);
    EXPECT_EQ(manager->widgetAppearance().visual(&field, QStyle::State_Enabled).borderColors[0],
              manager->colors().dropdownBorder);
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
    colors.insert(QStringLiteral("local.background.node.shell.background"), shell);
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

TEST(ThemeMetricsMigration, InspectorTableMarkersFollowTheirTableChromeDuringColorPreview)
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

    const QColor shell("#28374a");
    auto preview = theme.appearance();
    preview.themeId = builtinThemeId();
    preview.paletteId = QStringLiteral("dark");
    auto& colors = preview.colors[preview.themeId][preview.paletteId];
    colors.insert(QStringLiteral("global.component.input.background"), QColor("#85303b"));
    colors.insert(QStringLiteral("global.component.input.border"), QColor("#187ce0"));
    colors.insert(QStringLiteral("global.component.table.background.shell"), shell);
    for (const QColor border : {QColor("#b8875a"), QColor("#548c66")}) {
        colors.insert(QStringLiteral("global.component.table.border"), border);
        ASSERT_TRUE(theme.previewAppearance(preview).ok());
        QCoreApplication::processEvents();
        const auto image = renderWidget(panel);
        const auto sourceRect = sourceMarker->rect();
        const auto effectRect = effectMarker->rect();
        const int sourceMidY = sourceRect.center().y();
        const int effectMidY = effectRect.center().y();
        EXPECT_EQ(image.pixelColor(sourceMarker->mapTo(&panel, sourceRect.center())), shell);
        EXPECT_EQ(image.pixelColor(sourceMarker->mapTo(&panel, QPoint(0, sourceMidY))), border);
        EXPECT_EQ(image.pixelColor(effectMarker->mapTo(&panel, effectRect.center())), shell);
        EXPECT_EQ(image.pixelColor(effectMarker->mapTo(&panel, QPoint(effectRect.right(), effectMidY))), border);
    }
}

TEST(ThemeMetricsMigration, OwnedPanelSurfaceSurvivesVisibilityAndColorPreview)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QWidget window;
    window.setStyle(&style);
    auto* layout = new QVBoxLayout(&window);
    ControlPanel panel(&window);
    panel.setStyle(&style);
    layout->addWidget(&panel);
    window.resize(1000, 220);
    window.show();
    QCoreApplication::processEvents();
    const QRect geometry = panel.geometry();
    const auto check = [&](const char* stage) {
        SCOPED_TRACE(stage);
        ASSERT_TRUE(panel.isVisible());
        const auto image = renderWidget(window);
        const auto origin = panel.mapTo(&window, QPoint());
        EXPECT_EQ(image.pixelColor(origin + QPoint(1, panel.height() / 2)),
                  manager->colors().panelBackground);
        EXPECT_EQ(image.pixelColor(origin + QPoint(panel.width() / 2, 0)),
                  manager->colors().borderPanel);
        EXPECT_EQ(panel.geometry(), geometry);
    };
    check("initial show");
    panel.hide();
    auto preview = manager->appearance();
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.border.panel"),
                                             QColor(QStringLiteral("#945bd1")));
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.background.panel"),
                                             QColor(QStringLiteral("#1a2836")));
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    panel.show();
    QCoreApplication::processEvents();
    check("preview after show");
    manager->cancelAppearancePreview();
    QCoreApplication::processEvents();
    check("cancel preview");
}

TEST(ThemeMetricsMigration, ProgressContentsPreserveOuterBorderAcrossDirectionsAndPreview)
{
    ensureApp();
    QTemporaryDir root;
    auto manager = makeManager(root.path());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), manager.get());
    QProgressBar progress;
    progress.setProperty("shellRole", QStringLiteral("statusProgress"));
    progress.setStyle(&style);
    progress.setRange(0, 100);
    progress.setTextVisible(false);
    progress.resize(320, 30);
    progress.show();
    QCoreApplication::processEvents();
    const QRect geometry = progress.geometry();
    const auto checkBoundary = [&] {
        for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
            progress.setLayoutDirection(direction);
            for (const bool inverted : {false, true}) {
                progress.setInvertedAppearance(inverted);
                for (const int value : {0, 37, 100}) {
                    SCOPED_TRACE(::testing::Message() << "direction=" << direction
                        << " inverted=" << inverted << " value=" << value);
                    progress.setValue(value);
                    const auto image = renderWidget(progress);
                    const QPoint center = image.rect().center();
                    const auto border = manager->widgetAppearance().visual(&progress,
                        QStyle::State_Enabled).borderColors[0];
                    EXPECT_EQ(image.pixelColor(center.x(), 0), border);
                    EXPECT_EQ(image.pixelColor(center.x(), image.height() - 1), border);
                    EXPECT_EQ(image.pixelColor(0, center.y()), border);
                    EXPECT_EQ(image.pixelColor(image.width() - 1, center.y()), border);
                    if (value == 0)
                        EXPECT_EQ(image.pixelColor(center), manager->colors().inputBackground);
                    if (value == 100)
                        EXPECT_EQ(image.pixelColor(center), manager->colors().activated);
                    EXPECT_EQ(progress.geometry(), geometry);
                }
            }
        }
    };
    checkBoundary();
    auto preview = manager->appearance();
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.component.input.border"), QColor(QStringLiteral("#ffb68442")));
    preview.colors[preview.themeId][preview.paletteId].insert(QStringLiteral("global.state.activated"), QColor(QStringLiteral("#ff327f95")));
    ASSERT_TRUE(manager->previewAppearance(preview).ok());
    QCoreApplication::processEvents();
    checkBoundary();
    manager->cancelAppearancePreview();
    QCoreApplication::processEvents();
    checkBoundary();
}

TEST(ThemeMetricsMigration, MatrixThemeChangesPreserveEditingState)
{
    ensureApp();
    QTemporaryDir root;
    ASSERT_TRUE(writeDenseMetricsPackage(root.path(), QStringLiteral("matrix-dense")));
    auto manager = makeManager(root.path());
    const QString style = qApp->styleSheet();
    const auto restoreStyle = qScopeGuard([&] { qApp->setStyleSheet(style); });
    harken::studio::MatrixTableWidget matrix(nullptr, manager.get());
    auto* view = matrix.table();
    view->setRowCount(2);
    view->setColumnCount(2);
    auto* header = new QWidget;
    auto* layout = new QVBoxLayout(header);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* axis = new QLineEdit("axis", header);
    auto* input = new QLineEdit("unfinished", header);
    layout->addWidget(axis);
    layout->addWidget(input);
    matrix.setHeaderWidget(0, header);
    auto* row = new QLineEdit("row");
    view->setCellWidget(0, 1, row);
    view->setCurrentCell(0, 0);
    matrix.resize(640, 300);
    matrix.show();
    input->setCursorPosition(4);
    for (const auto& theme : {QStringLiteral("matrix-dense"), harken::studio::builtinThemeId()}) {
        ASSERT_TRUE(manager->selectTheme(theme).ok());
        QCoreApplication::processEvents();
        matrix.refreshLayout();
        EXPECT_EQ(view->currentRow(), 0);
        EXPECT_EQ(view->currentColumn(), 0);
        EXPECT_EQ(input->text(), "unfinished");
        EXPECT_EQ(input->cursorPosition(), 4);
    }
}

TEST(ThemeMetricsMigration, TableThemeChangesPreserveEditingStateAcrossBodies)
{
    ensureApp();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    ASSERT_TRUE(writeDenseMetricsPackage(directory.path(), QStringLiteral("table-dense")));
    auto manager = makeManager(directory.path());
    const auto restore = qScopeGuard([&] { manager->selectTheme(harken::studio::builtinThemeId()); });
    harken::studio::TableWidget table(nullptr, manager.get());
    table.setColumns(QStringLiteral("ThemeTable"), {
        {QStringLiteral("Name"), QStringLiteral("Name"), 500},
        {QStringLiteral("Value"), QStringLiteral("Value"), 500}
    });
    auto* row = new QWidget(table.rowsWidget());
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* name = new QLabel(QStringLiteral("Parameter"), row);
    auto* cell = table.createCell(row);
    auto* edit = new QLineEdit(QStringLiteral("unfinished input"), cell);
    auto* otherEdit = new QLineEdit(QStringLiteral("second input"), cell);
    edit->setCursorPosition(5);
    int changes = 0;
    QObject::connect(edit, &QLineEdit::textChanged, &table, [&] { ++changes; });
    layout->addWidget(name);
    cell->addWidget(edit);
    cell->addWidget(otherEdit);
    layout->addWidget(cell);
    table.registerRow(row, {name, cell});
    table.rowsLayout()->addWidget(row);
    harken::studio::ProportionalTreeWidget native({500, 500}, nullptr, manager.get());
    native.setHeaderLabels({"Name", "Value"});
    auto* item = new QTreeWidgetItem(&native, {"Parameter", "value"});
    native.setCurrentItem(item);
    harken::studio::TableWidget listTable(nullptr, manager.get());
    auto* list = listTable.createCustomView(QStringLiteral("ThemeList"),
        [](QWidget* parent, harken::studio::ThemeManager*) { return new QListWidget(parent); });
    auto* listItem = new QListWidgetItem(QStringLiteral("Shelf item"), list);
    list->setCurrentItem(listItem);
    table.resize(600, 180);
    table.show();
    native.resize(600, 180);
    native.show();
    listTable.resize(600, 180);
    listTable.show();
    for (const auto& theme : {harken::studio::builtinThemeId(), QStringLiteral("table-dense"),
                              harken::studio::builtinThemeId()}) {
        ASSERT_TRUE(manager->selectTheme(theme).ok());
        QCoreApplication::processEvents();
        table.refreshLayout();
        EXPECT_EQ(edit->text(), QStringLiteral("unfinished input"));
        EXPECT_EQ(edit->cursorPosition(), 5);
        EXPECT_EQ(changes, 0);
        EXPECT_EQ(native.currentItem(), item);
        EXPECT_EQ(list->currentItem(), listItem);
    }
}

TEST(ThemeMetricsMigration, ItemViewPaintedRowsRemainDisjointAfterPolishAndScaleChanges)
{
    class RecordingDelegate final : public QStyledItemDelegate
    {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;
        mutable QVector<QRect> rectangles = QVector<QRect>(4);

        void paint(QPainter* painter, const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override
        {
            rectangles[index.row()] = option.rect;
            QStyledItemDelegate::paint(painter, option, index);
        }
    };
    ensureApp();
    QTemporaryDir directory;
    auto manager = makeManager(directory.path());
    qApp->setStyle(new harken::studio::HarkenStyle(QStyleFactory::create(QStringLiteral("Fusion")), manager.get()));
    const auto restore = qScopeGuard([] { qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion"))); });
    for (const auto& name : {QString(), QStringLiteral("settingsCategoryList")}) {
        SCOPED_TRACE(name.toStdString());
        QWidget window;
        auto* layout = new QVBoxLayout(&window);
        const auto createList = [&] {
            auto* list = new QListWidget;
            list->setObjectName(name);
            list->setItemDelegate(new RecordingDelegate(list));
            list->addItems({"First", "Second", "Third", "Fourth"});
            list->setCurrentRow(2);
            layout->addWidget(list);
            return list;
        };
        auto* existing = createList();
        window.resize(800, 1400);
        window.show();
        for (const int percent : {100, 300, 50, 125, 100}) {
            SCOPED_TRACE(percent);
            manager->setUIScale(percent);
            auto* fresh = createList();
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            renderWidget(window);
            for (auto* list : {existing, fresh}) {
                const auto* delegate = static_cast<RecordingDelegate*>(list->itemDelegate());
                for (int row = 0; row < list->count(); ++row) {
                    const auto rect = delegate->rectangles[row];
                    EXPECT_GE(rect.height(), list->fontMetrics().height());
                    if (row > 0) EXPECT_GT(rect.top(), delegate->rectangles[row - 1].bottom());
                }
                EXPECT_EQ(list->currentRow(), 2);
            }
            delete fresh;
        }
    }
}

TEST(ThemeMetricsMigration, ExistingLayoutsFollowMetricsWithoutReplacingEditorsOrCommittingGestures)
{
    ensureApp();
    QTemporaryDir directory;
    ASSERT_TRUE(writeMetricsPackage(directory.path(), QStringLiteral("geometry"), R"json({
        "metrics": {
            "spacing.small": 16,
            "spacing.medium": 24,
            "spacing.xSmall": 8,
            "control.height": 40
        }
    })json"));
    auto manager = makeManager(directory.path());
    const auto restore = qScopeGuard([&] { manager->selectTheme(harken::studio::builtinThemeId()); });
    harken::studio::ParameterBinding binding;
    binding.setName(QStringLiteral("Gain"));
    binding.setValue(0.25);
    QWidget panel;
    auto* layout = new QVBoxLayout(&panel);
    harken::studio::ThemeLayout::margins(layout, harken::studio::ThemeLayout::Space::Panel, *manager);
    harken::studio::ThemeLayout::spacing(layout, harken::studio::ThemeLayout::Space::Section, *manager);
    auto* editor = new QLineEdit(QStringLiteral("unfinished input"), &panel);
    layout->addWidget(editor);
    harken::studio::ThemeLayout::addSpacing(layout, harken::studio::ThemeLayout::Space::Section, *manager);
    const int spacerIndex = layout->count() - 1;
    auto* slider = new harken::studio::LinearSliderPresenter(&binding, true, manager.get(), &panel);
    auto* fader = new harken::studio::VerticalFaderPresenter(&binding, manager.get(), &panel);
    layout->addWidget(slider);
    layout->addWidget(fader);
    panel.resize(700, 700);
    panel.show();
    QCoreApplication::processEvents();
    auto* valueInput = slider->valueEditor()->findChild<QLineEdit*>();
    auto* faderInput = fader->valueEditor()->findChild<QLineEdit*>();
    ASSERT_NE(valueInput, nullptr);
    ASSERT_NE(faderInput, nullptr);
    editor->setSelection(2, 5);
    const auto originalMargins = layout->contentsMargins();
    const int originalFaderHeight = fader->slider()->minimumHeight();
    binding.beginEdit();
    binding.previewEdit(0.75);
    ASSERT_TRUE(manager->selectTheme(QStringLiteral("geometry")).ok());
    QCoreApplication::processEvents();
    EXPECT_GT(layout->contentsMargins().left(), originalMargins.left());
    EXPECT_GT(fader->slider()->minimumHeight(), originalFaderHeight);
    EXPECT_EQ(editor->selectedText(), QStringLiteral("finis"));
    EXPECT_TRUE(binding.isEditing());
    EXPECT_DOUBLE_EQ(binding.value(), 0.75);

    valueInput->selectAll();
    const QString selectedValue = valueInput->selectedText();
    for (int percent : {125, 150, 200, 100}) {
        manager->setUIScale(percent);
        QCoreApplication::processEvents();
        EXPECT_EQ(layout->contentsMargins().left(), manager->metrics().layout.panelPadding);
        EXPECT_EQ(fader->slider()->minimumHeight(), manager->metrics().parameter.faderMinimumHeight);
        EXPECT_EQ(editor->selectedText(), QStringLiteral("finis"));
        EXPECT_TRUE(binding.isEditing());
        EXPECT_DOUBLE_EQ(binding.value(), 0.75);
        EXPECT_EQ(valueInput->font(), slider->valueEditor()->font());
        EXPECT_EQ(faderInput->font(), fader->valueEditor()->font());
        EXPECT_EQ(valueInput->selectedText(), selectedValue);
    }

    QWidget fresh;
    auto* freshLayout = new QVBoxLayout(&fresh);
    harken::studio::ThemeLayout::margins(freshLayout, harken::studio::ThemeLayout::Space::Panel, *manager);
    harken::studio::ThemeLayout::spacing(freshLayout, harken::studio::ThemeLayout::Space::Section, *manager);
    harken::studio::ThemeLayout::addSpacing(freshLayout, harken::studio::ThemeLayout::Space::Section, *manager);
    EXPECT_EQ(layout->contentsMargins(), freshLayout->contentsMargins());
    EXPECT_EQ(layout->spacing(), freshLayout->spacing());
    EXPECT_EQ(layout->itemAt(spacerIndex)->sizeHint(), freshLayout->itemAt(0)->sizeHint());
    delete layout->takeAt(spacerIndex);
    delete freshLayout->takeAt(0);
    ASSERT_TRUE(manager->reloadTheme().ok());
    binding.cancelEdit();
    EXPECT_DOUBLE_EQ(binding.value(), 0.25);
    ASSERT_TRUE(manager->selectTheme(harken::studio::builtinThemeId()).ok());
    QCoreApplication::processEvents();
    EXPECT_EQ(layout->contentsMargins(), originalMargins);
    EXPECT_EQ(fader->slider()->minimumHeight(), originalFaderHeight);
    EXPECT_EQ(editor->text(), QStringLiteral("unfinished input"));
    EXPECT_EQ(editor->selectedText(), QStringLiteral("finis"));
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

TEST(ThemeMetricsMigration, WindowChromePreservesControlBoundsAndSurfaceAcrossPresentationChanges)
{
    ensureApp();
    auto& theme = harken::studio::ThemeManager::instance();
    const qreal originalScale = theme.snapshot()->uiScale * 100;
    const auto restore = qScopeGuard([&] {
        theme.cancelAppearancePreview();
        theme.setUIScale(originalScale);
    });
    ASSERT_TRUE(theme.reloadTheme().ok());
    harken::studio::HarkenStyle style(QStyleFactory::create(QStringLiteral("Fusion")), &theme);
    QMainWindow main;
    QWidget floating;
    QDialog dialog;
    auto* mainBar = new harken::studio::TitleBarWidget(&main);
    main.menuBar()->addMenu(QStringLiteral("File"));
    mainBar->embedMenuBar(main.menuBar());
    main.setMenuWidget(mainBar);
    auto* floatingLayout = new QVBoxLayout(&floating);
    floatingLayout->setContentsMargins(0, 0, 0, 0);
    auto* floatingBar = new harken::studio::FloatingTitleBar(&floating);
    floatingLayout->addWidget(floatingBar);
    floatingLayout->addStretch();
    auto* dialogLayout = new QVBoxLayout(&dialog);
    auto* dialogBar = new harken::studio::DialogTitleBar(&dialog);
    dialogBar->setTitle(QStringLiteral("Dialog"));
    dialogLayout->setMenuBar(dialogBar);
    dialogLayout->addStretch();

    const QList<QWidget*> windows{&main, &floating, &dialog};
    const QList<harken::studio::TitleBarBase*> bars{mainBar, floatingBar, dialogBar};
    for (auto* window : windows) {
        window->setAttribute(Qt::WA_DontShowOnScreen);
        window->setStyle(&style);
        for (auto* widget : window->findChildren<QWidget*>())
            widget->setStyle(&style);
        window->resize(900, 240);
        window->show();
    }
    floating.setObjectName(QStringLiteral("chromeHost"));
    floating.setStyleSheet(theme.widgetAppearance().updateWidgetStyle(&floating,
        QStringLiteral("#chromeHost { background-color: #ff00ff; }")));

    const auto check = [&] {
        QEventLoop events;
        QTimer::singleShot(20, &events, &QEventLoop::quit);
        events.exec();
        for (auto* bar : bars) {
            SCOPED_TRACE(bar->metaObject()->className());
            EXPECT_EQ(bar->height(), mainBar->height());
            EXPECT_GE(bar->height(), bar->fontMetrics().height());
            const auto buttons = bar->findChildren<QAbstractButton*>(QString(), Qt::FindDirectChildrenOnly);
            ASSERT_FALSE(buttons.isEmpty());
            for (auto* button : buttons) {
                EXPECT_TRUE(bar->rect().contains(button->geometry()));
                EXPECT_EQ(button->height(), bar->height());
                EXPECT_EQ(button->width(), mainBar->closeButton()->width());
                EXPECT_TRUE(button->visibleRegion().contains(button->rect()));
            }
            const auto image = renderWidget(*bar);
            EXPECT_EQ(image.pixelColor(image.width() / 2, image.height() - 2),
                      theme.colors().shellHeaderBackground);
        }
    };

    for (const auto& palette : theme.availablePalettes()) {
        SCOPED_TRACE(palette.id.toStdString());
        auto appearance = theme.appearance();
        appearance.paletteId = palette.id;
        ASSERT_TRUE(theme.previewAppearance(appearance).ok());
        for (const qreal scale : {50.0, 125.0, 200.0, 300.0, 100.0}) {
            SCOPED_TRACE(scale);
            theme.setUIScale(scale);
            check();
            for (auto* window : windows) {
                window->hide();
                window->resize(720, 240);
                window->show();
            }
            check();
        }
    }
    for (auto* bar : bars) {
        QFont font = bar->font();
        font.setPointSizeF(font.pointSizeF() * 3);
        bar->setFont(font);
    }
    check();
}

TEST(ThemeMetricsMigration, TimeHandlePaintAndHitGeometryShareThemeDimensions)
{
    ensureApp();
    QTemporaryDir directory;
    ASSERT_TRUE(writeMetricsPackage(directory.path(), QStringLiteral("handles"), R"json({
        "metrics": {"spacing.medium": 28}
    })json"));
    auto manager = makeManager(directory.path());
    const auto restore = qScopeGuard([&] { manager->selectTheme(harken::studio::builtinThemeId()); });
    for (const auto& theme : {harken::studio::builtinThemeId(), QStringLiteral("handles")}) {
        ASSERT_TRUE(manager->selectTheme(theme).ok());
        const auto& geometry = manager->metrics().timeAxis;
        for (bool start : {false, true}) {
            const auto shape = start ? harken::studio::TimelineMarkerShape::EntryHandle : harken::studio::TimelineMarkerShape::ExitHandle;
            const QRect hit = harken::studio::TimelineRenderer::markerHandleRect(50, 100, shape, geometry);
            EXPECT_EQ(hit, harken::studio::timeAxisHandleRect(50, 0, start, geometry));
            QImage image(100, 100, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            harken::studio::drawTimeAxisHandle(painter, Qt::red, Qt::white, hit);
            painter.end();
            QRect painted;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (qAlpha(image.pixel(x, y)) != 0)
                        painted = painted.united(QRect(x, y, 1, 1));
            EXPECT_EQ(painted, hit);
        }
    }
}
