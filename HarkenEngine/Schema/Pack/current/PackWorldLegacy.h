#ifndef HARKEN_PACK_WORLD_LEGACY_H
#define HARKEN_PACK_WORLD_LEGACY_H

#include "PackWorldBody.h"

// Wire layouts for the legacy Container, Track, Segment and Transition
// tables. Existing packs and replay tools depend on these exact sizes and
// offsets. Music bodies use PackMusicBody.h and require empty legacy tables.

#define HK_PACK_BODY_WORLD_CHILD_TIMING_INLINE_SOUND 1u
#define HK_PACK_BODY_WORLD_CHILD_TIMING_SCHEDULE_REFERENCE 2u

typedef struct HkPackBodyWorldChildHeader {
    HkPackBodyWorldPlayableRef playable;
    uint32_t stableChildOrdinal;
    uint32_t authoredStableOrder;
    uint32_t frequencyWeight;
    uint32_t orderWeight;
    uint32_t queueStopPolicy;
    uint32_t reserved;
    uint32_t timingKind;
    uint32_t timingReserved;
} HkPackBodyWorldChildHeader;
HK_PACK_SIZE(HkPackBodyWorldChildHeader, 96);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, playable, 0);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, stableChildOrdinal, 64);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, authoredStableOrder, 68);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, frequencyWeight, 72);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, orderWeight, 76);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, queueStopPolicy, 80);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, reserved, 84);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, timingKind, 88);
HK_PACK_OFFSET(HkPackBodyWorldChildHeader, timingReserved, 92);

#pragma pack(push, 1)
typedef struct HkPackBodyWorldContainerHeader {
    HkPackObjectId containerStableId;
    uint64_t programSemanticFingerprint;
    uint32_t mode;
    uint32_t randomDiscipline;
    uint32_t memoryScope;
    uint32_t retriggerPolicy;
    uint32_t resetPolicy;
    uint32_t sequenceEndPolicy;
    uint32_t queueCycle;
    uint32_t queueSplice;
    uint32_t queueCycleCount;
    uint8_t resumePosition;
    uint8_t reserved[3];
    uint32_t avoidLastN;
    uint32_t initialSequenceCursor;
    uint32_t discreteTiming;
    uint32_t continuousTiming;
    uint32_t continuousNormalization;
    uint32_t evaluationPeriodFrames;
    uint32_t envelopeFrames;
    uint32_t maxActiveRows;
    uint32_t maxLiveRows;
    uint32_t childCount;
    uint32_t curveCount;
    uint32_t discreteAxisCount;
    uint32_t discreteRowCount;
    uint32_t continuousAxisCount;
    uint32_t continuousRowCount;
    uint32_t transitionProgramIndex;
    uint32_t authoredStableOrder;
} HkPackBodyWorldContainerHeader;
#pragma pack(pop)
HK_PACK_SIZE(HkPackBodyWorldContainerHeader, 132);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, containerStableId, 0);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, programSemanticFingerprint, 16);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, mode, 24);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, randomDiscipline, 28);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, memoryScope, 32);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, retriggerPolicy, 36);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, resetPolicy, 40);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, sequenceEndPolicy, 44);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, queueCycle, 48);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, queueSplice, 52);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, queueCycleCount, 56);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, resumePosition, 60);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, reserved, 61);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, avoidLastN, 64);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, initialSequenceCursor, 68);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, discreteTiming, 72);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, continuousTiming, 76);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, continuousNormalization, 80);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, evaluationPeriodFrames, 84);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, envelopeFrames, 88);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, maxActiveRows, 92);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, maxLiveRows, 96);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, childCount, 100);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, curveCount, 104);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, discreteAxisCount, 108);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, discreteRowCount, 112);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, continuousAxisCount, 116);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, continuousRowCount, 120);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, transitionProgramIndex, 124);
HK_PACK_OFFSET(HkPackBodyWorldContainerHeader, authoredStableOrder, 128);

typedef struct HkPackBodyWorldContinuousCell {
    uint32_t kind;
    float lower;
    float upper;
    uint8_t lowerInclusive;
    uint8_t upperInclusive;
    uint16_t reserved;
    uint32_t leftCurveLocalId;
    uint32_t rightCurveLocalId;
} HkPackBodyWorldContinuousCell;
HK_PACK_SIZE(HkPackBodyWorldContinuousCell, 24);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, kind, 0);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, lower, 4);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, upper, 8);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, lowerInclusive, 12);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, upperInclusive, 13);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, reserved, 14);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, leftCurveLocalId, 16);
HK_PACK_OFFSET(HkPackBodyWorldContinuousCell, rightCurveLocalId, 20);

typedef struct HkPackBodyWorldContinuousGridHeader {
    uint32_t stableRowOrdinal;
    uint32_t authoredStableOrder;
    uint32_t childStableOrdinal;
    uint32_t cellCount;
} HkPackBodyWorldContinuousGridHeader;
HK_PACK_SIZE(HkPackBodyWorldContinuousGridHeader, 16);
HK_PACK_OFFSET(HkPackBodyWorldContinuousGridHeader, stableRowOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyWorldContinuousGridHeader, authoredStableOrder, 4);
HK_PACK_OFFSET(HkPackBodyWorldContinuousGridHeader, childStableOrdinal, 8);
HK_PACK_OFFSET(HkPackBodyWorldContinuousGridHeader, cellCount, 12);

typedef struct HkPackBodyWorldCurveHandle {
    float h1x;
    float h1y;
    float h2x;
    float h2y;
} HkPackBodyWorldCurveHandle;
HK_PACK_SIZE(HkPackBodyWorldCurveHandle, 16);
HK_PACK_OFFSET(HkPackBodyWorldCurveHandle, h1x, 0);
HK_PACK_OFFSET(HkPackBodyWorldCurveHandle, h1y, 4);
HK_PACK_OFFSET(HkPackBodyWorldCurveHandle, h2x, 8);
HK_PACK_OFFSET(HkPackBodyWorldCurveHandle, h2y, 12);

typedef struct HkPackBodyWorldCurveHeader {
    uint32_t curveLocalId;
    uint32_t pointCount;
} HkPackBodyWorldCurveHeader;
HK_PACK_SIZE(HkPackBodyWorldCurveHeader, 8);
HK_PACK_OFFSET(HkPackBodyWorldCurveHeader, curveLocalId, 0);
HK_PACK_OFFSET(HkPackBodyWorldCurveHeader, pointCount, 4);

typedef struct HkPackBodyWorldCurvePoint {
    float x;
    float y;
} HkPackBodyWorldCurvePoint;
HK_PACK_SIZE(HkPackBodyWorldCurvePoint, 8);
HK_PACK_OFFSET(HkPackBodyWorldCurvePoint, x, 0);
HK_PACK_OFFSET(HkPackBodyWorldCurvePoint, y, 4);

typedef struct HkPackBodyWorldDiscreteCell {
    uint32_t kind;
    int32_t exactValue;
} HkPackBodyWorldDiscreteCell;
HK_PACK_SIZE(HkPackBodyWorldDiscreteCell, 8);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteCell, kind, 0);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteCell, exactValue, 4);

typedef struct HkPackBodyWorldDiscreteGridHeader {
    uint32_t stableRowOrdinal;
    uint32_t authoredStableOrder;
    uint32_t childStableOrdinal;
    uint32_t cellCount;
} HkPackBodyWorldDiscreteGridHeader;
HK_PACK_SIZE(HkPackBodyWorldDiscreteGridHeader, 16);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteGridHeader, stableRowOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteGridHeader, authoredStableOrder, 4);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteGridHeader, childStableOrdinal, 8);
HK_PACK_OFFSET(HkPackBodyWorldDiscreteGridHeader, cellCount, 12);

typedef struct HkPackBodyWorldFade {
    uint8_t active;
    uint8_t reserved[3];
    uint32_t durationFrames;
    uint32_t curveLocalId;
} HkPackBodyWorldFade;
HK_PACK_SIZE(HkPackBodyWorldFade, 12);
HK_PACK_OFFSET(HkPackBodyWorldFade, active, 0);
HK_PACK_OFFSET(HkPackBodyWorldFade, reserved, 1);
HK_PACK_OFFSET(HkPackBodyWorldFade, durationFrames, 4);
HK_PACK_OFFSET(HkPackBodyWorldFade, curveLocalId, 8);

typedef struct HkPackBodyWorldGridAxis {
    uint32_t stableAxisOrdinal;
    uint32_t authoredColumnOrder;
    HkPackObjectId variableId;
} HkPackBodyWorldGridAxis;
HK_PACK_SIZE(HkPackBodyWorldGridAxis, 24);
HK_PACK_OFFSET(HkPackBodyWorldGridAxis, stableAxisOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyWorldGridAxis, authoredColumnOrder, 4);
HK_PACK_OFFSET(HkPackBodyWorldGridAxis, variableId, 8);

typedef struct HkPackBodyWorldInlineSound {
    HkPackBodyWorldTime startOffset;
    HkPackBodyWorldTime duration;
    uint32_t loopCount;
    uint8_t loopRegionPresent;
    uint8_t reserved[3];
    HkPackBodyWorldTime loopStart;
    HkPackBodyWorldTime loopEnd;
} HkPackBodyWorldInlineSound;
HK_PACK_SIZE(HkPackBodyWorldInlineSound, 72);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, startOffset, 0);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, duration, 16);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, loopCount, 32);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, loopRegionPresent, 36);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, reserved, 37);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, loopStart, 40);
HK_PACK_OFFSET(HkPackBodyWorldInlineSound, loopEnd, 56);

typedef struct HkPackBodyWorldMarker {
    HkPackObjectId stableMarkerId;
    uint32_t markerId;
    uint32_t markerKind;
    uint64_t position;
} HkPackBodyWorldMarker;
HK_PACK_SIZE(HkPackBodyWorldMarker, 32);
HK_PACK_OFFSET(HkPackBodyWorldMarker, stableMarkerId, 0);
HK_PACK_OFFSET(HkPackBodyWorldMarker, markerId, 16);
HK_PACK_OFFSET(HkPackBodyWorldMarker, markerKind, 20);
HK_PACK_OFFSET(HkPackBodyWorldMarker, position, 24);

typedef struct HkPackBodyWorldPathStep {
    HkPackBodyWorldPlayableRef playable;
    uint32_t stableChildOrdinal;
    uint32_t reserved;
    HkPackObjectId trackId;
    HkPackObjectId clipId;
    uint64_t clipGuidHigh;
    uint64_t clipGuidLow;
} HkPackBodyWorldPathStep;
HK_PACK_SIZE(HkPackBodyWorldPathStep, 120);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, playable, 0);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, stableChildOrdinal, 64);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, reserved, 68);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, trackId, 72);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, clipId, 88);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, clipGuidHigh, 104);
HK_PACK_OFFSET(HkPackBodyWorldPathStep, clipGuidLow, 112);

typedef struct HkPackBodyWorldPlacement {
    uint32_t stablePlacementOrdinal;
    uint32_t stableOccurrenceOrdinal;
    HkPackBodyWorldPlayableRef content;
    uint64_t authoredStart;
    uint64_t authoredDuration;
    uint64_t authoredFadeIn;
    uint64_t authoredFadeOut;
    HkPackObjectId clipId;
    uint64_t clipGuidHigh;
    uint64_t clipGuidLow;
} HkPackBodyWorldPlacement;
HK_PACK_SIZE(HkPackBodyWorldPlacement, 136);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, stablePlacementOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, stableOccurrenceOrdinal, 4);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, content, 8);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, authoredStart, 72);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, authoredDuration, 80);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, authoredFadeIn, 88);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, authoredFadeOut, 96);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, clipId, 104);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, clipGuidHigh, 120);
HK_PACK_OFFSET(HkPackBodyWorldPlacement, clipGuidLow, 128);

typedef struct HkPackBodyWorldScheduleKey {
    uint32_t kind;
    uint32_t reserved;
    HkPackObjectId stableId;
    uint64_t scheduleSemanticFingerprint;
} HkPackBodyWorldScheduleKey;
HK_PACK_SIZE(HkPackBodyWorldScheduleKey, 32);
HK_PACK_OFFSET(HkPackBodyWorldScheduleKey, kind, 0);
HK_PACK_OFFSET(HkPackBodyWorldScheduleKey, reserved, 4);
HK_PACK_OFFSET(HkPackBodyWorldScheduleKey, stableId, 8);
HK_PACK_OFFSET(HkPackBodyWorldScheduleKey, scheduleSemanticFingerprint, 24);

typedef struct HkPackBodyWorldSegmentEntryTimeline {
    HkPackObjectId stableMarkerId;
    uint64_t position;
    uint64_t contentStart;
    uint64_t contentEnd;
    uint64_t nominalStart;
    uint64_t nominalEnd;
} HkPackBodyWorldSegmentEntryTimeline;
HK_PACK_SIZE(HkPackBodyWorldSegmentEntryTimeline, 56);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, stableMarkerId, 0);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, position, 16);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, contentStart, 24);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, contentEnd, 32);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, nominalStart, 40);
HK_PACK_OFFSET(HkPackBodyWorldSegmentEntryTimeline, nominalEnd, 48);

typedef struct HkPackBodyWorldSegmentHeader {
    HkPackBodyWorldPlayableRef rootDefinition;
    uint64_t scheduleSemanticFingerprint;
    uint32_t timeKind;
    uint32_t startPointKind;
    uint32_t startMarkerId;
    uint32_t reserved;
    uint64_t microsPerQuarter;
    uint32_t meterNumerator;
    uint32_t meterDenominator;
    uint32_t trackRefCount;
    uint32_t markerCount;
} HkPackBodyWorldSegmentHeader;
HK_PACK_SIZE(HkPackBodyWorldSegmentHeader, 112);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, rootDefinition, 0);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, scheduleSemanticFingerprint, 64);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, timeKind, 72);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, startPointKind, 76);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, startMarkerId, 80);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, reserved, 84);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, microsPerQuarter, 88);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, meterNumerator, 96);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, meterDenominator, 100);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, trackRefCount, 104);
HK_PACK_OFFSET(HkPackBodyWorldSegmentHeader, markerCount, 108);

typedef struct HkPackBodyWorldTrackHeader {
    HkPackBodyWorldPlayableRef rootDefinition;
    uint64_t scheduleSemanticFingerprint;
    uint32_t placementCount;
    uint32_t reserved;
} HkPackBodyWorldTrackHeader;
HK_PACK_SIZE(HkPackBodyWorldTrackHeader, 80);
HK_PACK_OFFSET(HkPackBodyWorldTrackHeader, rootDefinition, 0);
HK_PACK_OFFSET(HkPackBodyWorldTrackHeader, scheduleSemanticFingerprint, 64);
HK_PACK_OFFSET(HkPackBodyWorldTrackHeader, placementCount, 72);
HK_PACK_OFFSET(HkPackBodyWorldTrackHeader, reserved, 76);

typedef struct HkPackBodyWorldTrackRef {
    HkPackBodyWorldPlayableRef trackDefinition;
    uint64_t trackScheduleSemanticFingerprint;
    uint32_t stableTrackOrdinal;
    uint32_t reserved;
} HkPackBodyWorldTrackRef;
HK_PACK_SIZE(HkPackBodyWorldTrackRef, 80);
HK_PACK_OFFSET(HkPackBodyWorldTrackRef, trackDefinition, 0);
HK_PACK_OFFSET(HkPackBodyWorldTrackRef, trackScheduleSemanticFingerprint, 64);
HK_PACK_OFFSET(HkPackBodyWorldTrackRef, stableTrackOrdinal, 72);
HK_PACK_OFFSET(HkPackBodyWorldTrackRef, reserved, 76);

typedef struct HkPackBodyWorldTransitionHeader {
    HkPackObjectId ownerContainerStableId;
    uint32_t ruleCount;
    uint32_t defaultRuleIndex;
    uint32_t downwardPathStepCount;
    uint32_t maxContainerDescent;
    uint32_t maxOwnerAscent;
    uint32_t watchFallback;
} HkPackBodyWorldTransitionHeader;
HK_PACK_SIZE(HkPackBodyWorldTransitionHeader, 40);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, ownerContainerStableId, 0);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, ruleCount, 16);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, defaultRuleIndex, 20);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, downwardPathStepCount, 24);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, maxContainerDescent, 28);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, maxOwnerAscent, 32);
HK_PACK_OFFSET(HkPackBodyWorldTransitionHeader, watchFallback, 36);

typedef struct HkPackBodyWorldTransitionRule {
    uint32_t stableRuleOrdinal;
    uint8_t sourceAny;
    uint8_t targetAny;
    uint8_t bridgePresent;
    uint8_t reserved;
    HkPackBodyWorldPlayableRef source;
    HkPackBodyWorldPlayableRef target;
    uint32_t sourceExit;
    uint32_t targetEntry;
    HkPackBodyWorldPlayableRef bridge;
    HkPackBodyWorldFade sourceFade;
    HkPackBodyWorldFade bridgeFadeIn;
    HkPackBodyWorldFade bridgeFadeOut;
    HkPackBodyWorldFade targetFade;
    uint64_t requiredClockFingerprint;
    HkPackObjectId requiredMarkerStableId;
    uint64_t samePositionCompatibilityFingerprint;
    uint32_t authoredStableOrder;
    uint32_t reserved2;
} HkPackBodyWorldTransitionRule;
HK_PACK_SIZE(HkPackBodyWorldTransitionRule, 296);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, stableRuleOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, sourceAny, 4);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, targetAny, 5);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, bridgePresent, 6);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, reserved, 7);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, source, 8);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, target, 72);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, sourceExit, 136);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, targetEntry, 140);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, bridge, 144);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, sourceFade, 208);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, bridgeFadeIn, 220);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, bridgeFadeOut, 232);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, targetFade, 244);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, requiredClockFingerprint, 256);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, requiredMarkerStableId, 264);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, samePositionCompatibilityFingerprint, 280);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, authoredStableOrder, 288);
HK_PACK_OFFSET(HkPackBodyWorldTransitionRule, reserved2, 292);

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldTrack[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldTrackHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldPlacement, HkPackBodyWorldTrackHeader, placementCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldSegment[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldSegmentHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldTrackRef, HkPackBodyWorldSegmentHeader, trackRefCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldMarker, HkPackBodyWorldSegmentHeader, markerCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldSegmentEntryScheduling[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldSegmentHeader),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldSegmentEntryTimeline),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldTrackRef, HkPackBodyWorldSegmentHeader, trackRefCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldMarker, HkPackBodyWorldSegmentHeader, markerCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldCurve[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldCurveHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldCurvePoint, HkPackBodyWorldCurveHeader, pointCount),
    HK_PACK_STREAM_RECORD_EACH_LESS_ONE(HkPackBodyWorldCurveHandle, HkPackBodyWorldCurveHeader, pointCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldChild[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldChildHeader),
    HK_PACK_STREAM_RECORD_WHEN(HkPackBodyWorldInlineSound, HkPackBodyWorldChildHeader, timingKind, HK_PACK_BODY_WORLD_CHILD_TIMING_INLINE_SOUND),
    HK_PACK_STREAM_RECORD_WHEN(HkPackBodyWorldScheduleKey, HkPackBodyWorldChildHeader, timingKind, HK_PACK_BODY_WORLD_CHILD_TIMING_SCHEDULE_REFERENCE),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldDiscreteGrid[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldDiscreteGridHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldDiscreteCell, HkPackBodyWorldDiscreteGridHeader, cellCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldContinuousGrid[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldContinuousGridHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldContinuousCell, HkPackBodyWorldContinuousGridHeader, cellCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldContainer[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldContainerHeader),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldCurve, HkPackBodyWorldContainerHeader, curveCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldChild, HkPackBodyWorldContainerHeader, childCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldGridAxis, HkPackBodyWorldContainerHeader, discreteAxisCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldDiscreteGrid, HkPackBodyWorldContainerHeader, discreteRowCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldGridAxis, HkPackBodyWorldContainerHeader, continuousAxisCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldContinuousGrid, HkPackBodyWorldContainerHeader, continuousRowCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldTransition[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldTransitionHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldPathStep, HkPackBodyWorldTransitionHeader, downwardPathStepCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldTransitionRule, HkPackBodyWorldTransitionHeader, ruleCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorld[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldPrefix),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldActionCapacity),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldStructuralCount),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldCapacity),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldProjectId),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldVariableHeader, HkPackBodyWorldPrefix, variableCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldProperty, HkPackBodyWorldPrefix, playablePropertyProgramCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldOccurrence, HkPackBodyWorldPrefix, playableOccurrencePropertyCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldTrack, HkPackBodyWorldPrefix, trackScheduleCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldSegment, HkPackBodyWorldPrefix, segmentScheduleCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldContainer, HkPackBodyWorldPrefix, containerCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldTransition, HkPackBodyWorldPrefix, transitionProgramCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldAction, HkPackBodyWorldActionCapacity, actionCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldEntryScheduling[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyWorldPrefix),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldActionCapacity),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldStructuralCount),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldCapacity),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldProjectId),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldVariableHeader, HkPackBodyWorldPrefix, variableCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldProperty, HkPackBodyWorldPrefix, playablePropertyProgramCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldOccurrence, HkPackBodyWorldPrefix, playableOccurrencePropertyCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldTrack, HkPackBodyWorldPrefix, trackScheduleCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldSegmentEntryScheduling, HkPackBodyWorldPrefix, segmentScheduleCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldContainer, HkPackBodyWorldPrefix, containerCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldTransition, HkPackBodyWorldPrefix, transitionProgramCount),
    HK_PACK_STREAM_NESTED_EACH(hkPackStreamBodyWorldAction, HkPackBodyWorldActionCapacity, actionCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyWorldSignalRelations[] = {
    HK_PACK_STREAM_NESTED(hkPackStreamBodyWorld),
    HK_PACK_STREAM_RECORD(HkPackBodyWorldSignalCounts),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldSignalRelation, HkPackBodyWorldSignalCounts, signalRelationCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyWorldSignalReceiver, HkPackBodyWorldSignalCounts, signalReceiverCount),
};

HK_PACK_TABLE HkPackStreamStep hkPackStreamCanonicalDefinitionPartition[] = {
    HK_PACK_STREAM_RECORD(HkPackCanonicalPartitionHeader),
    HK_PACK_STREAM_NESTED_WHEN(hkPackStreamBodyWorld, HkPackCanonicalPartitionHeader, bodyVintage, HK_PACK_SHIPPING_BODY_VINTAGE),
    HK_PACK_STREAM_NESTED_WHEN(hkPackStreamBodyWorldEntryScheduling, HkPackCanonicalPartitionHeader, bodyVintage, HK_PACK_ENTRY_SCHEDULING_BODY_VINTAGE),
    HK_PACK_STREAM_NESTED_WHEN(hkPackStreamBodyWorldSignalRelations, HkPackCanonicalPartitionHeader, bodyVintage, HK_PACK_SIGNAL_RELATIONS_BODY_VINTAGE),
};

#endif
