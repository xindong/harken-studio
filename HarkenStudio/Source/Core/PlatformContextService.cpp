#include "PlatformContextService.h"

#include "ProjectManager.h"
#include "PropertyEditSession.h"
#include "LanguageContextService.h"

#include <utility>

namespace harken::studio {

PlatformContextService& PlatformContextService::instance()
{
    static PlatformContextService instance;
    return instance;
}

PlatformContextService::PlatformContextService()
    : PlatformContextService(
          SettingsStorageFactory::create(
              SettingsStorageFactory::StorageType::QSettings,
              QStringLiteral("HarkenSound"),
              QStringLiteral("HarkenStudio")))
{
}

PlatformContextService::PlatformContextService(
    std::unique_ptr<ISettingsStorage> storage,
    QObject* parent)
    : QObject(parent)
    , storage_(std::move(storage))
{
    auto& pm = ProjectManager::instance();
    connect(&pm, &ProjectManager::projectSessionOpened, this, &PlatformContextService::recompute);
    connect(&pm, &ProjectManager::projectClosed, this, &PlatformContextService::recompute);
    connect(&pm, &ProjectManager::targetPlatformsChanged, this,
            [this](QStringList) { recompute(); });
    recompute();
}

void PlatformContextService::setPrimary(ProjectPlatformId primary)
{
    applyContext(resolvePlatformContext(ProjectPlatformSemantics::idString(primary),
                                        ProjectManager::instance().getTargetPlatforms()));
}

QString PlatformContextService::storageGroup() const
{
    const auto* project = ProjectManager::instance().currentProject();
    return project ? QStringLiteral("PlatformContext/%1").arg(project->projectId) : QString();
}

void PlatformContextService::persistContext(const PlatformContext& context)
{
    if (!storage_ || storageGroup().isEmpty())
        return;
    storage_->beginGroup(storageGroup());
    storage_->setValue(QStringLiteral("primaryId"), ProjectPlatformSemantics::idString(context.primary));
    storage_->endGroup();
    storage_->sync();
}

QString PlatformContextService::persistedPrimaryId() const
{
    if (!storage_ || storageGroup().isEmpty())
        return {};
    storage_->beginGroup(storageGroup());
    const QString primary =
        storage_->value(QStringLiteral("primaryId")).toString();
    storage_->endGroup();
    return primary;
}

void PlatformContextService::recompute()
{
    applyContext(resolvePlatformContext(persistedPrimaryId(),
                                        ProjectManager::instance().getTargetPlatforms()));
}

void PlatformContextService::applyContext(const PlatformContext& next)
{
    if (next == context_)
        return;
    PropertyEditSession::finishAllActive(true);
    if (next.primary != ProjectPlatformId{})
        persistContext(next);
    context_ = next;
    ProjectManager::instance().refreshSoundSourceProjections(
        context_.primary, LanguageContextService::instance().language());
    emit contextChanged(context_);
}

void PlatformContextService::setStorage(std::unique_ptr<ISettingsStorage> storage)
{
    storage_ = std::move(storage);
    recompute();
}

void PlatformContextService::setStorageForTesting(std::unique_ptr<ISettingsStorage> storage)
{
    setStorage(std::move(storage));
}

}
