#include "ActionStepEditing.h"
#include "ActionStepUtils.h"

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QUuid>

namespace Edit = harken::studio::ActionStepEditing;

TEST(ActionStepEditing, TargetAndQuantizeGuidsArePreserved)
{
    const QUuid targetGuid = QUuid::createUuid();
    const QUuid referenceGuid = QUuid::createUuid();
    QJsonObject quantize;
    quantize[QStringLiteral("timing")] = QStringLiteral("NextBeat");
    quantize[QStringLiteral("reference_id")] = referenceGuid.toString(QUuid::WithoutBraces);
    QJsonObject o{
        {QStringLiteral("type"), QStringLiteral("Play")},
        {QStringLiteral("target_id"), targetGuid.toString(QUuid::WithoutBraces)},
        {QStringLiteral("quantize"), quantize}
    };
    const auto steps = Edit::stepsFromJson(QJsonArray{o});
    ASSERT_EQ(steps.size(), 1u);
    EXPECT_EQ(steps[0].targetGuid, targetGuid);
    EXPECT_EQ(steps[0].quantize.referenceGuid, referenceGuid);
}

TEST(ActionStepEditing, PlayProbabilityDefaultsToAlwaysAndSurvivesRoundTrip)
{
    const QJsonObject play{{QStringLiteral("type"), QStringLiteral("Play")}};
    auto steps = Edit::stepsFromJson(QJsonArray{play});
    ASSERT_EQ(steps.size(), 1u);
    EXPECT_EQ(steps[0].probability, 100);

    for (const int probability : {0, 35, 100}) {
        steps[0].probability = probability;
        const auto restored = Edit::checkedStepsFromJson(Edit::stepsToJson(steps));
        ASSERT_TRUE(restored);
        ASSERT_EQ(restored->size(), 1u);
        EXPECT_EQ(restored->front().probability, probability);
    }
}

TEST(ActionStepEditing, PlayProbabilityMustBeAWholePercent)
{
    for (const QJsonValue& probability :
         {QJsonValue(-1), QJsonValue(101), QJsonValue(12.5), QJsonValue(QStringLiteral("50"))}) {
        const QJsonObject play{{QStringLiteral("type"), QStringLiteral("Play")},
                               {QStringLiteral("probability"), probability}};
        QString error;
        EXPECT_FALSE(Edit::checkedStepsFromJson(QJsonArray{play}, &error));
        EXPECT_FALSE(error.isEmpty());
    }
}

TEST(ActionStepEditing, LeavingPlayResetsProbability)
{
    using harken::studio::VActionStep;
    VActionStep step;
    step.probability = 25;
    harken::studio::EditorUtils::applyActionStepTypeChange(step, VActionStep::Type::Stop, {});
    harken::studio::EditorUtils::applyActionStepTypeChange(step, VActionStep::Type::Play, {});
    EXPECT_EQ(step.probability, 100);
}
