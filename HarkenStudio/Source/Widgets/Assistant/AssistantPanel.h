
#pragma once

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QHash>
#include <QTimer>
#include <QComboBox>
#include "../../Core/AI/AIStepEvent.h"

namespace harken::studio {

class AIAssistantService;

class AIMessageWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AIMessageWidget(const QString& text, QWidget* parent = nullptr);

    QSize sizeHint() const override;
    int heightForContentWidth(int width) const;

    void applyFont();

private:
    void setupUI(const QString& text);

    QLabel* contentLabel_;
};

class UserMessageWidget : public QWidget
{
    Q_OBJECT
public:
    explicit UserMessageWidget(const QString& text, QWidget* parent = nullptr);

    QSize sizeHint() const override;
    int heightForContentWidth(int width) const;

    void applyFont();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void setupUI(const QString& text);
    void updateBubbleGeometry();

    QFrame* bubbleFrame_ = nullptr;
    QLabel* contentLabel_;
};

class AssistantPanel : public QWidget
{
    Q_OBJECT

public:
    explicit AssistantPanel(QWidget* parent = nullptr);
    ~AssistantPanel() override;

    void addMessage(const QString& text, bool isUser);
    void setAssistantService(AIAssistantService* service);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

public slots:
    void onResponseReady(const QString& requestId, const QString& response);
    void onTurnFailed(const QString& requestId, const QString& code,
                      const QString& message);
    void onConfirmationRequired(const QString& requestId, const QJsonObject& command);
    void onServiceEvent(const AIStepEvent& event);
    void onServiceDiagnostic(const AIServiceDiagnostic& diagnostic);
    void onConversationCleared();
    void onConversationRestored(const QJsonArray& messages);
    void onConversationSessionsChanged(
        const QJsonArray& sessions,
        const QString& activeSessionId);

private slots:
    void onSendClicked();
    void onNewConversationClicked();
    void onConversationSelectionChanged(int index);

private:
    void setupUI();
    void applyFonts();
    void applyAppearance();
    void refreshSendIcon();
    void refreshMessages();
    void relayoutMessages();
    void applyNewConversationButtonStyle();
    void updateInputFrameStyle(bool focused);
    void updateEmptyState();
    void applyEmptyLabelStyle();
    void removeThinkingPlaceholder();
    void onStopClicked();
    void setTurnActive(bool active);
    void renderConfirmationCard(const QString& requestId, const QJsonObject& command);
    void resolveConfirmation(const QString& requestId, bool approved);
    void clearConfirmationCards(const QString& requestId);
    void resetServiceUiState();
    void clearStepStatus(const QString& expectedText);
    void scheduleMessageRelayout();

private:

    QListWidget* chatList_;
    QWidget* emptyState_;
    QLabel* emptyIcon_;
    QLabel* emptyLabel_;
    QFrame* inputFrame_;
    QLineEdit* inputEdit_;
    QPushButton* sendBtn_;
    QPushButton* newConversationBtn_;
    QComboBox* conversationSelector_;
    QLabel* stepStatusLabel_ = nullptr;
    AIAssistantService* aiService_ = nullptr;
    QList<QMetaObject::Connection> serviceConnections_;
    QTimer* statusClearTimer_ = nullptr;
    QString trackedRequestId_;
    bool turnActive_ = false;
    bool batchingMessages_ = false;
    bool relayoutActive_ = false;
    bool failedStepSeen_ = false;
    bool inServiceCall_ = false;
    bool updatingConversationSelector_ = false;
    
    struct MessageData {
        QString text;
        bool isUser;
    };
    QVector<MessageData> messageHistory_;
    QHash<QString, QJsonObject> liveConfirmationCards_;
};

}
