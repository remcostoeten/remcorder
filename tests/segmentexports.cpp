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

constexpr double kTolerance = 0.2;

struct ProbedDurations
{
    double format = 0.0;
    double video = 0.0;
    double audio = -1.0;
    int audioStreams = 0;
};

bool run(const QString &program, const QStringList &arguments, QByteArray *output = nullptr)
{
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(120000) || process.exitStatus() != QProcess::NormalExit
        || process.exitCode() != 0) {
        qWarning().noquote() << program << arguments.join(QLatin1Char(' '))
                             << process.readAllStandardError();
        return false;
    }
    if (output)
        *output = process.readAllStandardOutput();
    return true;
}

ProbedDurations probe(const QString &path)
{
    QByteArray json;
    ProbedDurations durations;
    if (!run(QStandardPaths::findExecutable(QStringLiteral("ffprobe")),
             {QStringLiteral("-v"), QStringLiteral("error"),
              QStringLiteral("-show_entries"), QStringLiteral("format=duration:stream=codec_type,duration"),
              QStringLiteral("-of"), QStringLiteral("json"), path},
             &json))
        return durations;
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    durations.format = root.value(QStringLiteral("format")).toObject()
                           .value(QStringLiteral("duration")).toString().toDouble();
    for (const QJsonValue &value : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject stream = value.toObject();
        const double duration = stream.value(QStringLiteral("duration")).toString().toDouble();
        if (stream.value(QStringLiteral("codec_type")).toString() == QStringLiteral("audio")) {
            ++durations.audioStreams;
            durations.audio = duration;
        } else {
            durations.video = duration;
        }
    }
    return durations;
}

QList<Segment> demoTimeline()
{
    return {
        {0.0, 2.0, 1.0, false},
        {2.0, 4.0, 1.0, true},
        {4.0, 8.0, 4.0, false},
        {8.0, 10.0, 8.0, false},
    };
}

}

class SegmentExportsTests : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_directory;
    QString m_ffmpeg;
    QString m_withAudio;
    QString m_silent;

    QString output(const QString &name) const { return m_directory.filePath(name); }

private slots:
    void initTestCase()
    {
        m_ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (m_ffmpeg.isEmpty() || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty())
            QSKIP("FFmpeg is not installed");
        QVERIFY(m_directory.isValid());
        m_withAudio = output(QStringLiteral("with-audio.mp4"));
        m_silent = output(QStringLiteral("silent.mp4"));
        const QStringList video{
            QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y"),
            QStringLiteral("-f"), QStringLiteral("lavfi"),
            QStringLiteral("-i"), QStringLiteral("testsrc=size=320x240:rate=30:duration=10"),
        };
        const QStringList encode{
            QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-preset"), QStringLiteral("ultrafast"),
            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        };
        if (!run(m_ffmpeg, video + encode + QStringList{m_silent}))
            QSKIP("FFmpeg cannot encode libx264 test clips");
        QVERIFY(run(m_ffmpeg, video + QStringList{
            QStringLiteral("-f"), QStringLiteral("lavfi"),
            QStringLiteral("-i"), QStringLiteral("sine=frequency=440:duration=10"),
        } + encode + QStringList{QStringLiteral("-c:a"), QStringLiteral("aac"), QStringLiteral("-shortest"), m_withAudio}));
    }

    void videoExportCutsAndSpeedsUpWithAudio()
    {
        const QList<Segment> kept = keptSegments(demoTimeline(), 0.0, 10.0);
        QCOMPARE(outputSeconds(kept), 2.0 + 1.0 + 0.25);
        const QString path = output(QStringLiteral("video.mp4"));
        QVERIFY(run(m_ffmpeg, videoArguments({exportRange(m_withAudio, kept, 30.0), {}, "libx264",
                                               {QStringLiteral("-preset"), QStringLiteral("ultrafast")},
                                               0.5, 1, path})));
        const ProbedDurations durations = probe(path);
        QVERIFY2(qAbs(durations.video - 3.25) < kTolerance, qPrintable(QString::number(durations.video)));
        QCOMPARE(durations.audioStreams, 1);
        QVERIFY2(qAbs(durations.audio - 3.25) < kTolerance, qPrintable(QString::number(durations.audio)));
    }

    void videoExportOfASilentClipHasNoAudio()
    {
        const QList<Segment> kept = keptSegments(demoTimeline(), 1.0, 9.0);
        const QString path = output(QStringLiteral("silent-out.mp4"));
        QVERIFY(run(m_ffmpeg, videoArguments({exportRange(m_silent, kept, 30.0),
                                               QStringLiteral("fps=30.000,tmix=frames=2:weights=1 2"),
                                               "libx264", {QStringLiteral("-preset"), QStringLiteral("ultrafast")},
                                               1.0, 0, path})));
        const ProbedDurations durations = probe(path);
        QVERIFY2(qAbs(durations.video - outputSeconds(kept)) < kTolerance, qPrintable(QString::number(durations.video)));
        QCOMPARE(durations.audioStreams, 0);
    }

    void mutedVideoExportDropsAudio()
    {
        const QList<Segment> kept = keptSegments(demoTimeline(), 0.0, 10.0);
        const QString path = output(QStringLiteral("muted.mp4"));
        QVERIFY(run(m_ffmpeg, videoArguments({exportRange(m_withAudio, kept, 30.0), {}, "libx264",
                                               {QStringLiteral("-preset"), QStringLiteral("ultrafast")},
                                               0.0, 1, path})));
        const ProbedDurations durations = probe(path);
        QVERIFY(qAbs(durations.video - 3.25) < kTolerance);
        QCOMPARE(durations.audioStreams, 0);
    }

    void gifExportFollowsTheSegments()
    {
        const QList<Segment> kept = keptSegments(demoTimeline(), 0.0, 10.0);
        const QString path = output(QStringLiteral("clip.gif"));
        QVERIFY(run(m_ffmpeg, gifArguments({exportRange(m_withAudio, kept, 30.0), {}, 160, 10, path})));
        const ProbedDurations durations = probe(path);
        QVERIFY2(qAbs(durations.format - 3.25) < kTolerance, qPrintable(QString::number(durations.format)));
    }

    void sizeLimitExportFollowsTheSegments()
    {
        const QList<Segment> kept = keptSegments(demoTimeline(), 0.0, 10.0);
        const QString path = output(QStringLiteral("limited.mp4"));
        const SizeLimitPlan plan{exportRange(m_withAudio, kept, 30.0), {}, 400, kSizeLimitAudioKbps, 1.0,
                                 output(QStringLiteral("pass")), path, 1};
        QVERIFY(run(m_ffmpeg, sizeLimitPassArguments(plan, 1)));
        QVERIFY(run(m_ffmpeg, sizeLimitPassArguments(plan, 2)));
        const ProbedDurations durations = probe(path);
        QVERIFY2(qAbs(durations.video - 3.25) < kTolerance, qPrintable(QString::number(durations.video)));
        QCOMPARE(durations.audioStreams, 1);
        QVERIFY2(qAbs(durations.audio - 3.25) < kTolerance, qPrintable(QString::number(durations.audio)));
    }
};

QTEST_GUILESS_MAIN(SegmentExportsTests)
#include "segmentexports.moc"
