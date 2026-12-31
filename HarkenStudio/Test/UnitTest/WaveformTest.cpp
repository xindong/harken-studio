#include "Core/AssetPipeline/AssetImporter.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/AssetPipeline/WaveformDetail.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/WaveformRenderer.h"

#include <gtest/gtest.h>

#include <QDataStream>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <vector>

namespace {

using namespace harken::studio;

bool writeWav(const QString& path, const std::vector<float>& interleaved, quint16 channels = 1)
{
    const quint32 bytes = quint32(interleaved.size() * sizeof(float));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("RIFF", 4);
    stream << quint32(36 + bytes);
    stream.writeRawData("WAVEfmt ", 8);
    stream << quint32(16) << quint16(3) << channels << quint32(48000) << quint32(48000 * channels * 4)
           << quint16(channels * 4) << quint16(32);
    stream.writeRawData("data", 4);
    stream << bytes;
    stream.writeRawData(reinterpret_cast<const char*>(interleaved.data()), int(bytes));
    return stream.status() == QDataStream::Ok;
}

WaveformSlice sharpSlice(const WaveformPeakData& data, double start, double count, int columns)
{
    QElapsedTimer waited;
    waited.start();
    for (;;) {
        auto slice = WaveformDetail::instance().mixSlice(data, start, count, columns);
        if (slice.complete || waited.elapsed() > 5000)
            return slice;
        QEventLoop loop;
        QObject::connect(&WaveformDetail::instance(), &WaveformDetail::ready, &loop, &QEventLoop::quit);
        QTimer::singleShot(1000, &loop, &QEventLoop::quit);
        loop.exec();
    }
}

}

TEST(WaveformTest, EveryLevelKeepsEachSampleInItsOwnPeak)
{
    for (const uint32_t frames : {1u, 2u, 2049u, 4095u, 9600u, 16384u, 16385u, 40000u, 5000000u}) {
        SCOPED_TRACE(frames);
        for (const uint32_t hit : {0u, frames / 3, frames / 2, frames - 1}) {
            std::vector<float> samples(frames, 0.0f);
            samples[hit] = 0.5f;
            WaveformAccumulator accumulator(1, 1, 16384, 256);
            for (uint32_t first = 0; first < frames; first += 4096)
                accumulator.add(samples.data() + first, std::min(4096u, frames - first));
            for (const auto& level : buildWaveformLevels(accumulator.finish(), 1)) {
                ASSERT_EQ(level.numPeaks, (frames + level.framesPerPeak - 1) / level.framesPerPeak);
                for (uint32_t i = 0; i < level.numPeaks; ++i)
                    ASSERT_EQ(level.peaks[i].high, i == hit / level.framesPerPeak ? 0.5f : 0.0f);
            }
        }
    }
}

TEST(WaveformTest, MixFollowsTheSumOfTheChannels)
{
    std::vector<float> samples;
    for (int i = 0; i < 1000; ++i) {
        const float value = 0.8f * std::sin(i * 0.1f);
        samples.insert(samples.end(), {value, i < 500 ? value : -value});
    }
    WaveformAccumulator accumulator(2, 500);
    accumulator.add(samples.data(), 1000);
    const auto level = accumulator.finish();
    ASSERT_EQ(level.numPeaks, 2u);
    EXPECT_NEAR(level.lane(2)[0].high, 0.8f, 0.01f);
    EXPECT_FLOAT_EQ(level.lane(2)[1].high, 0.0f);
    EXPECT_NEAR(level.lane(1)[1].high, 0.8f, 0.01f);
}

// The integration accepts version 2 only: equal buckets, and a last one that is never longer than the others.
TEST(WaveformTest, PublishedWaveformKeepsTheIntegrationFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    for (const uint32_t frames : {100u, 4095u, 9600u, 200000u}) {
        SCOPED_TRACE(frames);
        const QString path = dir.filePath(QStringLiteral("%1.wav").arg(frames));
        const uint32_t hit = frames - frames / 10;
        std::vector<float> samples(frames * 2, 0.0f);
        samples[hit * 2 + 1] = 0.5f;
        ASSERT_TRUE(writeWav(path, samples, 2));
        QByteArray bytes;
        ASSERT_TRUE(WaveformCache::readForBuild(path, path, AssetImporter::computeContentHash(path), bytes));

        QDataStream stream(bytes);
        stream.setByteOrder(QDataStream::LittleEndian);
        quint32 magic, version, sections, reserved, type, offset, size, peaks, stride, channels, rate;
        quint64 sourceSize;
        qint64 sourceTime;
        double duration;
        stream >> magic >> version >> sourceSize >> sourceTime >> sections >> reserved
               >> type >> offset >> size >> peaks >> stride >> channels >> rate >> duration;
        EXPECT_EQ(magic, 0x41444B56u);
        EXPECT_EQ(version, 2u);
        EXPECT_EQ(sections, 1u);
        EXPECT_EQ(type, 0x45564157u);
        EXPECT_EQ(offset, 44u);
        EXPECT_EQ(size, 24 + peaks * channels * 8);
        EXPECT_EQ(quint32(bytes.size()), offset + size);
        EXPECT_EQ(channels, 2u);
        EXPECT_EQ(quint32(std::llround(duration * rate)), frames);
        EXPECT_LE(peaks, 2048u);
        EXPECT_EQ(peaks, (frames + stride - 1) / stride);
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        for (quint32 channel = 0; channel < channels; ++channel) {
            for (quint32 i = 0; i < peaks; ++i) {
                float low, high;
                stream >> low >> high;
                ASSERT_EQ(high, channel == 1 && i == hit / stride ? 0.5f : 0.0f);
            }
        }
    }
}

TEST(WaveformTest, ZoomingInReachesTheSamplesOfTheSource)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("long.wav"));
    std::vector<float> samples(5000000);
    for (size_t i = 0; i < samples.size(); ++i)
        samples[i] = 0.9f * std::sin(float(i % 48000) * 0.05f);
    ASSERT_TRUE(writeWav(path, samples));
    ASSERT_TRUE(WaveformCache::generate(path));
    const auto data = WaveformCache::loadShared(path);
    ASSERT_NE(data, nullptr);

    const auto overview = WaveformDetail::instance().mixSlice(*data, 0, double(samples.size()), 1000);
    EXPECT_TRUE(overview.complete);

    for (const double count : {200000.0, 20000.0, 500.0}) {
        SCOPED_TRACE(count);
        const double start = 3000000.0;
        const auto slice = sharpSlice(*data, start, count, 1000);
        ASSERT_TRUE(slice.complete);
        EXPECT_LE(slice.framesPerPeak, std::max(1.0, count / 1000));
        ASSERT_LE(slice.startFrame, uint64_t(start));
        ASSERT_GE(slice.startFrame + slice.peaks.size() * slice.framesPerPeak, uint64_t(start + count));
        for (size_t i = 0; i < slice.peaks.size(); ++i) {
            const auto first = samples.begin() + ptrdiff_t(slice.startFrame + i * slice.framesPerPeak);
            const auto [low, high] = std::minmax_element(first, first + slice.framesPerPeak);
            ASSERT_FLOAT_EQ(slice.peaks[i].low, *low);
            ASSERT_FLOAT_EQ(slice.peaks[i].high, *high);
        }
    }
}

TEST(WaveformTest, SoundsAreDrawnWhereTheyHappen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto style = ThemeManager::instance().snapshot()->domains.waveform;
    for (const uint32_t frames : {3840u, 9600u, 24000u}) {
        const QString path = dir.filePath(QStringLiteral("%1.wav").arg(frames));
        const uint32_t hit = frames * 3 / 4;
        std::vector<float> samples(frames, 0.0f);
        samples[hit] = 1.0f;
        ASSERT_TRUE(writeWav(path, samples));
        ASSERT_TRUE(WaveformCache::generate(path));
        const auto data = WaveformCache::loadShared(path);
        ASSERT_NE(data, nullptr);
        for (const double scale : {1.0, 1.5, 2.0}) {
            SCOPED_TRACE(testing::Message() << frames << " frames at " << scale);
            QImage image((QSizeF(260, 40) * scale).toSize(), QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(scale);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            WaveformRenderer::render(painter, QRectF(0, 0, 260, 40), *data, 0.0, frames, style);
            painter.end();
            int column = -1;
            for (int x = 0; x < image.width() && column < 0; ++x)
                if (image.pixelColor(x, image.height() / 4).alpha() > 0)
                    column = x;
            EXPECT_NEAR(column, image.width() * 0.75, 1.0);
        }
    }
}

TEST(WaveformTest, ZoomingPastSingleSamplesNeverJumpsInLightOrColour)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("zoom.wav"));
    std::vector<float> samples(12000);
    uint32_t noise = 1;
    for (size_t i = 0; i < samples.size(); ++i) {
        noise = noise * 1664525u + 1013904223u;
        samples[i] = 0.6f * std::sin(float(i) * 0.02f) + 0.15f * (float(noise >> 16) / 32768.0f - 1.0f);
    }
    ASSERT_TRUE(writeWav(path, samples));
    ASSERT_TRUE(WaveformCache::generate(path));
    const auto data = WaveformCache::loadShared(path);
    ASSERT_NE(data, nullptr);
    const auto style = ThemeManager::instance().snapshot()->domains.waveform;

    QImage image(800, 200, QImage::Format_RGB32);
    double previousLight = 0.0;
    double previousHue = 0.0;
    for (double frames = 3000.0; frames > 60.0; frames /= 1.02) {
        SCOPED_TRACE(testing::Message() << image.width() / frames << " pixels per sample");
        image.fill(Qt::black);
        {
            QPainter painter(&image);
            WaveformRenderer::render(painter, QRectF(image.rect()), *data, 6000.0 - frames / 2, frames, style);
        }
        double green = 0.0;
        double blue = 0.0;
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                green += qGreen(line[x]);
                blue += qBlue(line[x]);
            }
        }
        const double light = green + blue;
        ASSERT_GT(light, 0.0);
        const double hue = (blue - green) / light;
        if (previousLight > 0.0) {
            EXPECT_NEAR(light / previousLight, 1.0, 0.1);
            EXPECT_NEAR(hue, previousHue, 0.02);
        }
        previousLight = light;
        previousHue = hue;
    }
}
