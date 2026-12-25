#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "UndoCommands.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PlatformContextService.h"
#include "Widgets/Blueprint/SignalPathEditing.h"
#include "Widgets/Blueprint/SignalPathScope.h"

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <algorithm>

namespace {

using namespace harken::studio;
using T = ProjectItemType;

class SignalPathEditingTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
        PlatformContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ASSERT_TRUE(directory.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("SignalPathEditingProject");
        config.location = directory.path();
        config.platforms = {{QUuid::createUuid(), QStringLiteral("Windows"), BasePlatform::Windows}};
        ASSERT_TRUE(manager.createProject(config));
        master = manager.getMasterBusItem();
        busA = manager.createItem(master, QStringLiteral("BusA"), T::Bus);
        busB = manager.createItem(master, QStringLiteral("BusB"), T::Bus);
        busC = manager.createItem(master, QStringLiteral("BusC"), T::Bus);
        root = manager.createItem(nullptr, QStringLiteral("Root"), T::Layer);
        child = manager.createItem(root, QStringLiteral("Child"), T::Container);
        ASSERT_TRUE(busA && busB && busC && root && child);
        ASSERT_TRUE(manager.createItem(child, QStringLiteral("Sound"), T::Sound));
        root->fieldGroups.output.shared = output(busA);
        root->fieldGroups.send.shared = sends({busB});
    }

    void TearDown() override
    {
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
    }

    static GroupState<OutputFieldGroup> output(const ProjectItem* bus)
    {
        return {FieldGroupMode::Local, OutputFieldGroup{toFieldGroupGuid(bus->guid()), -3.0f}};
    }

    static GroupState<SendFieldGroup> sends(const std::vector<const ProjectItem*>& buses)
    {
        SendFieldGroup group;
        for (const auto* bus : buses)
            group.sends.push_back({toFieldGroupGuid(QUuid::createUuid()), toFieldGroupGuid(bus->guid()), -6.0f, {}});
        return {FieldGroupMode::Local, std::move(group)};
    }

    static GroupState<SidechainFieldGroup> sidechains(const ProjectItem* bus)
    {
        return {FieldGroupMode::Local, SidechainFieldGroup{{{toFieldGroupGuid(QUuid::createUuid()),
            toFieldGroupGuid(bus->guid()), -6.0f, true, {}}}}};
    }

    SignalPathGraph graph() const { return buildProjectSignalPathGraph(*manager.currentProject(), {}); }

    static std::vector<size_t> routesOf(const SignalPathGraph& graph, const ProjectItem* definition,
                                        const ProjectItem* bus = nullptr)
    {
        std::vector<size_t> result;
        for (size_t index = 0; index < graph.edges.size(); ++index) {
            const auto& edge = graph.edges[index];
            if (edge.routingSource && edge.routingSource->objectGuid == definition->guid()
                && (!bus || graph.nodes[edge.to.occurrenceIndex].key.objectGuid == bus->guid()))
                result.push_back(index);
        }
        return result;
    }

    void remove(const ProjectItem* definition, const ProjectItem* bus = nullptr)
    {
        const auto current = graph();
        ASSERT_TRUE(current.ok());
        auto plan = prepareSignalPathDisconnect(current, routesOf(current, definition, bus));
        ASSERT_TRUE(plan.ok()) << plan.error.toStdString();
        ASSERT_TRUE(applySignalPathConnect(std::move(plan)));
    }

    DefinitionFieldGroups inheritedInInspector(const ProjectItem* item, FieldGroupId group) const
    {
        FieldGroupEditRequest request;
        request.definition = item->guid();
        request.group = group;
        request.scopes.shared = true;
        request.operation = SetFieldGroupMode{FieldGroupMode::Inherit};
        const auto result = prepareFieldGroupEdit(*manager.currentProject(), request);
        EXPECT_TRUE(result.ok());
        return result.after.value_or(item->fieldGroups);
    }

    ProjectManager& manager = ProjectManager::instance();
    QTemporaryDir directory;
    ProjectItem* master = nullptr;
    ProjectItem* busA = nullptr;
    ProjectItem* busB = nullptr;
    ProjectItem* busC = nullptr;
    ProjectItem* root = nullptr;
    ProjectItem* child = nullptr;
};

TEST_F(SignalPathEditingTest, DeletingAChildRouteEqualsTurningOnInherit)
{
    const DefinitionFieldGroups inherited = child->fieldGroups;
    const auto verify = [&](FieldGroupId group, const auto& author) {
        SCOPED_TRACE(static_cast<int>(group));
        child->fieldGroups = inherited;
        author(child->fieldGroups);
        const auto before = child->fieldGroups;
        const auto expected = inheritedInInspector(child, group);
        ASSERT_NE(expected, before);
        remove(child);
        EXPECT_EQ(child->fieldGroups, expected);
        EXPECT_TRUE(routesOf(graph(), child).empty());
        EXPECT_FALSE(routesOf(graph(), root).empty());
        ASSERT_TRUE(UndoRedoManager::instance().undo());
        EXPECT_EQ(child->fieldGroups, before);
    };
    verify(FieldGroupId::Output, [&](auto& groups) { groups.output.shared = output(busC); });
    verify(FieldGroupId::Output, [&](auto& groups) { groups.output.shared = output(master); });
    verify(FieldGroupId::Send, [&](auto& groups) { groups.send.shared = sends({master, busB}); });
    verify(FieldGroupId::Sidechain, [&](auto& groups) { groups.sidechain.shared = sidechains(busC); });
}

TEST_F(SignalPathEditingTest, AChildKeepsItsRemainingSendsUntilTheLastOneIsDeleted)
{
    child->fieldGroups.send.shared = sends({master, busB});
    remove(child, busB);
    ASSERT_EQ(child->fieldGroups.send.shared.mode, FieldGroupMode::Local);
    ASSERT_EQ(child->fieldGroups.send.shared.localHistory->sends.size(), 1u);
    EXPECT_EQ(child->fieldGroups.send.shared.localHistory->sends.front().targetBusID, toFieldGroupGuid(master->guid()));
    remove(child, master);
    EXPECT_EQ(child->fieldGroups.send.shared.mode, FieldGroupMode::Inherit);
}

TEST_F(SignalPathEditingTest, RootRoutesFallBackToMasterAndNeverInherit)
{
    remove(root);
    EXPECT_EQ(root->fieldGroups.output.shared.mode, FieldGroupMode::Local);
    EXPECT_EQ(root->fieldGroups.output.shared.localHistory->outputBusRef, toFieldGroupGuid(master->guid()));
    EXPECT_EQ(root->fieldGroups.send.shared.mode, FieldGroupMode::Local);
    EXPECT_TRUE(root->fieldGroups.send.shared.localHistory->sends.empty());

    const auto current = graph();
    const auto toMaster = routesOf(current, root, master);
    ASSERT_EQ(toMaster.size(), 1u);
    EXPECT_FALSE(signalPathEdgeDeletable(current, toMaster.front()));
    EXPECT_FALSE(prepareSignalPathDisconnect(current, toMaster).ok());
}

}
