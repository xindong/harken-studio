#ifndef HARKEN_PACK_MUSIC_BODY_H
#define HARKEN_PACK_MUSIC_BODY_H

#include "PackWorldTypes.h"

#define HK_PACK_MUSIC_BODY_VINTAGE UINT64_C(22)
#define HK_PACK_MUSIC_ABSENT UINT32_MAX
#define HK_PACK_MUSIC_PPQ 960u
#define HK_PACK_MUSIC_FEATURE_BASE (UINT64_C(1) << 0)
#define HK_PACK_MUSIC_FEATURE_QUEUE (UINT64_C(1) << 1)
#define HK_PACK_MUSIC_FEATURE_LIVE (UINT64_C(1) << 2)
#define HK_PACK_MUSIC_FEATURE_BLEND (UINT64_C(1) << 3)
#define HK_PACK_MUSIC_FEATURE_TRANSITION (UINT64_C(1) << 4)
#define HK_PACK_MUSIC_FEATURE_STEM (UINT64_C(1) << 5)

#define HK_PACK_MUSIC_MODE_SINGLE 0u
#define HK_PACK_MUSIC_MODE_QUEUE 1u
#define HK_PACK_MUSIC_MODE_MATCH 2u
#define HK_PACK_MUSIC_MODE_BLEND 3u
#define HK_PACK_MUSIC_ORDER_SEQUENCE 0u
#define HK_PACK_MUSIC_ORDER_RANDOM 1u
#define HK_PACK_MUSIC_RESPONSE_FIXED 0u
#define HK_PACK_MUSIC_RESPONSE_LIVE 1u
#define HK_PACK_MUSIC_BLEND_SIMULTANEOUS 0u
#define HK_PACK_MUSIC_BLEND_BY_REGION 1u
#define HK_PACK_MUSIC_ENDPOINT_ANY 0u
#define HK_PACK_MUSIC_ENDPOINT_NONE 1u
#define HK_PACK_MUSIC_ENDPOINT_CHILD 2u
#define HK_PACK_MUSIC_EXIT_IMMEDIATE 0u
#define HK_PACK_MUSIC_EXIT_NEXT_BEAT 1u
#define HK_PACK_MUSIC_EXIT_NEXT_MEASURE 2u
#define HK_PACK_MUSIC_EXIT_POINT 3u
#define HK_PACK_MUSIC_ENTER_ENTRY_POINT 0u
#define HK_PACK_MUSIC_ENTER_SAME_POSITION 1u
#define HK_PACK_MUSIC_LATE_POSTPONE 0u
#define HK_PACK_MUSIC_LATE_STAY_ON_TIME 1u

#pragma pack(push, 1)
typedef struct HkPackBodyMusicHeader {
    uint64_t byteCount;
    uint64_t features;
    uint32_t nodesCount;
    uint32_t childrenCount;
    uint32_t segmentsCount;
    uint32_t tracksCount;
    uint32_t trackBoundsCount;
    uint32_t clipsCount;
    uint32_t containersCount;
    uint32_t rowsCount;
    uint32_t axesCount;
    uint32_t matchCellsCount;
    uint32_t blendCellsCount;
    uint32_t rulesCount;
    uint32_t curvesCount;
    uint32_t pointsCount;
    uint32_t handlesCount;
    uint32_t isolatedContextsCount;
    uint32_t isolatedStemsCount;
    uint32_t ancestorsCount;
} HkPackBodyMusicHeader;
HK_PACK_SIZE(HkPackBodyMusicHeader, 88);
HK_PACK_OFFSET(HkPackBodyMusicHeader, byteCount, 0);
HK_PACK_OFFSET(HkPackBodyMusicHeader, features, 8);
HK_PACK_OFFSET(HkPackBodyMusicHeader, nodesCount, 16);
HK_PACK_OFFSET(HkPackBodyMusicHeader, childrenCount, 20);
HK_PACK_OFFSET(HkPackBodyMusicHeader, segmentsCount, 24);
HK_PACK_OFFSET(HkPackBodyMusicHeader, tracksCount, 28);
HK_PACK_OFFSET(HkPackBodyMusicHeader, trackBoundsCount, 32);
HK_PACK_OFFSET(HkPackBodyMusicHeader, clipsCount, 36);
HK_PACK_OFFSET(HkPackBodyMusicHeader, containersCount, 40);
HK_PACK_OFFSET(HkPackBodyMusicHeader, rowsCount, 44);
HK_PACK_OFFSET(HkPackBodyMusicHeader, axesCount, 48);
HK_PACK_OFFSET(HkPackBodyMusicHeader, matchCellsCount, 52);
HK_PACK_OFFSET(HkPackBodyMusicHeader, blendCellsCount, 56);
HK_PACK_OFFSET(HkPackBodyMusicHeader, rulesCount, 60);
HK_PACK_OFFSET(HkPackBodyMusicHeader, curvesCount, 64);
HK_PACK_OFFSET(HkPackBodyMusicHeader, pointsCount, 68);
HK_PACK_OFFSET(HkPackBodyMusicHeader, handlesCount, 72);
HK_PACK_OFFSET(HkPackBodyMusicHeader, isolatedContextsCount, 76);
HK_PACK_OFFSET(HkPackBodyMusicHeader, isolatedStemsCount, 80);
HK_PACK_OFFSET(HkPackBodyMusicHeader, ancestorsCount, 84);

typedef struct HkPackBodyMusicRange {
    uint32_t first;
    uint32_t count;
} HkPackBodyMusicRange;
HK_PACK_SIZE(HkPackBodyMusicRange, 8);
HK_PACK_OFFSET(HkPackBodyMusicRange, first, 0);
HK_PACK_OFFSET(HkPackBodyMusicRange, count, 4);

typedef struct HkPackBodyMusicNode {
    HkPackBodyWorldPlayableRef self;
    HkPackObjectId parent;
    uint64_t programFingerprint;
    HkPackBodyMusicRange children;
    uint32_t detail;
} HkPackBodyMusicNode;
HK_PACK_SIZE(HkPackBodyMusicNode, 100);
HK_PACK_OFFSET(HkPackBodyMusicNode, self, 0);
HK_PACK_OFFSET(HkPackBodyMusicNode, parent, 64);
HK_PACK_OFFSET(HkPackBodyMusicNode, programFingerprint, 80);
HK_PACK_OFFSET(HkPackBodyMusicNode, children, 88);
HK_PACK_OFFSET(HkPackBodyMusicNode, detail, 96);

typedef struct HkPackBodyMusicChild {
    uint32_t ordinal;
    HkPackBodyWorldPlayableRef target;
    uint64_t expectedMusicFingerprint;
} HkPackBodyMusicChild;
HK_PACK_SIZE(HkPackBodyMusicChild, 76);
HK_PACK_OFFSET(HkPackBodyMusicChild, ordinal, 0);
HK_PACK_OFFSET(HkPackBodyMusicChild, target, 4);
HK_PACK_OFFSET(HkPackBodyMusicChild, expectedMusicFingerprint, 68);

typedef struct HkPackBodyMusicBounds {
    int64_t contentStart;
    int64_t contentEnd;
    int64_t exit;
} HkPackBodyMusicBounds;
HK_PACK_SIZE(HkPackBodyMusicBounds, 24);
HK_PACK_OFFSET(HkPackBodyMusicBounds, contentStart, 0);
HK_PACK_OFFSET(HkPackBodyMusicBounds, contentEnd, 8);
HK_PACK_OFFSET(HkPackBodyMusicBounds, exit, 16);

typedef struct HkPackBodyMusicClock {
    int64_t microsPerQuarter;
    uint32_t numerator;
    uint32_t denominator;
} HkPackBodyMusicClock;
HK_PACK_SIZE(HkPackBodyMusicClock, 16);
HK_PACK_OFFSET(HkPackBodyMusicClock, microsPerQuarter, 0);
HK_PACK_OFFSET(HkPackBodyMusicClock, numerator, 8);
HK_PACK_OFFSET(HkPackBodyMusicClock, denominator, 12);

typedef struct HkPackBodyMusicSegment {
    HkPackBodyMusicBounds ticks;
    HkPackBodyMusicClock clock;
} HkPackBodyMusicSegment;
HK_PACK_SIZE(HkPackBodyMusicSegment, 40);
HK_PACK_OFFSET(HkPackBodyMusicSegment, ticks, 0);
HK_PACK_OFFSET(HkPackBodyMusicSegment, clock, 24);

typedef struct HkPackBodyMusicTrack {
    uint32_t ownBounds;
    HkPackBodyMusicRange clips;
} HkPackBodyMusicTrack;
HK_PACK_SIZE(HkPackBodyMusicTrack, 12);
HK_PACK_OFFSET(HkPackBodyMusicTrack, ownBounds, 0);
HK_PACK_OFFSET(HkPackBodyMusicTrack, clips, 4);

typedef struct HkPackBodyMusicClip {
    HkPackObjectId clipId;
    uint64_t guidHigh;
    uint64_t guidLow;
    uint32_t placementOrdinal;
    uint32_t occurrenceOrdinal;
    uint32_t childOrdinal;
    int64_t start;
    int64_t duration;
    int64_t fadeIn;
    int64_t fadeOut;
} HkPackBodyMusicClip;
HK_PACK_SIZE(HkPackBodyMusicClip, 76);
HK_PACK_OFFSET(HkPackBodyMusicClip, clipId, 0);
HK_PACK_OFFSET(HkPackBodyMusicClip, guidHigh, 16);
HK_PACK_OFFSET(HkPackBodyMusicClip, guidLow, 24);
HK_PACK_OFFSET(HkPackBodyMusicClip, placementOrdinal, 32);
HK_PACK_OFFSET(HkPackBodyMusicClip, occurrenceOrdinal, 36);
HK_PACK_OFFSET(HkPackBodyMusicClip, childOrdinal, 40);
HK_PACK_OFFSET(HkPackBodyMusicClip, start, 44);
HK_PACK_OFFSET(HkPackBodyMusicClip, duration, 52);
HK_PACK_OFFSET(HkPackBodyMusicClip, fadeIn, 60);
HK_PACK_OFFSET(HkPackBodyMusicClip, fadeOut, 68);

typedef struct HkPackBodyMusicCount {
    uint32_t total;
    uint32_t infinite;
} HkPackBodyMusicCount;
HK_PACK_SIZE(HkPackBodyMusicCount, 8);
HK_PACK_OFFSET(HkPackBodyMusicCount, total, 0);
HK_PACK_OFFSET(HkPackBodyMusicCount, infinite, 4);

typedef struct HkPackBodyMusicContainer {
    uint32_t mode;
    uint32_t order;
    uint32_t response;
    uint32_t blendPlay;
    uint32_t discipline;
    uint32_t memoryScope;
    uint32_t sequenceEnd;
    uint32_t retrigger;
    uint32_t reset;
    uint32_t avoidLastN;
    uint32_t initialCursor;
    uint32_t resumeFromLast;
    HkPackBodyMusicCount queueLoop;
    uint32_t normalization;
    uint32_t evaluationPeriodFrames;
    uint32_t envelopeFrames;
    uint32_t maxActiveRows;
    uint32_t maxLiveRows;
    HkPackBodyMusicRange rows;
    HkPackBodyMusicRange axes;
    HkPackBodyMusicRange rules;
} HkPackBodyMusicContainer;
HK_PACK_SIZE(HkPackBodyMusicContainer, 100);
HK_PACK_OFFSET(HkPackBodyMusicContainer, mode, 0);
HK_PACK_OFFSET(HkPackBodyMusicContainer, order, 4);
HK_PACK_OFFSET(HkPackBodyMusicContainer, response, 8);
HK_PACK_OFFSET(HkPackBodyMusicContainer, blendPlay, 12);
HK_PACK_OFFSET(HkPackBodyMusicContainer, discipline, 16);
HK_PACK_OFFSET(HkPackBodyMusicContainer, memoryScope, 20);
HK_PACK_OFFSET(HkPackBodyMusicContainer, sequenceEnd, 24);
HK_PACK_OFFSET(HkPackBodyMusicContainer, retrigger, 28);
HK_PACK_OFFSET(HkPackBodyMusicContainer, reset, 32);
HK_PACK_OFFSET(HkPackBodyMusicContainer, avoidLastN, 36);
HK_PACK_OFFSET(HkPackBodyMusicContainer, initialCursor, 40);
HK_PACK_OFFSET(HkPackBodyMusicContainer, resumeFromLast, 44);
HK_PACK_OFFSET(HkPackBodyMusicContainer, queueLoop, 48);
HK_PACK_OFFSET(HkPackBodyMusicContainer, normalization, 56);
HK_PACK_OFFSET(HkPackBodyMusicContainer, evaluationPeriodFrames, 60);
HK_PACK_OFFSET(HkPackBodyMusicContainer, envelopeFrames, 64);
HK_PACK_OFFSET(HkPackBodyMusicContainer, maxActiveRows, 68);
HK_PACK_OFFSET(HkPackBodyMusicContainer, maxLiveRows, 72);
HK_PACK_OFFSET(HkPackBodyMusicContainer, rows, 76);
HK_PACK_OFFSET(HkPackBodyMusicContainer, axes, 84);
HK_PACK_OFFSET(HkPackBodyMusicContainer, rules, 92);

typedef struct HkPackBodyMusicSelectionRow {
    uint32_t stableRowOrdinal;
    uint32_t authoredOrder;
    uint32_t childOrdinal;
    uint32_t occurrenceOrdinal;
    uint32_t frequencyWeight;
    uint32_t orderWeight;
    uint32_t stopPolicy;
    HkPackBodyMusicCount repeat;
    HkPackBodyMusicRange conditions;
} HkPackBodyMusicSelectionRow;
HK_PACK_SIZE(HkPackBodyMusicSelectionRow, 44);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, stableRowOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, authoredOrder, 4);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, childOrdinal, 8);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, occurrenceOrdinal, 12);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, frequencyWeight, 16);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, orderWeight, 20);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, stopPolicy, 24);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, repeat, 28);
HK_PACK_OFFSET(HkPackBodyMusicSelectionRow, conditions, 36);

typedef struct HkPackBodyMusicAxis {
    uint32_t stableAxisOrdinal;
    uint32_t columnOrder;
    HkPackObjectId variable;
} HkPackBodyMusicAxis;
HK_PACK_SIZE(HkPackBodyMusicAxis, 24);
HK_PACK_OFFSET(HkPackBodyMusicAxis, stableAxisOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyMusicAxis, columnOrder, 4);
HK_PACK_OFFSET(HkPackBodyMusicAxis, variable, 8);

typedef struct HkPackBodyMusicMatchCell {
    uint32_t kind;
    int32_t exact;
} HkPackBodyMusicMatchCell;
HK_PACK_SIZE(HkPackBodyMusicMatchCell, 8);
HK_PACK_OFFSET(HkPackBodyMusicMatchCell, kind, 0);
HK_PACK_OFFSET(HkPackBodyMusicMatchCell, exact, 4);

typedef struct HkPackBodyMusicBlendCell {
    uint32_t kind;
    float lower;
    float upper;
    uint32_t lowerInclusive;
    uint32_t upperInclusive;
    uint32_t leftCurve;
    uint32_t rightCurve;
} HkPackBodyMusicBlendCell;
HK_PACK_SIZE(HkPackBodyMusicBlendCell, 28);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, kind, 0);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, lower, 4);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, upper, 8);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, lowerInclusive, 12);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, upperInclusive, 16);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, leftCurve, 20);
HK_PACK_OFFSET(HkPackBodyMusicBlendCell, rightCurve, 24);

typedef struct HkPackBodyMusicEndpoint {
    uint32_t kind;
    uint32_t childOrdinal;
} HkPackBodyMusicEndpoint;
HK_PACK_SIZE(HkPackBodyMusicEndpoint, 8);
HK_PACK_OFFSET(HkPackBodyMusicEndpoint, kind, 0);
HK_PACK_OFFSET(HkPackBodyMusicEndpoint, childOrdinal, 4);

typedef struct HkPackBodyMusicGainCurve {
    uint32_t stableOrdinal;
    HkPackBodyMusicRange points;
    HkPackBodyMusicRange handles;
} HkPackBodyMusicGainCurve;
HK_PACK_SIZE(HkPackBodyMusicGainCurve, 20);
HK_PACK_OFFSET(HkPackBodyMusicGainCurve, stableOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyMusicGainCurve, points, 4);
HK_PACK_OFFSET(HkPackBodyMusicGainCurve, handles, 12);

typedef struct HkPackBodyMusicFade {
    uint32_t enabled;
    uint32_t curve;
    int64_t offsetNs;
    uint64_t durationNs;
} HkPackBodyMusicFade;
HK_PACK_SIZE(HkPackBodyMusicFade, 24);
HK_PACK_OFFSET(HkPackBodyMusicFade, enabled, 0);
HK_PACK_OFFSET(HkPackBodyMusicFade, curve, 4);
HK_PACK_OFFSET(HkPackBodyMusicFade, offsetNs, 8);
HK_PACK_OFFSET(HkPackBodyMusicFade, durationNs, 16);

typedef struct HkPackBodyMusicRule {
    uint32_t stableRuleOrdinal;
    HkPackBodyMusicEndpoint from;
    HkPackBodyMusicEndpoint to;
    uint32_t exitAt;
    uint32_t enterAt;
    uint32_t whenLate;
    uint32_t postExit;
    uint32_t preEntry;
    HkPackBodyMusicFade fadeOut;
    HkPackBodyMusicFade fadeIn;
} HkPackBodyMusicRule;
HK_PACK_SIZE(HkPackBodyMusicRule, 88);
HK_PACK_OFFSET(HkPackBodyMusicRule, stableRuleOrdinal, 0);
HK_PACK_OFFSET(HkPackBodyMusicRule, from, 4);
HK_PACK_OFFSET(HkPackBodyMusicRule, to, 12);
HK_PACK_OFFSET(HkPackBodyMusicRule, exitAt, 20);
HK_PACK_OFFSET(HkPackBodyMusicRule, enterAt, 24);
HK_PACK_OFFSET(HkPackBodyMusicRule, whenLate, 28);
HK_PACK_OFFSET(HkPackBodyMusicRule, postExit, 32);
HK_PACK_OFFSET(HkPackBodyMusicRule, preEntry, 36);
HK_PACK_OFFSET(HkPackBodyMusicRule, fadeOut, 40);
HK_PACK_OFFSET(HkPackBodyMusicRule, fadeIn, 64);

typedef struct HkPackBodyMusicCurvePoint {
    float x;
    float y;
} HkPackBodyMusicCurvePoint;
HK_PACK_SIZE(HkPackBodyMusicCurvePoint, 8);
HK_PACK_OFFSET(HkPackBodyMusicCurvePoint, x, 0);
HK_PACK_OFFSET(HkPackBodyMusicCurvePoint, y, 4);

typedef struct HkPackBodyMusicCurveHandlePair {
    float h1x;
    float h1y;
    float h2x;
    float h2y;
} HkPackBodyMusicCurveHandlePair;
HK_PACK_SIZE(HkPackBodyMusicCurveHandlePair, 16);
HK_PACK_OFFSET(HkPackBodyMusicCurveHandlePair, h1x, 0);
HK_PACK_OFFSET(HkPackBodyMusicCurveHandlePair, h1y, 4);
HK_PACK_OFFSET(HkPackBodyMusicCurveHandlePair, h2x, 8);
HK_PACK_OFFSET(HkPackBodyMusicCurveHandlePair, h2y, 12);

typedef struct HkPackBodyMusicSegmentContext {
    HkPackObjectId segmentId;
    HkPackBodyMusicBounds ticks;
    HkPackBodyMusicClock clock;
    uint64_t timingFingerprint;
} HkPackBodyMusicSegmentContext;
HK_PACK_SIZE(HkPackBodyMusicSegmentContext, 64);
HK_PACK_OFFSET(HkPackBodyMusicSegmentContext, segmentId, 0);
HK_PACK_OFFSET(HkPackBodyMusicSegmentContext, ticks, 16);
HK_PACK_OFFSET(HkPackBodyMusicSegmentContext, clock, 40);
HK_PACK_OFFSET(HkPackBodyMusicSegmentContext, timingFingerprint, 56);

typedef struct HkPackBodyMusicIsolatedStemBinding {
    uint32_t node;
    uint32_t segmentContext;
    HkPackBodyMusicRange ancestorChain;
    uint64_t effectiveTimingFingerprint;
} HkPackBodyMusicIsolatedStemBinding;
HK_PACK_SIZE(HkPackBodyMusicIsolatedStemBinding, 24);
HK_PACK_OFFSET(HkPackBodyMusicIsolatedStemBinding, node, 0);
HK_PACK_OFFSET(HkPackBodyMusicIsolatedStemBinding, segmentContext, 4);
HK_PACK_OFFSET(HkPackBodyMusicIsolatedStemBinding, ancestorChain, 8);
HK_PACK_OFFSET(HkPackBodyMusicIsolatedStemBinding, effectiveTimingFingerprint, 16);

#pragma pack(pop)

HK_PACK_TABLE HkPackStreamStep hkPackStreamBodyMusic[] = {
    HK_PACK_STREAM_RECORD(HkPackBodyMusicHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicNode, HkPackBodyMusicHeader, nodesCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicChild, HkPackBodyMusicHeader, childrenCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicSegment, HkPackBodyMusicHeader, segmentsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicTrack, HkPackBodyMusicHeader, tracksCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicBounds, HkPackBodyMusicHeader, trackBoundsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicClip, HkPackBodyMusicHeader, clipsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicContainer, HkPackBodyMusicHeader, containersCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicSelectionRow, HkPackBodyMusicHeader, rowsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicAxis, HkPackBodyMusicHeader, axesCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicMatchCell, HkPackBodyMusicHeader, matchCellsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicBlendCell, HkPackBodyMusicHeader, blendCellsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicRule, HkPackBodyMusicHeader, rulesCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicGainCurve, HkPackBodyMusicHeader, curvesCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicCurvePoint, HkPackBodyMusicHeader, pointsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicCurveHandlePair, HkPackBodyMusicHeader, handlesCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicSegmentContext, HkPackBodyMusicHeader, isolatedContextsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackBodyMusicIsolatedStemBinding, HkPackBodyMusicHeader, isolatedStemsCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackObjectId, HkPackBodyMusicHeader, ancestorsCount),
};

#endif
