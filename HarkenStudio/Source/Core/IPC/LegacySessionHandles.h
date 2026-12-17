#pragma once

#include "Core/ProjectTypes.h"

#include <QUuid>
#include <cstdint>

namespace harken::studio::LegacySessionHandles {

inline constexpr uint32_t kMasterBusAlias = 0;
inline constexpr uint32_t kMasterBusHandle = 1;

uint32_t handleFor(const ProjectData* project, const QUuid& guid);
uint32_t handleFor(const ProjectData* project, const ProjectItem* item);
uint32_t handleForCurrentProject(const QUuid& guid);
uint32_t handleForCurrentProject(const ProjectItem* item);
QUuid guidForHandle(const ProjectData* project, uint32_t handle);
ProjectItem* findItem(ProjectData* project, uint32_t handle);
const ProjectItem* findItem(const ProjectData* project, uint32_t handle);
ProjectItem* findItemInCurrentProject(uint32_t handle);
ProjectItem* findBus(ProjectData* project, uint32_t handle);
const ProjectItem* findBus(const ProjectData* project, uint32_t handle);
ProjectItem* findBusInCurrentProject(uint32_t handle);
void clear(const ProjectData* project);
void clearAll();

}
