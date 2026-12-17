#include "LegacySessionHandles.h"

#include "Core/ObjectRegistry.h"
#include "Core/ProjectManager.h"

#include <QHash>

#include <mutex>

namespace harken::studio::LegacySessionHandles {

namespace {

struct ProjectHandleTable
{
    QHash<QUuid, uint32_t> guidToHandle;
    QHash<uint32_t, QUuid> handleToGuid;
    uint32_t nextHandle = kMasterBusHandle + 1;
};

struct HandleStore
{
    std::mutex mutex;
    QHash<const ProjectData*, ProjectHandleTable> tables;
};

HandleStore& store()
{
    static HandleStore instance;
    return instance;
}

QUuid masterBusGuid(const ProjectData* project)
{
    if (!project || project->busses().empty() || !project->busses().front().rootItem)
        return {};
    return project->busses().front().rootItem->guid();
}

}

uint32_t handleFor(const ProjectData* project, const QUuid& guid)
{
    if (!project || guid.isNull())
        return 0;
    const QUuid masterGuid = masterBusGuid(project);
    if (!masterGuid.isNull() && guid == masterGuid)
        return kMasterBusHandle;
    auto& state = store();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto& table = state.tables[project];
    if (const auto it = table.guidToHandle.constFind(guid); it != table.guidToHandle.cend())
        return *it;
    const uint32_t handle = table.nextHandle++;
    table.guidToHandle.insert(guid, handle);
    table.handleToGuid.insert(handle, guid);
    return handle;
}

uint32_t handleFor(const ProjectData* project, const ProjectItem* item)
{
    return item ? handleFor(project, item->guid()) : 0;
}

uint32_t handleForCurrentProject(const QUuid& guid)
{
    return handleFor(ProjectManager::instance().currentProject(), guid);
}

uint32_t handleForCurrentProject(const ProjectItem* item)
{
    return item ? handleFor(ProjectManager::instance().currentProject(), item->guid()) : 0;
}

QUuid guidForHandle(const ProjectData* project, uint32_t handle)
{
    if (!project || handle == 0)
        return {};
    if (handle == kMasterBusHandle)
        return masterBusGuid(project);
    auto& state = store();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto tableIt = state.tables.constFind(project);
    if (tableIt == state.tables.cend())
        return {};
    return tableIt->handleToGuid.value(handle);
}

ProjectItem* findItem(ProjectData* project, uint32_t handle)
{
    if (!project || handle == 0)
        return nullptr;
    const QUuid guid = guidForHandle(project, handle);
    if (guid.isNull())
        return nullptr;
    return project->registry().item(guid);
}

const ProjectItem* findItem(const ProjectData* project, uint32_t handle)
{
    return findItem(const_cast<ProjectData*>(project), handle);
}

ProjectItem* findItemInCurrentProject(uint32_t handle)
{
    return findItem(ProjectManager::instance().currentProject(), handle);
}

ProjectItem* findBus(ProjectData* project, uint32_t handle)
{
    if (!project)
        return nullptr;
    if (handle == kMasterBusAlias || handle == kMasterBusHandle) {
        return (!project->busses().empty() && project->busses().front().rootItem)
            ? project->busses().front().rootItem.get()
            : nullptr;
    }
    ProjectItem* item = findItem(project, handle);
    return (item && item->type == ProjectItem::Type::Bus) ? item : nullptr;
}

const ProjectItem* findBus(const ProjectData* project, uint32_t handle)
{
    return findBus(const_cast<ProjectData*>(project), handle);
}

ProjectItem* findBusInCurrentProject(uint32_t handle)
{
    return findBus(ProjectManager::instance().currentProject(), handle);
}

void clear(const ProjectData* project)
{
    if (!project)
        return;
    auto& state = store();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.tables.remove(project);
}

void clearAll()
{
    auto& state = store();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.tables.clear();
}

}
