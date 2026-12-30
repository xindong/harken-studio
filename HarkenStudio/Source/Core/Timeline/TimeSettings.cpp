#include "TimeSettings.h"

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
    return {base, microsecondsPerQuarter, numerator, denominator};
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
        {QStringLiteral("denominator"), denominator},
        {QStringLiteral("base"), timeBaseName(base)}
    };
}

std::optional<TimeSettings> TimeSettings::fromJson(const QJsonObject& json)
{
    const auto integer = [&json](const char* key) {
        const QJsonValue value = json.value(QLatin1String(key));
        const double number = value.toDouble();
        return value.isDouble() && number == std::trunc(number) ? value.toInteger() : 0;
    };
    const auto base = timeBaseNamed(json.value(QStringLiteral("base")).toString());
    const TimeSettings settings{integer("microsecondsPerQuarter"),
                                static_cast<int32_t>(integer("numerator")),
                                static_cast<int32_t>(integer("denominator")),
                                base.value_or(TimeBase::Absolute)};
    return json.size() == 4 && base && settings.isValid() ? std::optional(settings) : std::nullopt;
}

QJsonObject TimeSettings::toPropertyJson() const
{
    return {
        {QStringLiteral("tempo"), tempo()},
        {QStringLiteral("timeSignature"), timeSignature()},
        {QStringLiteral("base"), timeBaseName(base)}
    };
}

QString timeBaseName(TimeBase base)
{
    return base == TimeBase::Musical ? QStringLiteral("Musical") : QStringLiteral("Absolute");
}

std::optional<TimeBase> timeBaseNamed(const QString& name)
{
    for (const TimeBase base : {TimeBase::Absolute, TimeBase::Musical})
        if (timeBaseName(base) == name) return base;
    return std::nullopt;
}

}
