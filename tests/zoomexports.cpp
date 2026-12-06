#include "AutoZoom.h"
#include "ExportPresets.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

using namespace ExportPresets;

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 180;
constexpr double kRate = 30.0;
constexpr double kTolerance = 0.2;

struct Rgb
{
    int red = -1;
    int green = -1;
    int blue = -1;
};

bool run(const QString &program, const QStringList &arguments, QByteArray *output = nullptr)
{
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(120000) || process.exitStatus() != QProcess::NormalExit
        || process.exitCode() != 0) {
        qWarning().noquote() << program << arguments.join(QLatin1Char(' ')).left(2000)
                             << process.readAllStandardError();
        return false;
    }
    if (output)
        *output = process.readAllStandardOutput();
    return true;
}

QJsonObject probe(const QString &path)
{
    QByteArray json;
    run(QStandardPaths::findExecutable(QStringLiteral("ffprobe")),
        {QStringLiteral("-v"), QStringLiteral("error"),
         QStringLiteral("-select_streams"), QStringLiteral("v:0"),
         QStringLiteral("-show_entries"), QStringLiteral("format=duration:stream=width,height"),
         QStringLiteral("-of"), QStringLiteral("json"), path},
        &json);
    return QJsonDocument::fromJson(json).object();
}

double duration(const QString &path)
{
    return probe(path).value(QStringLiteral("format")).toObject()
        .value(QStringLiteral("duration")).toString().toDouble();
}

QSize frameSize(const QString &path)
{
    const QJsonObject stream = probe(path).value(QStringLiteral("streams")).toArray().first().toObject();
    return {stream.value(QStringLiteral("width")).toInt(), stream.value(QStringLiteral("height")).toInt()};
}

bool isWhite(const Rgb &color)
{
    return color.red > 215 && color.green > 215 && color.blue > 215;
}

bool isRed(const Rgb &color)
{
    return color.red > 200 && color.green < 50 && color.blue < 50;
}

bool isUnzoomed(const Rgb &color)
{
    return color.red > 90 && color.red < 170 && color.blue > 90 && color.blue < 170 && color.green < 140;
}

QList<AutoZoom::Keyframe> keyframes(double topLeftStart, double bottomRightStart)
{
    return AutoZoom::normalizedKeyframes({
        {topLeftStart, topLeftStart + 1.0, kWidth / 4.0, kHeight / 4.0, 2.0},
        {bottomRightStart, bottomRightStart + 1.0, kWidth * 3.0 / 4.0, kHeight * 3.0 / 4.0, 2.0},
    }, kWidth, kHeight);
}

}

class ZoomExportsTests : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_directory;
    QString m_ffmpeg;
    QString m_steady;
    QString m_variable;

    QString output(const QString &name) const { return m_directory.filePath(name); }

    Rgb sample(const QString &path, double seconds) const
    {
        QByteArray pixel;
        const bool ok = run(m_ffmpeg, {
            QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
            QStringLiteral("-ss"), QString::number(seconds, 'f', 3),
            QStringLiteral("-i"), path,
            QStringLiteral("-frames:v"), QStringLiteral("1"),
            QStringLiteral("-vf"), QStringLiteral("scale=1:1:flags=area"),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-pix_fmt"), QStringLiteral("rgb24"),
            QStringLiteral("-"),
        }, &pixel);
        if (!ok || pixel.size() < 3)
            return {};
        return {static_cast<uchar>(pixel.at(0)), static_cast<uchar>(pixel.at(1)), static_cast<uchar>(pixel.at(2))};
    }

    bool makeQuadrants(const QString &path, const QString &timing)
    {
        const QString tile = QStringLiteral("color=c=%1:s=%2x%3:r=30:d=10");
        QString graph;
        const QStringList colors{QStringLiteral("red"), QStringLiteral("green"),
                                 QStringLiteral("blue"), QStringLiteral("white")};
        for (int index = 0; index < colors.size(); ++index)
            graph += tile.arg(colors.at(index)).arg(kWidth / 2).arg(kHeight / 2)
                + QStringLiteral("[t%1];").arg(index);
        graph += QStringLiteral("[t0][t1][t2][t3]xstack=inputs=4:layout=0_0|w0_0|0_h0|w0_h0,%1[v]").arg(timing);
        return run(m_ffmpeg, {
            QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y"),
            QStringLiteral("-filter_complex"), graph,
            QStringLiteral("-map"), QStringLiteral("[v]"),
            QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-preset"), QStringLiteral("ultrafast"),
            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
            QStringLiteral("-fps_mode"), QStringLiteral("passthrough"),
            path,
        });
    }

    ExportRange zoomedRange(const QString &source, const QList<Segment> &timeline, double end,
                            const QList<AutoZoom::Keyframe> &zoom) const
    {
        const QList<Segment> kept = keptSegments(timeline, 0.0, end);
        ExportRange range = exportRange(source, kept, kRate);
        range.zoomFilter = AutoZoom::zoomFilter(zoom, range.startSeconds, range.durationSeconds,
                                                kWidth, kHeight, kRate);
        return range;
    }

    QStringList videoPlan(const ExportRange &range, const QString &path) const
    {
        return videoArguments({
            range, {}, QStringLiteral("libx264"),
            {QStringLiteral("-preset"), QStringLiteral("ultrafast"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p")},
            1.0, 0, path,
        });
    }

private slots:
    void initTestCase()
    {
        m_ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (m_ffmpeg.isEmpty() || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty())
            QSKIP("FFmpeg is not installed");
        QVERIFY(m_directory.isValid());
        m_steady = output(QStringLiteral("steady.mp4"));
        m_variable = output(QStringLiteral("variable.mp4"));
        if (!makeQuadrants(m_steady, QStringLiteral("null")))
            QSKIP("FFmpeg cannot encode libx264 test clips");
        QVERIFY(makeQuadrants(m_variable, QStringLiteral("setpts='if(gt(N,90),PTS+0.5/TB,PTS)'")));
        QVERIFY(qAbs(duration(m_variable) - 10.5) < kTolerance);
    }

    void plainExportZoomsAtSourceTimesOfAVariableRateClip()
    {
        const QString path = output(QStringLiteral("plain.mp4"));
        const ExportRange range = zoomedRange(m_variable, {}, 10.5, keyframes(1.0, 5.5));
        QVERIFY(!range.zoomFilter.isEmpty());
        QVERIFY(run(m_ffmpeg, videoPlan(range, path)));

        QVERIFY(qAbs(duration(path) - 10.5) < kTolerance);
        QCOMPARE(frameSize(path), QSize(kWidth, kHeight));
        QVERIFY(isUnzoomed(sample(path, 0.3)));
        QVERIFY(isRed(sample(path, 1.75)));
        QVERIFY(isUnzoomed(sample(path, 4.0)));
        QVERIFY(isWhite(sample(path, 6.25)));
        QVERIFY(isUnzoomed(sample(path, 8.0)));
    }

    void segmentedExportFollowsCutsAndSpeed()
    {
        const QList<Segment> timeline{
            {0.0, 2.0, 1.0, false},
            {2.0, 4.0, 1.0, true},
            {4.0, 8.0, 2.0, false},
            {8.0, 10.0, 1.0, false},
        };
        const QString path = output(QStringLiteral("segmented.mp4"));
        const ExportRange range = zoomedRange(m_steady, timeline, 10.0, keyframes(5.0, 8.4));
        QVERIFY(!range.segments.isEmpty());
        QVERIFY(run(m_ffmpeg, videoPlan(range, path)));

        QVERIFY(qAbs(duration(path) - 6.0) < kTolerance);
        QCOMPARE(frameSize(path), QSize(kWidth, kHeight));
        QVERIFY(isUnzoomed(sample(path, 1.9)));
        QVERIFY(isRed(sample(path, 2.875)));
        QVERIFY(isUnzoomed(sample(path, 3.8)));
        QVERIFY(isWhite(sample(path, 5.15)));
    }

    void trimmedExportOffsetsKeyframesByTheRangeStart()
    {
        const QString path = output(QStringLiteral("trimmed.mp4"));
        const ExportRange range = zoomedRange(m_steady, {{3.0, 9.0, 1.0, false}}, 10.0, keyframes(1.0, 5.5));
        QVERIFY(range.segments.isEmpty());
        QCOMPARE(range.startSeconds, 3.0);
        QVERIFY(run(m_ffmpeg, videoPlan(range, path)));

        QVERIFY(qAbs(duration(path) - 6.0) < kTolerance);
        QVERIFY(isUnzoomed(sample(path, 1.0)));
        QVERIFY(isWhite(sample(path, 3.25)));
    }

    void gifAndSizeLimitExportsKeepTheZoom()
    {
        const QList<Segment> timeline{{0.0, 3.0, 1.0, false}, {3.0, 5.0, 1.0, true}, {5.0, 7.0, 1.0, false}};
        const ExportRange range = zoomedRange(m_steady, timeline, 7.0, keyframes(0.5, 5.5));

        const QString gif = output(QStringLiteral("zoom.gif"));
        QVERIFY(run(m_ffmpeg, gifArguments({range, {}, 0, 10, gif})));
        QVERIFY(qAbs(duration(gif) - 5.0) < 0.3);
        QCOMPARE(frameSize(gif), QSize(kWidth, kHeight));
        QVERIFY(isRed(sample(gif, 1.25)));
        QVERIFY(isWhite(sample(gif, 4.25)));

        QTemporaryDir passes;
        QVERIFY(passes.isValid());
        const QString sized = output(QStringLiteral("zoom-10mb.mp4"));
        const SizeLimitPlan plan{range, {}, 400, 0, 1.0, passes.filePath(QStringLiteral("pass")), sized, 0};
        QVERIFY(run(m_ffmpeg, sizeLimitPassArguments(plan, 1)));
        QVERIFY(run(m_ffmpeg, sizeLimitPassArguments(plan, 2)));
        QVERIFY(qAbs(duration(sized) - 5.0) < kTolerance);
        QCOMPARE(frameSize(sized), QSize(kWidth, kHeight));
        QVERIFY(isRed(sample(sized, 1.25)));
        QVERIFY(isWhite(sample(sized, 4.25)));
    }
};

QTEST_GUILESS_MAIN(ZoomExportsTests)
#include "zoomexports.moc"
