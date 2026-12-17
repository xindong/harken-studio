#include "ActionStepEditing.h"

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
    quantize[QStringLiteral("referenceGuid")] = referenceGuid.toString(QUuid::WithoutBraces);
    QJsonObject o{
        {QStringLiteral("type"), QStringLiteral("Play")},
        {QStringLiteral("targetGuid"), targetGuid.toString(QUuid::WithoutBraces)},
        {QStringLiteral("quantize"), quantize}
    };
    const auto steps = Edit::stepsFromJson(QJsonArray{o});
    ASSERT_EQ(steps.size(), 1u);
    EXPECT_EQ(steps[0].targetGuid, targetGuid);
    EXPECT_EQ(steps[0].quantize.referenceGuid, referenceGuid);
}
