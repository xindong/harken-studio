#pragma once

#include <QSpinBox>

#include <cstdint>

class QToolButton;

namespace harken::studio {

class CountSpinBox final : public QSpinBox
{
    Q_OBJECT

public:
    explicit CountSpinBox(QWidget* parent = nullptr);

    void setCount(uint32_t count);
    void discardEdit();
    void stepBy(int steps) override;
    QSize minimumSizeHint() const override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    QString textFromValue(int value) const override;
    int valueFromText(const QString& text) const override;
    QValidator::State validate(QString& text, int& position) const override;
    void focusInEvent(QFocusEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void refreshSteppers();

    QToolButton* decrease_ = nullptr;
    QToolButton* increase_ = nullptr;
    int stepperExtent_ = 0;
};

}
