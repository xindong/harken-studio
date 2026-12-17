
#include "BlueprintEdgeKind.h"

#include "../../Core/Components/VMixNode.h"
#include "../../Core/Components/VBus.h"
#include "../../Core/Components/VMixNode.h"
#include "../../Core/ProjectManager.h"

#include <unordered_set>

namespace harken::studio {

namespace {

void appendItemEdges(const ProjectItem& item,
                     const ProjectItem* parent,
                     std::vector<BlueprintEdgeView>& out)
{
    const QUuid fromGuid = item.guid();
    if (fromGuid.isNull())
    {
        return;
    }

    if (parent != nullptr && !parent->guid().isNull())
    {
        BlueprintEdgeView e;
        e.fromItemGuid = fromGuid;
        e.toItemGuid   = parent->guid();
        e.kind         = BlueprintEdgeKind::Containment;
        out.push_back(e);
    }

    const auto* mc = item.comp<VMixNode>();
    const ProjectItem* outBus = (mc && !mc->outputBusGuid.isNull())
        ? ProjectManager::instance().findBusItem(mc->outputBusGuid) : nullptr;
    if (outBus && !outBus->guid().isNull())
    {
        BlueprintEdgeView e;
        e.fromItemGuid = fromGuid;
        e.toItemGuid   = outBus->guid();
        e.kind = item.isOutputBusOverride()
                     ? BlueprintEdgeKind::Override
                     : BlueprintEdgeKind::BusRoute;
        out.push_back(e);
    }
}

void walk(const ProjectItem& item,
          const ProjectItem* parent,
          std::vector<BlueprintEdgeView>& out)
{
    appendItemEdges(item, parent, out);
    for (const auto& childPtr : item.children())
    {
        if (!childPtr) continue;
        walk(*childPtr, &item, out);
    }
}

}

std::vector<BlueprintEdgeView> deriveAllEdges(const ProjectItem& root)
{
    std::vector<BlueprintEdgeView> out;
    for (const auto& childPtr : root.children())
    {
        if (!childPtr) continue;
        walk(*childPtr, &root, out);
    }
    return out;
}

std::vector<BlueprintEdgeView> deriveEdgesForItem(const ProjectItem& item,
                                                  const ProjectItem* parent)
{
    std::vector<BlueprintEdgeView> out;
    appendItemEdges(item, parent, out);
    return out;
}

namespace {

void appendBusSendEdges(const VMixNode& mix,
                        const QUuid& busGuid,
                        std::vector<BlueprintEdgeView>& out)
{
    if (busGuid.isNull()) return;

    const auto sends = mix.effectiveSends({});
    for (size_t i = 0; i < sends.size(); ++i)
    {
        const auto& send = sends[i];
        const ProjectItem* targetBus = ProjectManager::instance().findBusItem(send.targetBusGuid);
        if (!targetBus || targetBus->guid().isNull()) continue;
        BlueprintEdgeView e;
        e.fromItemGuid = busGuid;
        e.toItemGuid   = targetBus->guid();
        e.kind         = BlueprintEdgeKind::Send;
        e.sendIndex    = static_cast<uint32_t>(i);
        e.sendType     = send.type;
        e.duckTarget   = send.duckTarget;
        out.push_back(e);
    }
}

}

std::vector<BlueprintEdgeView> deriveAllEdges(const ProjectData& project)
{
    std::vector<BlueprintEdgeView> out;
    for (const auto* binding : project.allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        walk(*binding->rootItem, nullptr, out);
    }
    if (!project.busses().empty() && project.busses()[0].rootItem)
    {
        std::function<void(const ProjectItem*)> walkBus =
            [&](const ProjectItem* node) {
                if (node == nullptr) return;
                if (node->comp<harken::studio::VBus>())
                    if (const auto* mix = node->comp<harken::studio::VMixNode>())
                        appendBusSendEdges(*mix, node->guid(), out);
                for (auto const& child : node->children()) walkBus(child.get());
            };
        walkBus(project.busses()[0].rootItem.get());
    }
    return out;
}

}
