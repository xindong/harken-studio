#include "Core/MigrationManager.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTemporaryDir>
#include <QUuid>

namespace {

using harken::studio::MigrationManager;

// Both sides are written out in full: a published generation never changes, so neither may this result.
const QMap<QString, QByteArray> kReleasedProject{
    {QStringLiteral("Demo.hsp"), R"({
        "metadata": {
            "name": "Demo", "author": "Composer", "version": "1.0", "enableLFE": false,
            "sampleRate": 48000, "channelConfig": 1,
            "platforms": [
                {"id": "@windows", "name": "Windows", "basePlatform": "Windows", "profile": {
                    "performResample": true, "sizePolicies": [
                        {"maxBytes": 100, "config": @rate4000}, {"maxBytes": 300, "config": @rate32000},
                        {"maxBytes": 1000, "config": @rate30000}, {"maxBytes": null, "config": @rate96000}]}},
                {"id": "@android", "name": "Android", "basePlatform": "Android", "profile": {
                    "performResample": false, "sizePolicies": [{"maxBytes": null, "config": @rate32000}]}}]},
        "projectLanguages": ["English"], "defaultLanguage": "English",
        "packExportCurrentPlatformId": "@windows", "packExportSelectedPlatformIds": ["@windows"],
        "paths": {"audioFolder": "Layers"}, "actionPublishedNameHistory": []})"},
    {QStringLiteral("Busses/Master.vp"), R"({
        "type": "Bus", "guid": "@master", "name": "Master", "parentRef": {"kind": "root"},
        "componentData": {"pan": 0.5},
        "components": {"mixnode": {"volume": -2, "makeUpGain": 3, "effects": [
            {"guid": "@effect", "type": "limiter", "parameters": [-1, 5], "bypass": true}]}},
        "playableProperties": {"presence": "0000000000000005", "volume": -2, "makeUpGain": 3}})"},
    {QStringLiteral("Layers/Main.vp"), R"({
        "type": "Layer", "guid": "@layer", "name": "Main", "order": 0, "children": [], "expanded": true,
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "mainOutput": {"inherit": true, "values": {"mainOutputBusRef": "@master", "outputBusVolume": -1}},
                "send": {"inherit": true, "values": {"sends": []}},
                "spatialRating": {"inherit": true, "values": {"spatialPanning": 0, "spatialIs3DEnabled": false,
                    "spatialAttenuationRef": "@none", "spatialAttenuationDistanceScaling": 1}}},
            "platforms": {"@android": {"mainOutput": {"values": {"mainOutputBusRef": "@master"}}}}}})"},
    {QStringLiteral("Layers/Choice.vp"), R"({
        "type": "Container", "guid": "@choice", "name": "Choice", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": @inheritBefore,
        "components": {"selection": {
            "mode": 4, "playType": 0, "matchResponse": 1, "blendResponse": 1, "spliceByMarker": true,
            "transitions": {"rules": []},
            "selections": {
                "shared": {
                    "occurrenceOrdinalHighWater": 2, "ruleOrdinalHighWater": 3,
                    "matchAxes": ["@state"], "blendAxes": ["@state"],
                    "entries": [
                        {"childGuid": "@first", "stableMemberOrdinal": 0,
                         "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                         "conditions": [{"stableRuleOrdinal": 0, "priority": 2, "cells": [null]},
                                        {"stableRuleOrdinal": 1, "priority": 0, "cells": [1]}],
                         "curves": [{"variable": "@state", "order": 0,
                                     "points": [[0, 0], [1, 1]], "handles": [[0.25, 0, 0.75, 1]]}]},
                        {"childGuid": "@second", "stableMemberOrdinal": 1,
                         "occurrences": [{"stableOccurrenceOrdinal": 1, "order": 1, "weight": 20}],
                         "conditions": [{"stableRuleOrdinal": 2, "priority": 1, "cells": [{"labelId": "@idle"}]}],
                         "curves": []}]},
                "platforms": {"@android": {
                    "occurrenceOrdinalHighWater": 0, "ruleOrdinalHighWater": 0,
                    "matchAxes": [], "blendAxes": [], "entries": []}}}}}})"},
    {QStringLiteral("Layers/First.vp"), R"({
        "type": "Sound", "guid": "@first", "name": "First", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"},
        "fieldGroups": @inheritBefore,
        "playableProperties": {
            "presence": "0000000000009005", "volume": -3, "makeUpGain": 6, "signalGraph": [],
            "spatial.attenuationCurveType": 1,
            "platformOverrides": [{"platformId": "@android", "presence": "0000000000000005",
                                   "volume": -6, "makeUpGain": -12}]}})"},
    {QStringLiteral("Layers/Second.vp"), R"({
        "type": "Sound", "guid": "@second", "name": "Second", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"},
        "fieldGroups": @inheritBefore})"},
    {QStringLiteral("Layers/Music.vp"), R"({
        "type": "Piece", "guid": "@music", "name": "Music", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": @inheritBefore,
        "components": {"piecetimeline": {
            "pieceTime": {"domain": "Musical"},
            "markers": [{"markerGuid": "@marker", "kind": "Exit", "name": "Exit", "position": 960}]}}})"},
    {QStringLiteral("Layers/Lane.vp"), R"({
        "type": "Track", "guid": "@lane", "name": "Lane", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@music", "documentId": "@music"},
        "fieldGroups": @inheritBefore,
        "components": {"tracktimeline": {"occurrenceOrdinalHighWater": 0, "clips": []}}})"},
    {QStringLiteral("Actions/Play.vp"), R"({
        "type": "Action", "guid": "@action", "name": "Play", "parentRef": {"kind": "root"},
        "nameBindingRevision": 1,
        "actions": [{"type": "Play", "delay": 0.5, "targetRef": {"id": "@choice", "documentId": "@choice"},
                     "quantize": {"timing": "NextBar", "ifSilent": "Immediate"}}]})"},
    {QStringLiteral("Variables/State.vp"), R"({
        "type": "Variable", "guid": "@state", "name": "State", "parentRef": {"kind": "root"},
        "components": {"variable": {"kind": 0, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0,
                                    "labels": [{"id": "@idle", "anchor": 0, "name": "Idle"}]}}})"}};

const QMap<QString, QByteArray> kSchema10Project{
    {QStringLiteral("Demo.hsp"), R"({
        "metadata": {"name": "Demo"},
        "audio": {"renderSampleRate": 48000, "channelConfig": 1,
                  "defaultConversions": {"@windows": {"id": "@conversion", "documentId": "@conversion"}}},
        "deployPlatforms": [{"id": "@windows", "name": "Windows", "basePlatform": "Windows"},
                            {"id": "@android", "name": "Android", "basePlatform": "Android"}],
        "deployLanguages": ["English"], "defaultLanguage": "English"})"},
    {QStringLiteral("Busses/Master.vp"), R"({
        "type": "Bus", "guid": "@master", "name": "Master", "parentRef": {"kind": "root"},
        "components": {
            "bus": {"pan": 0.5},
            "mixnode": {"volume": -2, "effects": [{"guid": "@effect", "bypass": true, "mode": "custom",
                "custom": {"type": "limiter", "parameters": [-1, 5]}}]}},
        "playableProperties": {"presence": "0000000000000001", "volume": -2}})"},
    {QStringLiteral("Layers/Main.vp"), R"({
        "type": "Layer", "guid": "@layer", "name": "Main", "order": 0, "children": [],
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true, "values": {"outputBusRef": "@master", "outputBusVolume": -1}},
                "send": {"inherit": true, "values": {"sends": []}},
                "spatialRating": {"inherit": true, "values": {"spatialPanning": 0, "spatialIs3DEnabled": false,
                    "spatialAttenuationRef": "@none", "spatialAttenuationDistanceScaling": 1}},
                "effect": {"inherit": false, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}}},
            "platforms": {
                "@android": {"output": {"values": {"outputBusRef": "@master"}}},
                "@windows": {"conversion": {"inherit": false, "values": {"settingsRef": "@conversion"}}}}}})"},
    {QStringLiteral("Layers/Choice.vp"), R"({
        "type": "Container", "guid": "@choice", "name": "Choice", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": @inheritAfter,
        "components": {"selection": {
            "mode": 4, "playType": 0, "matchResponse": 1, "blendResponse": 1,
            "selections": {
                "shared": {
                    "occurrenceOrdinalHighWater": 2, "ruleOrdinalHighWater": 3,
                    "matchAxes": ["@state"], "blendAxes": [{"guid": "@blendRow", "variable": "@state"}],
                    "entries": [
                        {"childGuid": "@first", "stableMemberOrdinal": 0,
                         "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                         "curves": [{"blendGuid": "@blendRow", "order": 0,
                                     "points": [[0, 0], [1, 1]], "handles": [[0.25, 0, 0.75, 1]]}]},
                        {"childGuid": "@second", "stableMemberOrdinal": 1,
                         "occurrences": [{"stableOccurrenceOrdinal": 1, "order": 1, "weight": 20}],
                         "curves": []}],
                    "matchRows": [
                        {"stableRuleOrdinal": 1, "target": "@first", "cells": [{"labelId": "@busy"}]},
                        {"stableRuleOrdinal": 2, "target": "@second", "cells": [{"labelId": "@idle"}]},
                        {"stableRuleOrdinal": 0, "target": "@first", "cells": [null]}]},
                "platforms": {"@android": {
                    "occurrenceOrdinalHighWater": 0, "ruleOrdinalHighWater": 0,
                    "matchAxes": [], "blendAxes": [], "entries": [], "matchRows": []}}}}}})"},
    {QStringLiteral("Layers/First.vp"), R"({
        "type": "Sound", "guid": "@first", "name": "First", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"},
        "fieldGroups": @inheritAfter,
        "playableProperties": {
            "presence": "0000000000000001", "volume": -3,
            "platformOverrides": [{"platformId": "@android", "presence": "0000000000000001", "volume": -6}]}})"},
    {QStringLiteral("Layers/Second.vp"), R"({
        "type": "Sound", "guid": "@second", "name": "Second", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"},
        "fieldGroups": @inheritAfter})"},
    {QStringLiteral("Layers/Music.vp"), R"({
        "type": "Segment", "guid": "@music", "name": "Music", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": @inheritAfter,
        "components": {"segmenttimeline": {}}})"},
    {QStringLiteral("Layers/Lane.vp"), R"({
        "type": "Track", "guid": "@lane", "name": "Lane", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@music", "documentId": "@music"},
        "fieldGroups": @inheritAfter,
        "components": {"tracktimeline": {"occurrenceOrdinalHighWater": 0, "clips": []}}})"},
    {QStringLiteral("Actions/Play.vp"), R"({
        "type": "Action", "guid": "@action", "name": "Play", "parentRef": {"kind": "root"},
        "actions": [{"type": "Play", "delay": 0.5, "targetRef": {"id": "@choice", "documentId": "@choice"}}]})"},
    {QStringLiteral("Variables/State.vp"), R"({
        "type": "Variable", "guid": "@state", "name": "State", "parentRef": {"kind": "root"},
        "components": {"variable": {"kind": 0, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0,
                                    "labels": [{"id": "@idle", "anchor": 0, "name": "Idle"},
                                               {"id": "@busy", "anchor": 1, "name": ""}]}}})"},
    {QStringLiteral("Conversions/Conversion__@conversion.vp"), R"({
        "type": "Conversion", "guid": "@conversion", "name": "Conversion", "parentRef": {"kind": "root"},
        "components": {"conversion": {"rules": [
            {"maxBytes": 100, "sampleRate": 8000, "format": "PCM"},
            {"maxBytes": 300, "sampleRate": 32000, "format": "PCM"},
            {"maxBytes": 1000, "sampleRate": 24000, "format": "PCM"},
            {"maxBytes": null, "sampleRate": 0, "format": "PCM"}]}}})"}};

class ReleasedProject
{
public:
    ReleasedProject()
    {
        int next = 1;
        for (const auto* name : {"project", "windows", "android", "master", "effect", "layer", "choice", "first",
                                 "second", "music", "marker", "lane", "action", "state", "idle"})
            define(name, QStringLiteral("00000000-0000-4000-8000-%1").arg(next++, 12, 10, QLatin1Char('0')));
        define("none", QUuid().toString(QUuid::WithoutBraces));
        const QUuid state(names_.value(QStringLiteral("@state")));
        define("busy", derived(state, "grid-label-1"));
        define("blendRow", derived(QUuid(QStringLiteral("ff37991a-e8d0-4d2b-99c3-3f9ad6a4c33a")), state.toRfc4122()));
        define("conversion", derived(QUuid(names_.value(QStringLiteral("@project"))), "conversion-migration/"
            R"([{"format":"PCM","maxBytes":100,"sampleRate":8000},{"format":"PCM","maxBytes":300,"sampleRate":32000},)"
            R"({"format":"PCM","maxBytes":1000,"sampleRate":24000},{"format":"PCM","maxBytes":null,"sampleRate":0}])"));
        for (const int rate : {4000, 30000, 32000, 96000})
            define(qPrintable(QStringLiteral("rate%1").arg(rate)), QStringLiteral(
                R"({"format": 0, "targetSampleRate": %1, "vorbisAverageBitrate": 0, "vorbisEncodeMode": 0,)"
                R"("vorbisMaxBitrate": 0, "vorbisMinBitrate": 0, "vorbisQuality": 0.4})").arg(rate));
        define("inheritBefore", QStringLiteral(R"({"shared": {"mainOutput": {"inherit": true},
            "send": {"inherit": true}, "spatialRating": {"inherit": true}}})"));
        define("inheritAfter", QStringLiteral(R"({"shared": {"output": {"inherit": true},
            "send": {"inherit": true}, "spatialRating": {"inherit": true},
            "effect": {"inherit": false, "values": {"effects": []}}, "conversion": {"inherit": true}}})"));
    }

    QMap<QString, QJsonObject> contents(const QMap<QString, QByteArray>& source) const
    {
        QMap<QString, QJsonObject> result;
        for (auto file = source.cbegin(); file != source.cend(); ++file) {
            QJsonParseError error;
            const auto json = QJsonDocument::fromJson(resolve(QString::fromUtf8(file.value())).toUtf8(), &error);
            EXPECT_EQ(error.error, QJsonParseError::NoError)
                << qPrintable(file.key()) << ": " << qPrintable(error.errorString());
            result.insert(resolve(file.key()), json.object());
        }
        return result;
    }

    QJsonObject header(const QString& path, const QJsonObject& content, int schemaVersion) const
    {
        const bool root = path.endsWith(QStringLiteral(".hsp"));
        static const QMap<QString, QString> types{
            {QStringLiteral("Busses"), QStringLiteral("project.bus")},
            {QStringLiteral("Layers"), QStringLiteral("project.layer")},
            {QStringLiteral("Actions"), QStringLiteral("project.action")},
            {QStringLiteral("Variables"), QStringLiteral("project.variable")},
            {QStringLiteral("Conversions"), QStringLiteral("project.conversion")}};
        const auto project = names_.value(QStringLiteral("@project"));
        return {{QStringLiteral("type"), root ? QStringLiteral("project.root") : types.value(path.section('/', 0, 0))},
                {QStringLiteral("id"), root ? QJsonValue(project) : content.value(QStringLiteral("guid"))},
                {QStringLiteral("projectId"), project}, {QStringLiteral("schemaVersion"), schemaVersion}};
    }

private:
    static QString derived(const QUuid& space, const QByteArray& name)
    {
        return QUuid::createUuidV5(space, name).toString(QUuid::WithoutBraces);
    }

    void define(const char* name, const QString& value)
    {
        names_.insert(QLatin1Char('@') + QLatin1String(name), value);
    }

    QString resolve(QString text) const
    {
        for (auto name = names_.cend(); name != names_.cbegin();) {
            --name;
            text.replace(name.key(), name.value());
        }
        return text;
    }

    QMap<QString, QString> names_;
};

void write(const QString& path, const QJsonObject& object)
{
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_GT(file.write(QJsonDocument(object).toJson()), 0);
}

QJsonObject read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

class ReleasedProjectMigrationTest : public ::testing::TestWithParam<int> {};

TEST_P(ReleasedProjectMigrationTest, ProducesThePublishedSchema10Project)
{
    const int version = GetParam();
    const ReleasedProject project;
    QTemporaryDir source;
    QTemporaryDir staging;
    ASSERT_TRUE(source.isValid() && staging.isValid());
    const auto released = project.contents(kReleasedProject);
    for (auto file = released.cbegin(); file != released.cend(); ++file) {
        auto header = project.header(file.key(), file.value(), version);
        header.insert(QStringLiteral("savedStudioVersion"), QStringLiteral("0.9.4"));
        header.insert(QStringLiteral("propertyModel"), QStringLiteral("fieldGroupsV1"));
        for (const auto* directory : {&source, &staging})
            ASSERT_NO_FATAL_FAILURE(write(directory->filePath(file.key()),
                {{QStringLiteral("harkenDocument"), header}, {QStringLiteral("content"), file.value()}}));
    }

    MigrationManager migrations;
    // While 10 is still the current number, Studio checks it against the working format, not the published one.
    if (MigrationManager::CURRENT_PROJECT_SCHEMA_VERSION == 10)
        migrations.setTreeValidatorForTesting([](const QString&, int, QString*) { return true; });
    const QString projectFile = source.filePath(QStringLiteral("Demo.hsp"));
    const auto plan = migrations.planProject(source.path(), projectFile, version, 10);
    ASSERT_TRUE(plan.ok) << qPrintable(plan.error);
    QString error;
    ASSERT_TRUE(migrations.migrateProject(plan, source.path(), staging.path(), projectFile, nullptr, &error))
        << qPrintable(error);

    const auto expected = project.contents(kSchema10Project);
    EXPECT_EQ(plan.writeSet, expected.keys());
    for (auto file = expected.cbegin(); file != expected.cend(); ++file) {
        SCOPED_TRACE(qPrintable(file.key()));
        const auto document = read(staging.filePath(file.key()));
        auto header = document.value(QStringLiteral("harkenDocument")).toObject();
        if (file.key() == QStringLiteral("Demo.hsp"))
            EXPECT_FALSE(header.take(QStringLiteral("studioVersion")).toString().isEmpty());
        EXPECT_EQ(header, project.header(file.key(), file.value(), 10));
        EXPECT_EQ(document.value(QStringLiteral("content")).toObject(), file.value())
            << QJsonDocument(document.value(QStringLiteral("content")).toObject()).toJson().constData();
    }
}

INSTANTIATE_TEST_SUITE_P(SchemaGenerations, ReleasedProjectMigrationTest, ::testing::Values(7, 8, 9));

}
