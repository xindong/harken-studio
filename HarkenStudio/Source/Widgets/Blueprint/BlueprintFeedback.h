#pragma once

#include <QLabel>
#include <QPoint>
#include <QString>

#include <optional>

namespace harken::studio {

struct SignalPathConnectPlan;

// What the plan would do, told from the end its line was pulled from.
QString connectResultText(const SignalPathConnectPlan& plan, bool fromInput, bool addsSend);

// `inputs` tells whether the objects that lead to an input port are listed, for ports that can switch it.
QString portToolTip(bool input, std::optional<Qt::CheckState> inputs = {});

// Says next to the pointer what releasing the mouse would do.
class ConnectHint final : public QLabel
{
public:
    explicit ConnectHint(QWidget* viewport);

    void setMessage(const QString& message) { message_ = message; }
    void follow(const QPoint& pointer);
    void dismiss();

private:
    QString message_;
};

}
