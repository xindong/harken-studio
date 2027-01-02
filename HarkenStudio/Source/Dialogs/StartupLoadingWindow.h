#pragma once

#include "Core/StartupProgress.h"

#include <QWidget>

#include <memory>

class QLabel;
class QProgressBar;
class QToolButton;

namespace harken::studio {

class ProjectUpgradePage;
class StartupRenderer;

class StartupLoadingWindow : public QWidget
{
    Q_OBJECT

public:
    explicit StartupLoadingWindow(QWidget* parent = nullptr);
    ~StartupLoadingWindow() override;

    void showAfterInitialFrame();
    void setProjectName(const QString& projectName);
    void setPhase(StartupPhase phase, const QString& statusOverride = {});
    void setProgress(int percent, const QString& status, const QString& detail = {});
    // Replaces the progress area; the window keeps its size. Closing the page restarts the progress.
    void showPage(ProjectUpgradePage* page);
    void closePage();
    void setClosable(bool closable);
    void showFailure(const QString& message);
    void showCancelling();
    void dismiss();

    StartupPhase phase() const { return phase_; }
    int progressValue() const;
    bool renderThreadRunning() const;
    quintptr renderThreadId() const;
    bool renderSurfaceOwnedByGuiThread() const;

signals:
    void cancelRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void centerOnScreen();
    void updatePresentationGeometry();

    QWidget* topography_ = nullptr;
    QWidget* content_ = nullptr;
    ProjectUpgradePage* page_ = nullptr;
    QLabel* projectLabel_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QLabel* percentLabel_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QToolButton* closeButton_ = nullptr;
    std::unique_ptr<StartupRenderer> renderer_;
    StartupPhase phase_ = StartupPhase::PreparingApplication;
    int progress_ = 0;
    bool failed_ = false;
    bool cancelling_ = false;
    bool dismissing_ = false;
    bool closable_ = true;
    bool waitingForInitialFrame_ = false;
    bool initialPositionSet_ = false;
};

}
