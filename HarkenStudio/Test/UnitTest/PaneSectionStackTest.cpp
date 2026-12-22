#include "Widgets/Common/PaneSection.h"
#include "Widgets/Common/PaneSectionStack.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QMouseEvent>
#include <QSettings>
#include <QSplitter>

using namespace harken::studio;

namespace {

void dragHandle(QSplitterHandle* handle, int delta)
{
    const QPoint start = handle->mapToGlobal(handle->rect().center());
    const QPoint end = start + QPoint(0, delta);
    const auto send = [handle](QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, handle->mapFromGlobal(pos), pos, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(handle, &event);
    };
    send(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
}

}

TEST(PaneSectionStackTest, CollapsedMiddleKeepsTheOuterSectionsProportionalAndResizable)
{
    const QString group = QStringLiteral("PaneSectionStackTest");
    QSettings().remove(group);
    PaneSectionStack stack(group);
    auto* top = stack.addSection("Top", "top", 300);
    auto* middle = stack.addSection("Middle", "middle", 200);
    auto* bottom = stack.addSection("Bottom", "bottom", 150);
    stack.resize(320, 720);
    stack.show();
    QApplication::processEvents();
    const int expandedHeight = middle->height();
    const double ratio = double(top->height()) / bottom->height();
    middle->setExpanded(false);
    const int headerHeight = middle->height();
    EXPECT_NEAR(top->height(), bottom->height() * ratio, 2);

    const int before = top->height();
    dragHandle(stack.splitter()->handle(1), -60);
    EXPECT_LT(top->height(), before);
    EXPECT_EQ(middle->height(), headerHeight);
    const int after = top->height();
    dragHandle(stack.splitter()->handle(2), -40);
    EXPECT_LT(top->height(), after);
    EXPECT_EQ(middle->height(), headerHeight);

    const double adjustedRatio = double(top->height()) / bottom->height();
    middle->setExpanded(true);
    EXPECT_NEAR(middle->height(), expandedHeight, 2);
    EXPECT_NEAR(top->height(), bottom->height() * adjustedRatio, 2);

    middle->setExpanded(false);
    dragHandle(stack.splitter()->handle(1), -stack.height());
    const int minimum = top->height();
    middle->setExpanded(true);
    middle->setExpanded(false);
    EXPECT_NEAR(top->height(), minimum, 1);
}
