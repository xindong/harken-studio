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

// Only the files that generation 11 changes or adds; every other file stays as it was.
const QMap<QString, QByteArray> kSchema11Changes{
    {QStringLiteral("Layers/Main.vp"), R"({
        "type": "Layer", "guid": "@layer", "name": "Main", "order": 0, "children": [],
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true, "values": {"outputBusRef": "@master", "outputBusVolume": -1}},
                "send": {"inherit": true, "values": {"sends": []}},
                "spatialRating": {"inherit": true, "values": @spatialDefaults},
                "effect": {"inherit": false, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}},
                "mediaLoading": @mediaDefaults, "sidechain": {"inherit": true, "values": {"sidechains": []}}},
            "platforms": {"@windows": {"conversion": {"values": {"settingsRef": "@conversion"}}}}}})"},
    {QStringLiteral("Layers/Choice.vp"), R"({
        "type": "Container", "guid": "@choice", "name": "Choice", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"}, "fieldGroups": @inheritAfter11,
        "components": {
            "selection": {
                "mode": 4, "playType": 0, "matchResponse": 1, "blendResponse": 1,
                "selections": {
                    "blend": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first",
                                    "curves": [
                                        {
                                            "order": 0, "blendGuid": "@blendRow",
                                            "handles": [[0.25, 0, 0.75, 1]], "points": [[0, 0], [1, 1]]}],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0}],
                            "matchRows": []},
                        "platforms": {"@android": @emptyTable}, "occurrenceOrdinalHighWater": 2,
                        "ruleOrdinalHighWater": 3},
                    "blendAxes": [{"guid": "@blendRow", "variable": "@state"}],
                    "match": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0},
                                {
                                    "childGuid": "@second", "curves": [],
                                    "occurrences": [
                                        {"order": 1, "repeat": 1, "stableOccurrenceOrdinal": 1, "weight": 20}],
                                    "stableMemberOrdinal": 1}],
                            "matchRows": [
                                {
                                    "cells": {"@state": {"labelId": "@busy"}}, "stableRuleOrdinal": 1,
                                    "target": "@first"},
                                {
                                    "cells": {"@state": {"labelId": "@idle"}}, "stableRuleOrdinal": 2,
                                    "target": "@second"},
                                {"cells": {}, "stableRuleOrdinal": 0, "target": "@first"}]},
                        "platforms": {"@android": @emptyTable}, "occurrenceOrdinalHighWater": 2,
                        "ruleOrdinalHighWater": 3},
                    "matchAxes": ["@state"],
                    "random": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0},
                                {
                                    "childGuid": "@second", "curves": [],
                                    "occurrences": [
                                        {"order": 1, "repeat": 1, "stableOccurrenceOrdinal": 1, "weight": 20}],
                                    "stableMemberOrdinal": 1}],
                            "matchRows": []},
                        "platforms": {"@android": @emptyTable}, "occurrenceOrdinalHighWater": 2,
                        "ruleOrdinalHighWater": 3},
                    "sequence": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0},
                                {
                                    "childGuid": "@second", "curves": [],
                                    "occurrences": [
                                        {"order": 1, "repeat": 1, "stableOccurrenceOrdinal": 1, "weight": 20}],
                                    "stableMemberOrdinal": 1}],
                            "matchRows": []},
                        "platforms": {"@android": @emptyTable}, "occurrenceOrdinalHighWater": 2,
                        "ruleOrdinalHighWater": 3}},
                "blendPlayType": 0,
                "transitions": {
                    "rules": [
                        {
                            "enterAt": "EntryPoint", "exitAt": "Immediate",
                            "fadeIn": {
                                "curve": [{"value": 0, "x": 0}, {"value": 1, "x": 1}], "durationSeconds": 0,
                                "handles": [
                                    {"h1x": 0.44999998807907104, "h1y": 0, "h2x": 0.550000011920929, "h2y": 1}],
                                "offsetSeconds": 0},
                            "fadeOut": {
                                "curve": [{"value": 0, "x": 0}, {"value": 1, "x": 1}], "durationSeconds": 0,
                                "handles": [
                                    {"h1x": 0.44999998807907104, "h1y": 0, "h2x": 0.550000011920929, "h2y": 1}],
                                "offsetSeconds": 0},
                            "postExit": true, "preEntry": true, "source": "Any", "target": "Any",
                            "whenLate": "Postpone"}]}}}})"},
    {QStringLiteral("Layers/First.vp"), R"({
        "type": "Sound", "guid": "@first", "name": "First", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"}, "fieldGroups": @inheritAfter11,
        "playableProperties": {
            "presence": "0000000000000001", "volume": -3,
            "platformOverrides": [{"platformId": "@android", "presence": "0000000000000001", "volume": -6}]}})"},
    {QStringLiteral("Layers/Second.vp"), R"({
        "type": "Sound", "guid": "@second", "name": "Second", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@choice", "documentId": "@choice"}, "fieldGroups": @inheritAfter11})"},
    {QStringLiteral("Layers/Music.vp"), R"({
        "type": "Segment", "guid": "@music", "name": "Music", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"}, "fieldGroups": @inheritAfter11,
        "components": {"segmenttimeline": @clock}})"},
    {QStringLiteral("Layers/Lane.vp"), R"({
        "type": "Track", "guid": "@lane", "name": "Lane", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@music", "documentId": "@music"}, "fieldGroups": @inheritAfter11,
        "components": {"tracktimeline": {"occurrenceOrdinalHighWater": 0, "clips": []}}})"}};

// Every difference between platforms and every Loop that generation 11 can no longer express.
const QMap<QString, QByteArray> kSchema10Differences{
    {QStringLiteral("Demo.hsp"), R"({
        "metadata": {"name": "Demo"},
        "audio": {"renderSampleRate": 48000, "channelConfig": 1, "defaultConversions": {}},
        "deployPlatforms": [
            {"id": "@windows", "name": "Windows", "basePlatform": "Windows"},
            {"id": "@android", "name": "Android", "basePlatform": "Android"}],
        "deployLanguages": ["English"], "defaultLanguage": "English", "sourceAssets": {}})"},
    {QStringLiteral("Busses/Master.vp"), R"({
        "type": "Bus", "guid": "@master", "name": "Master", "parentRef": {"kind": "root"},
        "components": {"bus": {"pan": 0}}, "playableProperties": @noProperties})"},
    {QStringLiteral("Busses/Reverb.vp"), R"({
        "type": "Bus", "guid": "@reverb", "name": "Reverb",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {"bus": {"pan": 0}},
        "playableProperties": {
            "presence": "0000000000000080",
            "sends": [{"targetBusRef": {"id": "@voice", "documentId": "@voice"}, "sendLevel": -10}],
            "platformOverrides": [{"platformId": "@windows", "presence": "0000000000000080", "sends": []}]}})"},
    {QStringLiteral("Busses/Voice.vp"), R"({
        "type": "Bus", "guid": "@voice", "name": "Voice",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {"bus": {"pan": 0}},
        "playableProperties": {
            "presence": "0000000000000080",
            "sends": [{"targetBusRef": {"id": "@sfx", "documentId": "@sfx"}, "sendLevel": -9}]}})"},
    {QStringLiteral("Busses/Sfx.vp"), R"({
        "type": "Bus", "guid": "@sfx", "name": "Sfx",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {
            "bus": {"pan": 0},
            "mixnode": {
                "effects": [
                    {
                        "guid": "@slot", "mode": "preset",
                        "effectRef": {"id": "@limiter", "documentId": "@limiter"}}],
                "effectsPlatforms": {
                    "@android": [
                        {
                            "guid": "@slotAndroid", "mode": "preset",
                            "effectRef": {"id": "@limiter", "documentId": "@limiter"}}]}}},
        "playableProperties": {
            "presence": "0000000000000080",
            "sends": [
                {"targetBusRef": {"id": "@reverb", "documentId": "@reverb"}, "sendLevel": -6},
                {
                    "targetBusRef": {"id": "@reverb", "documentId": "@reverb"}, "sendLevel": 0,
                    "type": "Sidechain", "duckTarget": true}],
            "platformOverrides": [{"platformId": "@android", "presence": "0000000000000080", "sends": []}]}})"},
    {QStringLiteral("Effects/Limiter.vp"), R"({
        "type": "Effect", "guid": "@limiter", "name": "Limiter", "parentRef": {"kind": "root"},
        "components": {"effect": {"type": "limiter", "parameters": [-1, 5]}}})"},
    {QStringLiteral("Variables/State.vp"), R"({
        "type": "Variable", "guid": "@state", "name": "State", "parentRef": {"kind": "root"},
        "components": {
            "variable": {
                "kind": 0, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0,
                "labels": [{"id": "@idle", "anchor": 0, "name": "Idle"}]}}})"},
    {QStringLiteral("Variables/Mood.vp"), R"({
        "type": "Variable", "guid": "@mood", "name": "Mood", "parentRef": {"kind": "root"},
        "components": {
            "variable": {
                "kind": 0, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0,
                "labels": [{"id": "@calm", "anchor": 0, "name": "Calm"}]}}})"},
    {QStringLiteral("Variables/Heat.vp"), R"({
        "type": "Variable", "guid": "@heat", "name": "Heat", "parentRef": {"kind": "root"},
        "components": {"variable": {"kind": 1, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0}}})"},
    {QStringLiteral("Variables/Rain.vp"), R"({
        "type": "Variable", "guid": "@rain", "name": "Rain", "parentRef": {"kind": "root"},
        "components": {"variable": {"kind": 1, "rangeMin": 0, "rangeMax": 1, "defaultValue": 0}}})"},
    {QStringLiteral("Layers/Main.vp"), R"({
        "type": "Layer", "guid": "@layer", "name": "Main", "order": 0, "children": [],
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true, "values": {"outputBusRef": "@sfx", "outputBusVolume": -1}},
                "send": {
                    "inherit": true,
                    "values": {
                        "sends": [
                            {"targetBusID": "@reverb", "sendLevel": -6},
                            {"targetBusID": "@voice", "sendLevel": -3, "type": "Sidechain", "duckTarget": true}]}},
                "spatialRating": {"inherit": true, "values": @spatialDefaults},
                "effect": {"inherit": true, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}}},
            "platforms": {
                "@android": {
                    "output": {"values": {"outputBusRef": "@voice"}},
                    "send": {
                        "values": {
                            "sends": [
                                {"targetBusID": "@reverb", "sendLevel": -9},
                                {"targetBusID": "@sfx", "sendLevel": -12},
                                {
                                    "targetBusID": "@voice", "sendLevel": -5, "type": "Sidechain",
                                    "duckTarget": false}]}}}}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Steps.vp"), R"({
        "type": "Container", "guid": "@steps", "name": "Steps", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true}, "send": {"inherit": true}, "spatialRating": {"inherit": true},
                "effect": {"inherit": true}, "conversion": {"inherit": true}},
            "platforms": {
                "@android": {
                    "output": {"inherit": false, "values": {"outputBusRef": "@voice", "outputBusVolume": -2}}}}},
        "components": {
            "selection": {
                "mode": 0, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "shared": {
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0, "matchAxes": [],
                        "blendAxes": [],
                        "entries": [
                            {
                                "childGuid": "@second", "stableMemberOrdinal": 0,
                                "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                                "curves": []}],
                        "matchRows": []},
                    "platforms": {}}}},
        "playableProperties": {
            "presence": "0000000000000008", "loopCount": 3,
            "platformOverrides": [{"platformId": "@android", "presence": "0000000000000008", "loopCount": 0}]}})"},
    {QStringLiteral("Layers/Second.vp"), R"({
        "type": "Sound", "guid": "@second", "name": "Second", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@steps", "documentId": "@steps"}, "fieldGroups": @inheritAll10,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Shot.vp"), R"({
        "type": "Sound", "guid": "@shot", "name": "Shot", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": false, "values": {"outputBusRef": "@voice", "outputBusVolume": 0}},
                "send": {"inherit": true}, "spatialRating": {"inherit": true}, "effect": {"inherit": true},
                "conversion": {"inherit": true}},
            "platforms": {"@windows": {"output": {"values": {"outputBusRef": "@master"}}}}},
        "playableProperties": {"presence": "0000000000000018", "loopCount": 2, "streamingMode": 1}})"},
    {QStringLiteral("Layers/Mix.vp"), R"({
        "type": "Container", "guid": "@mix", "name": "Mix", "order": 2, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"}, "fieldGroups": @inheritAll10,
        "components": {
            "selection": {
                "mode": 5, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "shared": {
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 1, "matchAxes": ["@state"],
                        "blendAxes": [{"guid": "@heatRow", "variable": "@heat"}],
                        "entries": [
                            {
                                "childGuid": "@first", "stableMemberOrdinal": 0,
                                "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                                "curves": [
                                    {
                                        "blendGuid": "@heatRow", "order": 0, "points": [[0, 0], [1, 1]],
                                        "handles": [[0.25, 0, 0.75, 1]]}]}],
                        "matchRows": [
                            {"stableRuleOrdinal": 0, "target": "@first", "cells": [{"labelId": "@idle"}]}]},
                    "platforms": {
                        "@android": {
                            "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 2,
                            "matchAxes": ["@mood", "@state"],
                            "blendAxes": [{"guid": "@rainRow", "variable": "@rain"}],
                            "entries": [
                                {
                                    "childGuid": "@first", "stableMemberOrdinal": 0,
                                    "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                                    "curves": [
                                        {
                                            "blendGuid": "@rainRow", "order": 0, "points": [[0, 0], [1, 1]],
                                            "handles": [[0.25, 0, 0.75, 1]]}]}],
                            "matchRows": [
                                {"stableRuleOrdinal": 1, "target": null, "cells": [{"labelId": "@calm"}, null]}]}}}}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/First.vp"), R"({
        "type": "Sound", "guid": "@first", "name": "First", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@mix", "documentId": "@mix"}, "fieldGroups": @inheritAll10,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Theme.vp"), R"({
        "type": "Segment", "guid": "@theme", "name": "Theme", "order": 3, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"}, "fieldGroups": @inheritAll10,
        "components": {"segmenttimeline": {}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 2}})"},
    {QStringLiteral("Layers/Drums.vp"), R"({
        "type": "Track", "guid": "@drums", "name": "Drums", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@theme", "documentId": "@theme"}, "fieldGroups": @inheritAll10,
        "components": {
            "tracktimeline": {
                "occurrenceOrdinalHighWater": 1,
                "clips": [
                    {
                        "clipGuid": "@kickClip", "targetGuid": "@kick", "start": 100, "duration": 400,
                        "stableOccurrenceOrdinal": 0, "playableProperties": @noProperties}]}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 0}})"},
    {QStringLiteral("Layers/Kick.vp"), R"({
        "type": "Sound", "guid": "@kick", "name": "Kick", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@drums", "documentId": "@drums"}, "fieldGroups": @inheritAll10,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Pad.vp"), R"({
        "type": "Track", "guid": "@pad", "name": "Pad", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@theme", "documentId": "@theme"}, "fieldGroups": @inheritAll10,
        "components": {
            "tracktimeline": {
                "occurrenceOrdinalHighWater": 1,
                "clips": [
                    {
                        "clipGuid": "@padClip", "targetGuid": "@choice", "start": 50, "duration": 1000,
                        "stableOccurrenceOrdinal": 0, "playableProperties": @noProperties}]}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Chord.vp"), R"({
        "type": "Sound", "guid": "@choice", "name": "Chord", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@pad", "documentId": "@pad"}, "fieldGroups": @inheritAll10,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Solo.vp"), R"({
        "type": "Container", "guid": "@solo", "name": "Solo", "order": 1, "children": [],
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true, "values": {"outputBusRef": "@master", "outputBusVolume": 0}},
                "send": {"inherit": true, "values": {"sends": []}},
                "spatialRating": {"inherit": true, "values": @spatialDefaults},
                "effect": {"inherit": true, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}}}},
        "components": {
            "selection": {
                "mode": 2, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "shared": {
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0, "matchAxes": [],
                        "blendAxes": [],
                        "entries": [
                            {
                                "childGuid": "@soloChild", "stableMemberOrdinal": 0,
                                "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50}],
                                "curves": []}],
                        "matchRows": []},
                    "platforms": {}}}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 0}})"},
    {QStringLiteral("Layers/SoloChild.vp"), R"({
        "type": "Sound", "guid": "@soloChild", "name": "SoloChild", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@solo", "documentId": "@solo"}, "fieldGroups": @inheritAll10,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Actions/Play.vp"), R"({
        "type": "Action", "guid": "@action", "name": "Play", "parentRef": {"kind": "root"},
        "actions": [
            {"type": "Play", "delay": 0, "targetRef": {"id": "@steps", "documentId": "@steps"}},
            {"type": "Stop", "delay": 0, "fadeTime": 0, "targetRef": {"id": "@theme", "documentId": "@theme"}},
            {
                "type": "Reset", "delay": 0, "resetScope": "Emitter",
                "targetRef": {"id": "@steps", "documentId": "@steps"}}]})"}};

const QMap<QString, QByteArray> kSchema11Differences{
    {QStringLiteral("Actions/Play.vp"), R"({
        "type": "Action", "guid": "@action", "name": "Play", "parentRef": {"kind": "root"},
        "actions": [
            {"type": "Play", "delay": 0, "targetRef": {"id": "@stepsQueue", "documentId": "@stepsQueue"}},
            {
                "type": "Stop", "delay": 0, "fadeTime": 0,
                "targetRef": {"id": "@themeQueue", "documentId": "@themeQueue"}},
            {
                "type": "Reset", "delay": 0, "resetScope": "Emitter",
                "targetRef": {"id": "@steps", "documentId": "@steps"}}]})"},
    {QStringLiteral("Busses/Reverb.vp"), R"({
        "type": "Bus", "guid": "@reverb", "name": "Reverb",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {"bus": {"pan": 0}}, "playableProperties": @noProperties})"},
    {QStringLiteral("Busses/Sfx.vp"), R"({
        "type": "Bus", "guid": "@sfx", "name": "Sfx",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {
            "bus": {"pan": 0},
            "mixnode": {
                "effects": [
                    {
                        "guid": "@slot", "mode": "shared",
                        "effectRef": {"id": "@limiter", "documentId": "@limiter"}}],
                "effectsPlatforms": {
                    "@android": [
                        {
                            "guid": "@slotAndroid", "mode": "shared",
                            "effectRef": {"id": "@limiter", "documentId": "@limiter"}}]},
                "sidechains": [
                    {
                        "id": "@sfxKeysReverb", "platforms": {"@android": {"sendLevel": -96}},
                        "duckTarget": true, "sendLevel": 0,
                        "targetBusRef": {"id": "@reverb", "documentId": "@reverb"}}]}},
        "playableProperties": {
            "presence": "0000000000000080",
            "sends": [
                {
                    "targetBusRef": {"id": "@reverb", "documentId": "@reverb"}, "sendLevel": -6,
                    "id": "@sfxToReverb", "platforms": {"@android": {"sendLevel": -96}}}]}})"},
    {QStringLiteral("Busses/Voice.vp"), R"({
        "type": "Bus", "guid": "@voice", "name": "Voice",
        "parentRef": {"kind": "bus", "id": "@master", "documentId": "@master"},
        "components": {"bus": {"pan": 0}},
        "playableProperties": {
            "presence": "0000000000000080",
            "sends": [
                {"targetBusRef": {"id": "@sfx", "documentId": "@sfx"}, "sendLevel": -9, "id": "@voiceToSfx"}]}})"},
    {QStringLiteral("Layers/Chord.vp"), R"({
        "type": "Sound", "guid": "@choice", "name": "Chord", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@pad", "documentId": "@pad"}, "fieldGroups": @inheritAll11,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Drums.vp"), R"({
        "type": "Track", "guid": "@drums", "name": "Drums", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@drumsQueue", "documentId": "@drumsQueue"},
        "fieldGroups": @inheritAll11,
        "components": {
            "tracktimeline": {
                "occurrenceOrdinalHighWater": 1,
                "clips": [
                    {
                        "clipGuid": "@kickClip", "targetGuid": "@kick", "start": 100, "duration": 400,
                        "stableOccurrenceOrdinal": 0, "playableProperties": @noProperties}]}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Drums__@drumsQueue.vp"), R"({
        "type": "Container", "guid": "@drumsQueue", "name": "Drums", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@drumsTrack", "documentId": "@drumsTrack"},
        "components": {"selection": @drumsPlaylist, "spatial": {"spatializationMix": 1}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 0}, "fieldGroups": @inheritAll11})"},
    {QStringLiteral("Layers/Drums__@drumsTrack.vp"), R"({
        "type": "Track", "guid": "@drumsTrack", "name": "Drums", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@theme", "documentId": "@theme"},
        "components": {
            "spatial": {"spatializationMix": 1},
            "tracktimeline": {
                "clips": [
                    {
                        "playableProperties": @noProperties, "clipGuid": "@drumsClip",
                        "duration": 86400000000000, "stableOccurrenceOrdinal": 0, "start": 0,
                        "targetGuid": "@drumsQueue"}],
                "occurrenceOrdinalHighWater": 1}},
        "playableProperties": @noProperties, "fieldGroups": @inheritAll11})"},
    {QStringLiteral("Layers/First.vp"), R"({
        "type": "Sound", "guid": "@first", "name": "First", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@mix", "documentId": "@mix"}, "fieldGroups": @inheritAll11,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Kick.vp"), R"({
        "type": "Sound", "guid": "@kick", "name": "Kick", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@drums", "documentId": "@drums"}, "fieldGroups": @inheritAll11,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Main.vp"), R"({
        "type": "Layer", "guid": "@layer", "name": "Main", "order": 0, "children": [],
        "parentRef": {"kind": "root"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": true, "values": {"outputBusRef": "@sfx", "outputBusVolume": -1}},
                "send": {
                    "inherit": true,
                    "values": {
                        "sends": [
                            {
                                "targetBusID": "@reverb", "sendLevel": -6, "id": "@layerToReverb",
                                "platforms": {"@android": {"sendLevel": -9}}}]}},
                "spatialRating": {"inherit": true, "values": @spatialDefaults},
                "effect": {"inherit": true, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}},
                "mediaLoading": @mediaDefaults,
                "sidechain": {
                    "inherit": true,
                    "values": {
                        "sidechains": [
                            {
                                "id": "@layerToVoice",
                                "platforms": {"@android": {"duckTarget": false, "sendLevel": -5}},
                                "duckTarget": true, "sendLevel": -3, "targetBusID": "@voice"}]}}}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Mix.vp"), R"({
        "type": "Container", "guid": "@mix", "name": "Mix", "order": 2, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"}, "fieldGroups": @inheritAll11,
        "components": {
            "selection": {
                "mode": 5, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "blend": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first",
                                    "curves": [
                                        {
                                            "order": 0, "blendGuid": "@heatRow", "handles": [[0.25, 0, 0.75, 1]],
                                            "points": [[0, 0], [1, 1]]}],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0}],
                            "matchRows": []},
                        "platforms": {
                            "@android": {
                                "entries": [
                                    {
                                        "childGuid": "@first",
                                        "curves": [
                                            {
                                                "order": 0, "blendGuid": "@rainRow",
                                                "handles": [[0.25, 0, 0.75, 1]], "points": [[0, 0], [1, 1]]}],
                                        "occurrences": [
                                            {
                                                "order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0,
                                                "weight": 50}],
                                        "stableMemberOrdinal": 0}],
                                "matchRows": []}},
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 2},
                    "blendAxes": [
                        {"guid": "@heatRow", "variable": "@heat"}, {"guid": "@rainRow", "variable": "@rain"}],
                    "match": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0}],
                            "matchRows": [
                                {
                                    "cells": {"@state": {"labelId": "@idle"}}, "stableRuleOrdinal": 0,
                                    "target": "@first"}]},
                        "platforms": {
                            "@android": {
                                "entries": [],
                                "matchRows": [
                                    {
                                        "cells": {"@mood": {"labelId": "@calm"}}, "stableRuleOrdinal": 1,
                                        "target": null}]}},
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 2},
                    "matchAxes": ["@state", "@mood"],
                    "random": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0}],
                            "matchRows": []},
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 2},
                    "sequence": {
                        "shared": {
                            "entries": [
                                {
                                    "childGuid": "@first", "curves": [],
                                    "occurrences": [
                                        {"order": 0, "repeat": 1, "stableOccurrenceOrdinal": 0, "weight": 50}],
                                    "stableMemberOrdinal": 0}],
                            "matchRows": []},
                        "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 2}},
                "blendPlayType": 0}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Pad.vp"), R"({
        "type": "Track", "guid": "@pad", "name": "Pad", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@theme", "documentId": "@theme"}, "fieldGroups": @inheritAll11,
        "components": {
            "tracktimeline": {
                "occurrenceOrdinalHighWater": 1,
                "clips": [
                    {
                        "clipGuid": "@padClip", "targetGuid": "@choice", "start": 50, "duration": 1000,
                        "stableOccurrenceOrdinal": 0, "playableProperties": @noProperties}]}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Second.vp"), R"({
        "type": "Sound", "guid": "@second", "name": "Second", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@steps", "documentId": "@steps"}, "fieldGroups": @inheritAll11,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Shot.vp"), R"({
        "type": "Sound", "guid": "@shot", "name": "Shot", "order": 1, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": false, "values": {"outputBusRef": "@voice", "outputBusVolume": 0}},
                "send": {
                    "inherit": false,
                    "values": {
                        "sends": [
                            {
                                "id": "@layerToReverb", "platforms": {"@android": {"sendLevel": -9}},
                                "sendLevel": -6, "targetBusID": "@reverb"},
                            {
                                "id": "@layerToSfx", "platforms": {"@android": {"sendLevel": -12}},
                                "sendLevel": -96, "targetBusID": "@sfx"}]}},
                "spatialRating": {"inherit": true}, "effect": {"inherit": true}, "conversion": {"inherit": true},
                "mediaLoading": {"inherit": true},
                "sidechain": {
                    "inherit": false,
                    "values": {
                        "sidechains": [
                            {
                                "id": "@layerToVoice", "platforms": {"@android": {"sendLevel": -5}},
                                "duckTarget": false, "sendLevel": -3, "targetBusID": "@voice"}]}}}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 2}})"},
    {QStringLiteral("Layers/Solo.vp"), R"({
        "type": "Container", "guid": "@solo", "name": "Solo", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@soloQueue", "documentId": "@soloQueue"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": false, "values": {"outputBusRef": "@master", "outputBusVolume": 0}},
                "send": {"inherit": false, "values": {"sends": []}},
                "spatialRating": {"inherit": false, "values": @spatialDefaults},
                "effect": {"inherit": false, "values": {"effects": []}},
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}},
                "mediaLoading": @mediaDefaults, "sidechain": {"inherit": false, "values": {"sidechains": []}}}},
        "components": {
            "selection": {
                "mode": 2, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "blend": {"shared": @emptyTable, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "blendAxes": [],
                    "match": {"shared": @emptyTable, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "matchAxes": [],
                    "random": {
                        "shared": @onlySoloChild, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "sequence": {
                        "shared": @onlySoloChild, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0}},
                "blendPlayType": 0}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/SoloChild.vp"), R"({
        "type": "Sound", "guid": "@soloChild", "name": "SoloChild", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@solo", "documentId": "@solo"}, "fieldGroups": @inheritAll11,
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Solo__@soloQueue.vp"), R"({
        "type": "Container", "guid": "@soloQueue", "name": "Solo", "order": 1, "children": [],
        "parentRef": {"kind": "root"},
        "components": {"selection": @soloPlaylist, "spatial": {"spatializationMix": 1}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 0},
        "fieldGroups": {
            "shared": {
                "conversion": {"inherit": false, "values": {"settingsRef": "@none"}},
                "effect": {"inherit": false, "values": {"effects": []}}, "mediaLoading": @mediaDefaults,
                "output": {"inherit": false, "values": {"outputBusRef": "@master", "outputBusVolume": 0}},
                "send": {"inherit": false, "values": {"sends": []}},
                "sidechain": {"inherit": false, "values": {"sidechains": []}},
                "spatialRating": {"inherit": false, "values": @spatialDefaults}}}})"},
    {QStringLiteral("Layers/Steps.vp"), R"({
        "type": "Container", "guid": "@steps", "name": "Steps", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@stepsQueue", "documentId": "@stepsQueue"},
        "fieldGroups": {
            "shared": {
                "output": {"inherit": false, "values": {"outputBusRef": "@sfx", "outputBusVolume": -1}},
                "send": {"inherit": true}, "spatialRating": {"inherit": true}, "effect": {"inherit": true},
                "conversion": {"inherit": true}, "mediaLoading": {"inherit": true},
                "sidechain": {"inherit": true}},
            "platforms": {"@android": {"output": {"values": {"outputBusVolume": -2}}}}},
        "components": {
            "selection": {
                "mode": 0, "playType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {
                    "blend": {"shared": @emptyTable, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "blendAxes": [],
                    "match": {"shared": @emptyTable, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "matchAxes": [],
                    "random": {
                        "shared": @onlySecond, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0},
                    "sequence": {
                        "shared": @onlySecond, "occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0}},
                "blendPlayType": 0}},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Steps__@stepsQueue.vp"), R"({
        "type": "Container", "guid": "@stepsQueue", "name": "Steps", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "components": {"selection": @stepsPlaylist, "spatial": {"spatializationMix": 1}},
        "playableProperties": {
            "presence": "0000000000000008", "loopCount": 3,
            "platformOverrides": [{"presence": "0000000000000008", "loopCount": 0, "platformId": "@android"}]},
        "fieldGroups": @inheritAll11})"},
    {QStringLiteral("Layers/Theme.vp"), R"({
        "type": "Segment", "guid": "@theme", "name": "Theme", "order": 0, "children": [],
        "parentRef": {"kind": "item", "id": "@themeQueue", "documentId": "@themeQueue"},
        "fieldGroups": @inheritAll11, "components": {"segmenttimeline": @clock},
        "playableProperties": @noProperties})"},
    {QStringLiteral("Layers/Theme__@themeQueue.vp"), R"({
        "type": "Container", "guid": "@themeQueue", "name": "Theme", "order": 3, "children": [],
        "parentRef": {"kind": "item", "id": "@layer", "documentId": "@layer"},
        "components": {"selection": @themePlaylist, "spatial": {"spatializationMix": 1}},
        "playableProperties": {"presence": "0000000000000008", "loopCount": 2}, "fieldGroups": @inheritAll11})"}};

class ReleasedProject
{
public:
    ReleasedProject()
    {
        int next = 1;
        for (const auto* name : {"project", "windows", "android", "master", "effect", "layer", "choice", "first",
                                 "second", "music", "marker", "lane", "action", "state", "idle", "sfx", "reverb",
                                 "voice", "limiter", "slot", "slotAndroid", "mood", "calm", "heat", "rain", "heatRow",
                                 "rainRow", "steps", "shot", "mix", "theme", "drums", "pad", "kick", "kickClip",
                                 "padClip", "solo", "soloChild"})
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
        defineSchema11Names();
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
            {QStringLiteral("Conversions"), QStringLiteral("project.conversion")},
            {QStringLiteral("Effects"), QStringLiteral("project.effect")}};
        const auto project = names_.value(QStringLiteral("@project"));
        return {{QStringLiteral("type"), root ? QStringLiteral("project.root") : types.value(path.section('/', 0, 0))},
                {QStringLiteral("id"), root ? QJsonValue(project) : content.value(QStringLiteral("guid"))},
                {QStringLiteral("projectId"), project}, {QStringLiteral("schemaVersion"), schemaVersion}};
    }

private:
    void defineSchema11Names()
    {
        const auto derive = [&](const char* name, const char* owner, const QString& key) {
            define(name, derived(QUuid(resolve(QLatin1String(owner))), resolve(key).toUtf8()));
        };
        const auto queue = QStringLiteral("loop-migration/queue");
        derive("stepsQueue", "@steps", queue);
        derive("themeQueue", "@theme", queue);
        derive("drumsQueue", "@drums", queue);
        derive("soloQueue", "@solo", queue);
        derive("drumsTrack", "@drums", QStringLiteral("loop-migration/track"));
        derive("drumsClip", "@drumsTrack", QStringLiteral("clip"));
        derive("layerToReverb", "@layer", QStringLiteral("send/@reverb"));
        derive("layerToSfx", "@layer", QStringLiteral("send/@sfx"));
        derive("layerToVoice", "@layer", QStringLiteral("sidechain/@voice"));
        derive("sfxToReverb", "@sfx", QStringLiteral("send/@reverb"));
        derive("sfxKeysReverb", "@sfx", QStringLiteral("sidechain/@reverb"));
        derive("voiceToSfx", "@voice", QStringLiteral("send/@sfx"));

        define("noProperties", QStringLiteral(R"({"presence": "0000000000000000"})"));
        define("clock", QStringLiteral(
            R"({"time": {"base": "Absolute", "microsecondsPerQuarter": 500000, "numerator": 4, "denominator": 4}})"));
        define("mediaDefaults", QStringLiteral(
            R"({"inherit": false, "values": {"separateMediaFile": false, "stream": false}})"));
        define("spatialDefaults", resolve(QStringLiteral(R"({"spatialPanning": 0, "spatialIs3DEnabled": false,
            "spatialAttenuationRef": "@none", "spatialAttenuationDistanceScaling": 1})")));
        define("inheritAll10", QStringLiteral(R"({"shared": {"output": {"inherit": true}, "send": {"inherit": true},
            "spatialRating": {"inherit": true}, "effect": {"inherit": true}, "conversion": {"inherit": true}}})"));
        define("inheritAll11", QStringLiteral(R"({"shared": {"output": {"inherit": true}, "send": {"inherit": true},
            "sidechain": {"inherit": true}, "spatialRating": {"inherit": true}, "effect": {"inherit": true},
            "conversion": {"inherit": true}, "mediaLoading": {"inherit": true}}})"));
        define("inheritAfter11", QStringLiteral(R"({"shared": {"output": {"inherit": true}, "send": {"inherit": true},
            "sidechain": {"inherit": true}, "spatialRating": {"inherit": true},
            "effect": {"inherit": false, "values": {"effects": []}},
            "conversion": {"inherit": true}, "mediaLoading": {"inherit": true}}})"));
        define("emptyTable", QStringLiteral(R"({"entries": [], "matchRows": []})"));
        const auto only = [&](const char* child) {
            return resolve(QStringLiteral(R"({"entries": [{"childGuid": "%1", "stableMemberOrdinal": 0, "curves": [],
                "occurrences": [{"stableOccurrenceOrdinal": 0, "order": 0, "weight": 50, "repeat": 1}]}],
                "matchRows": []})").arg(QLatin1String(child)));
        };
        define("onlySecond", only("@second"));
        define("onlySoloChild", only("@soloChild"));
        for (const auto* name : {"steps", "theme", "drums", "solo"})
            define((QByteArray(name) + "Playlist").constData(), resolve(QStringLiteral(R"({
                "mode": 2, "playType": 1, "blendPlayType": 0, "matchResponse": 0, "blendResponse": 1,
                "selections": {"matchAxes": [], "blendAxes": [],
                    "random": {"occurrenceOrdinalHighWater": 0, "ruleOrdinalHighWater": 0, "shared": @emptyTable},
                    "sequence": {"occurrenceOrdinalHighWater": 1, "ruleOrdinalHighWater": 0, "shared": %1},
                    "match": {"occurrenceOrdinalHighWater": 0, "ruleOrdinalHighWater": 0, "shared": @emptyTable},
                    "blend": {"occurrenceOrdinalHighWater": 0, "ruleOrdinalHighWater": 0, "shared": @emptyTable}}})")
                .arg(only((QByteArray("@") + name).constData()))));
    }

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

QMap<QString, QByteArray> withChanges(QMap<QString, QByteArray> project, const QMap<QString, QByteArray>& changes)
{
    project.insert(changes);
    return project;
}

void expectMigration(const QMap<QString, QByteArray>& before, int from, const QMap<QString, QByteArray>& after, int to)
{
    const ReleasedProject project;
    QTemporaryDir source;
    QTemporaryDir staging;
    ASSERT_TRUE(source.isValid() && staging.isValid());
    const auto released = project.contents(before);
    for (auto file = released.cbegin(); file != released.cend(); ++file) {
        auto header = project.header(file.key(), file.value(), from);
        if (from < 10) {
            header.insert(QStringLiteral("savedStudioVersion"), QStringLiteral("0.9.4"));
            header.insert(QStringLiteral("propertyModel"), QStringLiteral("fieldGroupsV1"));
        } else if (file.key() == QStringLiteral("Demo.hsp")) {
            header.insert(QStringLiteral("studioVersion"), QStringLiteral("0.10.2"));
        }
        for (const auto* directory : {&source, &staging})
            ASSERT_NO_FATAL_FAILURE(write(directory->filePath(file.key()),
                {{QStringLiteral("harkenDocument"), header}, {QStringLiteral("content"), file.value()}}));
    }

    MigrationManager migrations;
    const QString projectFile = source.filePath(QStringLiteral("Demo.hsp"));
    const auto plan = migrations.planProject(source.path(), projectFile, from, to);
    ASSERT_TRUE(plan.ok) << qPrintable(plan.error);
    QString error;
    ASSERT_TRUE(migrations.migrateProject(plan, source.path(), staging.path(), projectFile, nullptr, &error))
        << qPrintable(error);

    const auto expected = project.contents(after);
    EXPECT_EQ(plan.writeSet, expected.keys());
    for (auto file = expected.cbegin(); file != expected.cend(); ++file) {
        SCOPED_TRACE(qPrintable(file.key()));
        const auto document = read(staging.filePath(file.key()));
        auto header = document.value(QStringLiteral("harkenDocument")).toObject();
        if (file.key() == QStringLiteral("Demo.hsp"))
            EXPECT_FALSE(header.take(QStringLiteral("studioVersion")).toString().isEmpty());
        EXPECT_EQ(header, project.header(file.key(), file.value(), to));
        EXPECT_EQ(document.value(QStringLiteral("content")).toObject(), file.value())
            << QJsonDocument(document.value(QStringLiteral("content")).toObject()).toJson().constData();
    }
}

class ReleasedProjectMigrationTest : public ::testing::TestWithParam<int> {};

TEST_P(ReleasedProjectMigrationTest, ProducesThePublishedSchema10Project)
{
    expectMigration(kReleasedProject, GetParam(), kSchema10Project, 10);
}

TEST_P(ReleasedProjectMigrationTest, ReachesSchema11InOneUpgrade)
{
    expectMigration(kReleasedProject, GetParam(), withChanges(kSchema10Project, kSchema11Changes), 11);
}

INSTANTIATE_TEST_SUITE_P(SchemaGenerations, ReleasedProjectMigrationTest, ::testing::Values(7, 8, 9));

TEST(ReleasedProjectSchema11, ProducesTheSameProjectFromSchema10)
{
    expectMigration(kSchema10Project, 10, withChanges(kSchema10Project, kSchema11Changes), 11);
}

TEST(ReleasedProjectSchema11, MergesPlatformDifferencesAndMovesLoopsToQueues)
{
    expectMigration(kSchema10Differences, 10, withChanges(kSchema10Differences, kSchema11Differences), 11);
}

}
