#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/ThemeManager.h"
#include "Widgets/SourceEditor/SourceEditorWaveformView.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QByteArray>
#include <QFile>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace {

void appendU16(QByteArray& out, uint16_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
}

void appendU32(QByteArray& out, uint32_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
    out.append(static_cast<char>((value >> 16) & 0xFFu));
    out.append(static_cast<char>((value >> 24) & 0xFFu));
}

void writeWavF32(const QString& path, const std::vector<float>& interleaved,
                 uint16_t channels, uint32_t sampleRate)
{
    ASSERT_NE(channels, 0);
    ASSERT_EQ(interleaved.size() % channels, 0u);
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));

    const uint32_t frames = static_cast<uint32_t>(interleaved.size() / channels);
    const uint32_t dataBytes = static_cast<uint32_t>(interleaved.size() * sizeof(float));
    const uint16_t blockAlign = static_cast<uint16_t>(channels * sizeof(float));
    const uint32_t byteRate = sampleRate * blockAlign;
    constexpr uint32_t fmtSize = 18;
    constexpr uint32_t factSize = 4;
    const uint32_t riffSize = 4 + (8 + fmtSize) + (8 + factSize) + (8 + dataBytes);

    QByteArray bytes;
    bytes.reserve(static_cast<int>(riffSize + 8));
    bytes.append("RIFF", 4);
    appendU32(bytes, riffSize);
    bytes.append("WAVE", 4);
    bytes.append("fmt ", 4);
    appendU32(bytes, fmtSize);
    appendU16(bytes, 3);
    appendU16(bytes, channels);
    appendU32(bytes, sampleRate);
    appendU32(bytes, byteRate);
    appendU16(bytes, blockAlign);
    appendU16(bytes, 32);
    appendU16(bytes, 0);
    bytes.append("fact", 4);
    appendU32(bytes, factSize);
    appendU32(bytes, frames);
    bytes.append("data", 4);
    appendU32(bytes, dataBytes);
    bytes.append(reinterpret_cast<const char*>(interleaved.data()),
                 static_cast<qsizetype>(dataBytes));

    ASSERT_EQ(file.write(bytes), bytes.size());
}

}

TEST(SourceEditorPanelTest, WaveformDetailReadsOnlyRequestedFramesAndPreservesChannels)
{
    QTemporaryDir temp;
    ASSERT_TRUE(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("detail.wav"));
    std::vector<float> samples;
    for (int frame = 0; frame < 20; ++frame) {
        samples.push_back(float(frame) / 20);
        samples.push_back(-float(frame) / 20);
        samples.push_back(0.125f);
    }
    writeWavF32(path, samples, 3, 48000);
    auto detail = harken::studio::WaveformCache::readRange(path, 7, 9, 3);
    ASSERT_TRUE(detail.isValid());
    EXPECT_EQ(detail.numChannels, 3u);
    EXPECT_EQ(detail.numPeaks, 3u);
    EXPECT_EQ(detail.samplesPerPeak, 3u);
    EXPECT_FLOAT_EQ(detail.peaks[0], 7.0f / 20);
    EXPECT_FLOAT_EQ(detail.peaks[1], 9.0f / 20);
    EXPECT_FLOAT_EQ(detail.peaks[6], -9.0f / 20);
    EXPECT_FLOAT_EQ(detail.peaks[7], -7.0f / 20);
    EXPECT_FLOAT_EQ(detail.peaks[12], 0.125f);
    detail = harken::studio::WaveformCache::readRange(path, 17, 20, 10);
    ASSERT_TRUE(detail.isValid());
    EXPECT_EQ(detail.numPeaks, 3u);
    EXPECT_EQ(detail.samplesPerPeak, 1u);
    EXPECT_FLOAT_EQ(detail.peaks[4], 19.0f / 20);
    EXPECT_FLOAT_EQ(detail.peaks[5], 19.0f / 20);
    detail = harken::studio::WaveformCache::readRange(path, 0, 20, 6);
    ASSERT_TRUE(detail.isValid());
    EXPECT_LE(detail.numPeaks, 6u);
    EXPECT_FLOAT_EQ(detail.peaks[(detail.numPeaks - 1) * 2 + 1], 19.0f / 20);
    EXPECT_FALSE(harken::studio::WaveformCache::readRange(path, 20, 1, 1).isValid());
    EXPECT_FALSE(harken::studio::WaveformCache::readRange(path, 0, 0, 1).isValid());
    EXPECT_FALSE(harken::studio::WaveformCache::readRange(path, 0, 1, 0).isValid());
}

class SourceTrimEditorTest : public ::testing::Test
{
protected:
    static constexpr uint64_t kFrames = 96000;

    void SetUp() override
    {
        harken::studio::AssetInfo asset;
        asset.sourceID = 1;
        asset.metadata.sampleRate = 48000;
        asset.metadata.channels = 1;
        asset.metadata.totalSamples = kFrames;
        source_.sourceId = 1;
        source_.entryId = QUuid::createUuid();
        view_.setEditable(true);
        view_.setCommitHandler([this](const auto& next) { commits_.push_back(next); });
        view_.resize(640, 240);
        view_.setAsset(&asset);
        view_.setSource(source_);
        view_.show();
        QCoreApplication::processEvents();
    }

    void send(QEvent::Type type, const QPoint& position, Qt::MouseButtons buttons)
    {
        QMouseEvent event(type, position, view_.mapToGlobal(position),
            type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
        QApplication::sendEvent(&view_, &event);
    }

    void drag(const QPoint& from, int distance)
    {
        const QPoint to = from + QPoint(distance, 0);
        send(QEvent::MouseButtonPress, from, Qt::LeftButton);
        send(QEvent::MouseMove, to, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, to, Qt::NoButton);
    }

    double framesPerPixel() const { return double(kFrames) / (view_.waveformRect().width() - 1); }

    harken::studio::SourceEditorWaveformView view_{
        nullptr, harken::studio::SourceEditorWaveformView::Presentation::TrimEditor};
    harken::studio::SoundSourceDef source_;
    std::vector<harken::studio::SoundSourceDef> commits_;
};

TEST_F(SourceTrimEditorTest, TrimIsDraggedOnTheRulerAndLeavesTheWholePlotToTheWaveform)
{
    const QRect plot = view_.waveformRect();
    const auto readoutAt = [&](int y) {
        send(QEvent::MouseMove, {plot.center().x(), y}, Qt::NoButton);
        return view_.crosshair();
    };
    EXPECT_TRUE(readoutAt(plot.top()).visible);
    EXPECT_EQ(readoutAt(plot.top()).label, readoutAt(plot.bottom()).label);

    const int distance = plot.width() / 4;
    const QPoint start = view_.handleHitPoint(0);
    const QPoint end = view_.handleHitPoint(3);
    EXPECT_LT(start.y(), plot.top());
    EXPECT_LT(end.y(), plot.top());
    drag(start, distance);
    ASSERT_EQ(commits_.size(), 1u);
    EXPECT_NEAR(double(commits_.back().trimStartFrame), distance * framesPerPixel(), framesPerPixel());
    EXPECT_FALSE(commits_.back().trimEndFrame);
    drag(end, -distance);
    ASSERT_EQ(commits_.size(), 2u);
    ASSERT_TRUE(commits_.back().trimEndFrame);
    EXPECT_NEAR(double(*commits_.back().trimEndFrame), double(kFrames) - distance * framesPerPixel(), framesPerPixel());
}

TEST_F(SourceTrimEditorTest, EachFadeHandleStaysReachableAtEveryLength)
{
    const QRect plot = view_.waveformRect();
    const int span = plot.width() - 1;
    const int grip = harken::studio::ThemeManager::instance().metrics().timeAxis.handleWidth;
    const int distance = span / 8;
    for (const auto& [fadeIn, fadeOut] : std::vector<std::pair<double, double>>{
             {0.0, 0.0}, {0.3, 0.2}, {0.5, 0.5}, {1.0, 0.0}, {0.0, 1.0}}) {
        for (const bool in : {true, false}) {
            SCOPED_TRACE(::testing::Message() << (in ? "in" : "out") << " of " << fadeIn << " + " << fadeOut);
            source_.fadeIn.durationFrames = uint64_t(std::llround(fadeIn * kFrames));
            source_.fadeOut.durationFrames = uint64_t(std::llround(fadeOut * kFrames));
            view_.setSource(source_);
            commits_.clear();

            const double length = in ? fadeIn : fadeOut;
            const double other = in ? fadeOut : fadeIn;
            const int reach = int(std::lround(length * span));
            const int x = in ? std::min(plot.left() + reach, plot.right() + 1 - grip) + grip / 3
                             : std::max(plot.right() - reach, plot.left() - 1 + grip) - grip / 3;
            const int inward = in ? distance : -distance;
            drag({x, plot.top() + 1}, length > 0.0 ? -inward : inward);

            const double change = distance * framesPerPixel() / double(kFrames);
            const double expected = length > 0.0 ? length - change : std::min(change, 1.0 - other);
            const auto& result = commits_.empty() ? source_ : commits_.back();
            EXPECT_EQ(commits_.size(), expected == length ? 0u : 1u);
            EXPECT_NEAR(double((in ? result.fadeIn : result.fadeOut).durationFrames), expected * kFrames,
                        framesPerPixel());
            EXPECT_EQ((in ? result.fadeOut : result.fadeIn).durationFrames,
                      (in ? source_.fadeOut : source_.fadeIn).durationFrames);
        }
    }
}

TEST_F(SourceTrimEditorTest, FadeHandlesKeepTheFadeColorAndOnlyHoverTintsThem)
{
    auto& themes = harken::studio::ThemeManager::instance();
    const auto restore = qScopeGuard([&] { themes.cancelAppearancePreview(); });
    const QColor color(255, 0, 255);
    const QColor hover(0, 255, 0);
    auto look = themes.appearance();
    auto& colors = look.colors[look.themeId][look.paletteId];
    colors.insert(QStringLiteral("local.curve.fade"), color);
    colors.insert(QStringLiteral("global.overlay.hover"), hover);
    ASSERT_TRUE(themes.previewAppearance(look).ok());

    const QRect plot = view_.waveformRect();
    for (const QPoint& handle : {plot.topLeft() + QPoint(3, 1), plot.topRight() + QPoint(-3, 1)}) {
        const auto shown = [&] { return view_.grab().toImage().pixelColor(handle); };
        EXPECT_EQ(shown(), color) << "idle";
        send(QEvent::MouseMove, handle, Qt::NoButton);
        EXPECT_EQ(shown(), hover) << "hovered";
        send(QEvent::MouseButtonPress, handle, Qt::LeftButton);
        EXPECT_EQ(shown(), hover) << "pressed";
        send(QEvent::MouseButtonRelease, handle, Qt::NoButton);
        send(QEvent::MouseMove, plot.center(), Qt::NoButton);
        EXPECT_EQ(shown(), color) << "selected";
    }
}

TEST_F(SourceTrimEditorTest, NothingSticksOutAboveATrimHandleInAnyState)
{
    auto& themes = harken::studio::ThemeManager::instance();
    const auto restore = qScopeGuard([&] { themes.cancelAppearancePreview(); });
    const QColor color(255, 0, 255);
    const QColor hover(0, 255, 0);
    auto look = themes.appearance();
    auto& colors = look.colors[look.themeId][look.paletteId];
    colors.insert(QStringLiteral("local.waveform.trim"), color);
    colors.insert(QStringLiteral("global.overlay.hover"), hover);
    ASSERT_TRUE(themes.previewAppearance(look).ok());

    const QRect plot = view_.waveformRect();
    const int width = themes.metrics().timeAxis.handleWidth;
    const QColor ruler = themes.snapshot()->domains.waveform.timeRulerBackground;
    for (const bool start : {true, false}) {
        SCOPED_TRACE(start ? "start" : "end");
        const QPoint handle = view_.handleHitPoint(start ? 0 : 3);
        const int line = start ? plot.left() : plot.right();
        const auto expectFlatTop = [&](const QColor& shown) {
            const QImage image = view_.grab().toImage();
            const auto painted = [&](int y) {
                int count = 0;
                for (int x = line - width; x <= line + width; ++x)
                    count += image.valid(x, y) && image.pixelColor(x, y) == shown;
                return count;
            };
            int top = 0;
            while (top < plot.top() && painted(top) == 0) ++top;
            EXPECT_EQ(painted(top), width);
            EXPECT_EQ(image.pixelColor(line, top - 1), ruler);
        };
        expectFlatTop(color);
        send(QEvent::MouseMove, handle, Qt::NoButton);
        expectFlatTop(hover);
        send(QEvent::MouseButtonPress, handle, Qt::LeftButton);
        expectFlatTop(hover);
        send(QEvent::MouseButtonRelease, handle, Qt::NoButton);
        send(QEvent::MouseMove, plot.center(), Qt::NoButton);
        expectFlatTop(color);
    }
}
