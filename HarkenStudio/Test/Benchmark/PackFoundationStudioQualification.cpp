#include "Core/ObjectRegistry.h"
#include "Core/ProjectTypes.h"
#include "ObjectQuery/ObjectSearchIndex.h"
#include <harken_buildinfo.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdlib>
#include <random>

namespace {

double elapsedMs(const QElapsedTimer& timer)
{
    return static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    int objectCount = 0;
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--objects") &&
            i + 1 < argc) {
            bool ok = false;
            objectCount = QString::fromLocal8Bit(argv[++i]).toInt(&ok);
            if (!ok || objectCount <= 0)
                return 2;
        } else {
            return 2;
        }
    }
    if (objectCount <= 0)
        return 2;

    using namespace harken::studio;
    static const char* prefixes[] = {"SFX", "Amb", "Music", "Voice", "UI"};
    static const char* middles[] = {"Weapon", "Forest", "Battle", "Menu",
                                    "Dialog", "Vehicle", "Weather"};
    static const char* suffixes[] = {"Shot", "Birds", "Rain", "Click",
                                     "Walk", "Run", "Explode"};
    constexpr int nPre = 5;
    constexpr int nMid = 7;
    constexpr int nSuf = 7;

    ProjectData syntheticProject;
    auto syntheticRoot = syntheticProject.registry().create(ProjectItem::Type::Layer, QStringLiteral("Root"));
    const bool rootAttached = syntheticProject.registry().attachRoot(
        syntheticRoot, ItemTypeCatalog::Bucket::Layers);
    if (!rootAttached)
        return 1;

    std::mt19937 rng(42);
    for (int i = 0; i < objectCount; ++i) {
        auto child = syntheticProject.registry().create(
            ProjectItem::Type::Sound,
            QStringLiteral("%1 %2 %3 %4")
                .arg(QLatin1String(prefixes[rng() % nPre]),
                     QLatin1String(middles[rng() % nMid]),
                     QLatin1String(suffixes[rng() % nSuf]))
                .arg(i));
        if (!syntheticProject.registry().attach(child, syntheticRoot->guid()))
            return 1;
    }

    ObjectSearchIndex index;
    QElapsedTimer timer;

    timer.start();
    index.sync(syntheticProject);
    const double rebuildMs = elapsedMs(timer);

    timer.restart();
    const auto wordRes = index.search(syntheticProject, {{QStringLiteral("text"), QStringLiteral("weapon")}});
    const double wordSearchMs = elapsedMs(timer);
    const int wordResultCount = wordRes.ok ? wordRes.data.value(QStringLiteral("items")).toArray().size() : 0;

    timer.restart();
    const auto phraseRes = index.search(syntheticProject, {{QStringLiteral("text"), QStringLiteral("weapon shot")}});
    const double phraseSearchMs = elapsedMs(timer);
    const int phraseResultCount = phraseRes.ok ? phraseRes.data.value(QStringLiteral("items")).toArray().size() : 0;

    timer.restart();
    const auto triRes = index.search(syntheticProject, {{QStringLiteral("text"), QStringLiteral("weapn")}});
    const double trigramSearchMs = elapsedMs(timer);
    const int trigramResultCount = triRes.ok ? triRes.data.value(QStringLiteral("items")).toArray().size() : 0;

    auto newItem = syntheticProject.registry().create(
        ProjectItem::Type::Sound, QStringLiteral("Benchmark_Incremental_Test"));
    const bool incAttached = syntheticProject.registry().attach(newItem, syntheticRoot->guid());
    timer.restart();
    index.sync(syntheticProject);
    const double incrementalIndexMs = elapsedMs(timer);

    constexpr int kBoundedBatchCount = 256;
    bool batchOk = incAttached;
    for (int i = 0; i < kBoundedBatchCount; ++i) {
        auto item = syntheticProject.registry().create(
            ProjectItem::Type::Sound, QStringLiteral("Batch_Weapon_Shot_%1").arg(i));
        batchOk = syntheticProject.registry().attach(item, syntheticRoot->guid()) && batchOk;
    }
    timer.restart();
    index.sync(syntheticProject);
    const double boundedBatchMs = elapsedMs(timer);
    const int boundedBatchCount = batchOk ? kBoundedBatchCount : 0;

    const bool complete = batchOk && wordRes.ok && phraseRes.ok && triRes.ok
        && wordResultCount > 0 && phraseResultCount > 0
        && trigramResultCount > 0 && boundedBatchCount == kBoundedBatchCount;

    QJsonObject record{
        {QStringLiteral("objectCount"), objectCount},
        {QStringLiteral("rebuildMs"), rebuildMs},
        {QStringLiteral("wordSearchMs"), wordSearchMs},
        {QStringLiteral("phraseSearchMs"), phraseSearchMs},
        {QStringLiteral("trigramSearchMs"), trigramSearchMs},
        {QStringLiteral("incrementalIndexMs"), incrementalIndexMs},
        {QStringLiteral("boundedBatchMs"), boundedBatchMs},
        {QStringLiteral("wordResultCount"), wordResultCount},
        {QStringLiteral("phraseResultCount"), phraseResultCount},
        {QStringLiteral("trigramResultCount"), trigramResultCount},
        {QStringLiteral("boundedBatchCount"), boundedBatchCount},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("benchmark"), QStringLiteral("pack-foundation-studio")},
        {QStringLiteral("schema"), QStringLiteral("plan05-f3-studio-v1")},
        {QStringLiteral("status"), complete ? QStringLiteral("complete") : QStringLiteral("failed")},
        {QStringLiteral("buildCommit"),
         QString::fromUtf8(Harken::BuildInfo::GitCommit.data(),
                           static_cast<int>(Harken::BuildInfo::GitCommit.size()))},
        {QStringLiteral("buildDirty"), Harken::BuildInfo::GitDirty},
        {QStringLiteral("buildConfiguration"), QStringLiteral(HARKEN_QUALIFICATION_CONFIGURATION)}
    };
#if defined(NDEBUG)
    record.insert(QStringLiteral("releaseBuild"), true);
#else
    record.insert(QStringLiteral("releaseBuild"), false);
#endif
    const QByteArray json = QJsonDocument(record).toJson(QJsonDocument::Compact);
    std::fwrite(json.constData(), 1, static_cast<std::size_t>(json.size()), stdout);
    std::fputc('\n', stdout);
    return complete ? 0 : 1;
}
