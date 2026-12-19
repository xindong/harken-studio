#ifndef HARKEN_PACK_WORLD_TYPES_H
#define HARKEN_PACK_WORLD_TYPES_H

#include "PackFile.h"

#define HK_PACK_WORLD_CAPABILITY_VARIABLE_DEFINITIONS (UINT64_C(1) << 0)
#define HK_PACK_WORLD_CAPABILITY_PLAYABLE_PROPERTIES (UINT64_C(1) << 1)
#define HK_PACK_WORLD_CAPABILITY_RANDOM_DRAW (UINT64_C(1) << 2)
#define HK_PACK_WORLD_CAPABILITY_RANDOM_ROTATION (UINT64_C(1) << 3)
#define HK_PACK_WORLD_CAPABILITY_SEQUENCE (UINT64_C(1) << 4)
#define HK_PACK_WORLD_CAPABILITY_RANDOM_QUEUE (UINT64_C(1) << 5)
#define HK_PACK_WORLD_CAPABILITY_SEQUENCE_QUEUE (UINT64_C(1) << 6)
#define HK_PACK_WORLD_CAPABILITY_VARIABLE_CONTROL (UINT64_C(1) << 7)
#define HK_PACK_WORLD_CAPABILITY_TRANSITION (UINT64_C(1) << 8)
#define HK_PACK_WORLD_CAPABILITY_ACTION_DEFINITIONS (UINT64_C(1) << 9)
#define HK_PACK_WORLD_CAPABILITY_ENTRY_SCHEDULING (UINT64_C(1) << 10)
#define HK_PACK_WORLD_CAPABILITY_SIGNAL_RELATIONS (UINT64_C(1) << 11)
#define HK_PACK_WORLD_CAPABILITY_MUSIC (UINT64_C(1) << 12)

#pragma pack(push, 1)
typedef struct HkPackBodyWorldTime {
    uint32_t domain;
    uint64_t numerator;
    uint32_t denominator;
} HkPackBodyWorldTime;
#pragma pack(pop)
HK_PACK_SIZE(HkPackBodyWorldTime, 16);
HK_PACK_OFFSET(HkPackBodyWorldTime, domain, 0);
HK_PACK_OFFSET(HkPackBodyWorldTime, numerator, 4);
HK_PACK_OFFSET(HkPackBodyWorldTime, denominator, 12);

typedef struct HkPackBodyWorldPlayableRef {
    uint32_t kind;
    uint32_t reserved;
    HkPackObjectId stableId;
    uint64_t expectedProgramSemanticFingerprint;
    uint64_t contentRevision;
    HkPackObjectId routeStableId;
    uint64_t compatibilityFingerprint;
} HkPackBodyWorldPlayableRef;
HK_PACK_SIZE(HkPackBodyWorldPlayableRef, 64);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, kind, 0);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, reserved, 4);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, stableId, 8);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, expectedProgramSemanticFingerprint, 24);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, contentRevision, 32);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, routeStableId, 40);
HK_PACK_OFFSET(HkPackBodyWorldPlayableRef, compatibilityFingerprint, 56);

#endif
