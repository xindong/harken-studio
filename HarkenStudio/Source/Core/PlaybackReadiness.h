#pragma once

#include "Components/VSound.h"
#include "ConversionResolution.h"
#include "FieldGroupProjectAdapter.h"
#include "ProjectPlatform.h"
#include "RuntimeSyncCoordinator.h"

#include <QHash>
#include <QObject>
#include <QSet>

#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace harken::studio {

struct ProjectData;
struct ProjectItem;
struct AssetInfo;
class ProjectManager;

std::optional<bridge::SoundDesc> describeRuntimeSound(
    const ProjectItem& sound, types::ObjectId parentRuntimeId,
    const FieldGroupEffectiveSnapshot& snapshot);

// Owns the media every Sound needs in the runtime and decides when a project
// object can play: its media must be part of the published project version.
// Outside events only ask for a re-check. Prepared media is dropped, and its
// playback invalidated, when what the Sound should play really differs.
class PlaybackReadiness final : public QObject
{
    Q_OBJECT

public:
    using MediaPreparation = bridge::CurrentWorldSoundPreparation;

    struct Requirement {
        RuntimeSyncCoordinator::RevisionBarrierSnapshot barrier;
        QSet<types::ObjectId> sounds;
    };

    explicit PlaybackReadiness(ProjectManager& projects);

    // Prepares what the target plays and requests a publication only if that
    // added something new. Safe to repeat while waiting for the barrier.
    Requirement require(const ProjectItem& target);

    // Media for a full publication. Converted media nobody asked for yet stays
    // unprepared and is reported with revision zero.
    bool collect(const FieldGroupEffectiveSnapshot& snapshot, MediaPreparation& preparation,
                 QString* error = nullptr);

    void recheckSource(uint32_t sourceId);
    void recheckSounds(std::span<ProjectItem* const> sounds);
    void recheckConversions();
    void recheckAll();
    void forget(const ProjectItem& root);
    void clear();

signals:
    void soundsInvalidated(const QSet<harken::studio::types::ObjectId>& sounds);

private:
    // What a Sound should play. Equal identities produce equal media.
    struct Identity {
        ProjectPlatformId platform;
        SoundSourceDef source;
        QString contentHash;
        double scheduleOffsetSec = 0;
        std::optional<ResolvedConversion> conversion;
        QString error;

        bool playable() const { return !contentHash.isEmpty() && error.isEmpty(); }
        bool operator==(const Identity&) const = default;
    };
    struct Entry {
        Identity identity;
        uint64_t revision = 0;
        std::shared_ptr<const bridge::PreparedPreviewMedia> media;
    };
    struct FileContent {
        qint64 size = 0;
        qint64 modifiedMs = 0;
        QString registryHash;
        QString hash;
    };
    struct Request {
        types::ObjectId target{};
        RuntimeSyncCoordinator::AuthoringRevision revision = 0;
        uint64_t generation = 0;

        bool operator==(const Request&) const = default;
    };
    // Whether a check may rely on file contents that were already examined.
    enum class Files { Examine, Known };
    using SharedSnapshot = std::shared_ptr<const FieldGroupEffectiveSnapshot>;

    void bindContext();
    SharedSnapshot conversionSnapshot() const;
    Identity identify(const ProjectItem& sound, const SharedSnapshot& conversions, Files files);
    QString contentHash(const AssetInfo& asset, Files files);
    bool updateIdentity(const ProjectItem& sound, const SharedSnapshot& conversions, Files files);
    void prepare(const ProjectItem& sound);
    void recheck(std::span<ProjectItem* const> sounds, Files files);
    std::vector<ProjectItem*> trackedSounds() const;
    void reportInvalidated();

    ProjectManager& projects_;
    QHash<types::ObjectId, Entry> entries_;
    QHash<QString, FileContent> contents_;
    QSet<types::ObjectId> invalidated_;
    std::optional<Request> satisfied_;
    QSet<types::ObjectId> satisfiedSounds_;
    uint64_t generation_ = 0;
    bool contextBound_ = false;
};

}
