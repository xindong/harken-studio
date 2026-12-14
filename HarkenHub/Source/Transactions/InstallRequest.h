#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>

namespace harken::hub {

struct InstallPreparation
{
    bool ok = false;
    QString error;
    QString transactionId;
    QString version;
    QString buildId;
    QString packageSha256;
    QString manifestSha256;
    bool standalonePackage = false;
};

class InstallRequest
{
public:
    static QString manifestPathForPackage(const QString& packagePath);
    static InstallPreparation prepare(const QString& packagePath,
                                      const QString& manifestEnvelopePath,
                                      const QByteArray& manifestPublicKey,
                                      const QDateTime& now,
                                      bool allowExpired = false);
    static InstallPreparation prepareStandalone(const QString& packagePath);
};

}
