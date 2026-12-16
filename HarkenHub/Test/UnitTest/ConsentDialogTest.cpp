#include "Legal/ConsentStore.h"
#include "Legal/LegalDocuments.h"
#include "Settings/HubSettings.h"
#include "UI/ConsentDialog.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>

namespace {

class ConsentDialogTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(dir.isValid());
        qputenv("HARKEN_HUB_USER_ROOT", dir.path().toUtf8());
        qunsetenv("HARKEN_HUB_EULA_FILE");
    }

    void TearDown() override
    {
        qunsetenv("HARKEN_HUB_USER_ROOT");
        qunsetenv("HARKEN_HUB_EULA_FILE");
    }

    QTemporaryDir dir;
};

TEST_F(ConsentDialogTest, BothLanguagesIncludePrivacyAndRenewOldConsent)
{
    for (const QString& language : {QStringLiteral("en"), QStringLiteral("zh_CN")}) {
        ASSERT_TRUE(harken::hub::HubSettings::setLanguagePreference(language));
        QTranslator translator;
        if (language == QStringLiteral("zh_CN")) {
            ASSERT_TRUE(translator.load(QString::fromUtf8(HARKEN_HUB_TRANSLATION_FILE)));
            QCoreApplication::installTranslator(&translator);
        }
        for (const QString& id : {harken::hub::ConsentDialog::hubDocumentId(),
                                  harken::hub::ConsentDialog::studioDocumentId()}) {
            ASSERT_TRUE(harken::hub::ConsentStore::recordConsent(
                id, QStringLiteral("2026-10-28"), QStringLiteral("old-text"),
                QStringLiteral("0.2.4"), QDateTime::currentDateTimeUtc()));
            QStringList shownTexts;
            QTimer::singleShot(0, [&shownTexts]() {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                EXPECT_NE(dialog, nullptr);
                if (!dialog)
                    return;
                const auto texts = dialog->findChildren<QPlainTextEdit*>();
                EXPECT_EQ(texts.size(), 2);
                for (auto* text : texts) {
                    EXPECT_TRUE(text->isReadOnly());
                    shownTexts.append(text->toPlainText());
                }
                dialog->accept();
            });
            ASSERT_TRUE(harken::hub::ConsentDialog::requestConsent(nullptr, id));
            ASSERT_EQ(shownTexts.size(), 2);
            const QStringList documents = harken::hub::LegalDocuments::texts();
            ASSERT_EQ(documents.size(), 2);
            EXPECT_EQ(shownTexts.at(0), QString(documents.at(0)).replace(QChar::Nbsp, QChar::Space));
            EXPECT_EQ(shownTexts.at(1), QString(documents.at(1)).replace(QChar::Nbsp, QChar::Space));
            const QByteArray content = documents.at(0).toUtf8() + "\n\n" + documents.at(1).toUtf8();
            const QString hash = QString::fromLatin1(QCryptographicHash::hash(
                content, QCryptographicHash::Sha256).toHex());
            EXPECT_EQ(hash, language == QStringLiteral("en")
                ? QStringLiteral("0d06f69aeece5086da1cc52f7d83a6ed6f6fee08460ef968f106151cf138cb30")
                : QStringLiteral("bcbec6f751303b40e2895527a800dec203d765a75e6164d90b963327c938520a"));
            EXPECT_TRUE(harken::hub::ConsentStore::hasConsent(
                id, QStringLiteral("2026-12-10"), hash));
            EXPECT_TRUE(harken::hub::ConsentDialog::requestConsent(nullptr, id));
            QFile consent(harken::hub::ConsentStore::filePath());
            ASSERT_TRUE(consent.open(QIODevice::ReadOnly));
            const QByteArray beforeViewing = consent.readAll();
            consent.close();
            QTimer::singleShot(0, [&shownTexts]() {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                EXPECT_NE(dialog, nullptr);
                if (!dialog)
                    return;
                const auto texts = dialog->findChildren<QPlainTextEdit*>();
                EXPECT_EQ(texts.size(), 2);
                if (texts.size() == 2) {
                    for (qsizetype i = 0; i < texts.size(); ++i) {
                        EXPECT_TRUE(texts.at(i)->isReadOnly());
                        EXPECT_EQ(texts.at(i)->toPlainText(), shownTexts.at(i));
                    }
                    auto* agreementScroll = texts.at(0)->verticalScrollBar();
                    auto* privacyScroll = texts.at(1)->verticalScrollBar();
                    EXPECT_GT(agreementScroll->maximum(), 0);
                    EXPECT_GT(privacyScroll->maximum(), 0);
                    agreementScroll->setValue(agreementScroll->maximum());
                    EXPECT_EQ(privacyScroll->value(), 0);
                    privacyScroll->setValue(privacyScroll->maximum());
                    EXPECT_EQ(agreementScroll->value(), agreementScroll->maximum());
                }
                dialog->accept();
            });
            harken::hub::ConsentDialog::showDocuments(nullptr);
            ASSERT_TRUE(consent.open(QIODevice::ReadOnly));
            EXPECT_EQ(consent.readAll(), beforeViewing);
        }
    }
}

TEST_F(ConsentDialogTest, DeclineDoesNotRecordConsent)
{
    ASSERT_TRUE(harken::hub::HubSettings::setLanguagePreference(QStringLiteral("en")));
    QTimer::singleShot(0, []() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        EXPECT_NE(dialog, nullptr);
        if (dialog) dialog->reject();
    });
    EXPECT_FALSE(harken::hub::ConsentDialog::requestConsent(
        nullptr, harken::hub::ConsentDialog::hubDocumentId()));
    EXPECT_FALSE(QFile::exists(harken::hub::ConsentStore::filePath()));
}

TEST_F(ConsentDialogTest, ViewingDocumentsDoesNotCreateConsent)
{
    QTimer::singleShot(0, []() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        EXPECT_NE(dialog, nullptr);
        if (dialog)
            dialog->accept();
    });
    harken::hub::ConsentDialog::showDocuments(nullptr);
    EXPECT_FALSE(QFile::exists(harken::hub::ConsentStore::filePath()));
}

TEST_F(ConsentDialogTest, OverrideDocumentKeepsItsConsentHashAndContent)
{
    const QByteArray content("Custom license agreement\n\nCustom terms.");
    QFile file(dir.filePath(QStringLiteral("eula.txt")));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write(content), content.size());
    file.close();
    qputenv("HARKEN_HUB_EULA_FILE", file.fileName().toUtf8());
    const auto inspect = [&content]() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        EXPECT_NE(dialog, nullptr);
        if (!dialog)
            return;
        const auto texts = dialog->findChildren<QPlainTextEdit*>();
        EXPECT_EQ(texts.size(), 1);
        if (texts.size() == 1) {
            EXPECT_TRUE(texts.first()->isReadOnly());
            EXPECT_EQ(texts.first()->toPlainText(), QString::fromUtf8(content));
        }
        dialog->accept();
    };
    QTimer::singleShot(0, inspect);
    ASSERT_TRUE(harken::hub::ConsentDialog::requestConsent(nullptr, harken::hub::ConsentDialog::hubDocumentId()));
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
    EXPECT_TRUE(harken::hub::ConsentStore::hasConsent(
        harken::hub::ConsentDialog::hubDocumentId(), harken::hub::ConsentDialog::documentVersion(), hash));
    QTimer::singleShot(0, inspect);
    harken::hub::ConsentDialog::showDocuments(nullptr);
}

}
