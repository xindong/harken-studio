#include "ActionManager.h"
#include "AudioEngine.h"
#include "UndoCommands.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QJsonObject>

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

class AdvancedActionResultTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        harken::studio::AudioEngine::instance().shutdown();
        QCoreApplication::processEvents();
        harken::studio::ActionManager::instance().clearAllForTesting();
        harken::studio::UndoRedoManager::instance().clear();
    }

    void TearDown() override
    {
        harken::studio::UndoRedoManager::instance().clear();
        harken::studio::ActionManager::instance().clearAllForTesting();
        harken::studio::AudioEngine::instance().shutdown();
        QCoreApplication::processEvents();
    }
};

TEST_F(AdvancedActionResultTest, DecimalStringPreservesFullWidthRuntimeIdentity)
{
    harken::studio::registerAdvancedActions(
        harken::studio::ActionManager::instance(), &harken::studio::AudioEngine::instance());
    const QJsonObject args{
        {QStringLiteral("action_handle"),
         QStringLiteral("18446744073709551615")},
        {QStringLiteral("position"), 0.5},
    };

    const auto result = harken::studio::ActionManager::instance().execute(
        QStringLiteral("seek_action"), args, harken::studio::ActionSource::IPC);

    EXPECT_EQ(result.data.value(QStringLiteral("action_handle")).toString(),
              QStringLiteral("18446744073709551615"));
}

}
