#pragma once
#include "CurveSemantics.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QUuid>

#include <cstdint>
#include <optional>
#include <vector>

namespace harken::studio {

struct ProjectItem;
struct VSelection;

enum class TransitionExitAt : uint8_t
{
    Immediate = 0,
    NextBeat,
    NextMeasure,
    ExitPoint
};

enum class TransitionEnterAt : uint8_t
{
    EntryPoint = 0,
    SamePosition
};

enum class TransitionWhenLate : uint8_t
{
    Postpone = 0,
    StayOnTime
};

struct TransitionEndpoint
{
    enum class Kind : uint8_t { Any = 0, None, Child };

    Kind kind = Kind::Any;
    QUuid child;

    static TransitionEndpoint any() { return {}; }
    static TransitionEndpoint none() { return {Kind::None, {}}; }
    static TransitionEndpoint of(const QUuid& guid) { return {Kind::Child, guid}; }

    bool isAny() const { return kind == Kind::Any; }
    bool isNone() const { return kind == Kind::None; }
    bool isChild() const { return kind == Kind::Child; }
    void remap(const QHash<QUuid, QUuid>& guids) { child = guids.value(child, child); }

    QString toString() const;
    static std::optional<TransitionEndpoint> fromString(const QString& text);

    bool operator==(const TransitionEndpoint&) const = default;
};

struct TransitionEndpoints
{
    TransitionEndpoint source;
    TransitionEndpoint target;

    bool operator==(const TransitionEndpoints&) const = default;
};

struct TransitionFadeDef
{
    float durationSeconds = 0.0f;
    float offsetSeconds = 0.0f;
    QVector<CurvePointDef> curve{{0.0f, 0.0f}, {1.0f, 1.0f}};
    QVector<CurveHandlePairDef> handles{{0.45f, 0.0f, 0.55f, 1.0f}};

    bool operator==(const TransitionFadeDef& other) const;
};

struct TransitionRuleDef : TransitionEndpoints
{
    std::optional<TransitionExitAt> exitAt;
    TransitionEnterAt enterAt = TransitionEnterAt::EntryPoint;
    TransitionFadeDef fadeOut;
    TransitionFadeDef fadeIn;
    bool postExit = true;
    bool preEntry = true;
    TransitionWhenLate whenLate = TransitionWhenLate::Postpone;

    bool isDefault() const { return source.isAny() && target.isAny(); }
    const TransitionEndpoints& endpoints() const { return *this; }
    bool operator==(const TransitionRuleDef&) const = default;
};

enum class TransitionError : uint8_t
{
    None = 0,
    InvalidJson,
    InvalidFade,
    EmptyIdentity,
    MissingDefault,
    MultipleDefaults,
    DuplicateEndpoints,
    SilentEndpoints,
    DefaultEndpoints,
    RuleNotFound,
    DefaultRuleRemoval,
    LockedField
};

struct TransitionValidation
{
    TransitionError error = TransitionError::None;
    QString message;
    int index = -1;

    bool ok() const { return error == TransitionError::None; }
    explicit operator bool() const { return ok(); }

    static TransitionValidation success();
    static TransitionValidation failure(TransitionError error,
                                        const QString& message,
                                        int index = -1);
};

struct TransitionTableDef
{
    std::vector<TransitionRuleDef> rules;

    QJsonObject toJson() const;
    static std::optional<TransitionTableDef> fromJson(
        const QJsonObject& json, QString* error = nullptr);

    int indexOf(const TransitionEndpoints& endpoints) const;
    TransitionValidation validate() const;
    TransitionValidation replaceRules(std::vector<TransitionRuleDef> replacement);
    TransitionValidation addRule(const TransitionRuleDef& rule);
    TransitionValidation updateRule(int index, const TransitionRuleDef& rule);
    TransitionValidation removeRule(int index);

    bool operator==(const TransitionTableDef&) const = default;
};

TransitionFadeDef canonicalTransitionFade(float durationSeconds = 0.0f);
TransitionRuleDef canonicalTransitionRule();
TransitionTableDef canonicalTransitionTable();

enum class TransitionFieldState : uint8_t
{
    Editable = 0,
    Locked,
    Unused
};

enum class TransitionFieldReason : uint8_t
{
    None = 0,
    Queue,
    Part,
    SourceNone,
    TargetNone,
    ExitImmediate
};

template <typename Value>
struct TransitionField
{
    Value value{};
    TransitionFieldState state = TransitionFieldState::Editable;
    TransitionFieldReason reason = TransitionFieldReason::None;

    bool editable() const { return state == TransitionFieldState::Editable; }
    bool used() const { return state != TransitionFieldState::Unused; }
};

struct EffectiveTransitionRule
{
    TransitionField<TransitionExitAt> exitAt;
    TransitionField<TransitionEnterAt> enterAt;
    TransitionField<TransitionFadeDef> fadeOut;
    TransitionField<TransitionFadeDef> fadeIn;
    TransitionField<bool> postExit;
    TransitionField<bool> preEntry;
    TransitionField<TransitionWhenLate> whenLate;
};

namespace TransitionSemantics {

bool applies(const ProjectItem& item);
bool applies(const VSelection& selection);
TransitionExitAt defaultExitAt(const VSelection& selection);
EffectiveTransitionRule effectiveRule(const VSelection& selection, const TransitionRuleDef& rule);
QJsonArray effectiveJson(const VSelection& selection);
TransitionValidation validateEdit(const VSelection& selection, const TransitionTableDef& replacement);
bool isEndpointCandidate(const ProjectItem& container,
                         const ProjectItem& candidate);
std::vector<int> rulesForDisplay(const TransitionTableDef& table);
std::optional<TransitionEndpoints> unusedEndpoints(const ProjectItem& container,
                                                   const TransitionTableDef& table);

}
}
