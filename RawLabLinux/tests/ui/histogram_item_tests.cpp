#include "Viewport/HistogramCurves.h"
#include "Viewport/HistogramItem.h"

#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>

namespace {

std::array<uint32_t, 768> makeCanonicalBins() {
    std::array<uint32_t, 768> bins{};
    for (int i = 0; i < 256; ++i) {
        bins[static_cast<size_t>(i)] = static_cast<uint32_t>(
            std::max(0, 900 - 12 * std::abs(i - 70)) + (i % 3 == 0 ? 60 : 0));
        bins[256u + static_cast<size_t>(i)] = static_cast<uint32_t>(
            std::max(0, 800 - 9 * std::abs(i - 110)) + (i % 4 == 1 ? 45 : 0));
        bins[512u + static_cast<size_t>(i)] = static_cast<uint32_t>(
            std::max(0, 700 - 7 * std::abs(i - 160)) + (i % 5 == 2 ? 80 : 0));
    }
    bins[0] = 40000u;
    bins[256u + 0u] = 25000u;
    bins[512u + 0u] = 12000u;
    bins[1] = 300u;
    bins[512u + 254u] = 2500u;
    bins[255] = 5000u;
    bins[256u + 255u] = 9000u;
    bins[512u + 255u] = 20000u;
    return bins;
}

QImage renderHistogramItem(
    rawlab::HistogramItem& item,
    qreal itemW,
    qreal itemH,
    qreal dpr
) {
    item.setWidth(itemW);
    item.setHeight(itemH);
    const int pxW = qRound(itemW * dpr);
    const int pxH = qRound(itemH * dpr);
    QImage out(pxW, pxH, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter painter(&out);
    painter.scale(dpr, dpr);
    item.paint(&painter);
    painter.end();
    return out.convertToFormat(QImage::Format_RGB888);
}

QColor blendOverLinuxBg(int r, int g, int b) {
    // Linux 直方图底色 #212124 = (33, 33, 36)，整体 94% 不透明。
    const auto mix = [](int fg, int bg) {
        return std::clamp(static_cast<int>(std::lround(fg * 0.94 + bg * 0.06)), 0, 255);
    };
    return QColor(mix(r, 33), mix(g, 33), mix(b, 36));
}

bool nearColor(const QColor& actual, const QColor& expected, int tol = 3) {
    return std::abs(actual.red() - expected.red()) <= tol &&
           std::abs(actual.green() - expected.green()) <= tol &&
           std::abs(actual.blue() - expected.blue()) <= tol;
}

}  // namespace

class HistogramItemTests final : public QObject {
    Q_OBJECT

private slots:
    void testCanonicalCurvesAndEdgeCases() {
        const auto bins = makeCanonicalBins();
        uint64_t sumR = 0, sumG = 0, sumB = 0;
        for (size_t i = 0; i < 256; ++i) {
            sumR += bins[i];
            sumG += bins[256u + i];
            sumB += bins[512u + i];
        }
        QCOMPARE(sumR, 117588ull);
        QCOMPARE(sumG, 107992ull);
        QCOMPARE(sumB, 108433ull);

        const auto curves = rawlab::computeSolidHistogramCurves(bins);
        QVERIFY(curves.hasData);
        QVERIFY2(std::abs(curves.peak - 909.333333) < 1e-5,
                 qPrintable(QStringLiteral("peak=%1").arg(curves.peak, 0, 'f', 6)));

        struct ExpectedBin {
            size_t bin;
            double r;
            double g;
            double b;
        };
        const ExpectedBin expected[] = {
            {0, 1.000000, 1.000000, 1.000000},
            {1, 0.317223, 0.047583, 0.000000},
            {2, 0.108561, 0.000000, 0.056395},
            {3, 0.124069, 0.005287, 0.028198},
            {40, 0.592150, 0.190334, 0.009399},
            {70, 0.961538, 0.475835, 0.083418},
            {90, 0.719039, 0.666169, 0.231455},
            {110, 0.465261, 0.848043, 0.379493},
            {128, 0.236860, 0.685202, 0.522126},
            {160, 0.021148, 0.380668, 0.743007},
            {200, 0.021148, 0.011514, 0.453512},
            {252, 0.021148, 0.015861, 0.088235},
            {253, 0.014099, 0.031722, 0.073901},
            {254, 0.000000, 0.000000, 1.000000},
            {255, 1.000000, 1.000000, 1.000000},
        };
        for (const auto& e : expected) {
            QVERIFY2(std::abs(curves.heights[0][e.bin] - e.r) < 1e-5,
                     qPrintable(QStringLiteral("bin %1 R got %2 want %3").arg(e.bin).arg(curves.heights[0][e.bin]).arg(e.r)));
            QVERIFY2(std::abs(curves.heights[1][e.bin] - e.g) < 1e-5,
                     qPrintable(QStringLiteral("bin %1 G got %2 want %3").arg(e.bin).arg(curves.heights[1][e.bin]).arg(e.g)));
            QVERIFY2(std::abs(curves.heights[2][e.bin] - e.b) < 1e-5,
                     qPrintable(QStringLiteral("bin %1 B got %2 want %3").arg(e.bin).arg(curves.heights[2][e.bin]).arg(e.b)));
        }

        // 红和绿在第 92、93 级之间交叉：位置 92.307692，高度 0.689757。
        const double d92 = curves.heights[0][92] - curves.heights[1][92];
        const double d93 = curves.heights[0][93] - curves.heights[1][93];
        QVERIFY(d92 * d93 < 0.0);
        const double frac = d92 / (d92 - d93);
        const double crossPos = 92.0 + frac;
        const double crossHeight = curves.heights[0][92] + (curves.heights[0][93] - curves.heights[0][92]) * frac;
        QVERIFY(std::abs(crossPos - 92.307692) < 1e-5);
        QVERIFY(std::abs(crossHeight - 0.689757) < 1e-5);

        // 全黑照片：三个通道仅第 0 级 = 1000 -> 第 0 级 0.961538，其余 0。
        std::array<uint32_t, 768> black{};
        black[0] = 1000u;
        black[256] = 1000u;
        black[512] = 1000u;
        const auto blackCurves = rawlab::computeSolidHistogramCurves(black);
        QVERIFY(blackCurves.hasData);
        QVERIFY(std::abs(blackCurves.peak - 1000.0) < 1e-5);
        for (size_t c = 0; c < 3; ++c) {
            QVERIFY(std::abs(blackCurves.heights[c][0] - 0.961538) < 1e-5);
            for (size_t b = 1; b < 256; ++b) {
                QCOMPARE(blackCurves.heights[c][b], 0.0);
            }
        }

        // 边上补齐：仅红[2]=90、红[253]=90 -> 定高度 60。
        std::array<uint32_t, 768> edge{};
        edge[2] = 90u;
        edge[253] = 90u;
        const auto edgeCurves = rawlab::computeSolidHistogramCurves(edge);
        QVERIFY(edgeCurves.hasData);
        QVERIFY(std::abs(edgeCurves.peak - 60.0) < 1e-5);
        QVERIFY(std::abs(edgeCurves.heights[0][2] - 0.961538) < 1e-5);
        QVERIFY(std::abs(edgeCurves.heights[0][3] - 0.480769) < 1e-5);
        QVERIFY(std::abs(edgeCurves.heights[0][4] - 0.160256) < 1e-5);
        QCOMPARE(edgeCurves.heights[0][5], 0.0);
        QCOMPARE(edgeCurves.heights[0][250], 0.0);
        QVERIFY(std::abs(edgeCurves.heights[0][251] - 0.160256) < 1e-5);
        QVERIFY(std::abs(edgeCurves.heights[0][252] - 0.480769) < 1e-5);
        QVERIFY(std::abs(edgeCurves.heights[0][253] - 0.961538) < 1e-5);

        // 全是 0：不画。
        std::array<uint32_t, 768> zero{};
        const auto zeroCurves = rawlab::computeSolidHistogramCurves(zero);
        QVERIFY(!zeroCurves.hasData);
    }

    void testSolidHistogramPixelsAndClippingTriangles() {
        const auto bins = makeCanonicalBins();
        rawlab::HistogramItem item;
        item.setBins(bins, 12u, 34u, 117588u);

        // 控件内边距 padX=4, padTop=5, padBottom=3 -> 318x76 点的绘图区正好为 310x68 点（2x 为 620x136 像素）。
        const QImage img = renderHistogramItem(item, 318.0, 76.0, 2.0);
        QCOMPARE(img.width(), 636);
        QCOMPARE(img.height(), 152);
        const QImage plot = img.copy(8, 10, 620, 136);

        // 在 bin 70（x ≈ 70/255*620 = 170）：R≈0.962, G≈0.476, B≈0.083
        // 顶部单红 (y=30 -> 高度 0.78)，中段红+绿 (y=100 -> 高度 0.26)，底部三色 (y=130 -> 高度 0.04)
        const int x70 = qRound(70.0 / 255.0 * 620.0);
        QVERIFY2(nearColor(plot.pixelColor(x70, 30), blendOverLinuxBg(204, 78, 70)),
                 qPrintable(plot.pixelColor(x70, 30).name()));
        QVERIFY2(nearColor(plot.pixelColor(x70, 100), blendOverLinuxBg(206, 182, 84)),
                 qPrintable(plot.pixelColor(x70, 100).name()));
        QVERIFY2(nearColor(plot.pixelColor(x70, 130), blendOverLinuxBg(158, 158, 162)),
                 qPrintable(plot.pixelColor(x70, 130).name()));

        // 在 bin 110（x ≈ 267）：G≈0.848, R≈0.465, B≈0.379 -> 顶部单绿 (y=40 -> 高度 0.71)
        const int x110 = qRound(110.0 / 255.0 * 620.0);
        QVERIFY2(nearColor(plot.pixelColor(x110, 40), blendOverLinuxBg(84, 166, 92)),
                 qPrintable(plot.pixelColor(x110, 40).name()));

        // 在 bin 160（x ≈ 389）：B≈0.743, G≈0.381, R≈0.021 -> 单蓝 (y=60) 与绿+蓝 (y=105)
        const int x160 = qRound(160.0 / 255.0 * 620.0);
        QVERIFY2(nearColor(plot.pixelColor(x160, 60), blendOverLinuxBg(70, 122, 204)),
                 qPrintable(plot.pixelColor(x160, 60).name()));
        QVERIFY2(nearColor(plot.pixelColor(x160, 105), blendOverLinuxBg(84, 174, 186)),
                 qPrintable(plot.pixelColor(x160, 105).name()));

        // 空白处：bin 220 高度极低，顶部 y=15 应保持底色 #212124。
        const int x220 = qRound(220.0 / 255.0 * 620.0);
        QVERIFY2(nearColor(plot.pixelColor(x220, 15), QColor(33, 33, 36), 1),
                 qPrintable(plot.pixelColor(x220, 15).name()));

        // 溢出三角盖在曲线上面：bin 0 和 bin 255 满高时，左上角仍为蓝三角 (#5b9be8)，右上角仍为黄三角 (#f2ce48)。
        QVERIFY2(nearColor(img.pixelColor(10, 10), QColor(QStringLiteral("#5b9be8")), 4),
                 qPrintable(img.pixelColor(10, 10).name()));
        QVERIFY2(nearColor(img.pixelColor(625, 10), QColor(QStringLiteral("#f2ce48")), 4),
                 qPrintable(img.pixelColor(625, 10).name()));

        // 全 0 统计不画任何曲线，底色保持纯净。
        std::array<uint32_t, 768> zero{};
        item.setBins(zero, 0u, 0u, 100u);
        const QImage zeroPlot = renderHistogramItem(item, 318.0, 76.0, 2.0).copy(8, 10, 620, 136);
        QVERIFY2(nearColor(zeroPlot.pixelColor(x70, 100), QColor(33, 33, 36), 1),
                 qPrintable(zeroPlot.pixelColor(x70, 100).name()));

        // 性能记录：100 次 2x 绘制的平均耗时。
        item.setBins(bins, 12u, 34u, 117588u);
        QImage benchTarget(636, 152, QImage::Format_ARGB32_Premultiplied);
        QElapsedTimer timer;
        timer.start();
        constexpr int kIters = 100;
        for (int i = 0; i < kIters; ++i) {
            QPainter p(&benchTarget);
            p.scale(2.0, 2.0);
            item.paint(&p);
        }
        const double avgMs = static_cast<double>(timer.nsecsElapsed()) / (1e6 * kIters);
        std::printf("[linux-histogram-bench] 636x152 (plot 620x136 @2x) avg=%.3f ms/frame over %d iters\n",
                    avgMs, kIters);
        std::fflush(stdout);
        QVERIFY2(avgMs < 10.0, qPrintable(QStringLiteral("Histogram paint too slow: %1 ms").arg(avgMs)));
    }

    void testOptionalDumpFromBinsJson() {
        const QString jsonPath = qEnvironmentVariable("RAWLAB_HISTOGRAM_BINS_JSON");
        const QString outDirPath = qEnvironmentVariable("RAWLAB_DUMP_HISTOGRAM_DIR");
        if (jsonPath.isEmpty() || outDirPath.isEmpty()) {
            return;
        }
        QFile file(jsonPath);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(jsonPath));
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!root.isEmpty());
        QVERIFY(QDir().mkpath(outDirPath));

        rawlab::HistogramItem item;
        for (auto it = root.begin(); it != root.end(); ++it) {
            const QJsonArray channels = it.value().toArray();
            QCOMPARE(channels.size(), 3);
            std::array<uint32_t, 768> bins{};
            uint64_t total = 0;
            for (int c = 0; c < 3; ++c) {
                const QJsonArray arr = channels[c].toArray();
                QCOMPARE(arr.size(), 256);
                for (int b = 0; b < 256; ++b) {
                    const uint32_t v = static_cast<uint32_t>(std::max(0.0, arr[b].toDouble()));
                    bins[static_cast<size_t>(c) * 256u + static_cast<size_t>(b)] = v;
                    if (c == 0) total += v;
                }
            }
            item.setBins(bins, 0u, 0u, static_cast<uint32_t>(std::min<uint64_t>(total, UINT32_MAX)));
            const QImage full = renderHistogramItem(item, 318.0, 76.0, 2.0);
            const QImage plot = full.copy(8, 10, 620, 136);
            QVERIFY(full.save(QDir(outDirPath).filePath(it.key() + QStringLiteral(".full.png"))));
            QVERIFY(plot.save(QDir(outDirPath).filePath(it.key() + QStringLiteral(".png"))));
        }
    }
};

QTEST_MAIN(HistogramItemTests)
#include "histogram_item_tests.moc"
