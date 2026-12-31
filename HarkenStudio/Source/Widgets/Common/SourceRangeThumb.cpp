#include "SourceRangeThumb.h"

#include "Core/SoundSourceSemantics.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/MediaPool.h"
#include "Core/AssetPipeline/WaveformDetail.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/WaveformRenderer.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace harken::studio {

namespace {

int frameX(uint64_t frame, uint64_t total, const QRectF& r)
{
    if (total == 0)
        return static_cast<int>(std::lround(r.left()));
    const double ratio = std::clamp(
        static_cast<double>(frame) / static_cast<double>(total), 0.0, 1.0);
    return static_cast<int>(std::lround(r.left() + ratio * r.width()));
}

}

SourceRangeThumb::SourceRangeThumb(QWidget* parent)
    : PreviewField(parent)
{
    setObjectName(QStringLiteral("sourceRangeThumb"));
    setEnabled(false);
    connect(&MediaPool::instance(), &MediaPool::waveformReady, this, [this](uint32_t sourceID) {
        if (source_.sourceId == sourceID)
            setSource(source_, AssetRegistry::instance().getAsset(sourceID));
    });
    connect(&WaveformDetail::instance(), &WaveformDetail::ready, this, [this](const QString& path) {
        if (peaks_ && peaks_->path == path)
            update();
    });
}

void SourceRangeThumb::setSource(const SoundSourceDef& source, const AssetInfo* asset)
{
    emptyText_.clear();
    source_ = source;
    asset_ = asset ? std::optional<AssetInfo>{*asset} : std::nullopt;
    sourceMissing_ = !AssetRegistry::instance().sourceFileExists(source.sourceId);
    setEnabled(!sourceMissing_);
    setCursor(sourceMissing_ ? Qt::ArrowCursor : Qt::PointingHandCursor);
    peaks_ = !sourceMissing_ && asset && !asset->absolutePath.isEmpty()
        ? WaveformCache::loadShared(asset->absolutePath) : nullptr;
    const auto range = SoundSourceSemantics::effectiveRange(source_, asset);
    const bool warning = !sourceMissing_ && range && !range->intact();
    QtControlSkin::setSemanticProperty(this, "rangeWarning", warning);
    update();
}

void SourceRangeThumb::clearSource(const QString& text)
{
    setSource({}, nullptr);
    emptyText_ = text;
}

void SourceRangeThumb::paintPreview(QPainter& painter, const QRectF& bounds)
{
    const auto& metrics = ThemeManager::instance().metrics();
    const QRect inner = bounds.toRect();
    if (!emptyText_.isEmpty()) {
        const auto& colors = ThemeManager::instance().colors();
        painter.setPen(isEnabled() ? colors.textSecondary : colors.disabled(colors.textSecondary));
        painter.drawText(inner, Qt::AlignCenter, emptyText_);
        return;
    }
    if (sourceMissing_) return;
    painter.setRenderHint(QPainter::Antialiasing);
    const auto& colors = ThemeManager::instance().colors();
    const auto& style = ThemeManager::instance().snapshot()->domains.waveform;
    const uint64_t total = asset_ ? asset_->metadata.totalSamples : 0;
    if (peaks_) {
        WaveformRenderOptions options;
        options.sourceView = SourceWaveformView(source_, total);
        WaveformRenderer::render(painter, inner, *peaks_, 0.0, double(total), style, options);
    } else {
        painter.setPen(isEnabled() ? colors.textSecondary : colors.disabled(colors.textSecondary));
        painter.drawText(inner, Qt::AlignCenter,
                         tr("Waveform unavailable"));
        return;
    }

    if (total == 0)
        return;

    const QRectF r = QRectF(inner);
    const uint64_t trimStart = source_.trimStartFrame;
    const uint64_t trimEnd = source_.trimEndFrame.value_or(total);
    const QColor dim = trimmedRangeFill(colors.inputBackground);
    const int trimStartX = frameX(trimStart, total, r);
    const int trimEndX = frameX(trimEnd, total, r);
    if (trimStartX > r.left())
        painter.fillRect(QRectF(r.left(), r.top(), trimStartX - r.left(), r.height()), dim);
    if (trimEndX < r.right())
        painter.fillRect(QRectF(trimEndX, r.top(), r.right() - trimEndX, r.height()), dim);

    if (source_.loopRegion) {
        const int loopStartX = frameX(source_.loopRegion->startFrame, total, r);
        const int loopEndX = frameX(source_.loopRegion->endFrame, total, r);
        painter.fillRect(QRect(loopStartX, inner.top(),
                               std::max(1, loopEndX - loopStartX), inner.height()),
                         selectedRangeFill(style));
        painter.setPen(QPen(style.trimHandle, metrics.borderWidth));
        painter.drawLine(loopStartX, inner.top(), loopStartX, inner.bottom());
        painter.drawLine(loopEndX, inner.top(), loopEndX, inner.bottom());
    }

    painter.setPen(QPen(style.trimHandle, metrics.borderWidth));
    painter.drawLine(trimStartX, inner.top(), trimStartX, inner.bottom());
    painter.drawLine(trimEndX, inner.top(), trimEndX, inner.bottom());
}

}
