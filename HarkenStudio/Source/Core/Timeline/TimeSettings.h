#pragma once

#include "TimelineTypes.h"

#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <optional>

namespace harken::studio {

struct TimeSettings
{
    static constexpr double kMinTempo = 1.0;
    static constexpr double kMaxTempo = 999.0;
    static constexpr int kMaxNumerator = 32;
    static constexpr int kMaxDenominator = 32;

    int64_t microsecondsPerQuarter = 500000;
    int32_t numerator = 4;
    int32_t denominator = 4;
    TimeBase base = TimeBase::Absolute;

    static std::optional<TimeSettings> fromTempo(double tempo, int32_t numerator, int32_t denominator);
    static bool isValidDenominator(int32_t denominator);

    double tempo() const;
    QString timeSignature() const;
    SegmentTimeSpec clock() const;
    bool isValid() const;

    QJsonObject toJson() const;
    static std::optional<TimeSettings> fromJson(const QJsonObject& json);
    QJsonObject toPropertyJson() const;

    bool operator==(const TimeSettings&) const = default;
};

QString timeBaseName(TimeBase base);
std::optional<TimeBase> timeBaseNamed(const QString& name);

}
