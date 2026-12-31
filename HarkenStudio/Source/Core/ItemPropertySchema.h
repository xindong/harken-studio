#pragma once

#include "PlayablePropertyAuthoringV1.h"
#include "FilterSemantics.h"
#include "Components/VEffect.h"
#include "harken_playable_properties/PlayablePropertyStudio.h"

#include <QJsonArray>
#include <QJsonObject>

namespace harken::studio {

inline QJsonObject setItemPropertySchema()
{
    QJsonArray propertyNames{
        QStringLiteral("notes"), QStringLiteral("volume"), QStringLiteral("mode"), QStringLiteral("playType"),
        QStringLiteral("variableResponse"),
        QStringLiteral("behavior"), QStringLiteral("selections"),
        QStringLiteral("loopCount"), QStringLiteral("sources"),
        QStringLiteral("scheduleOffsetSec"), QStringLiteral("distinguishLanguage"),
        QStringLiteral("clips"), QStringLiteral("markers"),
        QStringLiteral("exitFollowsContent"), QStringLiteral("time"),
        QStringLiteral("dimensions"), QStringLiteral("maxDistance"),
        QStringLiteral("kind"), QStringLiteral("range"), QStringLiteral("rangeMin"),
        QStringLiteral("rangeMax"), QStringLiteral("defaultValue"), QStringLiteral("labels"),
        QStringLiteral("transitions"), QStringLiteral("steps"), QStringLiteral("filter"),
        QStringLiteral("effects"), QStringLiteral("sidechains"),
        QStringLiteral("ignoreParentVoiceLimit"), QStringLiteral("voiceLimit"),
        QStringLiteral("voiceLimitEnabled"), QStringLiteral("voiceLimitMaxInstances"),
        QStringLiteral("voiceLimitScope"), QStringLiteral("voiceLimitBehavior")};
    for (const auto& field : FilterSemantics::fields())
        propertyNames.append(QLatin1String(field.field));
    for (const auto& field : VEffect::schema())
        propertyNames.append(field.field);
    for (const auto& field : harken::studio::PlayablePropertyAuthoringV1::fields()) {
        if (!PlayablePropertyAuthoringV1::isEditorExposed(field.id)) continue;
        const QString name = QString::fromLatin1(field.fieldName);
        if (!propertyNames.contains(name)) propertyNames.append(name);
    }
    QJsonObject schema{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{
            {QStringLiteral("id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("minLength"), 1},
                {QStringLiteral("description"), QStringLiteral("Object reference: guid, project path, Action:Name, or Variable:Name.")}}},
            {QStringLiteral("property"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), propertyNames}}},
            {QStringLiteral("override_operation"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("set_override"),
                    QStringLiteral("clear_override"),
                    QStringLiteral("clear_platform_override")}}}},
            {QStringLiteral("range_policy"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("stretch"), QStringLiteral("fix")}},
                {QStringLiteral("description"), QStringLiteral("Required for Variable range changes. Consumers are inspected after a policy is supplied. Stretch scales X coordinates and values proportionally; Fix clips curves at their existing X coordinates and clamps values.")}}},
            {QStringLiteral("allow_invalid_references"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("description"), QStringLiteral("Explicitly retain Match conditions made unreachable by a Variable range change.")}}},
            {QStringLiteral("platform_ids"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("items"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")}}}}},
            {QStringLiteral("occurrence_kind"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("track_clip"),
                    QStringLiteral("container_child")}}}},
            {QStringLiteral("occurrence_id"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("occurrence_target_id"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("occurrence_ordinal"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}, {QStringLiteral("maximum"), 4294967295.0}}},
            {QStringLiteral("undo_text"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("minLength"), 1}}},
            {QStringLiteral("value"), QJsonObject{}}
        }},
        {QStringLiteral("required"), QJsonArray{QStringLiteral("id"), QStringLiteral("property")}},
        {QStringLiteral("additionalProperties"), false},
        {QStringLiteral("propertyValues"), QJsonObject{
            {QStringLiteral("notes"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("variableResponse"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("enum"), QJsonArray{0, 1}},
                {QStringLiteral("description"), QStringLiteral("Response of the current Match or Blend mode to variable changes: 0 Fixed, 1 Live.")}}},
            {QStringLiteral("mode"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("enum"), QJsonArray{0, 2, 4, 5}},
                {QStringLiteral("description"), QStringLiteral("Container selection mode: 0 Random, 2 Sequence, 4 Match, 5 Blend.")}}},
            {QStringLiteral("playType"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("enum"), QJsonArray{0, 1}},
                {QStringLiteral("description"), QStringLiteral("Play type of the current mode. Random and Sequence: 0 Single, 1 Queue. Blend: 0 Simultaneous, 1 By Region. Not available in Match mode or for a Container inside a Segment.")}}},
            {QStringLiteral("steps"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("description"), QStringLiteral("Ordered Action steps. Use target_id (object reference: GUID or project path). get_action_definition.steps returns the editable array.")},
                {QStringLiteral("items"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("additionalProperties"), false},
                    {QStringLiteral("required"), QJsonArray{QStringLiteral("type")}},
                    {QStringLiteral("properties"), QJsonObject{
                        {QStringLiteral("type"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                        {QStringLiteral("target_id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                        {QStringLiteral("delay"), QJsonObject{{"type", "number"}, {"minimum", 0}, {"description", "Delay in milliseconds."}}},
                        {QStringLiteral("probability"), QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 100}, {"description", "Play trigger probability in percent. Omitted means 100."}}},
                        {QStringLiteral("fadeTime"), QJsonObject{{"type", "number"}, {"description", "Stop fade time in milliseconds."}}},
                        {QStringLiteral("value"), QJsonObject{{"type", "number"}, {"description", "SetVariable value."}}},
                        {QStringLiteral("scope"), QJsonObject{{"enum", QJsonArray{"Emitter", "Global"}}, {"description", "SetVariable scope."}}},
                        {QStringLiteral("resetScope"), QJsonObject{{"enum", QJsonArray{"Emitter", "Global"}}, {"description", "Reset scope."}}},
                        {QStringLiteral("quantize"), QJsonObject{{"type", "object"}, {"additionalProperties", false}, {"description",
                            "Play, Stop or Post Action timing with reference_id (object reference), timing and ifSilent."},
                            {"properties", QJsonObject{{"reference_id", QJsonObject{{"type", "string"}}},
                                {"timing", QJsonObject{{"enum", QJsonArray{"Immediate", "NextBeat", "NextBar", "NextMarker", "NaturalEnd", "CurrentLoopEnd", "EntryMarker", "ExitMarker"}}}},
                                {"ifSilent", QJsonObject{{"enum", QJsonArray{"Immediate", "Drop"}}}}}}}}
                    }}
                }}
            }},
            {QStringLiteral("dimensions"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("rowFields"), QJsonArray{
                    QStringLiteral("type"), QStringLiteral("points"), QStringLiteral("handles")}}}},
            {QStringLiteral("maxDistance"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")}, {QStringLiteral("minimum"), 0}}},
            {QStringLiteral("clips"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("description"), QStringLiteral("Track clips with rows and occurrenceOrdinalHighWater. Start is measured from the Entry Point, so it may be negative. It is in nanoseconds, or in ticks at 960 PPQ inside a Segment whose time base is Musical. Duration is positive, always in nanoseconds, and is the only clip length.")},
                {QStringLiteral("required"), QJsonArray{
                    QStringLiteral("rows"), QStringLiteral("occurrenceOrdinalHighWater")}}}},
            {QStringLiteral("markers"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("description"), QStringLiteral("Entry and Exit markers of a Segment, or of a Track outside Segments, with markerGuid, kind, name and position. Positions are in nanoseconds, or in ticks at 960 PPQ in a Segment whose time base is Musical. The Entry marker is the zero point: writing another Entry position moves the zero point there and shifts everything else. Without an Entry marker the zero point is the start of the content. Changing or removing Exit stops it from following the content. Exit must not come before Entry. Custom marker authoring is hidden.")}}},
            {QStringLiteral("exitFollowsContent"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("description"), QStringLiteral("Whether Exit stays at the end of the content of a Segment, or of a Track outside Segments, after every edit.")}}},
            {QStringLiteral("time"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("description"), QStringLiteral("Tempo, time signature and time base of a Segment: tempo in quarter notes per minute, timeSignature as \"4/4\", base as Absolute or Musical. Leave one out to keep it. When the tempo changes, clip starts and markers keep their time with base Absolute and their beat with base Musical; clips keep their length in both. Changing the base moves nothing and converts the stored positions; given together with a tempo, the base applies first.")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("tempo"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("minimum"), 1}, {QStringLiteral("maximum"), 999}}},
                    {QStringLiteral("timeSignature"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                    {QStringLiteral("base"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("Absolute"), QStringLiteral("Musical")}}}}}}}},
            {QStringLiteral("transitions"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("description"), QStringLiteral("Transition rules {rules}, used by a Queue outside Segments and by a Match Container with Live response; other Containers keep theirs, but refuse edits. source and target are \"Any\", \"None\" (nothing plays) or the GUID of a direct child; the most specific rule wins, source first. Any to Any is the default rule and always exists; None to None is not allowed. exitAt: Immediate, NextBeat, NextBar or ExitPoint; leave it out to follow the default, ExitPoint outside Segments and NextBeat inside. enterAt: EntryPoint or SamePosition. postExit plays the source after its Exit Point, preEntry the target before its Entry Point. whenLate: Postpone moves the sync point back until the target fits, StayOnTime keeps it. An option that cannot be met at playback becomes Immediate or EntryPoint. Fields that never apply are locked: a Queue always uses ExitPoint and EntryPoint, a Container inside a Segment always SamePosition, a None endpoint has no fade or tail of its own, and whenLate needs something to wait for; effectiveTransitions lists what each rule does.")}}},
            {QStringLiteral("volume"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
            {QStringLiteral("loopCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"), QStringLiteral("How often a Sound plays its audio, or a Queue its whole list; 0 is endless. Other objects have no loop.")}}},
            {QStringLiteral("scheduleOffsetSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}, {QStringLiteral("minimum"), 0}}},
            {QStringLiteral("distinguishLanguage"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
            {QStringLiteral("behavior"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("fields"), QJsonArray{
                    QStringLiteral("discipline"),
                    QStringLiteral("avoidRepeat"), QStringLiteral("memoryScope"),
                    QStringLiteral("resumeFromLast")}}}},
            {QStringLiteral("selections"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("description"), QStringLiteral("Complete selection lists. matchAxes (ordered Variable GUIDs) and blendAxes ({guid, variable}) are shared by every mode and every platform. random, sequence, match and blend each hold occurrenceOrdinalHighWater, ruleOrdinalHighWater, a shared list and optional platforms {platformId: list}; a platform list replaces the shared list of that mode on that platform as a whole, and mode picks the mode that plays. Every list has entries and matchRows. An entry holds its childGuid, stableMemberOrdinal, curves and occurrences {stableOccurrenceOrdinal, order, weight, repeat}: repeat is how many times Random and Sequence play that row each time it is chosen, 0 for endless; Match, Blend and Containers inside a Segment do not use it. matchRows are ordered Match rules {stableRuleOrdinal, target, cells}: stableRuleOrdinal is unique and below ruleOrdinalHighWater; target is the childGuid of an entry, or null for None, which plays nothing while the rule matches; cells maps a matchAxes Variable GUID to an integer Variable value or {labelId}, and a missing Variable matches any value. Curves name their blendAxes row with blendGuid.")},
                {QStringLiteral("required"), QJsonArray{QStringLiteral("matchAxes"), QStringLiteral("blendAxes"),
                                                        QStringLiteral("random"), QStringLiteral("sequence"),
                                                        QStringLiteral("match"), QStringLiteral("blend")}}}},
            {QStringLiteral("sources"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("required"), QJsonArray{
                    QStringLiteral("plain"), QStringLiteral("localized")}},
                {QStringLiteral("setFields"), QJsonArray{
                    QStringLiteral("entries"), QStringLiteral("active"),
                    QStringLiteral("platforms")}},
                {QStringLiteral("rowFields"), QJsonArray{
                    QStringLiteral("entryId"), QStringLiteral("sourceId"),
                    QStringLiteral("trimStartFrame"), QStringLiteral("trimEndFrame"),
                    QStringLiteral("fadeIn"), QStringLiteral("fadeOut"),
                    QStringLiteral("loopRegion"), QStringLiteral("loopProvenance"),
                    QStringLiteral("rangeContentHash"), QStringLiteral("name")}}}}
        }}
    };
    auto values = schema.value(QStringLiteral("propertyValues")).toObject();
    values.insert(QStringLiteral("filter"), QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("required"), QJsonArray{
            QStringLiteral("lowPass"), QStringLiteral("highPass"),
            QStringLiteral("lowShelf"), QStringLiteral("highShelf")}}});
    values.insert(QStringLiteral("ignoreParentVoiceLimit"), QJsonObject{{"type", "boolean"}, {"description",
        "Whether voices under this object ignore the voice limits of every object above it. Default false: they count toward those limits too. Shared by all platforms and unavailable on top-level objects."}});
    const QJsonObject voiceLimitFields{
        {"enabled", QJsonObject{{"type", "boolean"}, {"description",
            "Enable Own Limit: whether this object limits the voices under it. Applies together with parent limits unless ignoreParentVoiceLimit is true."}}},
        {"maxInstances", QJsonObject{{"type", "integer"},
            {"minimum", VoiceLimitSemantics::kMinInstances}, {"maximum", VoiceLimitSemantics::kMaxInstances}}},
        {"scope", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"global", "perEmitter"}}}},
        {"behavior", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"rejectNew", "stopOldest"}}, {"description",
            "When the limit is reached: rejectNew keeps current voices, stopOldest stops the oldest voice."}}}};
    values.insert(QStringLiteral("voiceLimit"), QJsonObject{{"type", "object"},
        {"description", "Complete own voice limit. Omitted from object data while it equals the default: disabled, 32, global, rejectNew. Platform overrides replace all four fields together."},
        {"properties", voiceLimitFields}, {"additionalProperties", false},
        {"required", QJsonArray{"enabled", "maxInstances", "scope", "behavior"}}});
    values.insert(QStringLiteral("voiceLimitEnabled"), voiceLimitFields.value("enabled"));
    values.insert(QStringLiteral("voiceLimitMaxInstances"), voiceLimitFields.value("maxInstances"));
    values.insert(QStringLiteral("voiceLimitScope"), voiceLimitFields.value("scope"));
    values.insert(QStringLiteral("voiceLimitBehavior"), voiceLimitFields.value("behavior"));
    for (const auto& field : FilterSemantics::fields())
        values.insert(QLatin1String(field.field), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), field.minimum},
            {QStringLiteral("maximum"), field.maximum}});
    for (const auto& field : VEffect::schema())
        values.insert(field.field, QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), field.min.toDouble()},
            {QStringLiteral("maximum"), field.max.toDouble()}});
    schema.insert(QStringLiteral("propertyValues"), values);
    return schema;
}

}
