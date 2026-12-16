#include "Widgets/Meter/SpectrogramHistory.h"
#include "Widgets/Meter/MeterColorMap.h"
#include "Widgets/Meter/MeterScale.h"
#include "Widgets/Meter/SpectrogramMeterRenderer.h"
#include "Core/BuiltinTheme.h"

#include <gtest/gtest.h>

#include <QImage>
#include <QPainter>

#include <algorithm>
#include <vector>

namespace {

QList<QRgb> grayscalePalette()
{
    QList<QRgb> colors;
    for (int index = 0; index < 256; ++index)
        colors.append(qRgb(index, index, index));
    return colors;
}

}

TEST(SpectrogramHistory, SnapshotSurvivesLaterAppend)
{
    const auto palette = grayscalePalette();
    harken::studio::SpectrogramHistory history(48000, 2048, 4);
    std::vector<float> frame(1025);
    for (float db : {-72.0f, -60.0f, -48.0f, -36.0f, -24.0f, -12.0f}) {
        std::fill(frame.begin(), frame.end(), db);
        history.append(frame);
    }
    const QImage original = history.image(QSize(4, 9), 1.0, palette);
    const auto frozen = history;
    std::fill(frame.begin(), frame.end(), 0.0f);
    history.append(frame);
    EXPECT_EQ(frozen.image(QSize(4, 9), 1.0, palette), original);
    EXPECT_NE(history.image(QSize(4, 9), 1.0, palette), original);
}

TEST(SpectrogramHistory, PaletteUpdatesPreserveRgbaForEmptyAndSampledPixels)
{
    harken::studio::SpectrogramHistory history(48000, 2048, 2);
    std::vector<float> frame(1025, harken::studio::MeterScale::kMinDb);
    history.append(frame);
    std::fill(frame.begin(), frame.end(), harken::studio::MeterScale::kSpectrogramMaxDb);
    history.append(frame);
    for (int alpha : {255, 0, 64, 128, 255}) {
        SCOPED_TRACE(alpha);
        const QList<QRgb> palette{qRgba(42, 86, 130, alpha), qRgba(170, 110, 50, 255 - alpha)};
        const auto& image = history.image(QSize(3, 8), 1.0, palette);
        for (int y = 0; y < image.height(); ++y) {
            EXPECT_EQ(image.pixelColor(0, y), QColor(Qt::transparent));
            EXPECT_EQ(image.pixelColor(1, y), QColor::fromRgba(palette.front()));
            EXPECT_EQ(image.pixelColor(2, y), QColor::fromRgba(palette.back()));
        }
    }
}

TEST(SpectrogramHistory, HighColorAppliesAtFullScaleAndAbove)
{
    using namespace harken::studio;
    auto colors = createBuiltinDarkTheme().domains.meter.spectrogramMeter.colors;
    SpectrogramHistory history(48000, 2048, 3);
    for (float db : {-36.0f, 0.0f, MeterScale::kSpectrogramMaxDb})
        history.append(std::vector<float>(1025, db));

    const QImage original = history.image(QSize(3, 8), 1.0, MeterColorMap::colorTable(colors));
    EXPECT_EQ(original.pixelColor(1, 4), colors.gradientHigh);
    EXPECT_EQ(original.pixelColor(2, 4), colors.gradientHigh);

    colors.gradientHigh = QColor(20, 220, 35, 160);
    const auto& recolored = history.image(QSize(3, 8), 1.0, MeterColorMap::colorTable(colors));
    EXPECT_EQ(recolored.pixelColor(0, 4), original.pixelColor(0, 4));
    EXPECT_EQ(recolored.pixelColor(1, 4), colors.gradientHigh);
    EXPECT_EQ(recolored.pixelColor(2, 4), colors.gradientHigh);
}

TEST(SpectrogramMeterRenderer, HistoryColorsComposeOnceOverCanvas)
{
    auto style = harken::studio::createBuiltinDarkTheme().domains.meter;
    auto& colors = style.spectrogramMeter.colors;
    style.rulerBackground = QColor(80, 60, 40);
    colors.grid = Qt::transparent;
    colors.gradientLow = QColor(180, 90, 30, 128);
    harken::studio::SpectrogramMeterRenderFrame frame;
    frame.canvasBounds = QRect(0, 0, 8, 10);
    frame.plotBounds = QRect(1, 1, 6, 8);
    frame.hasPlot = true;
    const auto render = [&] {
        QImage image(frame.canvasBounds.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        harken::studio::SpectrogramMeterRenderer::render(painter, style, frame);
        return image;
    };
    for (int alpha : {255, 0, 64, 128, 255}) {
        SCOPED_TRACE(alpha);
        harken::studio::SpectrogramHistory history(48000, 2048, 4);
        colors.canvasBackground = QColor(24, 48, 72, alpha);
        const auto palette = harken::studio::MeterColorMap::colorTable(colors);
        frame.waterfallImage = {};
        QImage expected(frame.canvasBounds.size(), QImage::Format_ARGB32_Premultiplied);
        expected.fill(style.rulerBackground);
        {
            QPainter painter(&expected);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(frame.plotBounds, colors.canvasBackground);
        }
        EXPECT_EQ(render(), expected);
        frame.waterfallImage = history.image(frame.plotBounds.size(), 1.0, palette);
        EXPECT_EQ(render(), expected);
        history.append(std::vector<float>(1025, harken::studio::MeterScale::kMinDb));
        frame.waterfallImage = history.image(frame.plotBounds.size(), 1.0, palette);
        {
            QPainter painter(&expected);
            painter.fillRect(frame.plotBounds.right(), frame.plotBounds.top(), 1, frame.plotBounds.height(),
                             colors.gradientLow);
        }
        EXPECT_EQ(render(), expected);
    }
}
