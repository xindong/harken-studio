#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>

namespace harken::studio {

// Rewrites a complete generation 10 project, keyed by relative path, as generation 11.
void migrateToProjectSchema11(const QString& projectFile, QMap<QString, QJsonObject>& documents);

}
