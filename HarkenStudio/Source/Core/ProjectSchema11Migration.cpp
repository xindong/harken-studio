#include "ProjectSchema11Migration.h"

#include "NameValidator.h"
#include "harken_buildinfo.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QStringList>
#include <QUuid>

#include <algorithm>
#include <limits>
#include <optional>
#include <vector>

namespace harken::studio {
namespace {

using Documents = QMap<QString, QJsonObject>;

constexpr quint64 kLoopCountBit = 0x8;
constexpr quint64 kStreamingModeBit = 0x10;
constexpr quint64 kSendsBit = 0x80;
constexpr double kSilentLevel = -96.0;

const QString kGuid = QStringLiteral("guid");
const QString kShared = QStringLiteral("shared");
const QString kPlatforms = QStringLiteral("platforms");
const QString kInherit = QStringLiteral("inherit");
const QString kValues = QStringLiteral("values");
const QString kOutput = QStringLiteral("output");
const QString kSend = QStringLiteral("send");
const QString kSends = QStringLiteral("sends");
const QString kSidechain = QStringLiteral("sidechain");
const QString kSidechains = QStringLiteral("sidechains");
const QString kSendLevel = QStringLiteral("sendLevel");
const QString kDuckTarget = QStringLiteral("duckTarget");
const QString kEffect = QStringLiteral("effect");
const QString kEffects = QStringLiteral("effects");
const QString kOutputBusRef = QStringLiteral("outputBusRef");
const QString kPresence = QStringLiteral("presence");
const QString kLoopCount = QStringLiteral("loopCount");
const QString kPlatformOverrides = QStringLiteral("platformOverrides");
const QString kPlatformId = QStringLiteral("platformId");
const QString kFieldGroups = QStringLiteral("fieldGroups");
const QString kPlayableProperties = QStringLiteral("playableProperties");
const QString kComponents = QStringLiteral("components");
const QString kSelection = QStringLiteral("selection");
const QString kEntries = QStringLiteral("entries");
const QString kMatchRows = QStringLiteral("matchRows");

template <typename Edit>
void editObject(QJsonObject& owner, const QString& key, Edit edit)
{
    if (!owner.value(key).isObject()) return;
    auto object = owner.value(key).toObject();
    edit(object);
    owner.insert(key, object);
}

template <typename Edit>
void editObjects(QJsonObject& owner, const QString& key, Edit edit)
{
    if (!owner.value(key).isArray()) return;
    auto array = owner.value(key).toArray();
    for (qsizetype index = 0; index < array.size(); ++index) {
        auto object = array[index].toObject();
        edit(object);
        array[index] = object;
    }
    owner.insert(key, array);
}

QString derivedId(const QString& owner, const QString& name)
{
    return QUuid::createUuidV5(QUuid(owner), name.toUtf8()).toString(QUuid::WithoutBraces);
}

QJsonObject reference(const QString& id)
{
    return {{QStringLiteral("id"), id}, {QStringLiteral("documentId"), id}};
}

quint64 presenceOf(const QJsonObject& properties)
{
    return properties.value(kPresence).toString().toULongLong(nullptr, 16);
}

void setPresence(QJsonObject& properties, quint64 bits)
{
    properties.insert(kPresence, QStringLiteral("%1").arg(bits, 16, 16, QLatin1Char('0')));
}

void removeProperty(QJsonObject& properties, quint64 bit, const QString& key)
{
    properties.remove(key);
    if (presenceOf(properties) & bit) setPresence(properties, presenceOf(properties) & ~bit);
    if (!properties.value(kPlatformOverrides).isArray()) return;
    QJsonArray rows;
    for (const auto& value : properties.take(kPlatformOverrides).toArray()) {
        auto row = value.toObject();
        removeProperty(row, bit, key);
        if (presenceOf(row) != 0) rows.append(row);
    }
    if (!rows.isEmpty()) properties.insert(kPlatformOverrides, rows);
}

QHash<QString, QJsonObject> platformRows(const QJsonObject& properties)
{
    QHash<QString, QJsonObject> rows;
    for (const auto& value : properties.value(kPlatformOverrides).toArray())
        rows.insert(value.toObject().value(kPlatformId).toString(), value.toObject());
    return rows;
}

// --- Container lists ---

QJsonObject immediateTransitions()
{
    const QJsonObject fade{
        {QStringLiteral("durationSeconds"), 0}, {QStringLiteral("offsetSeconds"), 0},
        {QStringLiteral("curve"), QJsonArray{
            QJsonObject{{QStringLiteral("x"), 0}, {QStringLiteral("value"), 0}},
            QJsonObject{{QStringLiteral("x"), 1}, {QStringLiteral("value"), 1}}}},
        {QStringLiteral("handles"), QJsonArray{QJsonObject{
            {QStringLiteral("h1x"), double(0.45f)}, {QStringLiteral("h1y"), 0},
            {QStringLiteral("h2x"), double(0.55f)}, {QStringLiteral("h2y"), 1}}}}};
    return {{QStringLiteral("rules"), QJsonArray{QJsonObject{
        {QStringLiteral("source"), QStringLiteral("Any")}, {QStringLiteral("target"), QStringLiteral("Any")},
        {QStringLiteral("exitAt"), QStringLiteral("Immediate")}, {QStringLiteral("enterAt"), QStringLiteral("EntryPoint")},
        {QStringLiteral("fadeOut"), fade}, {QStringLiteral("fadeIn"), fade},
        {QStringLiteral("postExit"), true}, {QStringLiteral("preEntry"), true},
        {QStringLiteral("whenLate"), QStringLiteral("Postpone")}}}}};
}

QJsonObject modeTable(const QJsonObject& source, const QString& mode, const QHash<QString, QString>& blendRows)
{
    const bool match = mode == QStringLiteral("match");
    const bool blend = mode == QStringLiteral("blend");
    QJsonArray rows;
    QSet<QString> targets;
    if (match) {
        const auto axes = source.value(QStringLiteral("matchAxes")).toArray();
        for (const auto& value : source.value(kMatchRows).toArray()) {
            auto row = value.toObject();
            const auto before = row.value(QStringLiteral("cells")).toArray();
            QJsonObject cells;
            for (qsizetype index = 0; index < std::min(before.size(), axes.size()); ++index)
                if (!before[index].isNull()) cells.insert(axes[index].toString(), before[index]);
            row.insert(QStringLiteral("cells"), cells);
            targets.insert(row.value(QStringLiteral("target")).toString());
            rows.append(row);
        }
    }
    QJsonArray entries;
    for (const auto& value : source.value(kEntries).toArray()) {
        auto entry = value.toObject();
        if (match && !targets.contains(entry.value(QStringLiteral("childGuid")).toString())) continue;
        if (blend && entry.value(QStringLiteral("curves")).toArray().isEmpty()) continue;
        editObjects(entry, QStringLiteral("occurrences"),
                    [](QJsonObject& occurrence) { occurrence.insert(QStringLiteral("repeat"), 1); });
        if (!blend) entry.insert(QStringLiteral("curves"), QJsonArray{});
        editObjects(entry, QStringLiteral("curves"), [&](QJsonObject& curve) {
            const QString row = curve.value(QStringLiteral("blendGuid")).toString();
            curve.insert(QStringLiteral("blendGuid"), blendRows.value(row, row));
        });
        entries.append(entry);
    }
    return {{kEntries, entries}, {kMatchRows, rows}};
}

QJsonObject migrateSelections(const QJsonObject& source)
{
    struct Table
    {
        QString platform;
        QJsonObject json;
        QHash<QString, QString> blendRows;
    };
    std::vector<Table> tables{{{}, source.value(kShared).toObject(), {}}};
    const auto overrides = source.value(kPlatforms).toObject();
    for (auto table = overrides.begin(); table != overrides.end(); ++table)
        tables.push_back({table.key(), table.value().toObject(), {}});

    QJsonArray matchAxes;
    QJsonArray blendAxes;
    QSet<QString> blendGuids;
    QHash<QString, QString> rowByVariable;
    qint64 occurrences = 0;
    qint64 rules = 0;
    for (auto& table : tables) {
        occurrences = std::max(occurrences, table.json.value(QStringLiteral("occurrenceOrdinalHighWater")).toInteger());
        rules = std::max(rules, table.json.value(QStringLiteral("ruleOrdinalHighWater")).toInteger());
        for (const auto& axis : table.json.value(QStringLiteral("matchAxes")).toArray())
            if (!matchAxes.contains(axis)) matchAxes.append(axis);
        for (const auto& value : table.json.value(QStringLiteral("blendAxes")).toArray()) {
            auto row = value.toObject();
            const QString guid = row.value(kGuid).toString();
            const QString variable = row.value(QStringLiteral("variable")).toString();
            const QString key = variable.isEmpty() ? guid : variable;
            if (!rowByVariable.contains(key)) {
                const QString merged = blendGuids.contains(guid) ? derivedId(guid, key) : guid;
                blendGuids.insert(merged);
                rowByVariable.insert(key, merged);
                row.insert(kGuid, merged);
                blendAxes.append(row);
            }
            table.blendRows.insert(guid, rowByVariable.value(key));
        }
    }

    QJsonObject result{{QStringLiteral("matchAxes"), matchAxes}, {QStringLiteral("blendAxes"), blendAxes}};
    for (const auto* mode : {"random", "sequence", "match", "blend"}) {
        const QString key = QLatin1String(mode);
        const auto shared = modeTable(tables.front().json, key, tables.front().blendRows);
        QJsonObject platforms;
        for (auto table = tables.begin() + 1; table != tables.end(); ++table) {
            const auto local = modeTable(table->json, key, table->blendRows);
            if (local != shared) platforms.insert(table->platform, local);
        }
        QJsonObject modeTables{{QStringLiteral("occurrenceOrdinalHighWater"), occurrences},
                               {QStringLiteral("ruleOrdinalHighWater"), rules}, {kShared, shared}};
        if (!platforms.isEmpty()) modeTables.insert(kPlatforms, platforms);
        result.insert(key, modeTables);
    }
    return result;
}

void migrateSelection(QJsonObject& selection)
{
    editObject(selection, QStringLiteral("selections"),
               [](QJsonObject& selections) { selections = migrateSelections(selections); });
    selection.insert(QStringLiteral("blendPlayType"), 0);
    if (selection.value(QStringLiteral("mode")).toInt() == 4
        && selection.value(QStringLiteral("matchResponse")).toInt() == 1)
        selection.insert(QStringLiteral("transitions"), immediateTransitions());
}

// --- Sends and Sidechains ---

struct Route
{
    QString target;
    double level = 0.0;
    bool sidechain = false;
    bool duckTarget = false;

    bool operator==(const Route&) const = default;
};

using Routes = std::vector<Route>;

Routes readRoutes(const QJsonArray& rows)
{
    Routes routes;
    for (const auto& value : rows) {
        const auto row = value.toObject();
        const auto bus = row.value(QStringLiteral("targetBusRef")).toObject().value(QStringLiteral("id"));
        routes.push_back({(bus.isUndefined() ? row.value(QStringLiteral("targetBusID")) : bus).toString(),
                          row.value(kSendLevel).toDouble(),
                          row.value(QStringLiteral("type")) == QStringLiteral("Sidechain"),
                          row.value(kDuckTarget).toBool()});
    }
    return routes;
}

struct RouteTables
{
    QJsonArray sends;
    QJsonArray sidechains;
};

// Platforms may only differ in level and Target Ducking, so a row that a platform lacks is silent there.
RouteTables mergeRoutes(const QString& owner, Routes shared, const QMap<QString, Routes>& platforms, bool onBus)
{
    if (!platforms.isEmpty() && std::none_of(platforms.cbegin(), platforms.cend(),
                                             [&](const Routes& routes) { return routes == shared; }))
        shared = platforms.first();

    QSet<QString> bothDuckingStates;
    for (const auto& routes : platforms.values() + QList<Routes>{shared}) {
        QSet<QString> targets;
        for (const auto& route : routes) {
            if (!route.sidechain) continue;
            if (targets.contains(route.target)) bothDuckingStates.insert(route.target);
            targets.insert(route.target);
        }
    }
    const auto keyOf = [&](const Route& route) {
        if (!route.sidechain) return kSend + QLatin1Char('/') + route.target;
        const QString key = kSidechain + QLatin1Char('/') + route.target;
        return route.duckTarget && bothDuckingStates.contains(route.target) ? key + QStringLiteral("/duck") : key;
    };
    std::vector<std::pair<QString, Route>> rows;
    const auto addRows = [&](const Routes& routes, bool silent) {
        for (auto route : routes) {
            const QString key = keyOf(route);
            if (std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.first == key; })) continue;
            if (silent) route.level = kSilentLevel;
            rows.push_back({key, route});
        }
    };
    addRows(shared, false);
    for (const auto& routes : platforms) addRows(routes, true);

    RouteTables tables;
    for (const auto& [key, route] : rows) {
        QJsonObject cells;
        for (auto platform = platforms.cbegin(); platform != platforms.cend(); ++platform) {
            const auto local = std::find_if(platform->begin(), platform->end(),
                [&](const Route& candidate) { return keyOf(candidate) == key; });
            const bool present = local != platform->end();
            const double level = present ? local->level : kSilentLevel;
            QJsonObject cell;
            if (level != route.level) cell.insert(kSendLevel, level);
            if (present && local->duckTarget != route.duckTarget) cell.insert(kDuckTarget, local->duckTarget);
            if (!cell.isEmpty()) cells.insert(platform.key(), cell);
        }
        QJsonObject row{{QStringLiteral("id"), derivedId(owner, key)}, {kSendLevel, route.level}};
        if (onBus) row.insert(QStringLiteral("targetBusRef"), reference(route.target));
        else row.insert(QStringLiteral("targetBusID"), route.target);
        if (route.sidechain) row.insert(kDuckTarget, route.duckTarget);
        if (!cells.isEmpty()) row.insert(kPlatforms, cells);
        (route.sidechain ? tables.sidechains : tables.sends).append(row);
    }
    return tables;
}

class BusRoutes
{
public:
    BusRoutes(const Documents& documents, const QStringList& platforms)
    {
        for (const auto& document : documents) {
            const auto content = document.value(QStringLiteral("content")).toObject();
            if (content.value(QStringLiteral("type")) != QStringLiteral("Bus")) continue;
            const QString bus = content.value(kGuid).toString();
            const auto properties = content.value(kPlayableProperties).toObject();
            const Routes shared = readRoutes(properties.value(kSends).toArray());
            const auto overrides = platformRows(properties);
            QMap<QString, Routes> routes;
            for (const auto& platform : platforms) {
                const auto row = overrides.value(platform);
                routes.insert(platform,
                    presenceOf(row) & kSendsBit ? readRoutes(row.value(kSends).toArray()) : shared);
            }
            tables_.insert(bus, mergeRoutes(bus, shared, routes, true));
            feeds_[bus].append(content.value(QStringLiteral("parentRef")).toObject()
                .value(QStringLiteral("id")).toString());
        }
        // Buses that feed each other on different platforms would form a loop in the merged lists.
        // Rows that only some platforms have are added last, so they are the ones that give way.
        for (const bool silent : {false, true})
            for (auto bus = tables_.begin(); bus != tables_.end(); ++bus)
                for (auto* rows : {&bus->sends, &bus->sidechains}) addAcyclic(bus.key(), *rows, silent);
    }

    void write(QJsonObject& content) const
    {
        const auto tables = tables_.value(content.value(kGuid).toString());
        auto properties = content.value(kPlayableProperties).toObject();
        removeProperty(properties, kSendsBit, kSends);
        if (!tables.sends.isEmpty()) {
            properties.insert(kSends, tables.sends);
            setPresence(properties, presenceOf(properties) | kSendsBit);
        }
        if (!properties.isEmpty()) content.insert(kPlayableProperties, properties);

        auto components = content.value(kComponents).toObject();
        auto mix = components.value(QStringLiteral("mixnode")).toObject();
        mix.remove(kSends);
        if (!tables.sidechains.isEmpty()) mix.insert(kSidechains, tables.sidechains);
        if (mix.isEmpty()) components.remove(QStringLiteral("mixnode"));
        else components.insert(QStringLiteral("mixnode"), mix);
        content.insert(kComponents, components);
    }

private:
    void addAcyclic(const QString& bus, QJsonArray& rows, bool silent)
    {
        QJsonArray kept;
        for (const auto& value : rows) {
            const auto row = value.toObject();
            if ((row.value(kSendLevel).toDouble() == kSilentLevel) == silent) {
                const QString target = row.value(QStringLiteral("targetBusRef")).toObject()
                    .value(QStringLiteral("id")).toString();
                if (reaches(target, bus)) continue;
                feeds_[bus].append(target);
            }
            kept.append(row);
        }
        rows = kept;
    }

    bool reaches(const QString& from, const QString& to) const
    {
        QSet<QString> visited;
        QStringList pending{from};
        while (!pending.isEmpty()) {
            const QString bus = pending.takeLast();
            if (bus == to) return true;
            if (visited.contains(bus)) continue;
            visited.insert(bus);
            pending += feeds_.value(bus);
        }
        return false;
    }

    QMap<QString, RouteTables> tables_;
    QHash<QString, QStringList> feeds_;
};

// --- Inherited field groups ---

QJsonArray sharedEffects(QJsonArray effects)
{
    for (qsizetype index = 0; index < effects.size(); ++index) {
        auto effect = effects[index].toObject();
        if (effect.value(QStringLiteral("mode")) == QStringLiteral("preset"))
            effect.insert(QStringLiteral("mode"), kShared);
        effects[index] = effect;
    }
    return effects;
}

class FieldGroups
{
public:
    FieldGroups(const Documents& documents, QStringList platforms) : platforms_(std::move(platforms))
    {
        for (const auto& document : documents) {
            const auto content = document.value(QStringLiteral("content")).toObject();
            if (!content.contains(kFieldGroups)) continue;
            const auto groups = content.value(kFieldGroups).toObject();
            const auto parent = content.value(QStringLiteral("parentRef")).toObject();
            definitions_.insert(content.value(kGuid).toString(),
                {parent.value(QStringLiteral("id")).toString(), groups.value(kShared).toObject(),
                 groups.value(kPlatforms).toObject()});
        }
    }

    QHash<QString, QJsonObject> migrate()
    {
        for (const auto& id : definitions_.keys()) {
            Result result;
            for (const auto* name : {"output", "spatialRating", "effect", "conversion"})
                migrateValues(id, QLatin1String(name), result);
            migrateRoutes(id, result);
            result.shared.insert(QStringLiteral("mediaLoading"), isTop(id)
                ? QJsonObject{{kInherit, false}, {kValues, QJsonObject{
                      {QStringLiteral("separateMediaFile"), false}, {QStringLiteral("stream"), false}}}}
                : QJsonObject{{kInherit, true}});
            results_.insert(id, result);
        }
        const auto merged = results_;
        QSet<QString> settled;
        for (const auto& id : definitions_.keys()) removeOutputConflicts(id, merged, settled);

        QHash<QString, QJsonObject> groups;
        for (auto result = results_.cbegin(); result != results_.cend(); ++result) {
            QJsonObject json{{kShared, result->shared}};
            if (!result->platforms.isEmpty()) json.insert(kPlatforms, result->platforms);
            groups.insert(result.key(), json);
        }
        return groups;
    }

private:
    struct Definition
    {
        QString parent;
        QJsonObject shared;
        QJsonObject platforms;
    };
    struct Result
    {
        QJsonObject shared;
        QJsonObject platforms;
    };

    bool isTop(const QString& id) const { return !definitions_.contains(definitions_.value(id).parent); }

    QJsonObject overlay(const QString& id, const QString& group, const QString& platform) const
    {
        return definitions_.value(id).platforms.value(platform).toObject().value(group).toObject();
    }

    bool inherits(const QString& id, const QString& group, const QString& platform) const
    {
        const bool shared = definitions_.value(id).shared.value(group).toObject().value(kInherit).toBool();
        return !isTop(id) && overlay(id, group, platform).value(kInherit).toBool(shared);
    }

    bool differs(const QString& id, const QString& group) const
    {
        return std::any_of(platforms_.begin(), platforms_.end(),
            [&](const QString& platform) { return !overlay(id, group, platform).isEmpty(); });
    }

    // An empty platform reads the shared state, as generation 10 did.
    QJsonObject ownValues(const QString& id, const QString& group, const QString& platform) const
    {
        auto values = definitions_.value(id).shared.value(group).toObject().value(kValues).toObject();
        const auto local = overlay(id, group, platform).value(kValues).toObject();
        for (auto value = local.begin(); value != local.end(); ++value) values.insert(value.key(), value.value());
        return values;
    }

    QJsonObject effectiveValues(const QString& id, const QString& group, const QString& platform) const
    {
        QString source = id;
        for (auto steps = definitions_.size(); steps > 0 && inherits(source, group, platform); --steps)
            source = definitions_.value(source).parent;
        auto values = ownValues(source, group, platform);
        if (source != id && group == kEffect)
            editObjects(values, kEffects, [&](QJsonObject& effect) {
                effect.insert(kGuid, derivedId(id, effect.value(kGuid).toString()));
            });
        return values;
    }

    bool inheritsEverywhere(const QString& id, const QString& group) const
    {
        return std::all_of(platforms_.begin(), platforms_.end(),
            [&](const QString& platform) { return inherits(id, group, platform); });
    }

    void writeValues(const QString& group, QJsonObject shared, const QJsonObject& platforms, Result& result) const
    {
        const auto insert = [&](QJsonObject& scope, QJsonObject state) {
            if (group == kEffect)
                editObject(state, kValues, [](QJsonObject& values) {
                    if (values.contains(kEffects))
                        values.insert(kEffects, sharedEffects(values.value(kEffects).toArray()));
                });
            scope.insert(group, state);
        };
        insert(result.shared, shared);
        for (auto values = platforms.begin(); values != platforms.end(); ++values) {
            auto scope = result.platforms.value(values.key()).toObject();
            insert(scope, {{kValues, values.value()}});
            result.platforms.insert(values.key(), scope);
        }
    }

    void migrateValues(const QString& id, const QString& group, Result& result) const
    {
        auto shared = definitions_.value(id).shared.value(group).toObject();
        QJsonObject overrides;
        if (!differs(id, group)) return writeValues(group, shared, {}, result);
        if (inheritsEverywhere(id, group)) {
            shared.insert(kInherit, true);
            for (const auto& platform : platforms_) {
                auto values = overlay(id, group, platform).value(kValues).toObject();
                values.remove(kOutputBusRef);
                if (!values.isEmpty()) overrides.insert(platform, values);
            }
            return writeValues(group, shared, overrides, result);
        }
        auto base = effectiveValues(id, group, {});
        QMap<QString, QJsonObject> byPlatform;
        for (const auto& platform : platforms_) byPlatform.insert(platform, effectiveValues(id, group, platform));
        if (group == kOutput) {
            const auto bus = byPlatform.first().value(kOutputBusRef);
            if (std::all_of(byPlatform.cbegin(), byPlatform.cend(),
                    [&](const QJsonObject& values) { return values.value(kOutputBusRef) == bus; }))
                base.insert(kOutputBusRef, bus);
        }
        for (auto values = byPlatform.cbegin(); values != byPlatform.cend(); ++values) {
            const auto authored = inherits(id, group, values.key())
                ? QJsonObject{} : overlay(id, group, values.key()).value(kValues).toObject();
            QJsonObject local;
            for (auto value = values->begin(); value != values->end(); ++value)
                if (value.key() != kOutputBusRef
                    && (authored.contains(value.key()) || value.value() != base.value(value.key())))
                    local.insert(value.key(), value.value());
            if (!local.isEmpty()) overrides.insert(values.key(), local);
        }
        if (!isTop(id)) shared.insert(kInherit, false);
        shared.insert(kValues, base);
        writeValues(group, shared, overrides, result);
    }

    void writeRoutes(const QString& id, bool inherit, const std::optional<RouteTables>& tables, Result& result) const
    {
        QJsonObject send{{kInherit, inherit}};
        QJsonObject sidechain{{kInherit, inherit}};
        if (tables) {
            send.insert(kValues, QJsonObject{{kSends, tables->sends}});
            sidechain.insert(kValues, QJsonObject{{kSidechains, tables->sidechains}});
        }
        result.shared.insert(kSend, send);
        result.shared.insert(kSidechain, sidechain);
    }

    void migrateRoutes(const QString& id, Result& result) const
    {
        const auto shared = definitions_.value(id).shared.value(kSend).toObject();
        const bool inherit = shared.value(kInherit).toBool();
        const auto listOf = [](const QJsonObject& values) { return readRoutes(values.value(kSends).toArray()); };
        if (!differs(id, kSend)) {
            std::optional<RouteTables> tables;
            if (shared.contains(kValues))
                tables = mergeRoutes(id, listOf(shared.value(kValues).toObject()), {}, false);
            return writeRoutes(id, inherit, tables, result);
        }
        const bool unused = inheritsEverywhere(id, kSend);
        const bool authored = shared.contains(kValues) || std::any_of(platforms_.begin(), platforms_.end(),
            [&](const QString& platform) { return overlay(id, kSend, platform).contains(kValues); });
        if (unused && !authored) return writeRoutes(id, true, {}, result);
        const auto read = [&](const QString& platform) {
            return listOf(unused ? ownValues(id, kSend, platform) : effectiveValues(id, kSend, platform));
        };
        QMap<QString, Routes> byPlatform;
        for (const auto& platform : platforms_) byPlatform.insert(platform, read(platform));
        writeRoutes(id, unused || (inherit && isTop(id)), mergeRoutes(id, read({}), byPlatform, false), result);
    }

    QJsonValue sharedValue(const QMap<QString, Result>& results, QString id, const QString& group, const QString& key) const
    {
        const auto state = [&] { return results.value(id).shared.value(group).toObject(); };
        for (auto steps = definitions_.size(); steps > 0 && !isTop(id) && state().value(kInherit).toBool(); --steps)
            id = definitions_.value(id).parent;
        return state().value(kValues).toObject().value(key);
    }

    // Sharing one Output and one list can leave a row that feeds the Output Bus itself, which Studio never keeps.
    void removeOutputConflicts(const QString& id, const QMap<QString, Result>& merged, QSet<QString>& settled)
    {
        if (settled.contains(id)) return;
        settled.insert(id);
        if (!isTop(id)) removeOutputConflicts(definitions_.value(id).parent, merged, settled);
        const auto bus = sharedValue(merged, id, kOutput, kOutputBusRef);
        for (const auto& [group, key] : {std::pair{kSend, kSends}, std::pair{kSidechain, kSidechains}}) {
            QJsonArray after;
            for (const auto& value : sharedValue(merged, id, group, key).toArray()) {
                auto row = value.toObject();
                if (row.value(QStringLiteral("targetBusID")) == bus) {
                    if (group == kSend || row.value(kDuckTarget).toBool()) continue;
                    auto cells = row.take(kPlatforms).toObject();
                    for (const auto& platform : cells.keys()) {
                        auto cell = cells.value(platform).toObject();
                        cell.remove(kDuckTarget);
                        if (cell.isEmpty()) cells.remove(platform);
                        else cells.insert(platform, cell);
                    }
                    if (!cells.isEmpty()) row.insert(kPlatforms, cells);
                }
                after.append(row);
            }
            if (after == sharedValue(results_, id, group, key).toArray()) continue;
            auto& shared = results_[id].shared;
            auto state = shared.value(group).toObject();
            if (!isTop(id)) state.insert(kInherit, false);
            state.insert(kValues, QJsonObject{{key, after}});
            shared.insert(group, state);
        }
    }

    QStringList platforms_;
    QMap<QString, Definition> definitions_;
    QMap<QString, Result> results_;
};

// --- Loops ---

struct Loop
{
    qint64 shared = 1;
    QMap<QString, qint64> platforms;

    bool repeats() const
    {
        return shared != 1 || std::any_of(platforms.begin(), platforms.end(), [](qint64 count) { return count != 1; });
    }
};

Loop readLoop(const QJsonObject& properties)
{
    Loop loop;
    if (presenceOf(properties) & kLoopCountBit) loop.shared = properties.value(kLoopCount).toInteger(1);
    const auto rows = platformRows(properties);
    for (auto row = rows.cbegin(); row != rows.cend(); ++row)
        if (presenceOf(*row) & kLoopCountBit) loop.platforms.insert(row.key(), row->value(kLoopCount).toInteger(1));
    return loop;
}

QJsonObject loopProperties(const Loop& loop)
{
    QJsonObject properties{{kLoopCount, loop.shared}};
    setPresence(properties, kLoopCountBit);
    QJsonArray rows;
    for (auto count = loop.platforms.cbegin(); count != loop.platforms.cend(); ++count) {
        QJsonObject row{{kPlatformId, count.key()}, {kLoopCount, count.value()}};
        setPresence(row, kLoopCountBit);
        rows.append(row);
    }
    if (!rows.isEmpty()) properties.insert(kPlatformOverrides, rows);
    return properties;
}

QJsonObject queueOf(const QString& child)
{
    const QJsonObject empty{{kEntries, QJsonArray{}}, {kMatchRows, QJsonArray{}}};
    const QJsonObject table{{kEntries, QJsonArray{QJsonObject{
        {QStringLiteral("childGuid"), child}, {QStringLiteral("stableMemberOrdinal"), 0},
        {QStringLiteral("occurrences"), QJsonArray{QJsonObject{{QStringLiteral("stableOccurrenceOrdinal"), 0},
            {QStringLiteral("order"), 0}, {QStringLiteral("weight"), 50}, {QStringLiteral("repeat"), 1}}}},
        {QStringLiteral("curves"), QJsonArray{}}}}}, {kMatchRows, QJsonArray{}}};
    const auto tables = [](const QJsonObject& shared, int occurrences) {
        return QJsonObject{{QStringLiteral("occurrenceOrdinalHighWater"), occurrences},
                           {QStringLiteral("ruleOrdinalHighWater"), 0}, {kShared, shared}};
    };
    return {{QStringLiteral("mode"), 2}, {QStringLiteral("playType"), 1}, {QStringLiteral("blendPlayType"), 0},
            {QStringLiteral("matchResponse"), 0}, {QStringLiteral("blendResponse"), 1},
            {QStringLiteral("selections"), QJsonObject{
                {QStringLiteral("matchAxes"), QJsonArray{}}, {QStringLiteral("blendAxes"), QJsonArray{}},
                {QStringLiteral("random"), tables(empty, 0)}, {QStringLiteral("sequence"), tables(table, 1)},
                {QStringLiteral("match"), tables(empty, 0)}, {QStringLiteral("blend"), tables(empty, 0)}}}};
}

struct Span
{
    qint64 start = std::numeric_limits<qint64>::max();
    qint64 end = std::numeric_limits<qint64>::min();
};

class LoopMigration
{
public:
    explicit LoopMigration(Documents& documents) : documents_(documents)
    {
        for (auto document = documents.cbegin(); document != documents.cend(); ++document) {
            const auto content = document->value(QStringLiteral("content")).toObject();
            const QString guid = content.value(kGuid).toString();
            const auto parent = content.value(QStringLiteral("parentRef")).toObject();
            const QString type = content.value(QStringLiteral("type")).toString();
            paths_.insert(guid, document.key());
            if (type == QStringLiteral("Bus") && parent.value(QStringLiteral("kind")) == QStringLiteral("root"))
                masterBus_ = guid;
            if (type != QStringLiteral("Track")) continue;
            auto& span = trackSpans_[parent.value(QStringLiteral("id")).toString()];
            for (const auto& value : clipsOf(content)) {
                const auto clip = value.toObject();
                const qint64 start = clip.value(QStringLiteral("start")).toInteger();
                span.start = std::min(span.start, start);
                span.end = std::max(span.end, start + clip.value(QStringLiteral("duration")).toInteger());
            }
        }
    }

    void migrate()
    {
        for (const auto& path : paths_.values()) {
            const auto content = contentOf(path);
            const QString type = content.value(QStringLiteral("type")).toString();
            if (type != QStringLiteral("Track") && type != QStringLiteral("Segment")
                && (type != QStringLiteral("Container") || isQueue(content))) continue;
            move(path, content);
        }
        for (auto document = documents_.begin(); document != documents_.end(); ++document)
            editObject(*document, QStringLiteral("content"), [&](QJsonObject& content) { retarget(content); });
        documents_.insert(created_);
    }

private:
    static QJsonArray clipsOf(const QJsonObject& content)
    {
        return content.value(kComponents).toObject().value(QStringLiteral("tracktimeline")).toObject()
            .value(QStringLiteral("clips")).toArray();
    }

    static bool isQueue(const QJsonObject& content)
    {
        const auto selection = content.value(kComponents).toObject().value(kSelection).toObject();
        const int mode = selection.value(QStringLiteral("mode")).toInt();
        return selection.value(QStringLiteral("playType")).toInt() == 1 && (mode == 0 || mode == 2);
    }

    QJsonObject contentOf(const QString& path) const
    {
        return documents_.value(path).value(QStringLiteral("content")).toObject();
    }

    void move(const QString& path, QJsonObject content)
    {
        const auto loop = readLoop(content.value(kPlayableProperties).toObject());
        editObject(content, kPlayableProperties,
                   [](QJsonObject& properties) { removeProperty(properties, kLoopCountBit, kLoopCount); });
        if (loop.repeats()) wrap(path, content, loop);
        documents_[path].insert(QStringLiteral("content"), content);
    }

    void wrap(const QString& path, QJsonObject& content, const Loop& loop)
    {
        const QString guid = content.value(kGuid).toString();
        const QString queue = derivedId(guid, QStringLiteral("loop-migration/queue"));
        auto parent = content.value(QStringLiteral("parentRef")).toObject();
        auto order = content.value(QStringLiteral("order"));
        const QString segment = parent.value(QStringLiteral("id")).toString();
        if (contentOf(paths_.value(segment)).value(QStringLiteral("type")) == QStringLiteral("Segment")) {
            const auto span = trackSpans_.value(segment);
            if (span.end <= span.start) return;
            const QString track = derivedId(guid, QStringLiteral("loop-migration/track"));
            create(path, content, track, QStringLiteral("Track"), parent, order, {{QStringLiteral("tracktimeline"),
                QJsonObject{{QStringLiteral("occurrenceOrdinalHighWater"), 1}, {QStringLiteral("clips"),
                    QJsonArray{QJsonObject{
                        {QStringLiteral("clipGuid"), derivedId(track, QStringLiteral("clip"))},
                        {QStringLiteral("targetGuid"), queue}, {QStringLiteral("start"), span.start},
                        {QStringLiteral("duration"), span.end - span.start},
                        {QStringLiteral("stableOccurrenceOrdinal"), 0},
                        {kPlayableProperties, QJsonObject{{kPresence, QStringLiteral("0000000000000000")}}}}}}}}},
                {{kPresence, QStringLiteral("0000000000000000")}});
            alignToSegment(content, span.start);
            parent = itemRef(track);
            order = 0;
        }
        create(path, content, queue, QStringLiteral("Container"), parent, order,
               {{kSelection, queueOf(guid)}}, loopProperties(loop));
        if (parent.value(QStringLiteral("kind")) == QStringLiteral("root"))
            editObject(content, kFieldGroups, [](QJsonObject& groups) {
                editObject(groups, kShared, [](QJsonObject& shared) {
                    for (const auto& group : shared.keys())
                        editObject(shared, group, [](QJsonObject& state) { state.insert(kInherit, false); });
                });
            });
        content.insert(QStringLiteral("parentRef"), itemRef(queue));
        content.insert(QStringLiteral("order"), 0);
        queues_.insert(guid, queue);
    }

    // Every pass began at the start of the Segment's content, including any silence before the Track's first clip.
    static void alignToSegment(QJsonObject& track, qint64 origin)
    {
        const auto clips = clipsOf(track);
        if (clips.isEmpty() || std::any_of(clips.begin(), clips.end(), [&](const QJsonValue& clip) {
                return clip.toObject().value(QStringLiteral("start")).toInteger() == origin;
            })) return;
        editObject(track, kComponents, [&](QJsonObject& components) {
            editObject(components, QStringLiteral("tracktimeline"), [&](QJsonObject& timeline) {
                editObjects(timeline, QStringLiteral("clips"), [&](QJsonObject& clip) {
                    clip.insert(QStringLiteral("start"), clip.value(QStringLiteral("start")).toInteger() - origin);
                });
                const QString marker = derivedId(track.value(kGuid).toString(), QStringLiteral("loop-migration/entry"));
                timeline.insert(QStringLiteral("markers"), QJsonArray{QJsonObject{
                    {QStringLiteral("markerGuid"), marker},
                    {QStringLiteral("kind"), QStringLiteral("Entry")}, {QStringLiteral("name"), QString()},
                    {QStringLiteral("position"), 0}}});
            });
        });
    }

    static QJsonObject itemRef(const QString& guid)
    {
        auto ref = reference(guid);
        ref.insert(QStringLiteral("kind"), QStringLiteral("item"));
        return ref;
    }

    void create(const QString& besidePath, const QJsonObject& wrapped, const QString& guid, const QString& type,
                const QJsonObject& parent, const QJsonValue& order, QJsonObject components, const QJsonObject& properties)
    {
        components.insert(QStringLiteral("spatial"), QJsonObject{{QStringLiteral("spatializationMix"), 1}});
        const QString name = wrapped.value(QStringLiteral("name")).toString();
        auto header = documents_.value(besidePath).value(QStringLiteral("harkenDocument")).toObject();
        header.insert(QStringLiteral("id"), guid);
        const QString folder = besidePath.left(besidePath.lastIndexOf(QLatin1Char('/')) + 1);
        created_.insert(folder + NameValidator::objectFileName(name, QUuid(guid)), {
            {QStringLiteral("harkenDocument"), header},
            {QStringLiteral("content"), QJsonObject{
                {QStringLiteral("type"), type}, {kGuid, guid}, {QStringLiteral("name"), name},
                {QStringLiteral("parentRef"), parent}, {QStringLiteral("order"), order},
                {QStringLiteral("children"), QJsonArray{}}, {kComponents, components},
                {kPlayableProperties, properties},
                {kFieldGroups, newFieldGroups(parent.value(QStringLiteral("kind")) == QStringLiteral("root"))}}}});
    }

    QJsonObject newFieldGroups(bool top) const
    {
        QJsonObject shared;
        for (const auto* group : {"output", "send", "sidechain", "spatialRating", "effect", "conversion", "mediaLoading"})
            shared.insert(QLatin1String(group), QJsonObject{{kInherit, true}});
        if (!top) return {{kShared, shared}};
        const QString none = QUuid().toString(QUuid::WithoutBraces);
        const auto local = [&](const QString& group, const QJsonObject& values) {
            shared.insert(group, QJsonObject{{kInherit, false}, {kValues, values}});
        };
        local(kOutput, {{kOutputBusRef, masterBus_}, {QStringLiteral("outputBusVolume"), 0}});
        local(kSend, {{kSends, QJsonArray{}}});
        local(kSidechain, {{kSidechains, QJsonArray{}}});
        local(QStringLiteral("spatialRating"), {{QStringLiteral("spatialPanning"), 0},
            {QStringLiteral("spatialIs3DEnabled"), false}, {QStringLiteral("spatialAttenuationRef"), none},
            {QStringLiteral("spatialAttenuationDistanceScaling"), 1}});
        local(kEffect, {{kEffects, QJsonArray{}}});
        local(QStringLiteral("conversion"), {{QStringLiteral("settingsRef"), none}});
        local(QStringLiteral("mediaLoading"),
              {{QStringLiteral("separateMediaFile"), false}, {QStringLiteral("stream"), false}});
        return {{kShared, shared}};
    }

    void retarget(QJsonObject& content) const
    {
        const auto replace = [&](QJsonObject& object, const QString& key) {
            const auto queue = queues_.constFind(object.value(key).toString());
            if (queue != queues_.cend()) object.insert(key, *queue);
        };
        editObjects(content, QStringLiteral("actions"), [&](QJsonObject& step) {
            // Reset clears what the Container itself remembers, and that stays with the Container.
            if (step.value(QStringLiteral("type")) == QStringLiteral("Reset")) return;
            editObject(step, QStringLiteral("targetRef"), [&](QJsonObject& target) {
                replace(target, QStringLiteral("id"));
                replace(target, QStringLiteral("documentId"));
            });
        });
        editObject(content, kComponents, [&](QJsonObject& components) {
            editObject(components, QStringLiteral("tracktimeline"), [&](QJsonObject& timeline) {
                editObjects(timeline, QStringLiteral("clips"),
                            [&](QJsonObject& clip) { replace(clip, QStringLiteral("targetGuid")); });
            });
            editObject(components, kSelection, [&](QJsonObject& selection) {
                editObject(selection, QStringLiteral("selections"), [&](QJsonObject& selections) {
                    const auto retargetTable = [&](QJsonObject& table) {
                        editObjects(table, kEntries, [&](QJsonObject& entry) { replace(entry, QStringLiteral("childGuid")); });
                        editObjects(table, kMatchRows, [&](QJsonObject& row) { replace(row, QStringLiteral("target")); });
                    };
                    for (const auto* mode : {"random", "sequence", "match", "blend"})
                        editObject(selections, QLatin1String(mode), [&](QJsonObject& tables) {
                            editObject(tables, kShared, retargetTable);
                            editObject(tables, kPlatforms, [&](QJsonObject& platforms) {
                                for (const auto& platform : platforms.keys()) editObject(platforms, platform, retargetTable);
                            });
                        });
                });
            });
        });
    }

    Documents& documents_;
    Documents created_;
    QMap<QString, QString> paths_;
    QHash<QString, QString> queues_;
    QHash<QString, Span> trackSpans_;
    QString masterBus_;
};

void migrateContent(QJsonObject& content)
{
    const QString streamingMode = QStringLiteral("streamingMode");
    const auto stopStreaming = [&](QJsonObject& properties) { removeProperty(properties, kStreamingModeBit, streamingMode); };
    editObject(content, kPlayableProperties, stopStreaming);
    editObject(content, kComponents, [&](QJsonObject& components) {
        editObject(components, QStringLiteral("audio"), [&](QJsonObject& audio) { audio.remove(streamingMode); });
        editObject(components, QStringLiteral("tracktimeline"), [&](QJsonObject& timeline) {
            editObjects(timeline, QStringLiteral("clips"),
                        [&](QJsonObject& clip) { editObject(clip, kPlayableProperties, stopStreaming); });
        });
        editObject(components, kSelection, migrateSelection);
        if (content.value(QStringLiteral("type")) == QStringLiteral("Segment"))
            components.insert(QStringLiteral("segmenttimeline"), QJsonObject{{QStringLiteral("time"), QJsonObject{
                {QStringLiteral("base"), QStringLiteral("Absolute")}, {QStringLiteral("microsecondsPerQuarter"), 500000},
                {QStringLiteral("numerator"), 4}, {QStringLiteral("denominator"), 4}}}});
        editObject(components, QStringLiteral("mixnode"), [](QJsonObject& mix) {
            if (mix.contains(kEffects)) mix.insert(kEffects, sharedEffects(mix.value(kEffects).toArray()));
            editObject(mix, QStringLiteral("effectsPlatforms"), [](QJsonObject& chains) {
                for (const auto& platform : chains.keys())
                    chains.insert(platform, sharedEffects(chains.value(platform).toArray()));
            });
        });
    });
}

}

void migrateToProjectSchema11(const QString& projectFile, QMap<QString, QJsonObject>& documents)
{
    QStringList platforms;
    for (const auto& platform : documents.value(projectFile).value(QStringLiteral("content")).toObject()
             .value(QStringLiteral("deployPlatforms")).toArray())
        platforms.append(platform.toObject().value(QStringLiteral("id")).toString());

    const auto fieldGroups = FieldGroups(documents, platforms).migrate();
    const BusRoutes busRoutes(documents, platforms);
    for (auto document = documents.begin(); document != documents.end(); ++document) {
        editObject(*document, QStringLiteral("harkenDocument"), [&](QJsonObject& header) {
            header.insert(QStringLiteral("schemaVersion"), 11);
            if (document.key() == projectFile)
                header.insert(QStringLiteral("studioVersion"), QString::fromUtf8(
                    Harken::BuildInfo::Version.data(), static_cast<int>(Harken::BuildInfo::Version.size())));
        });
        editObject(*document, QStringLiteral("content"), [&](QJsonObject& content) {
            migrateContent(content);
            if (content.value(QStringLiteral("type")) == QStringLiteral("Bus")) busRoutes.write(content);
            if (document.key() == projectFile)
                editObject(content, QStringLiteral("audio"), [](QJsonObject& audio) {
                    const QString conversions = QStringLiteral("defaultConversions");
                    if (!audio.contains(conversions)) audio.insert(conversions, QJsonObject{});
                });
            if (content.contains(kFieldGroups))
                content.insert(kFieldGroups, fieldGroups.value(content.value(kGuid).toString()));
        });
    }
    LoopMigration(documents).migrate();
}

}
