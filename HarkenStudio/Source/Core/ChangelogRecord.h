#pragma once

#include <QString>

namespace harken::studio {

// The latest changelog version this computer has shown, shared by every installed Studio.
namespace ChangelogRecord {

bool isUnseen(const QString& version);
void markSeen(const QString& version);

}

}
