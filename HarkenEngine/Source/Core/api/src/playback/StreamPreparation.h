#pragma once

#include "../Engine.h"

namespace harken::detail {
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
void ObserveVariableRollbackSnapshotForTest(Engine& engine, EngineActionPlayScratch& scratch);
void ObserveDirectStartPublicationForTest(Engine& engine, EnginePlayableServiceRow& row);
#endif

VnResult ResolveScheduledStream(Engine& engine, const PackPartitionLease& lease,
                                const std::shared_ptr<const PackMediaRange>& range,
                                StreamManager::StreamFacts* facts,
                                std::shared_ptr<const PackMediaRange>* prepared);
} // namespace harken::detail
