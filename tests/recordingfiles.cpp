#include "RecordingFiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeData>
#include <QProcess>
#include <QScopedPointer>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

class RecordingFilesTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(m_directory.isValid());
        m_ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        m_ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    }

    void mimeDataCarriesTheFileAndItsPath()
    {
        const QString path = m_directory.filePath(QStringLiteral("clip with space.webm"));
        QScopedPointer<QMimeData> mime(recordingMimeData(path));

        QCOMPARE(mime->urls(), QList<QUrl>{QUrl::fromLocalFile(path)});
        QVERIFY(mime->hasFormat(QStringLiteral("text/uri-list")));
        QCOMPARE(mime->text(), path);
        QCOMPARE(mime->data(QStringLiteral("x-special/gnome-copied-files")),
                 "copy\n" + QUrl::fromLocalFile(path).toEncoded());
    }

    void temporaryFileIsNewPrivateAndKeepsFolderAndExtension()
    {
        const QString path = m_directory.filePath(QStringLiteral("take.one.webm"));
        const QString neighbour = m_directory.filePath(QStringLiteral(".take.one.muting.webm"));
        writeFile(neighbour, "keep me");

        const QString first = createMutingTemporaryFile(path);
        const QString second = createMutingTemporaryFile(path);
        QVERIFY(!first.isEmpty());
        QVERIFY(!second.isEmpty());
        QVERIFY(first != second);

        const QFileInfo temporary(first);
        QCOMPARE(temporary.absolutePath(), QFileInfo(path).absolutePath());
        QCOMPARE(temporary.suffix(), QStringLiteral("webm"));
        QVERIFY(temporary.fileName().startsWith(QLatin1Char('.')));
        QCOMPARE(temporary.permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        QCOMPARE(readFile(neighbour), QByteArray("keep me"));

        QFile::remove(first);
        QFile::remove(second);
        QFile::remove(neighbour);
    }

    void muteStripsTheAudioInPlace()
    {
        const QString path = makeRecording(QStringLiteral("talk.webm"));
        if (path.isEmpty())
            QSKIP("ffmpeg cannot encode VP9 and Opus here");
        const QFile::Permissions permissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup;
        QVERIFY(QFile::setPermissions(path, permissions));
        const QDateTime modified = QFileInfo(path).lastModified();
        QVERIFY(hasAudio(path));

        RecordingMuter muter;
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        QSignalSpy probed(&muter, &RecordingMuter::audioProbed);
        muter.mute(path);
        QVERIFY(muter.muting(path));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);

        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(!muter.muting(path));
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(leftoverTemporaries(), QStringList());
        QVERIFY(!hasAudio(path));
        QCOMPARE(QFileInfo(path).lastModified(), modified);
        QCOMPARE(QFileInfo(path).permissions() & 0x7077, permissions & 0x7077);
        QCOMPARE(probed.size(), 1);
        QCOMPARE(probed.first().at(1).toBool(), false);
    }

    void muteKeepsSubtitles()
    {
        const QString path = makeRecording(QStringLiteral("captioned.mkv"), true);
        if (path.isEmpty())
            QSKIP("ffmpeg cannot encode VP9, Opus and SubRip here");
        QCOMPARE(streamCount(path, QStringLiteral("s")), 1);

        RecordingMuter muter;
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        muter.mute(path);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);

        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(!hasAudio(path));
        QCOMPARE(streamCount(path, QStringLiteral("v")), 1);
        QCOMPARE(streamCount(path, QStringLiteral("s")), 1);
    }

    void probeStartedBeforeMuteIsDropped()
    {
        const QString path = makeRecording(QStringLiteral("raced.webm"));
        if (path.isEmpty())
            QSKIP("ffmpeg cannot encode VP9 and Opus here");

        RecordingMuter muter;
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        QSignalSpy probed(&muter, &RecordingMuter::audioProbed);
        muter.probeAudio(path);
        muter.mute(path);
        muter.probeAudio(path);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        QTest::qWait(1000);

        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(probed.size(), 1);
        QCOMPARE(probed.first().at(1).toBool(), false);
    }

    void probeReportsAudioTracks()
    {
        const QString path = makeRecording(QStringLiteral("probe.webm"));
        if (path.isEmpty())
            QSKIP("ffmpeg cannot encode VP9 and Opus here");

        RecordingMuter muter;
        QSignalSpy probed(&muter, &RecordingMuter::audioProbed);
        muter.probeAudio(path);
        QTRY_COMPARE_WITH_TIMEOUT(probed.size(), 1, 10000);
        QCOMPARE(probed.first().at(0).toString(), path);
        QCOMPARE(probed.first().at(1).toBool(), true);
    }

    void missingFfmpegLeavesTheFileAlone()
    {
        const QString path = m_directory.filePath(QStringLiteral("untouched.webm"));
        writeFile(path, "original");

        RecordingMuter muter;
        muter.setPrograms({}, {});
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        muter.mute(path);

        QCOMPARE(finished.size(), 1);
        QVERIFY(finished.first().at(1).toString().contains(QStringLiteral("ffmpeg")));
        QCOMPARE(readFile(path), QByteArray("original"));
    }

    void unstartableFfmpegLeavesTheFileAlone()
    {
        const QString path = m_directory.filePath(QStringLiteral("unstartable.webm"));
        writeFile(path, "original");

        RecordingMuter muter;
        muter.setPrograms(m_directory.filePath(QStringLiteral("no-such-ffmpeg")), {});
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        muter.mute(path);

        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(!finished.first().at(1).toString().isEmpty());
        QVERIFY(!muter.muting(path));
        QCOMPARE(readFile(path), QByteArray("original"));
        QCOMPARE(leftoverTemporaries(), QStringList());
    }

    void failedMuteLeavesTheFileAlone()
    {
        if (m_ffmpeg.isEmpty())
            QSKIP("ffmpeg is not installed");
        const QString path = m_directory.filePath(QStringLiteral("broken.webm"));
        writeFile(path, "not a video");

        RecordingMuter muter;
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        muter.mute(path);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);

        QVERIFY(!finished.first().at(1).toString().isEmpty());
        QCOMPARE(readFile(path), QByteArray("not a video"));
        QCOMPARE(leftoverTemporaries(), QStringList());
    }

    void missingFileIsReported()
    {
        RecordingMuter muter;
        QSignalSpy finished(&muter, &RecordingMuter::muteFinished);
        muter.mute(m_directory.filePath(QStringLiteral("gone.webm")));

        QCOMPARE(finished.size(), 1);
        QVERIFY(!finished.first().at(1).toString().isEmpty());
    }

private:
    QString makeRecording(const QString &name, bool withSubtitles = false)
    {
        if (m_ffmpeg.isEmpty() || m_ffprobe.isEmpty())
            return {};
        const QString path = m_directory.filePath(name);
        QStringList arguments{
            QStringLiteral("-nostdin"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y"),
            QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc=size=64x48:rate=10"),
            QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=frequency=440"),
        };
        if (withSubtitles) {
            const QString captions = m_directory.filePath(QStringLiteral("captions.srt"));
            writeFile(captions, "1\n00:00:00,000 --> 00:00:00,900\nHello\n");
            arguments << QStringLiteral("-i") << captions
                      << QStringLiteral("-map") << QStringLiteral("0") << QStringLiteral("-map") << QStringLiteral("1")
                      << QStringLiteral("-map") << QStringLiteral("2") << QStringLiteral("-c:s") << QStringLiteral("srt");
        }
        arguments << QStringLiteral("-t") << QStringLiteral("1")
                  << QStringLiteral("-c:v") << QStringLiteral("libvpx-vp9")
                  << QStringLiteral("-deadline") << QStringLiteral("realtime")
                  << QStringLiteral("-cpu-used") << QStringLiteral("8")
                  << QStringLiteral("-c:a") << QStringLiteral("libopus")
                  << path;
        QProcess ffmpeg;
        ffmpeg.start(m_ffmpeg, arguments);
        if (!ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0)
            return {};
        return path;
    }

    bool hasAudio(const QString &path) const
    {
        return streamCount(path, QStringLiteral("a")) > 0;
    }

    int streamCount(const QString &path, const QString &type) const
    {
        QProcess probe;
        probe.start(m_ffprobe, {
            QStringLiteral("-v"), QStringLiteral("error"),
            QStringLiteral("-select_streams"), type,
            QStringLiteral("-show_entries"), QStringLiteral("stream=index"),
            QStringLiteral("-of"), QStringLiteral("csv=p=0"),
            path,
        });
        probe.waitForFinished(10000);
        const QByteArray output = probe.readAllStandardOutput().trimmed();
        return output.isEmpty() ? 0 : int(output.count('\n')) + 1;
    }

    QStringList leftoverTemporaries() const
    {
        return QDir(m_directory.path()).entryList({QStringLiteral("*.muting*")}, QDir::Files | QDir::Hidden);
    }

    static void writeFile(const QString &path, const QByteArray &contents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }

    static QByteArray readFile(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }

    QTemporaryDir m_directory;
    QString m_ffmpeg;
    QString m_ffprobe;
};

QTEST_GUILESS_MAIN(RecordingFilesTests)
#include "recordingfiles.moc"
