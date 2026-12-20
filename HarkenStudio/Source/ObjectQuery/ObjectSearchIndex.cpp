#include "ObjectSearchIndex.h"

#include "../Core/CommandErrors.h"
#include "../Core/ItemTypeCatalog.h"
#include "../Core/ObjectCommand.h"
#include "../Core/ObjectRegistry.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <utility>

namespace harken::studio {
namespace {

uint64_t packTrigram(char16_t a, char16_t b, char16_t c)
{
    return (static_cast<uint64_t>(a) << 32)
        | (static_cast<uint64_t>(b) << 16)
        | static_cast<uint64_t>(c);
}

void appendTextTrigrams(QStringView text, std::vector<uint64_t>& out)
{
    const qsizetype len = text.size();
    qsizetype start = 0;
    while (start < len) {
        while (start < len && text.at(start).isSpace())
            ++start;
        qsizetype end = start;
        while (end < len && !text.at(end).isSpace())
            ++end;
        if (end - start >= 3) {
            for (qsizetype i = start; i + 2 < end; ++i) {
                out.push_back(packTrigram(text.at(i).unicode(),
                                          text.at(i + 1).unicode(),
                                          text.at(i + 2).unicode()));
            }
        }
        start = end;
    }
}

void finalizeUniqueTrigrams(std::vector<uint64_t>& trigrams)
{
    if (trigrams.size() <= 1)
        return;
    std::sort(trigrams.begin(), trigrams.end());
    trigrams.erase(std::unique(trigrams.begin(), trigrams.end()), trigrams.end());
}

void collectSubtreeGuids(const ProjectItem* root, QSet<QUuid>& out)
{
    if (!root)
        return;
    std::vector<const ProjectItem*> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const ProjectItem* node = stack.back();
        stack.pop_back();
        out.insert(node->guid());
        for (const auto& child : node->children()) {
            if (child)
                stack.push_back(child.get());
        }
    }
}

bool allTokensMatch(const QStringList& tokens,
                    const QString& nameLower,
                    const QString& pathLower,
                    const QString& notesLower,
                    const QString& sourceLower)
{
    for (const QString& token : tokens) {
        if (!nameLower.contains(token)
            && !pathLower.contains(token)
            && !notesLower.contains(token)
            && !sourceLower.contains(token))
            return false;
    }
    return true;
}

}

void ObjectSearchIndex::clear()
{
    boundInstanceId_ = 0;
    indexedRevision_ = 0;
    indexedProjectionRevision_ = 0;
    docs_.clear();
    guidToDoc_.clear();
    postings_.clear();
    liveCount_ = 0;
    deadCount_ = 0;
    hitCounts_.clear();
    touchedDocs_.clear();
    scratchTrigrams_.clear();
}

void ObjectSearchIndex::indexItem(const ProjectItem* item, const QString& itemPath)
{
    if (!item || item->guid().isNull())
        return;

    const uint32_t docId = static_cast<uint32_t>(docs_.size());
    Doc doc;
    doc.guid = item->guid();
    doc.type = item->type;
    doc.alive = true;
    doc.nameLower = item->name().toLower();
    doc.pathLower = itemPath.toLower();
    if (!item->notes.isEmpty())
        doc.notesLower = item->notes.toLower();
    if (item->type == ProjectItem::Type::Sound && !item->sourcePath.isEmpty())
        doc.sourceLower = item->sourcePath.toLower();

    scratchTrigrams_.clear();
    appendTextTrigrams(doc.nameLower, scratchTrigrams_);
    appendTextTrigrams(doc.pathLower, scratchTrigrams_);
    if (!doc.notesLower.isEmpty())
        appendTextTrigrams(doc.notesLower, scratchTrigrams_);
    if (!doc.sourceLower.isEmpty())
        appendTextTrigrams(doc.sourceLower, scratchTrigrams_);
    finalizeUniqueTrigrams(scratchTrigrams_);

    doc.trigramCount = static_cast<uint16_t>(
        std::min<size_t>(scratchTrigrams_.size(), std::numeric_limits<uint16_t>::max()));

    for (uint64_t tri : scratchTrigrams_)
        postings_[tri].push_back(docId);

    docs_.push_back(std::move(doc));
    guidToDoc_.insert(item->guid(), docId);
    ++liveCount_;
}

void ObjectSearchIndex::removeGuid(const QUuid& guid)
{
    const auto it = guidToDoc_.find(guid);
    if (it == guidToDoc_.end())
        return;
    const uint32_t docId = it.value();
    guidToDoc_.erase(it);
    if (docId < docs_.size() && docs_[docId].alive) {
        docs_[docId].alive = false;
        docs_[docId].nameLower.clear();
        docs_[docId].pathLower.clear();
        docs_[docId].notesLower.clear();
        docs_[docId].sourceLower.clear();
        --liveCount_;
        ++deadCount_;
    }
}

void ObjectSearchIndex::rebuild(const ProjectData& project)
{
    docs_.clear();
    guidToDoc_.clear();
    postings_.clear();
    liveCount_ = 0;
    deadCount_ = 0;

    const ObjectRegistry& registry = project.registry();
    const size_t estimated = registry.size();
    docs_.reserve(estimated);
    guidToDoc_.reserve(static_cast<qsizetype>(estimated));

    std::vector<std::pair<const ProjectItem*, QString>> stack;
    for (const ProjectFileBinding* binding : project.allFileBindings()) {
        if (!binding || !binding->rootItem)
            continue;
        const ProjectItem* root = binding->rootItem.get();
        const QString prefix = project.rootPathPrefix(root);
        const QString rootPath = prefix.isEmpty()
            ? root->name()
            : prefix + QLatin1Char('/') + root->name();
        stack.emplace_back(root, rootPath);
        while (!stack.empty()) {
            auto [node, path] = std::move(stack.back());
            stack.pop_back();
            if (registry.item(node->guid()) == node)
                indexItem(node, path);
            const auto& kids = node->children();
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
                if (*it)
                    stack.emplace_back(it->get(), path + QLatin1Char('/') + (*it)->name());
            }
        }
    }

    boundInstanceId_ = registry.instanceId();
    indexedRevision_ = registry.revision();
    indexedProjectionRevision_ = project.sourceProjectionRevision;
}

void ObjectSearchIndex::sync(const ProjectData& project)
{
    const ObjectRegistry& registry = project.registry();
    if (boundInstanceId_ != registry.instanceId()
        || indexedProjectionRevision_ != project.sourceProjectionRevision) {
        rebuild(project);
        return;
    }
    const quint64 currentRevision = registry.revision();
    if (currentRevision == indexedRevision_)
        return;

    const ObjectChanges changes = registry.changesSince(indexedRevision_);
    if (!changes.complete || changes.folders) {
        rebuild(project);
        return;
    }

    for (const QUuid& removed : changes.removed)
        removeGuid(removed);

    QSet<QUuid> toReindex;
    for (const QUuid& guid : changes.created)
        toReindex.insert(guid);
    for (const QUuid& guid : changes.touched)
        toReindex.insert(guid);
    for (const QUuid& guid : changes.moved) {
        if (const ProjectItem* item = registry.item(guid))
            collectSubtreeGuids(item, toReindex);
    }
    for (const QUuid& guid : changes.renamed) {
        if (const ProjectItem* item = registry.item(guid))
            collectSubtreeGuids(item, toReindex);
    }

    for (const QUuid& guid : toReindex) {
        removeGuid(guid);
        if (const ProjectItem* item = registry.item(guid))
            indexItem(item, registry.path(guid));
    }

    if (deadCount_ > 1024 && deadCount_ * 4 > docs_.size()) {
        rebuild(project);
        return;
    }

    indexedRevision_ = currentRevision;
}

ObjectQueryResult ObjectSearchIndex::search(const ProjectData& project, const QJsonObject& args)
{
    const ObjectRegistry& registry = project.registry();
    const quint64 revision = registry.revision();
    const PageWindow page = readPage(args, revision);
    if (page.revisionChanged)
        return {false, {}, CommandError::kRevisionChanged, QStringLiteral("The project revision changed")};

    const QString queryLower = args.value(QStringLiteral("text")).toString().trimmed().toLower();
    if (queryLower.isEmpty())
        return {false, {}, CommandError::kInvalidArguments, QStringLiteral("text must not be empty")};

    uint32_t typeMask = 0;
    if (args.contains(QStringLiteral("types"))) {
        for (const QJsonValue& value : args.value(QStringLiteral("types")).toArray()) {
            const auto parsed = ItemTypeCatalog::parseTypeName(value.toString(), Qt::CaseSensitive, false);
            if (!parsed)
                return {false, {}, CommandError::kInvalidArguments,
                        QStringLiteral("Unknown object type '%1'").arg(value.toString())};
            typeMask |= (1u << static_cast<uint32_t>(*parsed));
        }
    }

    sync(project);

    const QStringList tokens = queryLower.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    scratchTrigrams_.clear();
    appendTextTrigrams(queryLower, scratchTrigrams_);
    finalizeUniqueTrigrams(scratchTrigrams_);

    struct ScoredHit
    {
        uint32_t docId = 0;
        uint8_t tier = 0;
        double score = 0.0;
    };

    std::vector<ScoredHit> hits;
    const auto scoreDoc = [&](uint32_t docId, uint16_t triHits, size_t queryTriCount) {
        const Doc& doc = docs_[docId];
        if (!doc.alive)
            return;
        if (typeMask != 0 && (typeMask & (1u << static_cast<uint32_t>(doc.type))) == 0)
            return;

        uint8_t tier = 0;
        double subScore = 0.0;

        if (doc.nameLower == queryLower) {
            tier = 4;
            subScore = 1.0;
        } else if (doc.pathLower == queryLower) {
            tier = 4;
            subScore = 0.5;
        } else if (doc.nameLower.startsWith(queryLower)) {
            tier = 3;
            subScore = 0.5 + 0.5 * static_cast<double>(queryLower.size())
                / static_cast<double>(std::max<qsizetype>(1, doc.nameLower.size()));
        } else if (doc.pathLower.startsWith(queryLower)) {
            tier = 3;
            subScore = 0.5 * static_cast<double>(queryLower.size())
                / static_cast<double>(std::max<qsizetype>(1, doc.pathLower.size()));
        } else if (doc.nameLower.contains(queryLower)) {
            tier = 2;
            subScore = 0.75 + 0.25 * static_cast<double>(queryLower.size())
                / static_cast<double>(std::max<qsizetype>(1, doc.nameLower.size()));
        } else if (doc.sourceLower.contains(queryLower)
                   || doc.notesLower.contains(queryLower)
                   || doc.pathLower.contains(queryLower)) {
            tier = 2;
            subScore = 0.5;
        } else if (tokens.size() > 1
                   && allTokensMatch(tokens, doc.nameLower, doc.pathLower, doc.notesLower, doc.sourceLower)) {
            tier = 2;
            subScore = 0.25;
        } else if (queryTriCount > 0) {
            const size_t minHits = std::max<size_t>(1, (queryTriCount + 1) / 2);
            if (triHits >= minHits) {
                tier = 1;
                const double overlap = static_cast<double>(triHits) / static_cast<double>(queryTriCount);
                const double dice = (2.0 * static_cast<double>(triHits))
                    / static_cast<double>(queryTriCount + std::max<uint16_t>(1, doc.trigramCount));
                subScore = 0.5 * overlap + 0.5 * dice;
            }
        }

        if (tier > 0)
            hits.push_back({docId, tier, static_cast<double>(tier) * 10.0 + subScore});
    };

    if (scratchTrigrams_.empty()) {
        for (uint32_t docId = 0; docId < static_cast<uint32_t>(docs_.size()); ++docId)
            scoreDoc(docId, 0, 0);
    } else {
        if (hitCounts_.size() < docs_.size())
            hitCounts_.resize(docs_.size(), 0);
        touchedDocs_.clear();

        for (uint64_t tri : scratchTrigrams_) {
            const auto it = postings_.find(tri);
            if (it == postings_.end())
                continue;
            for (uint32_t docId : it->second) {
                if (hitCounts_[docId] == 0)
                    touchedDocs_.push_back(docId);
                if (hitCounts_[docId] < std::numeric_limits<uint16_t>::max())
                    ++hitCounts_[docId];
            }
        }

        hits.reserve(touchedDocs_.size());
        const size_t queryTriCount = scratchTrigrams_.size();
        for (uint32_t docId : touchedDocs_) {
            const uint16_t triHits = hitCounts_[docId];
            hitCounts_[docId] = 0;
            scoreDoc(docId, triHits, queryTriCount);
        }
    }

    const size_t total = hits.size();
    const size_t prefixEnd = std::min<size_t>(total, static_cast<size_t>(page.skip) + static_cast<size_t>(page.take));
    auto comparator = [this](const ScoredHit& a, const ScoredHit& b) {
        if (a.tier != b.tier) return a.tier > b.tier;
        if (a.score != b.score) return a.score > b.score;
        const Doc& da = docs_[a.docId];
        const Doc& db = docs_[b.docId];
        const int cmp = QString::compare(da.pathLower, db.pathLower, Qt::CaseSensitive);
        if (cmp != 0) return cmp < 0;
        return da.guid < db.guid;
    };
    if (prefixEnd < total)
        std::partial_sort(hits.begin(), hits.begin() + static_cast<ptrdiff_t>(prefixEnd), hits.end(), comparator);
    else
        std::sort(hits.begin(), hits.end(), comparator);

    QJsonArray window;
    for (size_t i = static_cast<size_t>(page.skip); i < prefixEnd; ++i) {
        const ScoredHit& hit = hits[i];
        const Doc& doc = docs_[hit.docId];
        const ProjectItem* item = registry.item(doc.guid);
        if (!item)
            continue;
        QJsonObject entry = objectIdentity(&project, item);
        entry.insert(QStringLiteral("score"), hit.score);
        window.append(entry);
    }

    return {true, pageResult(window, page, static_cast<qsizetype>(total), revision), {}, {}};
}

}
