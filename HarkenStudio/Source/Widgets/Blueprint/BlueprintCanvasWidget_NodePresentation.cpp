#include "BlueprintCanvasWidget.h"
#include "NodeContentSource.h"

#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/ProjectManager.h"

namespace harken::studio {

void BlueprintCanvasWidget::refreshNodeWaveforms_(uint32_t sourceID)
{
    const auto refresh = [](const QString& path, const std::vector<WaveformNode>& nodes) {
        const auto peaks = path.isEmpty() ? std::shared_ptr<const WaveformPeakData>{}
                                         : WaveformCache::loadShared(path);
        for (const auto& node : nodes)
            node.item->setWaveformPeakData(peaks, node.view);
    };
    if (sourceID != 0) {
        const auto* asset = AssetRegistry::instance().getAsset(sourceID);
        if (!asset) return;
        const auto nodes = waveformNodes_.constFind(asset->absolutePath);
        if (nodes != waveformNodes_.cend()) refresh(nodes.key(), nodes.value());
        return;
    }
    for (auto nodes = waveformNodes_.cbegin(); nodes != waveformNodes_.cend(); ++nodes)
        refresh(nodes.key(), nodes.value());
}

void BlueprintCanvasWidget::setAuditionTarget(const QUuid& guid, bool locked)
{
    if (auditionTarget_ == guid && auditionTargetLocked_ == locked) return;
    auditionTarget_ = guid;
    auditionTargetLocked_ = locked;
    refreshNodeTitles_();
}

void BlueprintCanvasWidget::refreshNodeTitles_()
{
    auto& manager = ProjectManager::instance();
    for (const auto& [key, node] : nodeMap_) {
        const auto* item = manager.findItemByGuid(key.id);
        const bool isTarget = item && !auditionTarget_.isNull() && item->guid() == auditionTarget_;
        node->setAuditionTarget(isTarget, isTarget && auditionTargetLocked_);
        if (!item) continue;
        node->setTitle(item->name());
        node->setTitleDirty(manager.isItemDirty(*item));
        node->setTitleColor(nodeMediaColor(*item));
    }
}

}
