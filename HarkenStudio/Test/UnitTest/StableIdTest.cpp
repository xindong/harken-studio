#include "DetachedItemBuilder.h"
#include "ObjectRegistry.h"
#include "ProjectSerializer.h"
#include "ProjectTypes.h"
#include "Components/VMixNode.h"
#include "Support/ProjectPlatformTestUtils.h"

#include <gtest/gtest.h>
#include <QJsonObject>

namespace {

std::shared_ptr<harken::studio::ProjectItem> makeItem(
    const QString& name,
    harken::studio::ProjectItem::Type type,
    uint32_t objectId,
    const QUuid& guid = {})
{
    auto item = harken::studio::DetachedItemBuilder::create(type, name, guid);
    item->objectID = objectId;
    return item;
}

void appendChild(const std::shared_ptr<harken::studio::ProjectItem>& parent,
                 const std::shared_ptr<harken::studio::ProjectItem>& child)
{
    EXPECT_TRUE(harken::studio::DetachedItemBuilder::attachChild(*parent, child));
}

}

TEST(EditorStableIds, IndependentBranchesDoNotShareObjectIdentity)
{
    auto first = makeItem(QStringLiteral("New Sound"), harken::studio::ProjectItem::Type::Sound, 5);
    auto second = makeItem(QStringLiteral("New Sound"), harken::studio::ProjectItem::Type::Sound, 5);
    EXPECT_EQ(first->objectID, second->objectID);
    EXPECT_NE(first->runtimeId(), second->runtimeId());
    EXPECT_EQ(harken::studio::authoringUuid(first->runtimeId()), first->guid());
    const auto original = first->runtimeId();
    ASSERT_TRUE(harken::studio::DetachedItemBuilder::setName(*first, QStringLiteral("Renamed")));
    first->sourcePath = QStringLiteral("Other/Source.wav");
    first->objectID = 99;
    EXPECT_EQ(first->runtimeId(), original);
}

TEST(EditorStableIds, DuplicateIdentityIsRejectedWithoutReminting)
{
    auto project = HarkenTest::projectWithPlatforms();
    auto& registry = project.registry();
    project.root = makeItem(QStringLiteral("Root"), harken::studio::ProjectItem::Type::None, 1);
    auto first = makeItem(QStringLiteral("One"), harken::studio::ProjectItem::Type::Sound, 2);
    auto second = makeItem(QStringLiteral("Two"), harken::studio::ProjectItem::Type::Action, 3);
    ASSERT_TRUE(harken::studio::DetachedItemBuilder::setIdentity(*second, first->guid(), second->name()));
    appendChild(project.root, first);
    appendChild(project.root, second);
    QString error;
    EXPECT_FALSE(harken::studio::ObjectRegistry::validateProject(project, &error));
    EXPECT_EQ(first->guid(), second->guid());
    EXPECT_FALSE(registry.loadFromProject(project, &error));
    ASSERT_TRUE(harken::studio::DetachedItemBuilder::setIdentity(*second, QUuid::createUuid(), second->name()));
    EXPECT_TRUE(harken::studio::ObjectRegistry::validateProject(project, &error));
}

TEST(EditorStableIds, MissingIdentityIsRejectedWithoutAssigningOne)
{
    auto project = HarkenTest::projectWithPlatforms();
    project.root = makeItem(QStringLiteral("Root"), harken::studio::ProjectItem::Type::None, 1);
    QString error;
    ASSERT_TRUE(harken::studio::ObjectRegistry::validateProject(project, &error));
    ASSERT_TRUE(harken::studio::DetachedItemBuilder::setIdentity(*project.root, QUuid{}, project.root->name()));
    EXPECT_FALSE(harken::studio::ObjectRegistry::validateProject(project, &error));
    EXPECT_TRUE(project.root->guid().isNull());
}

TEST(EditorStableIds, EmbeddedEntitiesShareTheProjectIdentityDomain)
{
    auto project = HarkenTest::projectWithPlatforms();
    project.root = makeItem(QStringLiteral("Root"), harken::studio::ProjectItem::Type::None, 1);
    auto sound = makeItem(QStringLiteral("Sound"), harken::studio::ProjectItem::Type::Sound, 2);
    appendChild(project.root, sound);
    auto binding = harken::studio::BindingSemantics::defaultBinding(
        harken::studio::BindingSemantics::volumeAddress(), QUuid::createUuid());
    binding.guid = sound->guid();
    binding.address = harken::studio::BindingSemantics::volumeAddress();
    binding.variable = QUuid::createUuid();
    ASSERT_TRUE(sound->compOrCreate<harken::studio::VMixNode>()->bindings.replace({binding}));
    QString error;
    EXPECT_FALSE(harken::studio::ObjectRegistry::validateProject(project, &error));
    binding.guid = QUuid::createUuid();
    ASSERT_TRUE(sound->comp<harken::studio::VMixNode>()->bindings.replace({binding}));
    EXPECT_TRUE(harken::studio::ObjectRegistry::validateProject(project, &error));
    ASSERT_TRUE(project.registry().loadFromProject(project, &error));
    const auto* location = project.registry().entry(harken::studio::authoringUuid(binding.runtimeId()));
    ASSERT_NE(location, nullptr);
    EXPECT_EQ(location->kind, harken::studio::ObjectKind::Binding);
    EXPECT_EQ(location->owner, sound->guid());
}

TEST(EditorStableIds, ProjectItemJsonRoundTripHasOneUuidIdentity)
{
    auto root = makeItem(QStringLiteral("Layer"), harken::studio::ProjectItem::Type::Layer, 100);
    auto child = makeItem(QStringLiteral("Shot"), harken::studio::ProjectItem::Type::Sound, 101);
    appendChild(root, child);
    harken::studio::ProjectSerializer serializer;
    const QJsonObject json = serializer.projectItemToJson(*root);
    harken::studio::ProjectItem loaded;
    ASSERT_TRUE(serializer.projectItemFromJson(json, loaded));
    EXPECT_EQ(loaded.runtimeId(), root->runtimeId());
    ASSERT_EQ(loaded.children().size(), 1u);
    EXPECT_EQ(loaded.children()[0]->runtimeId(), child->runtimeId());
    EXPECT_EQ(loaded.children()[0]->parent(), &loaded);
}

TEST(EditorStableIds, EqualLowHalvesRemainDistinctInProjectIndex)
{
    auto project = HarkenTest::projectWithPlatforms();
    auto& registry = project.registry();
    project.root = makeItem(QStringLiteral("Root"), harken::studio::ProjectItem::Type::None, 1);
    auto first = makeItem(QStringLiteral("One"), harken::studio::ProjectItem::Type::Sound, 2,
                          QUuid(QStringLiteral("11111111-1111-4111-8111-111111111111")));
    auto second = makeItem(QStringLiteral("Two"), harken::studio::ProjectItem::Type::Sound, 3,
                           QUuid(QStringLiteral("22222222-2222-4222-8111-111111111111")));
    appendChild(project.root, first);
    appendChild(project.root, second);
    ASSERT_EQ(first->runtimeId().low, second->runtimeId().low);
    ASSERT_TRUE(registry.loadFromProject(project));
    ASSERT_NE(registry.entry(harken::studio::authoringUuid(first->runtimeId())), nullptr);
    ASSERT_NE(registry.entry(harken::studio::authoringUuid(second->runtimeId())), nullptr);
    EXPECT_EQ(registry.displayName(harken::studio::authoringUuid(first->runtimeId())), first->name());
    EXPECT_EQ(registry.displayName(harken::studio::authoringUuid(second->runtimeId())), second->name());
}

TEST(EditorStableIds, JsonWithoutUuidCannotUseDestinationIdentity)
{
    auto source = makeItem(QStringLiteral("Layer"), harken::studio::ProjectItem::Type::Layer, 100);
    harken::studio::ProjectSerializer serializer;
    auto json = serializer.projectItemToJson(*source);
    harken::studio::ProjectItem valid;
    ASSERT_TRUE(serializer.projectItemFromJson(json, valid));
    json.remove(QStringLiteral("guid"));
    harken::studio::ProjectItem destination;
    const auto initialGuid = destination.guid();
    EXPECT_FALSE(serializer.projectItemFromJson(json, destination));
    EXPECT_EQ(destination.guid(), initialGuid);
}
