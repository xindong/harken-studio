#ifndef HARKEN_PACK_SMF_H
#define HARKEN_PACK_SMF_H
#include <stdint.h>

// All fields are little-endian. Offsets are relative to the start of this media.
#define HK_SMF_MAGIC "HARKSMF1"
#define HK_SMF_VERSION 1u
#define HK_SMF_PCM_CHUNK_FRAMES 4096u
#define HK_SMF_CHECK_BLOCK_BYTES 16384u
#pragma pack(push, 1)
typedef struct HkSmfHeader {
    uint8_t magic[8];
    uint32_t version;
    uint32_t headerBytes;
    uint32_t sampleFormat;
    uint32_t sampleRate;
    uint32_t channelCount;
    uint32_t pcmChunkFrames;
    uint64_t frameCount;
    uint64_t loopStartFrame;
    uint64_t loopEndFrame;
    uint32_t checkBlockBytes;
    uint32_t checkBlockCount;
    uint64_t directoryOffset;
    uint64_t payloadOffset;
    uint64_t payloadBytes;
    uint64_t payloadChecksum;
    // FNV-1a over header bytes preceding this field, then the LE u64 block checksums.
    uint64_t metadataHash;
} HkSmfHeader;
#pragma pack(pop)
#endif
