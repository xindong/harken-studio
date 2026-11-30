#pragma once

#include "ISettingsStorage.h"
#include "PlatformContext.h"

#include <QObject>
#include <QString>

#include <memory>

namespace harken::studio {

class PlatformContextService : public QObject
{
    Q_OBJECT

public:
    static PlatformContextService& instance();

    explicit PlatformContextService(std::unique_ptr<ISettingsStorage> storage,
                                    QObject* parent = nullptr);

    const PlatformContext& context() const { return context_; }

    void setPrimary(ProjectPlatformId primary);
    void setStorageForTesting(std::unique_ptr<ISettingsStorage> storage);

signals:
    void contextChanged(const harken::studio::PlatformContext& context);

private:
    PlatformContextService();

    QString storageGroup() const;
    void persistContext(const PlatformContext& context);
    QString persistedPrimaryId() const;
    void recompute();
    void applyContext(const PlatformContext& next);
    void setStorage(std::unique_ptr<ISettingsStorage> storage);

    std::unique_ptr<ISettingsStorage> storage_;
    PlatformContext context_;

    friend class PlatformFieldMergeInspector;
    friend class PlatformOverrideInspector;
    friend class PropertyEditorEnginePlatformContextSessionTest;
    friend class CurrentWorldPrimaryScope;
};

}
