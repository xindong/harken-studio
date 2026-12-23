#include "RuntimeU64Json.h"

#include <QString>

#include <cmath>
#include <limits>

namespace harken::studio {

bool parseRuntimeU64DecimalStringV1(const QJsonValue& value,
                                    uint64_t* result) noexcept
{
    if (!result || !value.isString()) return false;
    const QString text = value.toString();
    if (text.isEmpty() || text.size() > 20) return false;
    if (text.size() > 1 && text.front() == QLatin1Char('0')) return false;

    uint64_t parsed = 0;
    constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
    for (const QChar character : text) {
        if (character < QLatin1Char('0') || character > QLatin1Char('9'))
            return false;
        const uint64_t digit = static_cast<uint64_t>(
            character.unicode() - QLatin1Char('0').unicode());
        if (parsed > (maximum - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    *result = parsed;
    return true;
}

QJsonValue formatRuntimeU64DecimalStringV1(uint64_t value)
{
    return QJsonValue(QString::number(value));
}

QJsonValue exactUint64Json(uint64_t value)
{
    constexpr uint64_t kMaximumExactJsonInteger = (uint64_t{1} << 53) - 1;
    if (value <= kMaximumExactJsonInteger)
        return QJsonValue(static_cast<qint64>(value));
    return QJsonValue(QString::number(value));
}

bool parseExactPositiveUint64(const QJsonValue& value, uint64_t& parsed) noexcept
{
    if (value.isString()) {
        uint64_t id = 0;
        if (!parseRuntimeU64DecimalStringV1(value, &id) || id == 0)
            return false;
        parsed = id;
        return true;
    }

    if (!value.isDouble()) return false;
    constexpr double kMaximumExactJsonInteger = 9007199254740991.0;
    const double number = value.toDouble(0.0);
    if (!std::isfinite(number) || number <= 0.0
        || number > kMaximumExactJsonInteger || std::trunc(number) != number) {
        return false;
    }
    parsed = static_cast<uint64_t>(number);
    return true;
}

}
