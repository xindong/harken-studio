#include "UnitTest/StudioObjectIdTestSupport.h"
#include "Widgets/Blueprint/SignalPathGraph.h"
#include "Widgets/Blueprint/SignalPathGainEditing.h"
#include "Widgets/Blueprint/SignalPathSource.h"

#include "Core/BusRouteGraph.h"
#include "Core/Components/VMixNode.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/ObjectRegistry.h"
#include "Core/ReferenceSlotResolution.h"
#include "Support/ProjectPlatformTestUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace {

using namespace harken::studio;
using T = ProjectItemType;

class SignalPathGraphTest : public ::testing::Test
{
protected:
    ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android"});
    uint32_t nextID = 1;
    ProjectItem* master = create("Master", T::Bus);
    ProjectItem* b1 = create("B1", T::Bus, master);
    ProjectItem* b2 = create("B2", T::Bus, master);
    ProjectItem* b3 = create("B3", T::Bus, master);
    ProjectItem* l3 = create("L3", T::Layer);
    ProjectItem* l1 = create("L1", T::Layer, l3);
    ProjectItem* p1 = create("P1", T::Segment, l1);
    ProjectItem* t1 = create("T1", T::Track, p1);
    ProjectItem* s1 = create("S1", T::Sound, t1);
    ProjectItem* s2 = create("S2", T::Sound, t1);
    ProjectItem* t2 = create("T2", T::Track, p1);
    ProjectItem* s3 = create("S3", T::Sound, t2);
    ProjectItem* c1 = create("C1", T::Container, l1);
    ProjectItem* s4 = create("S4", T::Sound, c1);
    ProjectItem* s5 = create("S5", T::Sound, c1);
    ProjectItem* l2 = create("L2", T::Layer, l3);
    ProjectItem* t3 = create("T3", T::Track, l2);
    ProjectItem* s6 = create("S6", T::Sound, t3);
    std::array<ProjectItem*, 6> sounds{s1, s2, s3, s4, s5, s6};

    void SetUp() override
    {
        output(p1, b1);
        output(c1, b1);
        output(s5, b3);
        output(l2, b1);
        const auto row = [] { return toFieldGroupGuid(QUuid::createUuid()); };
        const auto bus = toFieldGroupGuid(b2->guid());
        c1->fieldGroups.send.shared = {FieldGroupMode::Local, SendFieldGroup{{{row(), bus, -6.0f}}}};
        c1->fieldGroups.sidechain.shared = {FieldGroupMode::Local,
            SidechainFieldGroup{{{row(), bus, 3.0f, true}, {row(), bus, -12.0f, false}}}};
    }

    ProjectItem* create(const char* name, T type, ProjectItem* parent = nullptr)
    {
        const uint32_t id = nextID++;
        auto item = project.registry().create(
            type, QString::fromLatin1(name),
            harken::studio::authoringUuid(harkentest::StudioObjectId(id)));
        item->objectID = id;
        auto* result = item.get();
        if (parent) {
            item->parentRef = {type == T::Bus ? ParentRef::Kind::Bus : ParentRef::Kind::Item,
                               parent->guid()};
            EXPECT_TRUE(project.registry().attach(std::move(item), parent->guid()));
        } else {
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type))
                item->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
            EXPECT_TRUE(project.registry().attachRoot(
                std::move(item),
                type == T::Bus ? ItemTypeCatalog::Bucket::Busses : ItemTypeCatalog::Bucket::Layers));
        }
        return result;
    }

    void output(ProjectItem* item, ProjectItem* bus)
    {
        item->fieldGroups.output.shared = {FieldGroupMode::Local,
            OutputFieldGroup{toFieldGroupGuid(bus->guid()), 0.0f}};
    }

    std::vector<SignalPathIdentity> inputs() const
    {
        std::vector<SignalPathIdentity> result;
        for (const auto* sound : sounds) result.push_back({sound->guid(), {}});
        return result;
    }

    SignalPathGraph build(FieldGroupScope platform = {}) const
    {
        return buildSignalPathGraph(project, inputs(), platform);
    }

};

TEST_F(SignalPathGraphTest, IdentitySurvivesInputOrderAndDuplicateRequests)
{
    const auto original = build();
    auto reordered = inputs();
    std::reverse(reordered.begin(), reordered.end());
    reordered.push_back(reordered.front());
    const auto rebuilt = buildSignalPathGraph(project, reordered);
    ASSERT_TRUE(original.ok());
    ASSERT_FALSE(original.nodes.empty());
    ASSERT_FALSE(original.paths.empty());
    ASSERT_TRUE(rebuilt.ok());
    ASSERT_EQ(rebuilt.nodes.size(), original.nodes.size());
    for (const auto& node : original.nodes) {
        EXPECT_EQ(std::count_if(rebuilt.nodes.begin(), rebuilt.nodes.end(), [&](const auto& candidate) {
            return candidate.key == node.key;
        }), 1);
    }
    for (const auto& path : original.paths) {
        const auto found = std::find_if(rebuilt.paths.begin(), rebuilt.paths.end(), [&](const auto& candidate) {
            return candidate.identity == path.identity;
        });
        ASSERT_NE(found, rebuilt.paths.end());
        EXPECT_EQ(found->routing, path.routing);
    }
}

TEST_F(SignalPathGraphTest, IncrementalContentsMatchReloadAcrossScopesAndGraphReplacement)
{
    const std::array<PlatformScope, 3> scopes{
        std::nullopt, HarkenTest::PlatformIds::Windows, HarkenTest::PlatformIds::Android};
    const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*s1);
    ASSERT_TRUE(locator);
    for (const auto& viewScope : scopes) {
        const auto fieldScope = toFieldGroupScope(viewScope);
        SignalPathSource incremental;
        incremental.loadGraph(project, build(fieldScope));
        const auto expectReloadEquivalent = [&](const std::vector<SignalPathIdentity>& sources) {
            SignalPathSource reloaded;
            reloaded.loadGraph(project, buildSignalPathGraph(project, sources, fieldScope));
            const auto actual = incremental.buildNodes();
            const auto expected = reloaded.buildNodes();
            ASSERT_EQ(actual.size(), expected.size());
            for (size_t index = 0; index < expected.size(); ++index) {
                EXPECT_EQ(actual[index].id, expected[index].id);
                EXPECT_EQ(actual[index].content, expected[index].content);
            }
            const auto actualEdges = incremental.buildEdges();
            const auto expectedEdges = reloaded.buildEdges();
            ASSERT_EQ(actualEdges.size(), expectedEdges.size());
            for (size_t index = 0; index < expectedEdges.size(); ++index)
                EXPECT_EQ(actualEdges[index].gainContent, expectedEdges[index].gainContent);
        };
        for (const auto& editScope : scopes) {
            for (const auto& [name, value] : std::array<std::pair<const char*, double>, 3>{
                     std::pair{"volume", -12.0}, {"pitch", 700.0}, {"loopCount", 4.0}}) {
                const auto fieldName = QString::fromLatin1(name);
                const auto* field = PlayablePropertyAuthoringV1::fieldByName(fieldName);
                ASSERT_NE(field, nullptr);
                ASSERT_TRUE(PlayablePropertyAuthoringV1::setOverride(
                    *s1, *locator, field->id, value, editScope));
                incremental.refreshNodeContents(*s1, fieldName);
                expectReloadEquivalent(inputs());
                ASSERT_TRUE(PlayablePropertyAuthoringV1::clearOverride(
                    *s1, *locator, field->id, editScope));
                incremental.refreshNodeContents(*s1, fieldName);
                expectReloadEquivalent(inputs());
            }
        }
        s1->comp<VSound>()->scheduleOffsetSec = 1.25;
        incremental.refreshNodeContents(*s1, QStringLiteral("scheduleOffsetSec"));
        expectReloadEquivalent(inputs());
        const std::vector<SignalPathIdentity> replacement{{s2->guid(), {}}};
        incremental.clear();
        incremental.loadGraph(project, buildSignalPathGraph(project, replacement, fieldScope));
        incremental.refreshNodeContents(*s1, QStringLiteral("volume"));
        expectReloadEquivalent(replacement);
    }
}

}
