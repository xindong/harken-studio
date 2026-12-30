#ifndef HARKEN_PACK_VOICE_LIMITS_H
#define HARKEN_PACK_VOICE_LIMITS_H

#include "PackFile.h"

/* A single entry per canonical Pack, id and relationOrdinal zero. Integers
 * are little endian. Object ids use the regular Pack byte order.
 * Init owns platformId and the global count, with no rows. Content uses
 * the same platformId, globalLimit=DEFAULT and only the referenced rows.
 * Preview supplies both halves in one image. No pointers, padding or tree
 * inference. Supply a row for every authored Sound, including an empty
 * chain when only the platform limit applies. */
#define HK_PACK_VOICE_LIMIT_DEFAULT UINT32_MAX
#define HK_PACK_VOICE_LIMIT_UNLIMITED 0u
#define HK_PACK_VOICE_LIMIT_DEFAULT_GLOBAL 256u
#define HK_PACK_VOICE_LIMIT_MAX_GLOBAL 16384u
#define HK_PACK_VOICE_LIMIT_MAX_INSTANCES 1000u
#define HK_PACK_VOICE_LIMIT_GLOBAL 0u
#define HK_PACK_VOICE_LIMIT_PER_EMITTER 1u
#define HK_PACK_VOICE_LIMIT_REJECT_NEW 0u
#define HK_PACK_VOICE_LIMIT_STOP_OLDEST 1u

typedef struct HkPackVoiceLimitHeader {
    HkPackObjectId platformId;
    uint32_t globalLimit;
    uint32_t nodeCount;
    uint32_t soundCount;
    uint32_t linkCount;
} HkPackVoiceLimitHeader;
HK_PACK_SIZE(HkPackVoiceLimitHeader, 32);
HK_PACK_OFFSET(HkPackVoiceLimitHeader, globalLimit, 16);
HK_PACK_OFFSET(HkPackVoiceLimitHeader, linkCount, 28);

typedef struct HkPackVoiceLimitNode {
    HkPackObjectId nodeId;
    uint32_t maxInstances;
    uint16_t scope;
    uint16_t behavior;
} HkPackVoiceLimitNode;
HK_PACK_SIZE(HkPackVoiceLimitNode, 24);
HK_PACK_OFFSET(HkPackVoiceLimitNode, maxInstances, 16);
HK_PACK_OFFSET(HkPackVoiceLimitNode, behavior, 22);

/* Sort both tables by id. Concatenate the chains in sound order.
 * A chain lists each included Own Limit once, innermost first, already
 * resolved for Share Parent and platform overrides. No global link. */
typedef struct HkPackVoiceLimitSound {
    HkPackObjectId soundId;
    uint32_t firstLink;
    uint32_t linkCount;
} HkPackVoiceLimitSound;
HK_PACK_SIZE(HkPackVoiceLimitSound, 24);
HK_PACK_OFFSET(HkPackVoiceLimitSound, firstLink, 16);

typedef struct HkPackVoiceLimitLink {
    uint32_t nodeIndex;
} HkPackVoiceLimitLink;
HK_PACK_SIZE(HkPackVoiceLimitLink, 4);

HK_PACK_TABLE HkPackStreamStep hkPackVoiceLimitStream[] = {
    HK_PACK_STREAM_RECORD(HkPackVoiceLimitHeader),
    HK_PACK_STREAM_RECORD_EACH(HkPackVoiceLimitNode, HkPackVoiceLimitHeader, nodeCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackVoiceLimitSound, HkPackVoiceLimitHeader, soundCount),
    HK_PACK_STREAM_RECORD_EACH(HkPackVoiceLimitLink, HkPackVoiceLimitHeader, linkCount)
};

#endif
