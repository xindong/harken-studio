#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

namespace harken::hub {

struct ExpectedPackage
{
    QString buildId;
    QString semanticVersion;
    QString sha256Hex;
    qint64 sizeBytes = -1;
};

struct PackageVerifyResult
{
    bool ok = false;
    QString error;
    QString buildId;
    QString semanticVersion;
    QString channel;
    QString sha256Hex;
    qint64 sizeBytes = 0;
    QStringList metadataEntries;
    QHash<QString, QString> fileSha256ByPath;
};

class PackageVerifier
{
public:
    static bool checkHostPlatform(const QString& archivePath, QString* error);
    static PackageVerifyResult verify(const QString& archivePath,
                                      const ExpectedPackage& expected);
    static PackageVerifyResult verifyStandalone(const QString& archivePath);
};

}
