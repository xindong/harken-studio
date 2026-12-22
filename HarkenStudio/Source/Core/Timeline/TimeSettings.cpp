#include "TimeSettings.h"

#include "../Components/VTime.h"

#include <cmath>

namespace harken::studio {
namespace {

constexpr double kMicrosecondsPerMinute = 60000000.0;

}

std::optional<TimeSettings> TimeSettings::fromTempo(double tempo, int32_t numerator, int32_t denominator)
{
    if (!std::isfinite(tempo) || tempo < kMinTempo || tempo > kMaxTempo) return std::nullopt;
    const TimeSettings settings{std::llround(kMicrosecondsPerMinute / tempo), numerator, denominator};
    return settings.isValid() ? std::optional(settings) : std::nullopt;
}

bool TimeSettings::isValidDenominator(int32_t denominator)
{
    return denominator > 0 && denominator <= kMaxDenominator && (denominator & (denominator - 1)) == 0;
}

double TimeSettings::tempo() const
{
    return kMicrosecondsPerMinute / static_cast<double>(microsecondsPerQuarter);
}

QString TimeSettings::timeSignature() const
{
    return QStringLiteral("%1/%2").arg(numerator).arg(denominator);
}

SegmentTimeSpec TimeSettings::clock() const
{
    return SegmentTimeSpec::musical(microsecondsPerQuarter, numerator, denominator);
}

bool TimeSettings::isValid() const
{
    return microsecondsPerQuarter >= std::llround(kMicrosecondsPerMinute / kMaxTempo)
        && microsecondsPerQuarter <= std::llround(kMicrosecondsPerMinute / kMinTempo)
        && numerator > 0 && numerator <= kMaxNumerator && isValidDenominator(denominator);
}

QJsonObject TimeSettings::toJson() const
{
    return {
        {QStringLiteral("microsecondsPerQuarter"), static_cast<qint64>(microsecondsPerQuarter)},
        {QStringLiteral("numerator"), numerator},
        {QStringLiteral("denominator"), denominator}
    };
}

std::optional<TimeSettings> TimeSettings::fromJson(const QJsonObject& json)
{
    const auto integer = [&json](const char* key) {
        const QJsonValue value = json.value(QLatin1String(key));
        const double number = value.toDouble();
        return value.isDouble() && number == std::trunc(number) ? value.toInteger() : 0;
    };
    const TimeSettings settings{integer("microsecondsPerQuarter"),
                                static_cast<int32_t>(integer("numerator")),
                                static_cast<int32_t>(integer("denominator"))};
    return json.size() == 3 && settings.isValid() ? std::optional(settings) : std::nullopt;
}

QJsonObject VTime::toJson() const
{
    QJsonObject json{{QStringLiteral("inherit"), inherit}};
    if (local) json.insert(QStringLiteral("local"), local->toJson());
    return json;
}

bool VTime::fromJson(const QJsonObject& json)
{
    if (!json.value(QStringLiteral("inherit")).isBool()) return false;
    std::optional<TimeSettings> parsed;
    if (json.contains(QStringLiteral("local"))) {
        parsed = TimeSettings::fromJson(json.value(QStringLiteral("local")).toObject());
        if (!parsed) return false;
    }
    inherit = json.value(QStringLiteral("inherit")).toBool();
    local = parsed;
    effective = local.value_or(TimeSettings{});
    return true;
}

}
