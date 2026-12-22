#include "Support/ProjectPlatformTestUtils.h"
#include "FieldGroupEditing.h"
#include "FieldGroupProjectAdapter.h"
#include "ConversionDefaults.h"
#include "ProjectSerializer.h"
#include "ReferenceSlotResolution.h"
#include "TemplateApplyService.h"

#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"
#include "DetachedItemBuilder.h"
#include "ObjectRegistry.h"
#include "ProjectTypes.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <map>
#include <memory>

namespace harken::studio {
namespace {

using namespace harken::studio::project_schema;
using States = std::map<QUuid, DefinitionFieldGroups>;

std::shared_ptr<ProjectItem> item(std::uint64_t id, ProjectItem::Type type)
{
    return DetachedItemBuilder::create(type, QString::number(id),
                                       QUuid(QStringLiteral("00000000-0000-0000-0001-%1")
                                                 .arg(id, 12, 16, QLatin1Char('0'))));
}

void own(const std::shared_ptr<ProjectItem>& parent,
         const std::shared_ptr<ProjectItem>& child)
{
    EXPECT_TRUE(DetachedItemBuilder::attachChild(*parent, child));
}

FieldGroupProjectView projectView(ProjectData& project, const States& states)
{
    return buildFieldGroupProjectView(project, [&](const ProjectItem& definition) {
        const auto found = states.find(definition.guid());
        return found == states.end() ? nullptr : &found->second;
    });
}

TEST(FieldGroupProjectAdapter, FileBindingEnumerationDoesNotCreateRootsOrReorderChildren)
{
    ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android", "macOS", "Linux", "iOS"});
    auto segment = item(1, ProjectItem::Type::Segment);
    auto first = item(2, ProjectItem::Type::Track);
    auto second = item(3, ProjectItem::Type::Track);
    ASSERT_TRUE(project.registry().attachRoot(second, ItemTypeCatalog::Bucket::Layers));
    ASSERT_TRUE(project.registry().attachRoot(first, ItemTypeCatalog::Bucket::Layers));
    ASSERT_TRUE(project.registry().attachRoot(segment, ItemTypeCatalog::Bucket::Layers));
    project.registry().clear();
    own(segment, first);
    own(segment, second);
    States states{{segment->guid(), MakeRootFieldGroups({0, 100})},
                  {first->guid(), {}}, {second->guid(), {}}};
    const auto index = harken::studio::bridge::canonicalRuntimeProjectSourceIndex(project);
    ASSERT_TRUE(index->valid);
    EXPECT_EQ(index->parentDefinition.at(first.get()), segment.get());
    EXPECT_EQ(index->parentDefinition.at(second.get()), segment.get());
    ASSERT_EQ(index->children.at(segment.get()).size(), 2u);
    EXPECT_EQ(index->children.at(segment.get())[0], first.get());
    EXPECT_EQ(index->children.at(segment.get())[1], second.get());
    const auto view = projectView(project, states);
    ASSERT_TRUE(view.ok());
    EXPECT_EQ(view.definitions.size(), 3u);
    EXPECT_TRUE(FieldGroupResolver(view.definitions, {0, 100}).ok());
}

TEST(FieldGroupProjectAdapter, RefusesDetachedParentReferences)
{
    ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android", "macOS", "Linux", "iOS"});
    auto sound = item(1, ProjectItem::Type::Sound);
    sound->parentRef.kind = ParentRef::Kind::Item;
    sound->parentRef.guid = item(2, ProjectItem::Type::Layer)->guid();
    project.registry().attachRoot(sound, ItemTypeCatalog::Bucket::Layers);
    const auto view = projectView(project, {{sound->guid(), {}}});
    EXPECT_FALSE(view.ok());
    EXPECT_TRUE(view.definitions.empty());
    ASSERT_FALSE(view.diagnostics.empty());
}

TEST(FieldGroupProjectAdapter, NumericPreviewMatchesPreparedEditsAcrossScopesAndInheritance)
{
    using Property = harkenplayableproperties::PlayablePropertyIdV1;
    auto project = HarkenTest::projectWithPlatforms({"Windows", "Android"});
    const auto bus = item(1, ProjectItem::Type::Bus);
    const auto layer = item(2, ProjectItem::Type::Layer);
    const auto sound = item(3, ProjectItem::Type::Sound);
    own(layer, sound);
    project.registry().attachRoot(bus, ItemTypeCatalog::Bucket::Busses);
    project.registry().attachRoot(layer, ItemTypeCatalog::Bucket::Layers);
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(bus->guid()));
    const std::array ancestry{fieldGroupDefinitionView(*sound), fieldGroupDefinitionView(*layer)};
    const auto windows = toFieldGroupGuid(project.platforms[0].id);
    const auto android = toFieldGroupGuid(project.platforms[1].id);
    const FieldGroupEditScopes shared{true, {}};
    const FieldGroupEditScopes platforms{false, {windows, android}};

    const auto check = [&](Property field, const FieldGroupEditScopes& scopes, float value, bool editable) {
        SCOPED_TRACE(::testing::Message() << "field=" << static_cast<int>(field)
                     << " shared=" << scopes.shared << " value=" << value);
        const auto before = sound->fieldGroups;
        const auto prepared = prepareFieldGroupEdit(project, {sound->guid(), *FieldGroupForProperty(field),
            scopes, SetFieldGroupField{field, value}, before});
        const auto preview = previewFieldGroupNumber(project, *sound, scopes, field, value, ancestry);
        EXPECT_EQ(prepared.after.has_value(), editable);
        EXPECT_EQ(preview, prepared.after);
        EXPECT_EQ(sound->fieldGroups, before);
    };
    const auto fields = {Property::OutputBusVolume, Property::SpatialPanning,
                         Property::SpatialAttenuationDistanceScaling};
    for (const auto field : fields) {
        check(field, shared, 0.5f, false);
        check(field, platforms, 0.5f, false);
    }

    sound->fieldGroups = layer->fieldGroups;
    sound->fieldGroups.output.shared.mode = FieldGroupMode::Local;
    sound->fieldGroups.spatialRating.shared.mode = FieldGroupMode::Local;
    auto output = *sound->fieldGroups.output.shared.localHistory;
    output.outputBusVolume = -12.0f;
    sound->fieldGroups.output.platforms[windows] = {FieldGroupMode::UseShared, output,
        FieldGroupFieldMask(Property::OutputBusVolume)};
    for (const auto field : fields) {
        check(field, shared, 0.5f, true);
        check(field, platforms, 0.5f, true);
        check(field, platforms, std::numeric_limits<float>::quiet_NaN(), false);
    }
}

TEST(FieldGroupProjectAdapter, ChangeValidationAgreesWithProjectValidation)
{
    auto project = HarkenTest::projectWithPlatforms({"Windows"});
    const auto master = item(1, ProjectItem::Type::Bus);
    const auto music = item(2, ProjectItem::Type::Bus);
    const auto layer = item(3, ProjectItem::Type::Layer);
    const auto container = item(4, ProjectItem::Type::Container);
    const auto sound = item(5, ProjectItem::Type::Sound);
    own(master, music);
    own(layer, container);
    own(container, sound);
    project.registry().attachRoot(master, ItemTypeCatalog::Bucket::Busses);
    project.registry().attachRoot(layer, ItemTypeCatalog::Bucket::Layers);
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    project.registry().touch(layer->guid());
    ASSERT_TRUE(validateFieldGroupProject(project).ok());

    const auto check = [&](const std::shared_ptr<ProjectItem>& changed, bool valid) {
        project.registry().touch(changed->guid());
        ObjectChanges changes;
        changes.touched = {changed->guid()};
        EXPECT_EQ(validateFieldGroupProject(project).ok(), valid);
        EXPECT_EQ(validateFieldGroupChanges(project, changes).ok(), valid);
    };
    const auto local = [&](const auto& edit) {
        sound->fieldGroups = layer->fieldGroups;
        sound->fieldGroups.output.shared.mode = FieldGroupMode::Local;
        sound->fieldGroups.send.shared.mode = FieldGroupMode::Local;
        edit(*sound->fieldGroups.output.shared.localHistory, *sound->fieldGroups.send.shared.localHistory);
        check(sound, sound->fieldGroups.output.shared.localHistory->outputBusRef
            == toFieldGroupGuid(music->guid()) && sound->fieldGroups.send.shared.localHistory->sends.empty());
    };
    local([&](OutputFieldGroup& output, SendFieldGroup&) { output.outputBusRef = toFieldGroupGuid(music->guid()); });
    local([&](OutputFieldGroup& output, SendFieldGroup&) { output.outputBusRef = toFieldGroupGuid(QUuid::createUuid()); });
    local([&](OutputFieldGroup& output, SendFieldGroup&) { output.outputBusRef = toFieldGroupGuid(sound->guid()); });
    local([&](OutputFieldGroup& output, SendFieldGroup& send) {
        output.outputBusRef = toFieldGroupGuid(music->guid());
        send.sends.push_back({toFieldGroupGuid(QUuid::createUuid()), toFieldGroupGuid(music->guid())});
    });
    sound->fieldGroups = {};
    check(sound, true);

    layer->fieldGroups.output.platforms[toFieldGroupGuid(QUuid::createUuid())] =
        layer->fieldGroups.output.shared;
    check(layer, false);
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    check(layer, true);

    layer->fieldGroups.output.shared.localHistory->outputBusRef = toFieldGroupGuid(music->guid());
    project.registry().touch(layer->guid());
    ASSERT_TRUE(validateFieldGroupProject(project).ok());
    ASSERT_NE(project.registry().detach(music->guid()), nullptr);
    ObjectChanges removed;
    removed.removed = {music->guid()};
    EXPECT_FALSE(validateFieldGroupProject(project).ok());
    EXPECT_FALSE(validateFieldGroupChanges(project, removed).ok());
}

TEST(FieldGroupProjectAdapter, PlatformEditsPreserveTheOtherValueOfAnAtomicGroup)
{
    auto project = HarkenTest::projectWithPlatforms({"Windows", "Android"});
    const auto master = item(1, ProjectItem::Type::Bus);
    const auto layer = item(2, ProjectItem::Type::Layer);
    const auto sound = item(3, ProjectItem::Type::Sound);
    own(layer, sound);
    project.registry().attachRoot(master, ItemTypeCatalog::Bucket::Busses);
    project.registry().attachRoot(layer, ItemTypeCatalog::Bucket::Layers);
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    const auto windows = toFieldGroupGuid(project.platforms[0].id);
    const auto android = toFieldGroupGuid(project.platforms[1].id);
    layer->fieldGroups.mediaLoading.shared.localHistory = MediaLoadingValues{true, false};
    layer->fieldGroups.mediaLoading.platforms[windows] = {FieldGroupMode::UseShared, MediaLoadingValues{}};
    const FieldGroupEditScopes platforms{false, {windows, android}};
    const FieldGroupEditRequest edit{layer->guid(), FieldGroupId::MediaLoading, platforms,
                                    SetMediaLoadingField{MediaLoadingField::Stream, true}, layer->fieldGroups};
    const auto result = prepareFieldGroupEdit(project, edit);
    ASSERT_TRUE(result.ok());
    layer->fieldGroups = *result.after;
    const auto effective = [&](AuthoringGuid platform) {
        const auto snapshot = buildFieldGroupEffectiveSnapshot(project, platform);
        return snapshot.definitions.at(toFieldGroupGuid(sound->guid())).mediaLoading;
    };
    EXPECT_EQ(effective(windows), (MediaLoadingValues{false, true}));
    EXPECT_EQ(effective(android), (MediaLoadingValues{true, true}));
    const auto cleared = prepareFieldGroupEdit(project, {layer->guid(), FieldGroupId::MediaLoading,
        {false, {windows}}, ClearMediaLoadingOverride{}, layer->fieldGroups});
    ASSERT_TRUE(cleared.ok());
    layer->fieldGroups = *cleared.after;
    EXPECT_EQ(effective(windows), (MediaLoadingValues{true, false}));
    EXPECT_EQ(effective(android), (MediaLoadingValues{true, true}));
}

TEST(FieldGroupProjectAdapter, RefusesMultipleOwnersAndDuplicateEdges)
{
    for (bool duplicateEdge : {false, true}) {
        ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android", "macOS", "Linux", "iOS"});
        auto first = item(1, ProjectItem::Type::Layer);
        auto second = item(2, ProjectItem::Type::Layer);
        auto sound = item(3, ProjectItem::Type::Sound);
        ASSERT_TRUE(project.registry().attachRoot(first, ItemTypeCatalog::Bucket::Layers));
        ASSERT_TRUE(project.registry().attachRoot(second, ItemTypeCatalog::Bucket::Layers));
        project.registry().clear();
        own(first, sound);
        ASSERT_TRUE(DetachedItemBuilder::setParent(*sound, nullptr));
        own(duplicateEdge ? first : second, sound);
        ASSERT_TRUE(DetachedItemBuilder::setParent(*sound, first.get()));
        const auto view = projectView(project,
            {{first->guid(), {}}, {second->guid(), {}}, {sound->guid(), {}}});
        EXPECT_FALSE(view.ok());
        EXPECT_TRUE(view.definitions.empty());
        EXPECT_TRUE(view.referenceTargets.empty());
    }
}

TEST(FieldGroupProjectAdapter, RefusesCyclesWithoutRecursingThroughDocumentPaths)
{
    ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android", "macOS", "Linux", "iOS"});
    auto first = item(1, ProjectItem::Type::Layer);
    auto second = item(2, ProjectItem::Type::Layer);
    ASSERT_TRUE(project.registry().attachRoot(first, ItemTypeCatalog::Bucket::Layers));
    project.registry().clear();
    own(first, second);
    ASSERT_TRUE(DetachedItemBuilder::setParent(*first, nullptr));
    own(second, first);
    const auto view = projectView(project, {{first->guid(), {}}, {second->guid(), {}}});
    EXPECT_FALSE(view.ok());
    EXPECT_TRUE(view.definitions.empty());
    EXPECT_TRUE(DetachedItemBuilder::clearChildren(*first));
    EXPECT_TRUE(DetachedItemBuilder::clearChildren(*second));
    EXPECT_TRUE(DetachedItemBuilder::setParent(*first, nullptr));
    EXPECT_TRUE(DetachedItemBuilder::setParent(*second, nullptr));
}

TEST(FieldGroupProjectAdapter, RefusesMismatchedBackPointersAndDuplicateGuids)
{
    ProjectData project = HarkenTest::projectWithPlatforms({"Windows", "Android", "macOS", "Linux", "iOS"});
    auto layer = item(1, ProjectItem::Type::Layer);
    auto sound = item(2, ProjectItem::Type::Sound);
    auto wrong = item(3, ProjectItem::Type::Layer);
    ASSERT_TRUE(project.registry().attachRoot(layer, ItemTypeCatalog::Bucket::Layers));
    ASSERT_TRUE(project.registry().attachRoot(wrong, ItemTypeCatalog::Bucket::Layers));
    project.registry().clear();
    own(layer, sound);
    ASSERT_TRUE(DetachedItemBuilder::setParent(*sound, wrong.get()));
    States states{{layer->guid(), {}}, {sound->guid(), {}}, {wrong->guid(), {}}};
    EXPECT_FALSE(projectView(project, states).ok());
    ASSERT_TRUE(DetachedItemBuilder::setParent(*sound, layer.get()));
    ASSERT_TRUE(DetachedItemBuilder::setIdentity(*wrong, sound->guid(), wrong->name()));
    EXPECT_FALSE(projectView(project, states).ok());
}

TEST(FieldGroupProjectAdapter, TemplateInstancesUseDestinationDefaultsThroughoutTheirOwnershipTree)
{
    auto project = HarkenTest::projectWithPlatforms();
    auto master = item(100, ProjectItem::Type::Bus);
    auto original = item(101, ProjectItem::Type::Conversion);
    auto destination = item(102, ProjectItem::Type::Conversion);
    auto layer = item(1, ProjectItem::Type::Layer);
    auto sound = item(2, ProjectItem::Type::Sound);
    for (const auto& value : {master, original, destination, layer, sound})
        value->attachDefaultComponents();
    ASSERT_TRUE(DetachedItemBuilder::setName(*master, QStringLiteral("Master Bus")));
    ASSERT_TRUE(project.registry().attachRoot(master, ItemTypeCatalog::Bucket::Busses));
    const auto platform = project.platforms.front().id;
    for (const auto& conversionItem : {original, destination}) {
        conversionItem->comp<VConversion>()->config = ConversionDefaults::newConfig();
        ASSERT_TRUE(project.registry().attachRoot(conversionItem, ItemTypeCatalog::Bucket::Conversions));
    }
    project.defaultConversionRefs.insert(platform, original->guid());
    layer->fieldGroups = MakeRootFieldGroups(toFieldGroupGuid(master->guid()));
    layer->fieldGroups.conversion.shared.localHistory = ConversionFieldGroup{toFieldGroupGuid(original->guid())};
    own(layer, sound);
    ASSERT_TRUE(project.registry().attachRoot(layer, ItemTypeCatalog::Bucket::Layers));
    ProjectSerializer serializer;
    ASSERT_TRUE(serializer.prepareReferenceWrite(project));
    ProjectTemplateData data;
    data.displayName = QStringLiteral("Ownership Tree");
    data.bus.name = master->name();
    data.bus.authoring = serializer.projectItemToJson(*master);
    data.content = {serializer.projectItemToJson(*layer)};
    ASSERT_FALSE(data.bus.authoring.isEmpty());
    ASSERT_FALSE(data.content.first().toObject().isEmpty());
    while (!project.layers().empty()) {
        ASSERT_NE(project.registry().detach(project.layers().back().rootItem->guid()), nullptr);
    }
    for (const auto& defaultRef : {destination->guid(), QUuid{}}) {
        SCOPED_TRACE(defaultRef.toString().toStdString());
        project.defaultConversionRefs.clear();
        if (!defaultRef.isNull()) project.defaultConversionRefs.insert(platform, defaultRef);
        QString error;
        ASSERT_TRUE(TemplateApplyService::seedTemplateInto(project, data, &error)) << error.toStdString();
        ASSERT_EQ(project.layers().size(), 1u);
        const auto root = project.layers().front().rootItem;
        ASSERT_NE(root, nullptr);
        ASSERT_EQ(root->children().size(), 1u);
        EXPECT_NE(root->guid(), layer->guid());
        const auto effective = std::make_shared<const FieldGroupEffectiveSnapshot>(
            buildFieldGroupEffectiveSnapshot(project, toFieldGroupGuid(platform)));
        ASSERT_TRUE(effective->ok());
        for (const auto* instance : {root.get(), root->children().front().get()}) {
            const auto resolved = ReferenceSlotResolution::resolveEffectiveConversion(
                ReferenceSlotResolution::buildResolutionScope(instance, effective));
            ASSERT_TRUE(resolved.valid) << resolved.error.toStdString();
            EXPECT_EQ(resolved.target, defaultRef.isNull() ? nullptr : destination.get());
        }
        while (!project.layers().empty()) {
            ASSERT_NE(project.registry().detach(project.layers().back().rootItem->guid()), nullptr);
        }
    }
}

}
}
