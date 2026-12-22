#include "ActionManager.h"
#include "Dialogs/Settings/ProjectSettingsPanel.h"
#include "ProjectManager.h"
#include "ProjectPlatformActivity.h"
#include "ProjectTypes.h"
#include "UndoCommands.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/ParameterPresenter.h"
#include "Widgets/Common/ParameterSlider.h"
#include "Widgets/Selector/ObjectRefWidget.h"

#include "Support/AITestSupport.h"
#include "Support/ProjectPlatformTestUtils.h"

#include <gtest/gtest.h>

#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QDoubleSpinBox>
#include <QTemporaryDir>
#include <QToolButton>

using namespace harken::studio;

namespace {

void editText(QLineEdit* edit, const QString& text)
{
    edit->setText(text);
    edit->setModified(true);
}

class ProjectSettingsPanelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        TestSupport::ensureApp();
        ActionManager::instance().clearAllForTesting();
        registerProjectActions(ActionManager::instance(), &ProjectManager::instance(), nullptr);
        ASSERT_TRUE(tempDir_.isValid());
        createProject(QStringLiteral("SettingsProject"));
    }

    void TearDown() override
    {
        UndoRedoManager::instance().clear();
        ProjectManager::instance().closeProject();
        ActionManager::instance().clearAllForTesting();
    }

    void createProject(const QString& name)
    {
        ProjectConfig config;
        config.name = name;
        config.location = tempDir_.path();
        config.sampleRate = 48000;
        config.channelConfig = AudioChannelConfig::Stereo_2_0;
        config.platforms = HarkenTest::platforms({QStringLiteral("Windows"), QStringLiteral("macOS")});
        ASSERT_TRUE(ProjectManager::instance().createProject(config));
        UndoRedoManager::instance().clear();
    }

    QTemporaryDir tempDir_;
};

}

TEST_F(ProjectSettingsPanelTest, CompletedEditsUseProjectHistoryAndExternalChangesRefreshWithoutWritingBack)
{
    auto& manager = ProjectManager::instance();
    auto* project = manager.currentProject();
    const auto platform = project->platforms.first().id;
    ASSERT_TRUE(manager.setDefaultConversion(platform, {}));
    UndoRedoManager::instance().clear();

    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* output = panel.findChild<QLineEdit*>("packBuildOutputDirEdit");
    auto* exported = panel.findChild<QCheckBox*>("buildExportProjectDataCheckBox");
    auto* conversion = panel.findChild<ObjectRefWidget*>("projectDefaultConversion");
    ASSERT_NE(name, nullptr);
    ASSERT_NE(output, nullptr);
    ASSERT_NE(exported, nullptr);
    ASSERT_NE(conversion, nullptr);
    EXPECT_TRUE(conversion->currentGuid().isNull());
    ASSERT_FALSE(project->conversionItems().empty());
    const auto* conversionItem = project->conversionItems().front().rootItem.get();
    ASSERT_NE(conversionItem, nullptr);
    const QString originalName = ProjectManager::instance().currentProject()->platforms.first().name;

    editText(name, QStringLiteral("Desktop"));
    EXPECT_EQ(ProjectManager::instance().currentProject()->platforms.first().name, originalName);
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 0);
    panel.finishEditing();
    EXPECT_EQ(ProjectManager::instance().currentProject()->platforms.first().name, QStringLiteral("Desktop"));
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 1);
    UndoRedoManager::instance().undo();
    EXPECT_EQ(name->text(), originalName);
    UndoRedoManager::instance().redo();
    EXPECT_EQ(name->text(), QStringLiteral("Desktop"));

    ASSERT_TRUE(ActionManager::instance().execute("set_pack_build_output_dir", {{"path", "Published"}}, ActionSource::IPC).success);
    EXPECT_EQ(output->text(), QStringLiteral("Published"));
    ASSERT_TRUE(ActionManager::instance().execute("set_build_project_data_export", {{"enabled", true}}, ActionSource::IPC).success);
    EXPECT_TRUE(exported->isChecked());
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 3);
    UndoRedoManager::instance().undo();
    EXPECT_FALSE(exported->isChecked());
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 3);
    emit conversion->refChanged(RefId::projectObject(conversionItem->guid()));
    EXPECT_EQ(project->defaultConversionFor(platform), conversionItem->guid());
    EXPECT_EQ(conversion->currentGuid(), conversionItem->guid());
    UndoRedoManager::instance().undo();
    EXPECT_TRUE(conversion->currentGuid().isNull());
    UndoRedoManager::instance().redo();
    EXPECT_EQ(conversion->currentGuid(), conversionItem->guid());
    ASSERT_TRUE(manager.setDefaultConversion(platform, QUuid{}));
    EXPECT_TRUE(conversion->currentGuid().isNull());
    UndoRedoManager::instance().undo();
    EXPECT_EQ(conversion->currentGuid(), conversionItem->guid());
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 4);
}

TEST_F(ProjectSettingsPanelTest, GlobalMaxVoiceInstancesFollowTheSelectedPlatformAndHistory)
{
    auto& manager = ProjectManager::instance();
    auto& history = UndoRedoManager::instance();
    auto* project = manager.currentProject();
    const auto first = project->platforms.first().id;
    const auto second = project->platforms.last().id;
    ProjectSettingsPanel panel;
    auto* platforms = panel.findChild<QListWidget*>("projectPlatformList");
    auto* voices = panel.findChild<ParameterSlider*>("projectGlobalMaxVoiceInstances");
    ASSERT_NE(platforms, nullptr);
    ASSERT_NE(voices, nullptr);
    auto* text = voices->presenter()->valueEditor()->findChild<QLineEdit*>();
    ASSERT_NE(text, nullptr);
    EXPECT_EQ(text->text(), QStringLiteral("256"));

    text->setText(QStringLiteral("32"));
    EXPECT_EQ(history.undoStack()->count(), 0);
    platforms->setCurrentRow(1);
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(first), 32);
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(second), 256);
    EXPECT_EQ(voices->value(), 256);
    voices->binding()->beginEdit();
    voices->binding()->previewEdit(64);
    voices->binding()->previewEdit(1000);
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(second), 256);
    voices->binding()->commitEdit();
    EXPECT_EQ(text->text(), QStringLiteral("1000"));
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(second), 1000);
    EXPECT_EQ(history.undoStack()->count(), 2);

    text->clear();
    panel.finishEditing();
    EXPECT_EQ(project->globalMaxVoiceInstancesFor(second), 1000);
    EXPECT_EQ(history.undoStack()->count(), 2);

    history.undo();
    EXPECT_EQ(voices->value(), 256);
    platforms->setCurrentRow(0);
    EXPECT_EQ(voices->value(), 32);
    manager.setGlobalMaxVoiceInstancesInternal(first, 64);
    EXPECT_EQ(voices->value(), 64);

    ProjectPlatformActivity::instance().begin();
    EXPECT_FALSE(voices->isEnabled());
    ProjectPlatformActivity::instance().end();
    EXPECT_TRUE(voices->isEnabled());
}

TEST_F(ProjectSettingsPanelTest, ConcurrentChangesCannotBeOverwrittenByUnfinishedFields)
{
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* output = panel.findChild<QLineEdit*>("packBuildOutputDirEdit");
    editText(name, QStringLiteral("Local"));
    editText(output, QStringLiteral("LocalPacks"));
    const auto id = ProjectManager::instance().currentProject()->platforms.first().id;
    ASSERT_TRUE(ActionManager::instance().execute("rename_project_platform",
        {{"platform_id", ProjectPlatformSemantics::idString(id)}, {"name", "External"}}, ActionSource::IPC).success);
    ASSERT_TRUE(ActionManager::instance().execute("set_pack_build_output_dir", {{"path", "ExternalPacks"}}, ActionSource::IPC).success);
    EXPECT_EQ(name->text(), QStringLiteral("Local"));
    EXPECT_EQ(output->text(), QStringLiteral("LocalPacks"));
    panel.finishEditing();
    EXPECT_EQ(name->text(), QStringLiteral("External"));
    EXPECT_EQ(output->text(), QStringLiteral("ExternalPacks"));
    EXPECT_EQ(ProjectManager::instance().currentProject()->platforms.first().name, QStringLiteral("External"));
    EXPECT_EQ(ProjectManager::instance().packBuildOutputDir(), QStringLiteral("ExternalPacks"));
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 2);
}

TEST_F(ProjectSettingsPanelTest, RedundantExportSettingUsesProjectHistoryAndPersists)
{
    auto& manager = ProjectManager::instance();
    const auto path = manager.currentProject()->projectPath;
    const auto savedContent = [&] {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
        return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("content")).toObject();
    };
    ProjectSettingsPanel panel;
    auto* cleanup = panel.findChild<QCheckBox*>("buildAutoCleanRedundantExportsCheckBox");
    ASSERT_NE(cleanup, nullptr);
    EXPECT_TRUE(cleanup->isChecked());
    const auto key = QStringLiteral("buildAutoCleanRedundantExports");
    const auto initialContent = savedContent();
    ASSERT_FALSE(initialContent.isEmpty());
    EXPECT_FALSE(initialContent.contains(key));

    cleanup->click();
    EXPECT_FALSE(manager.currentProject()->buildAutoCleanRedundantExports);
    ASSERT_EQ(UndoRedoManager::instance().undoStack()->count(), 1);
    UndoRedoManager::instance().undo();
    EXPECT_TRUE(cleanup->isChecked());
    UndoRedoManager::instance().redo();
    EXPECT_FALSE(cleanup->isChecked());

    ASSERT_TRUE(ActionManager::instance().execute("set_build_auto_clean_redundant_exports",
        {{"enabled", true}}, ActionSource::IPC).success);
    EXPECT_TRUE(cleanup->isChecked());
    UndoRedoManager::instance().undo();
    EXPECT_FALSE(cleanup->isChecked());
    ASSERT_TRUE(manager.saveProject());
    EXPECT_EQ(savedContent().value(key), QJsonValue(false));
    ASSERT_TRUE(manager.closeProject());
    ASSERT_TRUE(manager.loadProject(path));
    EXPECT_FALSE(manager.currentProject()->buildAutoCleanRedundantExports);
    EXPECT_FALSE(cleanup->isChecked());
}

TEST_F(ProjectSettingsPanelTest, InvalidInputIsMarkedAndRestoredWithoutCreatingHistory)
{
    ProjectManager::instance().setProjectLanguagesInternal({QStringLiteral("English"), QStringLiteral("Japanese")});
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* language = panel.findChild<QLineEdit*>("targetLanguageEdit");
    auto* output = panel.findChild<QLineEdit*>("packBuildOutputDirEdit");
    const QString originalName = name->text();
    editText(name, QString());
    editText(language, QStringLiteral("Japanese"));
    editText(output, QStringLiteral("Invalid*Path"));
    EXPECT_TRUE(name->property("inputInvalid").toBool());
    EXPECT_TRUE(language->property("inputInvalid").toBool());
    EXPECT_TRUE(output->property("inputInvalid").toBool());
    panel.finishEditing();
    EXPECT_EQ(name->text(), originalName);
    EXPECT_EQ(language->text(), QStringLiteral("English"));
    EXPECT_TRUE(output->text().isEmpty());
    EXPECT_FALSE(name->property("inputInvalid").toBool());
    EXPECT_FALSE(language->property("inputInvalid").toBool());
    EXPECT_FALSE(output->property("inputInvalid").toBool());
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 0);
}

TEST_F(ProjectSettingsPanelTest, SelectionChangesFinishTheOriginalTarget)
{
    ProjectManager::instance().setProjectLanguagesInternal({QStringLiteral("English"), QStringLiteral("Japanese")});
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* platforms = panel.findChild<QListWidget*>("projectPlatformList");
    auto* language = panel.findChild<QLineEdit*>("targetLanguageEdit");
    auto* languages = panel.findChild<QListWidget*>("targetLanguagesList");
    editText(name, QStringLiteral("Desktop"));
    platforms->setCurrentRow(1);
    EXPECT_EQ(ProjectManager::instance().currentProject()->platforms.first().name, QStringLiteral("Desktop"));
    EXPECT_EQ(name->text(), ProjectManager::instance().currentProject()->platforms.at(1).name);
    EXPECT_EQ(platforms->currentRow(), 1);
    editText(language, QStringLiteral("French"));
    languages->setCurrentRow(1);
    EXPECT_EQ(ProjectManager::instance().getProjectLanguages(), (QStringList{"French", "Japanese"}));
    EXPECT_EQ(language->text(), QStringLiteral("Japanese"));
    EXPECT_EQ(languages->currentRow(), 1);
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 2);
}

TEST_F(ProjectSettingsPanelTest, ProjectChangesDiscardUnfinishedInputAndRebindControls)
{
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* output = panel.findChild<QLineEdit*>("packBuildOutputDirEdit");
    auto* voices = panel.findChild<ParameterSlider*>("projectGlobalMaxVoiceInstances");
    ASSERT_NE(voices, nullptr);
    auto* voicesText = voices->presenter()->valueEditor()->findChild<QLineEdit*>();
    ASSERT_NE(voicesText, nullptr);
    voicesText->setText(QStringLiteral("99"));
    ASSERT_TRUE(ActionManager::instance().execute("rename_project_platform",
        {{"platform_id", ProjectPlatformSemantics::idString(ProjectManager::instance().currentProject()->platforms.first().id)},
         {"name", "External"}}, ActionSource::IPC).success);
    EXPECT_EQ(voicesText->text(), QStringLiteral("256"));
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 1);
    voicesText->setText(QStringLiteral("99"));
    UndoRedoManager::instance().undo();
    EXPECT_EQ(voicesText->text(), QStringLiteral("256"));
    EXPECT_TRUE(UndoRedoManager::instance().canRedo());
    voicesText->setText(QStringLiteral("99"));
    editText(name, QStringLiteral("OldProjectDraft"));
    editText(output, QStringLiteral("OldOutput"));
    ASSERT_TRUE(ProjectManager::instance().closeProject());
    createProject(QStringLiteral("OtherProject"));
    panel.finishEditing();
    EXPECT_NE(name->text(), QStringLiteral("OldProjectDraft"));
    EXPECT_TRUE(output->text().isEmpty());
    EXPECT_EQ(voicesText->text(), QStringLiteral("256"));
    EXPECT_TRUE(ProjectManager::instance().currentProject()->globalMaxVoiceInstances.isEmpty());
    EXPECT_TRUE(ProjectManager::instance().packBuildOutputDir().isEmpty());
    EXPECT_EQ(UndoRedoManager::instance().undoStack()->count(), 0);
}

TEST_F(ProjectSettingsPanelTest, RemovedSelectionTargetsCannotSurviveAnUnfinishedEdit)
{
    ProjectManager::instance().setProjectLanguagesInternal({QStringLiteral("English"), QStringLiteral("Japanese")});
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* platforms = panel.findChild<QListWidget*>("projectPlatformList");
    auto* language = panel.findChild<QLineEdit*>("targetLanguageEdit");
    auto* languages = panel.findChild<QListWidget*>("targetLanguagesList");
    editText(name, QStringLiteral("Desktop"));
    const auto removedId = ProjectManager::instance().currentProject()->platforms.at(1).id;
    ASSERT_TRUE(ActionManager::instance().execute("delete_project_platform",
        {{"platform_id", ProjectPlatformSemantics::idString(removedId)}}, ActionSource::IPC).success);
    platforms->setCurrentRow(1);
    EXPECT_EQ(platforms->count(), 1);
    EXPECT_EQ(name->text(), ProjectManager::instance().currentProject()->platforms.first().name);
    EXPECT_EQ(platforms->currentRow(), 0);
    editText(language, QStringLiteral("French"));
    ASSERT_TRUE(ActionManager::instance().execute("set_project_languages",
        {{"languages", QJsonArray{QStringLiteral("English")}}}, ActionSource::IPC).success);
    languages->setCurrentRow(1);
    EXPECT_EQ(languages->count(), 1);
    EXPECT_EQ(language->text(), ProjectManager::instance().getProjectLanguages().first());
    EXPECT_EQ(languages->currentRow(), 0);
}

TEST_F(ProjectSettingsPanelTest, PlatformWorkDisablesEditsUntilTheActivityCompletes)
{
    ProjectSettingsPanel panel;
    auto* name = panel.findChild<QLineEdit*>("projectPlatformName");
    auto* add = panel.findChild<QToolButton*>("projectPlatformAdd");
    auto activity = ProjectPlatformActivity::acquire();
    EXPECT_TRUE(name->isReadOnly());
    EXPECT_FALSE(add->isEnabled());
    activity.reset();
    EXPECT_FALSE(name->isReadOnly());
    EXPECT_TRUE(add->isEnabled());
}
