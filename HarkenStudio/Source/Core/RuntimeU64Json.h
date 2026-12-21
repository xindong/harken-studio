#pragma once

#include <QJsonValue>

#include <cstdint>

namespace harken::studio {

bool parseRuntimeU64DecimalStringV1(const QJsonValue& value,
                                    uint64_t* result) noexcept;
QJsonValue formatRuntimeU64DecimalStringV1(uint64_t value);

QJsonValue exactUint64Json(uint64_t value);
bool parseExactPositiveUint64(const QJsonValue& value, uint64_t& parsed) noexcept;

}
