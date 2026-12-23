#include "TransitionSemantics.h"

#include "Components/VSelection.h"
#include "ProjectTypes.h"
#include "PlaybackReferenceValidation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace harken::studio {
namespace {

bool equalPoint(const CurvePointDef& left, const CurvePointDef& right)
{
    return left.x == right.x && left.value == right.value;
}

bool equalHandle(const CurveHandlePairDef& left,
                 const CurveHandlePairDef& right)
{
    return left.h1x == right.h1x && left.h1y == right.h1y
        && left.h2x == right.h2x && left.h2y == right.h2y;
}

bool equalCurve(const QVector<CurvePointDef>& left,
                const QVector<CurvePointDef>& right)
{
    if (left.size() != right.size()) return false;
    for (qsizetype i = 0; i < left.size(); ++i)
        if (!equalPoint(left[i], right[i])) return false;
    return true;
}

bool equalHandles(const QVector<CurveHandlePairDef>& left,
                  const QVector<CurveHandlePairDef>& right)
{
    if (left.size() != right.size()) return false;
    for (qsizetype i = 0; i < left.size(); ++i)
        if (!equalHandle(left[i], right[i])) return false;
    return true;
}

template <typename Value>
struct Named
{
    Value value;
    const char* name;
};

constexpr std::array kExitAt{
    Named{TransitionExitAt::Immediate, "Immediate"},
    Named{TransitionExitAt::NextBeat, "NextBeat"},
    Named{TransitionExitAt::NextMeasure, "NextMeasure"},
    Named{TransitionExitAt::ExitPoint, "ExitPoint"}};
constexpr std::array kEnterAt{
    Named{TransitionEnterAt::EntryPoint, "EntryPoint"},
    Named{TransitionEnterAt::SamePosition, "SamePosition"}};
constexpr std::array kWhenLate{
    Named{TransitionWhenLate::Postpone, "Postpone"},
    Named{TransitionWhenLate::StayOnTime, "StayOnTime"}};

template <typename Value, size_t Size>
QString nameOf(const std::array<Named<Value>, Size>& names, Value value)
{
    const auto found = std::find_if(names.begin(), names.end(),
        [value](const auto& entry) { return entry.value == value; });
    return QString::fromLatin1(found->name);
}

template <typename Value, size_t Size>
bool parseName(const std::array<Named<Value>, Size>& names, const QJsonValue& json, Value* value)
{
    const auto found = std::find_if(names.begin(), names.end(), [text = json.toString()](const auto& entry) {
        return text == QLatin1StringView(entry.name);
    });
    if (found == names.end()) return false;
    *value = found->value;
    return true;
}

QJsonArray pointsToJson(const QVector<CurvePointDef>& points)
{
    QJsonArray json;
    for (const CurvePointDef& point : points)
        json.append(QJsonObject{{QStringLiteral("x"), point.x},
                                {QStringLiteral("value"), point.value}});
    return json;
}

QJsonArray handlesToJson(const QVector<CurveHandlePairDef>& handles)
{
    QJsonArray json;
    for (const CurveHandlePairDef& handle : handles) {
        json.append(QJsonObject{{QStringLiteral("h1x"), handle.h1x},
                                {QStringLiteral("h1y"), handle.h1y},
                                {QStringLiteral("h2x"), handle.h2x},
                                {QStringLiteral("h2y"), handle.h2y}});
    }
    return json;
}

bool finiteNumber(const QJsonValue& value, float* out)
{
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number)
        || number < -std::numeric_limits<float>::max()
        || number > std::numeric_limits<float>::max())
        return false;
    *out = static_cast<float>(number);
    return true;
}

void normalizeFade(TransitionFadeDef* fade)
{
    if (!fade) return;
    if (fade->curve.isEmpty()) {
        const float offset = fade->offsetSeconds;
        *fade = canonicalTransitionFade(fade->durationSeconds);
        fade->offsetSeconds = offset;
        return;
    }
    for (CurvePointDef& point : fade->curve)
        point.x = std::clamp(point.x, 0.0f, 1.0f);
    curveNormalize(0.0f, 1.0f, fade->curve, fade->handles);
}

QJsonObject fadeToJson(const TransitionFadeDef& fade)
{
    return QJsonObject{
        {QStringLiteral("durationSeconds"), fade.durationSeconds},
        {QStringLiteral("offsetSeconds"), fade.offsetSeconds},
        {QStringLiteral("curve"), pointsToJson(fade.curve)},
        {QStringLiteral("handles"), handlesToJson(fade.handles)}
    };
}

std::optional<TransitionFadeDef> fadeFromJson(const QJsonValue& value)
{
    if (!value.isObject()) return std::nullopt;
    const QJsonObject json = value.toObject();
    TransitionFadeDef fade;
    fade.curve.clear();
    fade.handles.clear();
    if (!finiteNumber(json.value(QStringLiteral("durationSeconds")),
                      &fade.durationSeconds)
        || fade.durationSeconds < 0.0f
        || !finiteNumber(json.value(QStringLiteral("offsetSeconds")), &fade.offsetSeconds)
        || !json.value(QStringLiteral("curve")).isArray()
        || !json.value(QStringLiteral("handles")).isArray())
        return std::nullopt;
    const QJsonArray points = json.value(QStringLiteral("curve")).toArray();
    const QJsonArray handles = json.value(QStringLiteral("handles")).toArray();
    if (points.size() > kCurveMaxPoints) return std::nullopt;
    for (const QJsonValue& pointValue : points) {
        if (!pointValue.isObject()) return std::nullopt;
        const QJsonObject pointJson = pointValue.toObject();
        CurvePointDef point;
        if (!finiteNumber(pointJson.value(QStringLiteral("x")), &point.x)
            || !finiteNumber(pointJson.value(QStringLiteral("value")),
                             &point.value))
            return std::nullopt;
        fade.curve.push_back(point);
    }
    for (const QJsonValue& handleValue : handles) {
        if (!handleValue.isObject()) return std::nullopt;
        const QJsonObject handleJson = handleValue.toObject();
        CurveHandlePairDef handle;
        if (!finiteNumber(handleJson.value(QStringLiteral("h1x")), &handle.h1x)
            || !finiteNumber(handleJson.value(QStringLiteral("h1y")), &handle.h1y)
            || !finiteNumber(handleJson.value(QStringLiteral("h2x")), &handle.h2x)
            || !finiteNumber(handleJson.value(QStringLiteral("h2y")), &handle.h2y))
            return std::nullopt;
        fade.handles.push_back(handle);
    }
    normalizeFade(&fade);
    return fade;
}

TransitionValidation validateFade(const TransitionFadeDef& fade, int index)
{
    if (!std::isfinite(fade.durationSeconds) || fade.durationSeconds < 0.0f
        || !std::isfinite(fade.offsetSeconds) || fade.curve.size() > kCurveMaxPoints)
        return TransitionValidation::failure(
            TransitionError::InvalidFade,
            QStringLiteral("Transition fade is invalid"), index);
    TransitionFadeDef normalized = fade;
    for (const CurvePointDef& point : normalized.curve)
        if (!std::isfinite(point.x) || !std::isfinite(point.value))
            return TransitionValidation::failure(
                TransitionError::InvalidFade,
                QStringLiteral("Transition fade contains a non-finite point"), index);
    for (const CurveHandlePairDef& handle : normalized.handles)
        if (!std::isfinite(handle.h1x) || !std::isfinite(handle.h1y)
            || !std::isfinite(handle.h2x) || !std::isfinite(handle.h2y))
            return TransitionValidation::failure(
                TransitionError::InvalidFade,
                QStringLiteral("Transition fade contains a non-finite handle"), index);
    normalizeFade(&normalized);
    if (!(normalized == fade))
        return TransitionValidation::failure(
            TransitionError::InvalidFade,
            QStringLiteral("Transition fade is not normalized"), index);
    return TransitionValidation::success();
}

QJsonObject ruleToJson(const TransitionRuleDef& rule)
{
    QJsonObject json{
        {QStringLiteral("source"), rule.source.toString()},
        {QStringLiteral("target"), rule.target.toString()},
        {QStringLiteral("enterAt"), nameOf(kEnterAt, rule.enterAt)},
        {QStringLiteral("fadeOut"), fadeToJson(rule.fadeOut)},
        {QStringLiteral("fadeIn"), fadeToJson(rule.fadeIn)},
        {QStringLiteral("postExit"), rule.postExit},
        {QStringLiteral("preEntry"), rule.preEntry},
        {QStringLiteral("whenLate"), nameOf(kWhenLate, rule.whenLate)}
    };
    if (rule.exitAt) json.insert(QStringLiteral("exitAt"), nameOf(kExitAt, *rule.exitAt));
    return json;
}

std::optional<TransitionRuleDef> ruleFromJson(const QJsonValue& value)
{
    if (!value.isObject()) return std::nullopt;
    const QJsonObject json = value.toObject();
    TransitionRuleDef rule;
    const auto fadeOut = fadeFromJson(json.value(QStringLiteral("fadeOut")));
    const auto fadeIn = fadeFromJson(json.value(QStringLiteral("fadeIn")));
    const QJsonValue postExit = json.value(QStringLiteral("postExit"));
    const QJsonValue preEntry = json.value(QStringLiteral("preEntry"));
    const auto source = TransitionEndpoint::fromString(json.value(QStringLiteral("source")).toString());
    const auto target = TransitionEndpoint::fromString(json.value(QStringLiteral("target")).toString());
    if (!source || !target
        || !parseName(kEnterAt, json.value(QStringLiteral("enterAt")), &rule.enterAt)
        || !parseName(kWhenLate, json.value(QStringLiteral("whenLate")), &rule.whenLate)
        || !fadeOut || !fadeIn || !postExit.isBool() || !preEntry.isBool())
        return std::nullopt;
    if (json.contains(QStringLiteral("exitAt"))) {
        TransitionExitAt exitAt;
        if (!parseName(kExitAt, json.value(QStringLiteral("exitAt")), &exitAt)) return std::nullopt;
        rule.exitAt = exitAt;
    }
    rule.source = *source;
    rule.target = *target;
    rule.fadeOut = *fadeOut;
    rule.fadeIn = *fadeIn;
    rule.postExit = postExit.toBool();
    rule.preEntry = preEntry.toBool();
    return rule;
}

template <typename Value>
void fix(TransitionField<Value>& field, TransitionFieldState state, TransitionFieldReason reason, Value value)
{
    field = {std::move(value), state, reason};
}

}

QString TransitionEndpoint::toString() const
{
    switch (kind) {
    case Kind::Any: return QStringLiteral("Any");
    case Kind::None: return QStringLiteral("None");
    case Kind::Child: return child.toString(QUuid::WithoutBraces);
    }
    return {};
}

std::optional<TransitionEndpoint> TransitionEndpoint::fromString(const QString& text)
{
    if (text == QStringLiteral("Any")) return any();
    if (text == QStringLiteral("None")) return none();
    const QUuid guid(text);
    return guid.isNull() ? std::nullopt : std::optional(of(guid));
}

bool TransitionFadeDef::operator==(const TransitionFadeDef& other) const
{
    return durationSeconds == other.durationSeconds
        && offsetSeconds == other.offsetSeconds
        && equalCurve(curve, other.curve)
        && equalHandles(handles, other.handles);
}

TransitionValidation TransitionValidation::success()
{
    return {};
}

TransitionValidation TransitionValidation::failure(TransitionError error,
                                                   const QString& message,
                                                   int index)
{
    return {error, message, index};
}

TransitionFadeDef canonicalTransitionFade(float durationSeconds)
{
    TransitionFadeDef fade;
    fade.durationSeconds = durationSeconds;
    fade.curve = {{0.0f, 0.0f}, {1.0f, 1.0f}};
    fade.handles = {{0.45f, 0.0f, 0.55f, 1.0f}};
    return fade;
}

TransitionRuleDef canonicalTransitionRule()
{
    TransitionRuleDef rule;
    rule.fadeOut = canonicalTransitionFade();
    rule.fadeIn = canonicalTransitionFade();
    return rule;
}

TransitionTableDef canonicalTransitionTable()
{
    return {{canonicalTransitionRule()}};
}

QJsonObject TransitionTableDef::toJson() const
{
    QJsonArray jsonRules;
    for (const TransitionRuleDef& rule : rules) jsonRules.append(ruleToJson(rule));
    return QJsonObject{{QStringLiteral("rules"), jsonRules}};
}

std::optional<TransitionTableDef> TransitionTableDef::fromJson(
    const QJsonObject& json, QString* error)
{
    if (!json.value(QStringLiteral("rules")).isArray()) {
        if (error) *error = QStringLiteral("Transition table rules must be an array");
        return std::nullopt;
    }
    TransitionTableDef table;
    const QJsonArray rules = json.value(QStringLiteral("rules")).toArray();
    table.rules.reserve(rules.size());
    for (qsizetype i = 0; i < rules.size(); ++i) {
        auto rule = ruleFromJson(rules[i]);
        if (!rule) {
            if (error) *error = QStringLiteral("Transition rule %1 is invalid").arg(i);
            return std::nullopt;
        }
        table.rules.push_back(std::move(*rule));
    }
    const TransitionValidation validation = table.validate();
    if (!validation) {
        if (error) *error = validation.message;
        return std::nullopt;
    }
    return table;
}

int TransitionTableDef::indexOf(const TransitionEndpoints& endpoints) const
{
    const auto found = std::find_if(rules.begin(), rules.end(),
        [&](const TransitionRuleDef& rule) { return rule.endpoints() == endpoints; });
    return found == rules.end() ? -1 : static_cast<int>(found - rules.begin());
}

TransitionValidation TransitionTableDef::validate() const
{
    int defaults = 0;
    for (size_t i = 0; i < rules.size(); ++i) {
        const TransitionRuleDef& rule = rules[i];
        for (const auto* endpoint : {&rule.source, &rule.target})
            if (endpoint->isChild() && endpoint->child.isNull())
                return TransitionValidation::failure(
                    TransitionError::EmptyIdentity,
                    QStringLiteral("Transition endpoint identity is empty"),
                    static_cast<int>(i));
        if (rule.source.isNone() && rule.target.isNone())
            return TransitionValidation::failure(
                TransitionError::SilentEndpoints,
                QStringLiteral("A transition from None to None does not exist"),
                static_cast<int>(i));
        if (rule.isDefault()) ++defaults;
        const TransitionFadeDef* fades[] = {&rule.fadeOut, &rule.fadeIn};
        for (const TransitionFadeDef* fade : fades) {
            const TransitionValidation validation = validateFade(
                *fade, static_cast<int>(i));
            if (!validation) return validation;
        }
        for (size_t previous = 0; previous < i; ++previous)
            if (rules[previous].endpoints() == rule.endpoints())
                return TransitionValidation::failure(
                    TransitionError::DuplicateEndpoints,
                    QStringLiteral("Transition endpoint combination is duplicated"),
                    static_cast<int>(i));
    }
    if (defaults == 0)
        return TransitionValidation::failure(
            TransitionError::MissingDefault,
            QStringLiteral("Transition table has no default rule"));
    if (defaults != 1)
        return TransitionValidation::failure(
            TransitionError::MultipleDefaults,
            QStringLiteral("Transition table has multiple default rules"));
    return TransitionValidation::success();
}

TransitionValidation TransitionTableDef::replaceRules(
    std::vector<TransitionRuleDef> replacement)
{
    TransitionTableDef candidate{std::move(replacement)};
    const TransitionValidation validation = candidate.validate();
    if (validation) rules = std::move(candidate.rules);
    return validation;
}

TransitionValidation TransitionTableDef::addRule(const TransitionRuleDef& rule)
{
    std::vector<TransitionRuleDef> candidate = rules;
    candidate.push_back(rule);
    return replaceRules(std::move(candidate));
}

TransitionValidation TransitionTableDef::updateRule(
    int index, const TransitionRuleDef& rule)
{
    if (index < 0 || index >= static_cast<int>(rules.size()))
        return TransitionValidation::failure(
            TransitionError::RuleNotFound,
            QStringLiteral("Transition rule does not exist"), index);
    if (rules[index].isDefault() && !rule.isDefault())
        return TransitionValidation::failure(
            TransitionError::DefaultEndpoints,
            QStringLiteral("Default transition endpoints cannot be changed"), index);
    std::vector<TransitionRuleDef> candidate = rules;
    candidate[index] = rule;
    return replaceRules(std::move(candidate));
}

TransitionValidation TransitionTableDef::removeRule(int index)
{
    if (index < 0 || index >= static_cast<int>(rules.size()))
        return TransitionValidation::failure(
            TransitionError::RuleNotFound,
            QStringLiteral("Transition rule does not exist"), index);
    if (rules[index].isDefault())
        return TransitionValidation::failure(
            TransitionError::DefaultRuleRemoval,
            QStringLiteral("Default transition rule cannot be removed"), index);
    std::vector<TransitionRuleDef> candidate = rules;
    candidate.erase(candidate.begin() + index);
    return replaceRules(std::move(candidate));
}

namespace TransitionSemantics {

bool applies(const VSelection& selection)
{
    return selection.isQueue() || selection.isMatchLive();
}

bool applies(const ProjectItem& item)
{
    const auto* selection = item.comp<VSelection>();
    return selection && applies(*selection);
}

TransitionExitAt defaultExitAt(const VSelection& selection)
{
    return selection.isPart() ? TransitionExitAt::NextBeat : TransitionExitAt::ExitPoint;
}

EffectiveTransitionRule effectiveRule(const VSelection& selection, const TransitionRuleDef& rule)
{
    using State = TransitionFieldState;
    using Reason = TransitionFieldReason;
    const TransitionRuleDef base = canonicalTransitionRule();
    const bool fromNone = rule.source.isNone();
    const bool toNone = rule.target.isNone();

    EffectiveTransitionRule effective;
    effective.exitAt.value = rule.exitAt.value_or(defaultExitAt(selection));
    effective.enterAt.value = rule.enterAt;
    effective.fadeOut.value = rule.fadeOut;
    effective.fadeIn.value = rule.fadeIn;
    effective.postExit.value = rule.postExit;
    effective.preEntry.value = rule.preEntry;
    effective.whenLate.value = rule.whenLate;

    if (selection.isPart()) {
        fix(effective.enterAt, State::Locked, Reason::Part, TransitionEnterAt::SamePosition);
    } else if (selection.isQueue()) {
        fix(effective.exitAt, State::Locked, Reason::Queue, TransitionExitAt::ExitPoint);
        fix(effective.enterAt, State::Locked, Reason::Queue, TransitionEnterAt::EntryPoint);
    }
    if (fromNone) {
        fix(effective.fadeOut, State::Unused, Reason::SourceNone, base.fadeOut);
        fix(effective.postExit, State::Unused, Reason::SourceNone, base.postExit);
        if (!selection.isPart()) {
            fix(effective.exitAt, State::Locked, Reason::SourceNone, TransitionExitAt::Immediate);
            fix(effective.enterAt, State::Locked, Reason::SourceNone, TransitionEnterAt::EntryPoint);
        }
    }
    if (toNone) {
        fix(effective.enterAt, State::Unused, Reason::TargetNone, base.enterAt);
        fix(effective.fadeIn, State::Unused, Reason::TargetNone, base.fadeIn);
        fix(effective.preEntry, State::Unused, Reason::TargetNone, base.preEntry);
        fix(effective.whenLate, State::Unused, Reason::TargetNone, base.whenLate);
    } else if (effective.exitAt.value == TransitionExitAt::Immediate) {
        fix(effective.whenLate, State::Unused,
            effective.exitAt.editable() ? Reason::ExitImmediate : effective.exitAt.reason, base.whenLate);
    }
    return effective;
}

QJsonArray effectiveJson(const VSelection& selection)
{
    QJsonArray rules;
    for (const TransitionRuleDef& rule : selection.transitions.rules) {
        const EffectiveTransitionRule effective = effectiveRule(selection, rule);
        QJsonObject json{{QStringLiteral("source"), rule.source.toString()},
                         {QStringLiteral("target"), rule.target.toString()}};
        QJsonArray locked;
        QJsonArray unused;
        const auto add = [&](const char* name, const auto& field, const QJsonValue& value) {
            const QString key = QString::fromLatin1(name);
            if (field.state == TransitionFieldState::Unused) {
                unused.append(key);
                return;
            }
            json.insert(key, value);
            if (!field.editable()) locked.append(key);
        };
        add("exitAt", effective.exitAt, nameOf(kExitAt, effective.exitAt.value));
        add("enterAt", effective.enterAt, nameOf(kEnterAt, effective.enterAt.value));
        add("fadeOut", effective.fadeOut, fadeToJson(effective.fadeOut.value));
        add("fadeIn", effective.fadeIn, fadeToJson(effective.fadeIn.value));
        add("postExit", effective.postExit, effective.postExit.value);
        add("preEntry", effective.preEntry, effective.preEntry.value);
        add("whenLate", effective.whenLate, nameOf(kWhenLate, effective.whenLate.value));
        json.insert(QStringLiteral("locked"), locked);
        json.insert(QStringLiteral("unused"), unused);
        rules.append(json);
    }
    return rules;
}

TransitionValidation validateEdit(const VSelection& selection, const TransitionTableDef& replacement)
{
    const auto validity = replacement.validate();
    if (!validity) return validity;
    const TransitionTableDef& current = selection.transitions;
    for (size_t index = 0; index < replacement.rules.size(); ++index) {
        const TransitionRuleDef& rule = replacement.rules[index];
        int origin = current.indexOf(rule);
        if (origin < 0 && index < current.rules.size() && replacement.indexOf(current.rules[index]) < 0)
            origin = static_cast<int>(index);
        const TransitionRuleDef before = origin < 0 ? canonicalTransitionRule() : current.rules[origin];
        const EffectiveTransitionRule effective = effectiveRule(selection, rule);
        QString locked;
        const auto check = [&locked](const auto& field, bool same, const char* name) {
            if (locked.isEmpty() && !field.editable() && !same) locked = QString::fromLatin1(name);
        };
        check(effective.exitAt, rule.exitAt == before.exitAt, "exitAt");
        check(effective.enterAt, rule.enterAt == before.enterAt, "enterAt");
        check(effective.fadeOut, rule.fadeOut == before.fadeOut, "fadeOut");
        check(effective.fadeIn, rule.fadeIn == before.fadeIn, "fadeIn");
        check(effective.postExit, rule.postExit == before.postExit, "postExit");
        check(effective.preEntry, rule.preEntry == before.preEntry, "preEntry");
        check(effective.whenLate, rule.whenLate == before.whenLate, "whenLate");
        if (!locked.isEmpty())
            return TransitionValidation::failure(TransitionError::LockedField,
                QStringLiteral("Transition rule %1: %2 is fixed for this Container and these endpoints")
                    .arg(index).arg(locked),
                static_cast<int>(index));
    }
    return TransitionValidation::success();
}

bool isEndpointCandidate(const ProjectItem& container,
                         const ProjectItem& candidate)
{
    return container.type == ProjectItem::Type::Container
        && validateDirectPlaybackTarget(container, candidate.guid(), &candidate);
}

std::vector<int> rulesForDisplay(const TransitionTableDef& table)
{
    std::vector<int> order(table.rules.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int left, int right) {
        const auto rank = [&](int index) {
            const TransitionRuleDef& rule = table.rules[index];
            return std::pair(rule.source.isAny(), rule.target.isAny());
        };
        return rank(left) < rank(right);
    });
    return order;
}

std::optional<TransitionEndpoints> unusedEndpoints(const ProjectItem& container,
                                                   const TransitionTableDef& table)
{
    std::vector<TransitionEndpoint> candidates;
    for (const auto& child : container.children())
        if (child) candidates.push_back(TransitionEndpoint::of(child->guid()));
    candidates.push_back(TransitionEndpoint::none());
    candidates.push_back(TransitionEndpoint::any());
    for (const bool repeated : {false, true})
        for (const auto& source : candidates)
            for (const auto& target : candidates) {
                const TransitionEndpoints endpoints{source, target};
                if ((source == target) == repeated && !(source.isNone() && target.isNone())
                    && table.indexOf(endpoints) < 0)
                    return endpoints;
            }
    return std::nullopt;
}

}
}
