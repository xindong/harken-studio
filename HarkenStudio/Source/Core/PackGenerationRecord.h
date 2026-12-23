#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUuid>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include "ProjectPlatform.h"

namespace harken::studio {

enum class PackGenerationStage {
    Queued,
    Preparing,
    Compiling,
    Writing,
    Complete,
    Failed,
    Canceled,
    Skipped
};

struct PackGenerationProgress
{
    QString platform;
    QString language;
    QString unitKey;
    int percent = 0;
    PackGenerationStage stage = PackGenerationStage::Queued;
};

enum class PackBuildObservationStage {
    PreparingMedia,
    CompilingProject,
    WritingPacks,
    Finalizing,
    Preparing,
    Prepared,
    Writing
};

struct PackBuildObservation
{
    QString platform;
    QString language;
    QString unitKey;
    PackBuildObservationStage stage = PackBuildObservationStage::PreparingMedia;
    QString packName;
};

struct PackGenerationRecord
{
    QString packName;
    QUuid objectGuid;
    QString source;
    QString platform;
    QString language;
    bool success = false;
    QString status;
    QString outputPath;
    QString warnings;
    QString errors;
    qint64 bytes = 0;
    qint64 elapsedMs = -1;
    QString platformName;
    BasePlatform basePlatform = BasePlatform::Windows;
    QJsonObject platformDefinition;
    QString unitKey;
    bool canceled = false;

    QJsonObject toJson() const;
    QString resolvedUnitKey() const;
};

class PackGenerationRecordStore : public QObject
{
    Q_OBJECT

public:
    static PackGenerationRecordStore& instance();

    void add(const PackGenerationRecord& record);
    void replace(const QVector<PackGenerationRecord>& records);
    void clear();
    QVector<PackGenerationRecord> records() const;
    const PackGenerationRecord* find(const QString& platform, const QString& language,
                                     const QString& unitKey) const;
    quint64 beginProgress(const std::shared_ptr<std::atomic_bool>& cancel);
    void finishPreflight(quint64 runId);
    bool isPreflighting() const { return preflighting_; }
    void updateProgress(quint64 runId, const PackGenerationProgress& progress);
    void updateObservation(quint64 runId, const PackBuildObservation& observation);
    void finishProgress(quint64 runId, bool canceled);
    const PackGenerationProgress* findProgress(const QString& platform, const QString& language,
                                               const QString& unitKey) const;
    const PackBuildObservation* globalObservation() const;
    const PackBuildObservation* findObservation(const QString& platform, const QString& language,
                                              const QString& unitKey) const;
    bool isExporting() const;
    bool isCurrentRun(quint64 runId) const;
    void cancelExport();

signals:
    void changed();
    void progressChanged(const QString& platform, const QString& language, const QString& unitKey);
    void exportActivityChanged(bool exporting);
    void preflightActivityChanged(bool active);
    void globalObservationChanged();
    void observationChanged(const harken::studio::PackBuildObservation& observation);
    void exportCancellationRequested();

private:
    struct ProgressEntry {
        PackGenerationProgress progress;
        quint64 runId = 0;
        std::optional<PackBuildObservation> observation;
    };

    PackGenerationRecordStore() = default;
    QVector<PackGenerationRecord> records_;
    QVector<ProgressEntry> progress_;
    std::optional<PackBuildObservation> globalObservation_;
    quint64 nextRunId_ = 0;
    quint64 activeRunId_ = 0;
    bool preflighting_ = false;
    std::shared_ptr<std::atomic_bool> cancel_;
};

}
