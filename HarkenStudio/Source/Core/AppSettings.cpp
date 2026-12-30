
#include "AppSettings.h"
#include "QSettingsStorage.h"
#include <QDebug>
#include <algorithm>
#include <cmath>

namespace harken::studio {
namespace {

int zoomLevelForScale(qreal percent)
{
    if (!qIsFinite(percent) || percent <= 0.0)
        return 0;
    const auto& presets = AppSettings::GLOBAL_SCALE_PRESETS;
    const auto nearest = std::min_element(presets.begin(), presets.end(), [percent](int left, int right) {
        return std::abs(left - percent) < std::abs(right - percent);
    });
    return int(nearest - presets.begin()) + AppSettings::MIN_GLOBAL_ZOOM_LEVEL;
}

}

AppSettings& AppSettings::instance()
{
    static AppSettings instance;
    return instance;
}

AppSettings::AppSettings(QObject* parent)
    : QObject(parent)
    , storage_(SettingsStorageFactory::create(
          SettingsStorageFactory::StorageType::QSettings,
          "HarkenSound", "HarkenStudio"))
{
    load();
}

void AppSettings::setStorage(std::unique_ptr<ISettingsStorage> storage)
{
    storage_ = std::move(storage);
    load();
}

void AppSettings::load()
{
    if (!storage_) return;
    
    storage_->beginGroup("Appearance");
    
    globalUIZoomLevel_ = zoomLevelForScale(
        storage_->value("GlobalUIScale", DEFAULT_GLOBAL_SCALE).toDouble());
    
    language_ = storage_->value("Language", QStringLiteral("en")).toString();

    storage_->endGroup();

    storage_->beginGroup("Developer");
    developerMode_ = storage_->value("DeveloperMode", false).toBool();
    storage_->endGroup();

    qDebug() << "[AppSettings] Loaded settings - UI Scale:" << globalUIScale() << "%";
}

void AppSettings::save()
{
    if (!storage_) return;
    
    storage_->beginGroup("Appearance");
    
    storage_->setValue("GlobalUIScale", globalUIScale());
    
    storage_->setValue("Language", language_);

    storage_->endGroup();

    storage_->beginGroup("Developer");
    storage_->setValue("DeveloperMode", developerMode_);
    storage_->endGroup();

    storage_->sync();

    qDebug() << "[AppSettings] Settings saved";
}

qreal AppSettings::globalUIScale() const
{
    return uiScaleForZoomLevel(globalUIZoomLevel_);
}

qreal AppSettings::uiScaleForZoomLevel(int level)
{
    return GLOBAL_SCALE_PRESETS[qBound(MIN_GLOBAL_ZOOM_LEVEL, level, MAX_GLOBAL_ZOOM_LEVEL)
                                - MIN_GLOBAL_ZOOM_LEVEL];
}

int AppSettings::globalUIZoomLevel() const
{
    return globalUIZoomLevel_;
}

void AppSettings::setGlobalUIScale(qreal percent)
{
    setGlobalUIZoomLevel(zoomLevelForScale(percent));
}

void AppSettings::setGlobalUIZoomLevel(int level)
{
    level = qBound(MIN_GLOBAL_ZOOM_LEVEL, level, MAX_GLOBAL_ZOOM_LEVEL);
    if (globalUIZoomLevel_ != level)
    {
        globalUIZoomLevel_ = level;
        emit globalUIScaleChanged(globalUIScale());
        emit settingsChanged();
        save();
    }
}

void AppSettings::increaseGlobalUIScale()
{
    setGlobalUIZoomLevel(globalUIZoomLevel_ + 1);
}

void AppSettings::decreaseGlobalUIScale()
{
    setGlobalUIZoomLevel(globalUIZoomLevel_ - 1);
}

bool AppSettings::canIncreaseGlobalUIScale() const
{
    return globalUIZoomLevel_ < MAX_GLOBAL_ZOOM_LEVEL;
}

bool AppSettings::canDecreaseGlobalUIScale() const
{
    return globalUIZoomLevel_ > MIN_GLOBAL_ZOOM_LEVEL;
}

bool AppSettings::developerMode() const
{
    return developerMode_;
}

void AppSettings::setDeveloperMode(bool enabled)
{
    if (developerMode_ != enabled)
    {
        developerMode_ = enabled;
        emit developerModeChanged(enabled);
        emit settingsChanged();
        save();
    }
}

QString AppSettings::language() const
{
    return language_;
}

void AppSettings::setLanguage(const QString& code)
{
    if (language_ != code)
    {
        language_ = code;
        emit languageChanged(code);
        emit settingsChanged();
        save();
    }
}

void AppSettings::resetToDefaults()
{
    globalUIZoomLevel_ = 0;
    developerMode_ = false;
    language_ = QStringLiteral("en");

    emit globalUIScaleChanged(globalUIScale());
    emit developerModeChanged(developerMode_);
    emit languageChanged(language_);
    
    emit settingsChanged();
    
    qDebug() << "[AppSettings] Reset to defaults";
}

}
