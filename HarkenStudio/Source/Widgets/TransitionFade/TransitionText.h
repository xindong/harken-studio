#pragma once

#include "Core/TransitionSemantics.h"

#include <QString>

namespace harken::studio {

enum class TransitionFieldId : uint8_t
{
    ExitAt = 0,
    EnterAt,
    PostExit,
    PreEntry,
    FadeOut,
    FadeIn,
    WhenLate
};

namespace TransitionText {

QString name(TransitionExitAt value);
QString name(TransitionEnterAt value);
QString name(TransitionWhenLate value);
QString description(TransitionExitAt value);
QString description(TransitionEnterAt value);
QString description(TransitionWhenLate value);
QString description(TransitionFieldId field);
QString reason(TransitionFieldId field, TransitionFieldReason reason);
QString endpoint(const TransitionEndpoint& endpoint);
QString endpointDescription(const TransitionEndpoint& endpoint, bool source);
QString endpointError(TransitionError error);
QString seconds(double value);
QString fadeSummary(const TransitionFadeDef& fade);

}
}
