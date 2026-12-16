#include "Core/AssetPipeline/AssetTypes.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VSound.h"
#include "Core/IntegrityScanner.h"
#include "Core/ObjectRegistry.h"
#include "Core/ProjectTypes.h"

#include <gtest/gtest.h>

#include <future>

TEST(PreparedProjectAssetReconcile, WorkerIntegrityScanUsesOnlyTheSuppliedProjectAndAssets)
{
    using namespace harken::studio;
    ProjectData project;
    const auto item = [&project](ProjectItem::Type type, uint32_t id) {
        auto result = project.registry().create(type, QString::number(id));
        result->objectID = id;
        return result;
    };
    auto master = item(ProjectItem::Type::Bus, 700);
    auto output = item(ProjectItem::Type::Bus, 701);
    auto send = item(ProjectItem::Type::Bus, 702);
    ASSERT_TRUE(project.registry().attachRoot(master, ItemTypeCatalog::Bucket::Busses));
    ASSERT_TRUE(project.registry().attach(output, master->guid()));
    ASSERT_TRUE(project.registry().attach(send, master->guid()));
    output->comp<VMixNode>()->sends = {{QUuid::createUuid(), send->objectID, 0.0f}};
    auto sound = item(ProjectItem::Type::Sound, 800);
    sound->comp<VMixNode>()->outputBusId = output->objectID;
    sound->comp<VSound>()->sources.plain.entries = {{QUuid::createUuid(), 1701, {}}};
    ASSERT_TRUE(project.registry().attachRoot(sound, ItemTypeCatalog::Bucket::Layers));
    AssetInfo asset;
    asset.sourceID = 1701;
    const QList<AssetInfo> assets{asset};
    const auto report = std::async(std::launch::async, [&] {
        return IntegrityScanner().scan(project, assets);
    }).get();
    EXPECT_TRUE(report.issues.empty());
    const auto missing = IntegrityScanner().scan(project, {});
    EXPECT_FALSE(missing.issues.empty());
}
