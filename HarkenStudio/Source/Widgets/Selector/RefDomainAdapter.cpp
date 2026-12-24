
#include "RefDomainAdapter.h"

#include "SelectorWindow.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AuthoringPolicy.h"
#include "Core/AssetPipeline/PathUtils.h"
#include "Core/Components/VSound.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeManager.h"
#include "Widgets/Shared/AudioAssetLabels.h"
#include "Widgets/Shared/TreeRowStyle.h"
#include "Widgets/Shared/TypeFilter.h"
#include "Widgets/Shared/UiHiddenBucket.h"

#include <QHash>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtGlobal>

#include <algorithm>
#include <functional>

namespace harken::studio {
namespace {

class ProjectObjectAdapter final : public IRefDomainAdapter
{
public:
    bool exists(const RefId& id) const override
    {
        return id.domain == RefDomain::ProjectObject
            && ProjectManager::instance().findItemByGuid(id.guid) != nullptr;
    }

    QString displayName(const RefId& id) const override
    {
        ProjectItem* item = id.domain == RefDomain::ProjectObject
            ? ProjectManager::instance().findItemByGuid(id.guid) : nullptr;
        return item ? item->name() : QString();
    }

    QString tooltip(const RefId& id) const override
    {
        ProjectItem* item = id.domain == RefDomain::ProjectObject
            ? ProjectManager::instance().findItemByGuid(id.guid) : nullptr;
        if (!item)
            return {};
        const auto* project = ProjectManager::instance().currentProject();
        QString tip = project ? project->itemPath(item) : item->name();
        if (const auto* sound = item->comp<VSound>()) {
            const auto appendSources = [&](const SoundSourceSet& sources, const QString& language) {
                for (const auto& source : sources.entries) {
                    const auto* asset = AssetRegistry::instance().getAsset(source.sourceId);
                    QString path = asset ? assetDisplayPath(*asset) : QObject::tr("Missing");
                    if (!source.name.isEmpty())
                        path = source.name + QStringLiteral(" \u2014 ") + path;
                    tip += QLatin1Char('\n') + (language.isEmpty()
                        ? QObject::tr("Source: %1").arg(path)
                        : QObject::tr("Source (%1): %2").arg(language, path));
                }
            };
            if (sound->distinguishLanguage) {
                for (auto it = sound->sources.localized.cbegin(); it != sound->sources.localized.cend(); ++it)
                    appendSources(it.value(), it.key());
            } else {
                appendSources(sound->sources.plain, {});
            }
        }
        return tip;
    }

    QString typeName(const RefFilter& filter) const override
    {
        return filter.multi.empty() ? ItemTypeCatalog::displayName(filter.single)
                                    : ItemTypeCatalog::displayName(filter.multi);
    }

    QIcon icon(const RefId& id, const QColor& tint) const override
    {
        ProjectItem* item = id.domain == RefDomain::ProjectObject
            ? ProjectManager::instance().findItemByGuid(id.guid) : nullptr;
        if (!item)
            return {};
        return tint.isValid() ? iconForItem(*item, tint) : iconForItem(*item);
    }

    bool matchesFilter(const RefId& id, const RefFilter& filter) const override
    {
        ProjectItem* item = id.domain == RefDomain::ProjectObject
            ? ProjectManager::instance().findItemByGuid(id.guid) : nullptr;
        if (!item)
            return false;
        return TypeFilter::matches(item->type, filter.single, filter.multi)
            && (filter.directChildParentGuid.isNull()
                || (item->parent() && item->parent()->guid() == filter.directChildParentGuid))
            && AuthoringPolicy::validateNewSubtree(*item, nullptr, [](const QUuid& guid) {
                return ProjectManager::instance().findItemByGuid(guid);
            });
    }

    std::unique_ptr<QObject> connectChanged(
        QObject* ctx, std::function<void()> onChanged,
        std::optional<RefId> target) const override
    {
        const std::optional<QUuid> targetGuid = target && target->domain == RefDomain::ProjectObject
            ? std::optional<QUuid>(target->guid) : std::nullopt;
        auto subscription = std::make_unique<QObject>(ctx);
        auto* receiver = subscription.get();
        auto* pm = &ProjectManager::instance();
        auto* registry = &AssetRegistry::instance();
        const auto refreshSources = [targetGuid, cb = onChanged](uint32_t sourceID) {
            if (targetGuid) {
                const auto* item = ProjectManager::instance().findItemByGuid(*targetGuid);
                const auto* sound = item ? item->comp<VSound>() : nullptr;
                if (!sound)
                    return;
                const auto containsSource = [sourceID](const SoundSourceSet& sources) {
                    return std::any_of(sources.entries.begin(), sources.entries.end(),
                        [sourceID](const auto& source) { return source.sourceId == sourceID; });
                };
                const bool affected = sound->distinguishLanguage
                    ? std::any_of(sound->sources.localized.cbegin(), sound->sources.localized.cend(),
                                  containsSource)
                    : containsSource(sound->sources.plain);
                if (!affected)
                    return;
            }
            cb();
        };
        QObject::connect(registry, &AssetRegistry::assetRegistered, receiver, refreshSources);
        QObject::connect(registry, &AssetRegistry::assetModified, receiver, refreshSources);
        QObject::connect(registry, &AssetRegistry::assetUnregistered, receiver, refreshSources);
        QObject::connect(pm, &ProjectManager::itemPropertyChanged, receiver,
            [targetGuid, cb = onChanged](ProjectItem* item, const QString& property, const QObject*) {
                if (item && (!targetGuid || item->guid() == *targetGuid)
                    && (property == QStringLiteral("mode")
                        || property == QStringLiteral("playType")
                        || property == QStringLiteral("kind")
                        || property == QStringLiteral("sources")
                        || property == QStringLiteral("sourceName")
                        || property == QStringLiteral("distinguishLanguage")))
                    cb();
            });
        QObject::connect(pm, &ProjectManager::itemRenamed, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::itemCreated, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::itemDeleted, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::itemMoved, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::folderCreated, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::folderRenamed, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::folderDeleted, receiver, onChanged);
        QObject::connect(pm, &ProjectManager::folderMoved, receiver, onChanged);
        return subscription;
    }

    void populate(QTreeWidget* tree, const SelectorRequest& request) const override
    {
        auto* project = ProjectManager::instance().currentProject();
        if (!project)
            return;

        std::function<QTreeWidgetItem*(ProjectItem*)> build =
            [&](ProjectItem* item) -> QTreeWidgetItem* {
            std::vector<QTreeWidgetItem*> childRows;
            if (request.directChildParentGuid.isNull() || item->guid() == request.directChildParentGuid) {
                for (const auto& child : item->children())
                    if (auto* row = build(child.get()))
                        childRows.push_back(row);
            }

            const bool matchesFilter =
                TypeFilter::matches(item->type, request.filterType, request.filterTypes)
                && (request.directChildParentGuid.isNull()
                    || (item->parent() && item->parent()->guid() == request.directChildParentGuid));
            if (!matchesFilter && childRows.empty())
                return nullptr;

            const TimelineValidation authoring = request.onToggled
                ? TimelineValidation::success()
                : AuthoringPolicy::validateNewSubtree(*item, nullptr, [](const QUuid& guid) {
                    return ProjectManager::instance().findItemByGuid(guid);
                });
            const RefId ref = RefId::projectObject(item->guid());
            const QString selectionError = matchesFilter && authoring && request.selectionError
                ? request.selectionError(ref) : QString();
            const bool selectable = matchesFilter && authoring && selectionError.isEmpty()
                && (!request.isSelectable || request.isSelectable(ref));

            auto* row = new QTreeWidgetItem;
            row->setText(0, item->name());
            row->setToolTip(0, tooltip(ref));
            if (!authoring)
                row->setToolTip(0, row->toolTip(0) + QLatin1Char('\n') + authoring.message);
            if (!selectionError.isEmpty())
                row->setToolTip(0, row->toolTip(0) + QLatin1Char('\n') + selectionError);
            row->setIcon(0, iconForItem(*item));
            row->setData(0, kRoleRefId, QVariant::fromValue(ref));
            row->setData(0, kRoleSelectable, selectable);
            row->setData(0, kRoleSearchPath, project->itemPath(item));
            if (!selectable) {
                row->setFlags(row->flags() & ~Qt::ItemIsSelectable);
                if (childRows.empty())
                    row->setFlags(row->flags() & ~Qt::ItemIsEnabled);
            }
            for (auto* childRow : childRows)
                row->addChild(childRow);
            return row;
        };

        if (!request.directChildParentGuid.isNull()) {
            if (auto* parent = ProjectManager::instance().findItemByGuid(request.directChildParentGuid))
                if (auto* row = build(parent))
                    tree->addTopLevelItem(row);
            return;
        }

        QHash<QString, QTreeWidgetItem*> buckets;
        auto bucketFor = [tree, &buckets](const QString& folder) {
            if (QTreeWidgetItem* existing = buckets.value(folder))
                return existing;
            QTreeWidgetItem* bucket = TreeRowStyle::makeBucketRow(folder);
            bucket->setData(0, kRoleFolderPath, folder);
            bucket->setFlags(bucket->flags() & ~Qt::ItemIsSelectable);
            tree->addTopLevelItem(bucket);
            bucket->setFirstColumnSpanned(true);
            buckets[folder] = bucket;
            return bucket;
        };

        QHash<const PhysicalFolder*, QTreeWidgetItem*> folders;
        const auto folderFor = [&](auto&& self, const PhysicalFolder* folder,
                                   const QString& bucket) -> QTreeWidgetItem* {
            if (!folder)
                return bucketFor(bucket);
            if (auto* existing = folders.value(folder))
                return existing;
            auto* parent = self(self, folder->parent, bucket);
            auto* row = TreeRowStyle::makeFolderRow(folder->name);
            const QString path = bucket + QLatin1Char('/') + project->folderRelPath(folder);
            row->setData(0, kRoleFolderPath, path);
            row->setData(0, kRoleSearchPath, path);
            row->setToolTip(0, path);
            row->setFlags(row->flags() & ~Qt::ItemIsSelectable);
            parent->addChild(row);
            folders.insert(folder, row);
            return row;
        };

        const auto bindings = project->allFileBindings();
        auto addBindingsFor = [&](const QString& folder) {
            for (auto* binding : bindings) {
                if (!binding || !binding->rootItem || binding->parentFolder != folder)
                    continue;
                if (auto* row = build(binding->rootItem.get()))
                    folderFor(folderFor, project->folderForItem(binding->rootItem.get()), folder)->addChild(row);
            }
        };

        if (!request.bucketFolders.isEmpty()) {
            for (const QString& folder : request.bucketFolders) {
                if (isUiHiddenBucket(folder))
                    continue;
                bucketFor(folder);
                addBindingsFor(folder);
            }
            return;
        }

        const QStringList standard = ProjectManager::getStandardDirectories();
        for (const QString& cat : standard) {
            if (isUiHiddenBucket(cat))
                continue;
            addBindingsFor(cat);
        }
        for (auto* binding : bindings) {
            if (!binding || standard.contains(binding->parentFolder)
                || isUiHiddenBucket(binding->parentFolder) || buckets.contains(binding->parentFolder))
                continue;
            addBindingsFor(binding->parentFolder);
        }
    }
};

class AudioAssetAdapter final : public IRefDomainAdapter
{
public:
    bool exists(const RefId& id) const override
    {
        return id.domain == RefDomain::AudioAsset && AssetRegistry::instance().contains(id.sourceId);
    }

    bool isAvailable(const RefId& id) const override
    {
        return id.domain == RefDomain::AudioAsset && AssetRegistry::instance().sourceFileExists(id.sourceId);
    }

    QString displayName(const RefId& id) const override
    {
        const AssetInfo* asset = id.domain == RefDomain::AudioAsset
            ? AssetRegistry::instance().getAsset(id.sourceId) : nullptr;
        return asset ? assetDisplayName(*asset) : QString();
    }

    QString tooltip(const RefId& id) const override
    {
        const AssetInfo* asset = id.domain == RefDomain::AudioAsset
            ? AssetRegistry::instance().getAsset(id.sourceId) : nullptr;
        return asset ? assetTooltip(*asset) : QString();
    }

    QString typeName(const RefFilter&) const override { return QObject::tr("Audio File"); }

    QIcon icon(const RefId&, const QColor& tint) const override
    {
        return ThemeManager::instance().resolveIcon(
            QString::fromLatin1(ThemeAssetIds::AudioSource),
            ThemeAssetVariant{QSize(), 1.0, 0, tint}).icon;
    }

    bool matchesFilter(const RefId& id, const RefFilter&) const override { return isAvailable(id); }

    std::unique_ptr<QObject> connectChanged(
        QObject* ctx, std::function<void()> onChanged,
        std::optional<RefId> target) const override
    {
        const std::optional<uint32_t> targetSourceId = target && target->domain == RefDomain::AudioAsset
            ? std::optional<uint32_t>(target->sourceId) : std::nullopt;
        auto subscription = std::make_unique<QObject>(ctx);
        auto* registry = &AssetRegistry::instance();
        auto invoke = [targetSourceId, cb = std::move(onChanged)](uint32_t id) {
            if (!targetSourceId || id == *targetSourceId)
                cb();
        };
        QObject::connect(registry, &AssetRegistry::assetRegistered, subscription.get(), invoke);
        QObject::connect(registry, &AssetRegistry::assetModified, subscription.get(), invoke);
        QObject::connect(registry, &AssetRegistry::assetUnregistered, subscription.get(), invoke);
        return subscription;
    }

    void populate(QTreeWidget* tree, const SelectorRequest& request) const override
    {
        QList<const AssetInfo*> assets = AssetRegistry::instance().getAllAssets();
        std::sort(assets.begin(), assets.end(), [](const AssetInfo* a, const AssetInfo* b) {
            return PathUtils::normalizeToUnix(a->relativePath)
                .compare(PathUtils::normalizeToUnix(b->relativePath), Qt::CaseInsensitive) < 0;
        });

        QHash<QString, QTreeWidgetItem*> folders;
        auto folderFor = [tree, &folders](const QStringList& segments) -> QTreeWidgetItem* {
            QTreeWidgetItem* parent = nullptr;
            QString key;
            for (const QString& segment : segments) {
                if (!key.isEmpty())
                    key += QLatin1Char('/');
                key += segment;
                if (QTreeWidgetItem* existing = folders.value(key)) {
                    parent = existing;
                    continue;
                }
                QTreeWidgetItem* folder = TreeRowStyle::makeFolderRow(segment);
                folder->setData(0, kRoleFolderPath, key);
                folder->setData(0, kRoleSearchPath, key);
                folder->setFlags(folder->flags() & ~Qt::ItemIsSelectable);
                if (parent)
                    parent->addChild(folder);
                else
                    tree->addTopLevelItem(folder);
                folders.insert(key, folder);
                parent = folder;
            }
            return parent;
        };

        for (const AssetInfo* asset : assets) {
            if (!asset)
                continue;
            const RefId ref = RefId::audioAsset(asset->sourceID);
            if (!isAvailable(ref))
                continue;
            const QString selectionError = request.selectionError
                ? request.selectionError(ref) : QString();
            const bool selectable = selectionError.isEmpty()
                && (!request.isSelectable || request.isSelectable(ref));
            auto* row = new QTreeWidgetItem;
            row->setText(0, assetDisplayName(*asset));
            row->setToolTip(0, tooltip(ref));
            if (!selectionError.isEmpty())
                row->setToolTip(0, row->toolTip(0) + QLatin1Char('\n') + selectionError);
            row->setIcon(0, icon(ref, QColor()));
            row->setData(0, kRoleRefId, QVariant::fromValue(ref));
            row->setData(0, kRoleSelectable, selectable);
            row->setData(0, kRoleSearchPath, assetDisplayPath(*asset));
            if (!selectable)
                row->setFlags(row->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsEnabled));
            if (QTreeWidgetItem* folder = folderFor(assetFolderSegments(*asset)))
                folder->addChild(row);
            else
                tree->addTopLevelItem(row);
        }
    }
};

}

const IRefDomainAdapter& refDomainAdapter(RefDomain domain)
{
    static const ProjectObjectAdapter kProjectObject;
    static const AudioAssetAdapter kAudioAsset;
    switch (domain) {
    case RefDomain::ProjectObject:
        return kProjectObject;
    case RefDomain::AudioAsset:
        return kAudioAsset;
    }
    Q_UNREACHABLE_RETURN(kProjectObject);
}

}
