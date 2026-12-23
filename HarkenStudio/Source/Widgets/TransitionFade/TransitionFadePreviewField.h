#pragma once

#include "Core/TransitionSemantics.h"
#include "Widgets/Common/PreviewField.h"

namespace harken::studio {

class TransitionFadePreviewField final : public PreviewField
{
    Q_OBJECT

public:
    explicit TransitionFadePreviewField(QWidget* parent = nullptr);
    void setRule(const EffectiveTransitionRule& rule);

protected:
    void paintPreview(QPainter& painter, const QRectF& bounds) override;

private:
    EffectiveTransitionRule rule_;
};

}
