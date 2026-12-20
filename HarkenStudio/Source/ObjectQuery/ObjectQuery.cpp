#include "ObjectQuery.h"

#include "ObjectDocument.h"
#include "../Core/CommandErrors.h"
#include "../Core/ItemTypeCatalog.h"
#include "../Core/ObjectCommand.h"
#include "../Core/ObjectRegistry.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {
namespace {

enum class BuiltinField : uint8_t
{
    None,
    Id,
    Name,
    Type,
    Path,
    Notes,
    OwnerId
};

enum class FilterOp : uint8_t
{
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    In,
    Contains,
    StartsWith,
    EndsWith,
    Exists
};

enum class NavAxis : uint8_t
{
    Children,
    Descendants,
    Parent,
    Ancestors,
    ReferencesFrom,
    ReferencesTo
};

struct FieldRef
{
    QString raw;
    BuiltinField builtin = BuiltinField::None;
    bool isPointer = false;
};

struct WhereClause
{
    FieldRef field;
    FilterOp op = FilterOp::Eq;
    QJsonValue value;
    bool hasValue = false;
};

struct OrderClause
{
    FieldRef field;
    bool desc = false;
};

struct NavStep
{
    NavAxis axis = NavAxis::Children;
    uint32_t roleMask = 0;
};

QString objectKindTypeName(ObjectKind kind)
{
    switch (kind) {
    case ObjectKind::Clip: return QStringLiteral("Clip");
    case ObjectKind::Marker: return QStringLiteral("Marker");
    case ObjectKind::Binding: return QStringLiteral("Binding");
    case ObjectKind::Effect: return QStringLiteral("Effect");
    case ObjectKind::Item: return {};
    }
    return {};
}

QString guidString(const QUuid& guid)
{
    return guid.toString(QUuid::WithoutBraces).toLower();
}

QString referenceErrorMessage(const QString& code)
{
    if (code == CommandError::kInvalidReference) return QStringLiteral("Invalid object reference");
    if (code == CommandError::kAmbiguousReference) return QStringLiteral("Object reference is ambiguous");
    return QStringLiteral("Object not found");
}

ObjectQueryResult queryError(const QString& code, const QString& message)
{
    return {false, {}, code, message};
}

bool parseFieldRef(const QString& name, FieldRef& out)
{
    out = {};
    out.raw = name;
    if (name == QLatin1String("id")) { out.builtin = BuiltinField::Id; return true; }
    if (name == QLatin1String("name")) { out.builtin = BuiltinField::Name; return true; }
    if (name == QLatin1String("type")) { out.builtin = BuiltinField::Type; return true; }
    if (name == QLatin1String("path")) { out.builtin = BuiltinField::Path; return true; }
    if (name == QLatin1String("notes")) { out.builtin = BuiltinField::Notes; return true; }
    if (name == QLatin1String("owner_id")) { out.builtin = BuiltinField::OwnerId; return true; }
    if (name.startsWith(QLatin1Char('/')) && isValidJsonPointer(name)) {
        out.isPointer = true;
        return true;
    }
    return false;
}

std::optional<FilterOp> parseFilterOp(QStringView text)
{
    if (text == QLatin1String("eq")) return FilterOp::Eq;
    if (text == QLatin1String("ne")) return FilterOp::Ne;
    if (text == QLatin1String("lt")) return FilterOp::Lt;
    if (text == QLatin1String("le")) return FilterOp::Le;
    if (text == QLatin1String("gt")) return FilterOp::Gt;
    if (text == QLatin1String("ge")) return FilterOp::Ge;
    if (text == QLatin1String("in")) return FilterOp::In;
    if (text == QLatin1String("contains")) return FilterOp::Contains;
    if (text == QLatin1String("starts_with")) return FilterOp::StartsWith;
    if (text == QLatin1String("ends_with")) return FilterOp::EndsWith;
    if (text == QLatin1String("exists")) return FilterOp::Exists;
    return std::nullopt;
}

std::optional<NavAxis> parseNavAxis(QStringView text)
{
    if (text == QLatin1String("children")) return NavAxis::Children;
    if (text == QLatin1String("descendants")) return NavAxis::Descendants;
    if (text == QLatin1String("parent")) return NavAxis::Parent;
    if (text == QLatin1String("ancestors")) return NavAxis::Ancestors;
    if (text == QLatin1String("references_from")) return NavAxis::ReferencesFrom;
    if (text == QLatin1String("references_to")) return NavAxis::ReferencesTo;
    return std::nullopt;
}

bool parseRoleMask(const QJsonArray& roles, uint32_t& mask, QString& error)
{
    mask = 0;
    for (const QJsonValue& value : roles) {
        const auto role = parseRefRole(value.toString());
        if (!role) {
            error = QStringLiteral("Unknown reference role '%1'").arg(value.toString());
            return false;
        }
        mask |= (1u << static_cast<uint32_t>(*role));
    }
    return true;
}

bool matchesRole(uint32_t mask, RefRole role)
{
    return mask == 0 || (mask & (1u << static_cast<uint32_t>(role))) != 0;
}

QJsonValue readBuiltinValue(const ObjectRegistry& registry,
                            const ObjectEntry& entry,
                            BuiltinField field)
{
    switch (field) {
    case BuiltinField::Id:
        return guidString(entry.guid);
    case BuiltinField::Name:
        if (entry.kind == ObjectKind::Item && entry.item)
            return entry.item->name();
        return registry.displayName(entry.guid);
    case BuiltinField::Type:
        if (entry.kind == ObjectKind::Item && entry.item)
            return ItemTypeCatalog::ipcName(entry.item->type);
        return objectKindTypeName(entry.kind);
    case BuiltinField::Path:
        return registry.path(entry.guid);
    case BuiltinField::Notes:
        return (entry.kind == ObjectKind::Item && entry.item) ? entry.item->notes : QString{};
    case BuiltinField::OwnerId:
        return entry.owner.isNull() ? QJsonValue(QJsonValue::Null) : QJsonValue(guidString(entry.owner));
    case BuiltinField::None:
        return QJsonValue::Undefined;
    }
    return QJsonValue::Undefined;
}

bool jsonValuesEqual(const QJsonValue& a, const QJsonValue& b)
{
    if (a.isUndefined() || b.isUndefined())
        return false;
    if (a.isDouble() && b.isDouble())
        return a.toDouble() == b.toDouble();
    return a == b;
}

bool evaluateWhere(const QJsonValue& lhs, const WhereClause& clause)
{
    if (clause.op == FilterOp::Exists) {
        const bool expected = !clause.hasValue || clause.value.toBool(true);
        return (!lhs.isUndefined()) == expected;
    }
    if (lhs.isUndefined())
        return false;

    switch (clause.op) {
    case FilterOp::Eq:
        return jsonValuesEqual(lhs, clause.value);
    case FilterOp::Ne:
        return !jsonValuesEqual(lhs, clause.value);
    case FilterOp::Lt:
    case FilterOp::Le:
    case FilterOp::Gt:
    case FilterOp::Ge: {
        int cmp = 0;
        if (lhs.isDouble() && clause.value.isDouble()) {
            const double a = lhs.toDouble();
            const double b = clause.value.toDouble();
            if (std::isnan(a) || std::isnan(b))
                return false;
            cmp = (a < b) ? -1 : (a > b ? 1 : 0);
        } else if (lhs.isString() && clause.value.isString()) {
            cmp = QString::compare(lhs.toString(), clause.value.toString(), Qt::CaseSensitive);
        } else {
            return false;
        }
        if (clause.op == FilterOp::Lt) return cmp < 0;
        if (clause.op == FilterOp::Le) return cmp <= 0;
        if (clause.op == FilterOp::Gt) return cmp > 0;
        return cmp >= 0;
    }
    case FilterOp::In: {
        if (!clause.value.isArray())
            return false;
        for (const QJsonValue& option : clause.value.toArray()) {
            if (jsonValuesEqual(lhs, option))
                return true;
        }
        return false;
    }
    case FilterOp::Contains: {
        if (lhs.isString() && clause.value.isString())
            return lhs.toString().contains(clause.value.toString(), Qt::CaseSensitive);
        if (lhs.isArray()) {
            for (const QJsonValue& element : lhs.toArray()) {
                if (jsonValuesEqual(element, clause.value))
                    return true;
            }
        }
        return false;
    }
    case FilterOp::StartsWith:
        return lhs.isString() && clause.value.isString()
            && lhs.toString().startsWith(clause.value.toString(), Qt::CaseSensitive);
    case FilterOp::EndsWith:
        return lhs.isString() && clause.value.isString()
            && lhs.toString().endsWith(clause.value.toString(), Qt::CaseSensitive);
    case FilterOp::Exists:
        return true;
    }
    return false;
}

int sortRank(const QJsonValue& value)
{
    if (value.isUndefined()) return 0;
    if (value.isNull()) return 1;
    if (value.isBool()) return 2;
    if (value.isDouble()) return 3;
    if (value.isString()) return 4;
    if (value.isArray()) return 5;
    return 6;
}

int compareJsonValues(const QJsonValue& a, const QJsonValue& b)
{
    const int ra = sortRank(a);
    const int rb = sortRank(b);
    if (ra != rb)
        return ra < rb ? -1 : 1;
    switch (ra) {
    case 0:
    case 1:
        return 0;
    case 2: {
        const bool ba = a.toBool();
        const bool bb = b.toBool();
        return ba == bb ? 0 : (ba ? 1 : -1);
    }
    case 3: {
        const double da = a.toDouble();
        const double db = b.toDouble();
        return da < db ? -1 : (da > db ? 1 : 0);
    }
    case 4:
        return QString::compare(a.toString(), b.toString(), Qt::CaseSensitive);
    default:
        return 0;
    }
}

int builtinClauseCost(BuiltinField field)
{
    switch (field) {
    case BuiltinField::Type: return 0;
    case BuiltinField::Name: return 1;
    case BuiltinField::Notes: return 2;
    case BuiltinField::Id: return 3;
    case BuiltinField::OwnerId: return 4;
    case BuiltinField::Path: return 5;
    case BuiltinField::None: return 6;
    }
    return 6;
}

bool matchesTypeMask(const ObjectEntry& entry, uint32_t typeMask)
{
    if (typeMask == 0)
        return true;
    if (entry.kind != ObjectKind::Item || !entry.item)
        return false;
    return (typeMask & (1u << static_cast<uint32_t>(entry.item->type))) != 0;
}

}

ObjectQueryResult queryObjects(const ProjectData& project, const QJsonObject& args)
{
    const ObjectRegistry& registry = project.registry();
    const quint64 revision = registry.revision();
    const PageWindow page = readPage(args, revision);
    if (page.revisionChanged)
        return queryError(CommandError::kRevisionChanged, QStringLiteral("The project revision changed"));

    uint32_t typeMask = 0;
    std::vector<ProjectItem::Type> requestedTypes;
    if (args.contains(QStringLiteral("types"))) {
        const QJsonArray typesArr = args.value(QStringLiteral("types")).toArray();
        for (const QJsonValue& value : typesArr) {
            const auto parsed = ItemTypeCatalog::parseTypeName(value.toString(), Qt::CaseSensitive, false);
            if (!parsed)
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Unknown object type '%1'").arg(value.toString()));
            const uint32_t bit = 1u << static_cast<uint32_t>(*parsed);
            if ((typeMask & bit) == 0) {
                typeMask |= bit;
                requestedTypes.push_back(*parsed);
            }
        }
    }

    std::vector<NavStep> navSteps;
    if (args.contains(QStringLiteral("navigate"))) {
        const QJsonArray navArr = args.value(QStringLiteral("navigate")).toArray();
        navSteps.reserve(static_cast<size_t>(navArr.size()));
        for (const QJsonValue& value : navArr) {
            const QJsonObject stepObj = value.toObject();
            const auto axis = parseNavAxis(stepObj.value(QStringLiteral("axis")).toString());
            if (!axis)
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Unknown navigate axis '%1'").arg(stepObj.value(QStringLiteral("axis")).toString()));
            NavStep step;
            step.axis = *axis;
            if (stepObj.contains(QStringLiteral("roles"))) {
                QString roleError;
                if (!parseRoleMask(stepObj.value(QStringLiteral("roles")).toArray(), step.roleMask, roleError))
                    return queryError(CommandError::kInvalidArguments, roleError);
            }
            navSteps.push_back(step);
        }
    }

    std::vector<WhereClause> builtinWhere;
    std::vector<WhereClause> pointerWhere;
    if (args.contains(QStringLiteral("where"))) {
        const QJsonArray whereArr = args.value(QStringLiteral("where")).toArray();
        for (const QJsonValue& value : whereArr) {
            const QJsonObject obj = value.toObject();
            WhereClause clause;
            const QString fieldName = obj.value(QStringLiteral("field")).toString();
            if (!parseFieldRef(fieldName, clause.field))
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Invalid query field '%1'").arg(fieldName));
            const auto op = parseFilterOp(obj.value(QStringLiteral("op")).toString());
            if (!op)
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Unknown query operator '%1'").arg(obj.value(QStringLiteral("op")).toString()));
            clause.op = *op;
            clause.hasValue = obj.contains(QStringLiteral("value"));
            clause.value = obj.value(QStringLiteral("value"));
            if (clause.op != FilterOp::Exists && !clause.hasValue)
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Operator '%1' requires a value").arg(obj.value(QStringLiteral("op")).toString()));
            if (clause.op == FilterOp::In && !clause.value.isArray())
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Operator 'in' requires an array value"));
            if (clause.field.isPointer)
                pointerWhere.push_back(std::move(clause));
            else
                builtinWhere.push_back(std::move(clause));
        }
    }
    std::stable_sort(builtinWhere.begin(), builtinWhere.end(),
                     [](const WhereClause& a, const WhereClause& b) {
                         return builtinClauseCost(a.field.builtin) < builtinClauseCost(b.field.builtin);
                     });

    std::vector<OrderClause> orderBy;
    if (args.contains(QStringLiteral("order_by"))) {
        const QJsonArray orderArr = args.value(QStringLiteral("order_by")).toArray();
        for (const QJsonValue& value : orderArr) {
            const QJsonObject obj = value.toObject();
            OrderClause clause;
            const QString fieldName = obj.value(QStringLiteral("field")).toString();
            if (!parseFieldRef(fieldName, clause.field))
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Invalid order_by field '%1'").arg(fieldName));
            clause.desc = obj.value(QStringLiteral("desc")).toBool(false);
            orderBy.push_back(std::move(clause));
        }
    }
    if (orderBy.empty()) {
        OrderClause defaultOrder;
        defaultOrder.field.raw = QStringLiteral("path");
        defaultOrder.field.builtin = BuiltinField::Path;
        orderBy.push_back(std::move(defaultOrder));
    }

    const bool hasCustomSelect = args.contains(QStringLiteral("select"));
    std::vector<FieldRef> selectFields;
    if (hasCustomSelect) {
        const QJsonArray selectArr = args.value(QStringLiteral("select")).toArray();
        selectFields.reserve(static_cast<size_t>(selectArr.size()));
        for (const QJsonValue& value : selectArr) {
            FieldRef ref;
            const QString fieldName = value.toString();
            if (!parseFieldRef(fieldName, ref))
                return queryError(CommandError::kInvalidArguments,
                                  QStringLiteral("Invalid select field '%1'").arg(fieldName));
            selectFields.push_back(std::move(ref));
        }
    }

    std::vector<QUuid> candidates;
    if (args.contains(QStringLiteral("from"))) {
        const QJsonArray fromArr = args.value(QStringLiteral("from")).toArray();
        QSet<QUuid> seen;
        candidates.reserve(static_cast<size_t>(fromArr.size()));
        for (const QJsonValue& value : fromArr) {
            const auto resolved = registry.resolve(value.toString());
            if (!resolved.errorCode.isEmpty())
                return queryError(resolved.errorCode, referenceErrorMessage(resolved.errorCode));
            const ObjectEntry* entry = registry.entry(resolved.guid);
            if (!entry || !matchesTypeMask(*entry, typeMask))
                continue;
            if (!seen.contains(entry->guid)) {
                seen.insert(entry->guid);
                candidates.push_back(entry->guid);
            }
        }
    } else if (!requestedTypes.empty()) {
        size_t total = 0;
        for (ProjectItem::Type type : requestedTypes)
            total += registry.itemsOfType(type).size();
        candidates.reserve(total);
        for (ProjectItem::Type type : requestedTypes) {
            for (const ProjectItem* item : registry.itemsOfType(type)) {
                if (item)
                    candidates.push_back(item->guid());
            }
        }
    } else {
        const auto& allTypes = ItemTypeCatalog::allTypes();
        size_t total = 0;
        for (ProjectItem::Type type : allTypes)
            total += registry.itemsOfType(type).size();
        candidates.reserve(total);
        for (ProjectItem::Type type : allTypes) {
            for (const ProjectItem* item : registry.itemsOfType(type)) {
                if (item)
                    candidates.push_back(item->guid());
            }
        }
    }

    for (const NavStep& step : navSteps) {
        std::vector<QUuid> next;
        QSet<QUuid> seen;
        const auto pushUnique = [&](const QUuid& guid) {
            if (!guid.isNull() && registry.entry(guid) && !seen.contains(guid)) {
                seen.insert(guid);
                next.push_back(guid);
            }
        };
        for (const QUuid& guid : candidates) {
            const ObjectEntry* entry = registry.entry(guid);
            if (!entry)
                continue;
            switch (step.axis) {
            case NavAxis::Children:
                if (entry->kind == ObjectKind::Item && entry->item) {
                    for (const auto& child : entry->item->children()) {
                        if (child)
                            pushUnique(child->guid());
                    }
                }
                break;
            case NavAxis::Descendants:
                if (entry->kind == ObjectKind::Item && entry->item) {
                    std::vector<const ProjectItem*> stack;
                    const auto& direct = entry->item->children();
                    for (auto it = direct.rbegin(); it != direct.rend(); ++it) {
                        if (*it)
                            stack.push_back(it->get());
                    }
                    while (!stack.empty()) {
                        const ProjectItem* node = stack.back();
                        stack.pop_back();
                        pushUnique(node->guid());
                        const auto& kids = node->children();
                        for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
                            if (*it)
                                stack.push_back(it->get());
                        }
                    }
                }
                break;
            case NavAxis::Parent:
                if (entry->kind == ObjectKind::Item && entry->item) {
                    if (const ProjectItem* parent = entry->item->parent())
                        pushUnique(parent->guid());
                } else if (!entry->owner.isNull()) {
                    pushUnique(entry->owner);
                }
                break;
            case NavAxis::Ancestors: {
                const ProjectItem* current = (entry->kind == ObjectKind::Item && entry->item)
                    ? entry->item->parent()
                    : entry->item;
                while (current) {
                    pushUnique(current->guid());
                    current = current->parent();
                }
                break;
            }
            case NavAxis::ReferencesFrom:
                if (entry->kind == ObjectKind::Item) {
                    for (const ObjectReference& ref : registry.referencesFrom(guid)) {
                        if (matchesRole(step.roleMask, ref.role))
                            pushUnique(ref.target);
                    }
                } else if (!entry->owner.isNull()) {
                    for (const ObjectReference& ref : registry.referencesFrom(entry->owner)) {
                        if (ref.sourceObject == guid && matchesRole(step.roleMask, ref.role))
                            pushUnique(ref.target);
                    }
                }
                break;
            case NavAxis::ReferencesTo:
                for (const ObjectReference& ref : registry.referencesTo(guid)) {
                    if (matchesRole(step.roleMask, ref.role))
                        pushUnique(ref.source);
                }
                break;
            }
        }
        candidates = std::move(next);
    }

    if (!builtinWhere.empty()) {
        std::vector<QUuid> filtered;
        filtered.reserve(candidates.size());
        for (const QUuid& guid : candidates) {
            const ObjectEntry* entry = registry.entry(guid);
            if (!entry)
                continue;
            bool match = true;
            for (const WhereClause& clause : builtinWhere) {
                const QJsonValue lhs = readBuiltinValue(registry, *entry, clause.field.builtin);
                if (!evaluateWhere(lhs, clause)) {
                    match = false;
                    break;
                }
            }
            if (match)
                filtered.push_back(guid);
        }
        candidates = std::move(filtered);
    }

    const bool orderNeedsPointer = std::any_of(orderBy.begin(), orderBy.end(),
                                               [](const OrderClause& c) { return c.field.isPointer; });
    const bool selectNeedsPointer = std::any_of(selectFields.begin(), selectFields.end(),
                                                [](const FieldRef& f) { return f.isPointer; });

    struct CandidateRow
    {
        QUuid guid;
        std::optional<QJsonObject> document;
        std::vector<QJsonValue> sortKeys;
    };

    std::vector<CandidateRow> rows;
    rows.reserve(candidates.size());
    for (const QUuid& guid : candidates) {
        const ObjectEntry* entry = registry.entry(guid);
        if (!entry)
            continue;
        std::optional<QJsonObject> doc;
        if (!pointerWhere.empty()) {
            if (entry->kind == ObjectKind::Item && entry->item) {
                QString docError;
                doc = buildObjectDocument(project, *entry->item, &docError);
                if (!doc)
                    return queryError(CommandError::kInvalidFieldGroups, docError);
            }
            const QJsonValue rootVal = doc ? QJsonValue(*doc) : QJsonValue::Undefined;
            bool match = true;
            for (const WhereClause& clause : pointerWhere) {
                const QJsonValue lhs = doc ? resolveJsonPointer(rootVal, clause.field.raw) : QJsonValue::Undefined;
                if (!evaluateWhere(lhs, clause)) {
                    match = false;
                    break;
                }
            }
            if (!match)
                continue;
        }
        CandidateRow row;
        row.guid = guid;
        if (doc && (orderNeedsPointer || selectNeedsPointer))
            row.document = std::move(doc);
        rows.push_back(std::move(row));
    }

    for (CandidateRow& row : rows) {
        const ObjectEntry* entry = registry.entry(row.guid);
        if (orderNeedsPointer && !row.document && entry && entry->kind == ObjectKind::Item && entry->item) {
            QString docError;
            row.document = buildObjectDocument(project, *entry->item, &docError);
            if (!row.document)
                return queryError(CommandError::kInvalidFieldGroups, docError);
        }
        row.sortKeys.reserve(orderBy.size());
        for (const OrderClause& clause : orderBy) {
            if (clause.field.isPointer) {
                row.sortKeys.push_back(row.document
                    ? resolveJsonPointer(*row.document, clause.field.raw)
                    : QJsonValue::Undefined);
            } else if (entry) {
                row.sortKeys.push_back(readBuiltinValue(registry, *entry, clause.field.builtin));
            } else {
                row.sortKeys.push_back(QJsonValue::Undefined);
            }
        }
    }

    const size_t total = rows.size();
    const size_t prefixEnd = std::min<size_t>(total, static_cast<size_t>(page.skip) + static_cast<size_t>(page.take));
    auto comparator = [&orderBy](const CandidateRow& a, const CandidateRow& b) {
        for (size_t i = 0; i < orderBy.size(); ++i) {
            const int cmp = compareJsonValues(a.sortKeys[i], b.sortKeys[i]);
            if (cmp != 0)
                return orderBy[i].desc ? (cmp > 0) : (cmp < 0);
        }
        return a.guid < b.guid;
    };
    if (prefixEnd < total)
        std::partial_sort(rows.begin(), rows.begin() + static_cast<ptrdiff_t>(prefixEnd), rows.end(), comparator);
    else
        std::sort(rows.begin(), rows.end(), comparator);

    QJsonArray window;
    for (size_t i = static_cast<size_t>(page.skip); i < prefixEnd; ++i) {
        CandidateRow& row = rows[i];
        const ObjectEntry* entry = registry.entry(row.guid);
        if (!entry)
            continue;
        QJsonObject projected;
        if (!hasCustomSelect) {
            projected.insert(QStringLiteral("id"), readBuiltinValue(registry, *entry, BuiltinField::Id));
            projected.insert(QStringLiteral("name"), readBuiltinValue(registry, *entry, BuiltinField::Name));
            projected.insert(QStringLiteral("type"), readBuiltinValue(registry, *entry, BuiltinField::Type));
            projected.insert(QStringLiteral("path"), readBuiltinValue(registry, *entry, BuiltinField::Path));
            if (entry->kind != ObjectKind::Item)
                projected.insert(QStringLiteral("owner_id"), readBuiltinValue(registry, *entry, BuiltinField::OwnerId));
        } else {
            if (selectNeedsPointer && !row.document && entry->kind == ObjectKind::Item && entry->item) {
                QString docError;
                row.document = buildObjectDocument(project, *entry->item, &docError);
                if (!row.document)
                    return queryError(CommandError::kInvalidFieldGroups, docError);
            }
            for (const FieldRef& field : selectFields) {
                QJsonValue value;
                if (field.isPointer) {
                    value = row.document ? resolveJsonPointer(*row.document, field.raw) : QJsonValue::Undefined;
                    if (value.isUndefined())
                        value = QJsonValue::Null;
                } else {
                    value = readBuiltinValue(registry, *entry, field.builtin);
                }
                projected.insert(field.raw, value);
            }
        }
        window.append(projected);
    }

    return {true, pageResult(window, page, static_cast<qsizetype>(total), revision), {}, {}};
}

ObjectQueryResult getObjectReferences(const ProjectData& project, const QJsonObject& args)
{
    const ObjectRegistry& registry = project.registry();
    const quint64 revision = registry.revision();
    const PageWindow page = readPage(args, revision);
    if (page.revisionChanged)
        return queryError(CommandError::kRevisionChanged, QStringLiteral("The project revision changed"));

    const auto resolved = registry.resolve(args.value(QStringLiteral("id")).toString());
    if (!resolved.errorCode.isEmpty())
        return queryError(resolved.errorCode, referenceErrorMessage(resolved.errorCode));
    const ObjectEntry* entry = registry.entry(resolved.guid);
    if (!entry)
        return queryError(CommandError::kObjectNotFound, QStringLiteral("Object not found"));

    const QString direction = args.value(QStringLiteral("direction")).toString(QStringLiteral("both"));
    const bool includeFrom = direction == QLatin1String("from") || direction == QLatin1String("both");
    const bool includeTo = direction == QLatin1String("to") || direction == QLatin1String("both");
    if (!includeFrom && !includeTo)
        return queryError(CommandError::kInvalidArguments, QStringLiteral("direction must be 'to', 'from', or 'both'"));

    uint32_t roleMask = 0;
    if (args.contains(QStringLiteral("roles"))) {
        QString roleError;
        if (!parseRoleMask(args.value(QStringLiteral("roles")).toArray(), roleMask, roleError))
            return queryError(CommandError::kInvalidArguments, roleError);
    }

    struct RefRow
    {
        bool incoming = false;
        ObjectReference ref;
        QString role;
        QString sourcePath;
        QString targetPath;
    };

    std::vector<RefRow> rows;
    const auto appendRef = [&](bool incoming, const ObjectReference& ref) {
        if (!matchesRole(roleMask, ref.role))
            return;
        RefRow row;
        row.incoming = incoming;
        row.ref = ref;
        row.role = QString::fromLatin1(refRoleName(ref.role));
        row.sourcePath = registry.path(ref.source);
        row.targetPath = registry.path(ref.target);
        rows.push_back(std::move(row));
    };

    if (includeFrom) {
        if (entry->kind == ObjectKind::Item) {
            for (const ObjectReference& ref : registry.referencesFrom(entry->guid))
                appendRef(false, ref);
        } else if (!entry->owner.isNull()) {
            for (const ObjectReference& ref : registry.referencesFrom(entry->owner)) {
                if (ref.sourceObject == entry->guid)
                    appendRef(false, ref);
            }
        }
    }
    if (includeTo) {
        for (const ObjectReference& ref : registry.referencesTo(entry->guid))
            appendRef(true, ref);
    }

    const size_t total = rows.size();
    const size_t prefixEnd = std::min<size_t>(total, static_cast<size_t>(page.skip) + static_cast<size_t>(page.take));
    auto comparator = [](const RefRow& a, const RefRow& b) {
        if (a.incoming != b.incoming) return !a.incoming;
        if (a.role != b.role) return a.role < b.role;
        if (a.sourcePath != b.sourcePath) return a.sourcePath < b.sourcePath;
        if (a.ref.source != b.ref.source) return a.ref.source < b.ref.source;
        if (a.ref.sourceObject != b.ref.sourceObject) return a.ref.sourceObject < b.ref.sourceObject;
        if (a.targetPath != b.targetPath) return a.targetPath < b.targetPath;
        return a.ref.target < b.ref.target;
    };
    if (prefixEnd < total)
        std::partial_sort(rows.begin(), rows.begin() + static_cast<ptrdiff_t>(prefixEnd), rows.end(), comparator);
    else
        std::sort(rows.begin(), rows.end(), comparator);

    QJsonArray window;
    for (size_t i = static_cast<size_t>(page.skip); i < prefixEnd; ++i) {
        const RefRow& row = rows[i];
        QJsonObject obj;
        obj.insert(QStringLiteral("direction"), row.incoming ? QStringLiteral("to") : QStringLiteral("from"));
        obj.insert(QStringLiteral("role"), row.role);
        obj.insert(QStringLiteral("referrer_id"), guidString(row.ref.source));
        if (const ProjectItem* sourceItem = registry.item(row.ref.source))
            obj.insert(QStringLiteral("referrer"), objectIdentity(&project, sourceItem));
        if (!row.ref.sourceObject.isNull())
            obj.insert(QStringLiteral("referrer_object_id"), guidString(row.ref.sourceObject));
        obj.insert(QStringLiteral("referent_id"), guidString(row.ref.target));
        if (const ProjectItem* targetItem = registry.item(row.ref.target))
            obj.insert(QStringLiteral("referent"), objectIdentity(&project, targetItem));
        window.append(obj);
    }

    return {true, pageResult(window, page, static_cast<qsizetype>(total), revision), {}, {}};
}

}
