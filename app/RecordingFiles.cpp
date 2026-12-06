#include "RecordingFiles.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeData>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrl>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

QMimeData *recordingMimeData(const QString &path)
{
    const QUrl url = QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath());
    auto *mime = new QMimeData;
    mime->setUrls({url});
    mime->setText(url.toLocalFile());
    mime->setData(QStringLiteral("x-special/gnome-copied-files"), "copy\n" + url.toEncoded());
    return mime;
}

QString createMutingTemporaryFile(const QString &path)
{
    const QFileInfo info(path);
    QString name = QStringLiteral(".%1.XXXXXX.muting").arg(info.completeBaseName());
    if (!info.suffix().isEmpty())
        name += QLatin1Char('.') + info.suffix();
    QTemporaryFile file(info.dir().filePath(name));
    file.setAutoRemove(false);
    if (!file.open())
        return {};
    return file.fileName();
}

static bool copyOwnershipAndMode(const QString &from, const QString &to)
{
    struct stat original {};
    const QByteArray target = QFile::encodeName(to);
    if (::stat(QFile::encodeName(from).constData(), &original) != 0)
        return false;
    mode_t mode = original.st_mode & 07777;
    if (::chown(target.constData(), original.st_uid, original.st_gid) != 0)
        mode &= ~(S_IRWXG | S_IRWXO | S_ISGID);
    return ::chmod(target.constData(), mode) == 0;
}

RecordingMuter::RecordingMuter(QObject *parent)
    : QObject(parent)
    , m_ffmpeg(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")))
    , m_ffprobe(QStandardPaths::findExecutable(QStringLiteral("ffprobe")))
{
}

RecordingMuter::~RecordingMuter()
{
    for (const MuteJob &job : std::as_const(m_muteJobs)) {
        job.process->disconnect(this);
        job.process->kill();
        job.process->waitForFinished(500);
        QFile::remove(job.temporary);
    }
}

void RecordingMuter::setPrograms(const QString &ffmpeg, const QString &ffprobe)
{
    m_ffmpeg = ffmpeg;
    m_ffprobe = ffprobe;
}

void RecordingMuter::probeAudio(const QString &path)
{
    if (path.isEmpty() || m_ffprobe.isEmpty() || m_probeJobs.contains(path) || m_muteJobs.contains(path)
        || !QFileInfo::exists(path))
        return;

    auto *process = new QProcess(this);
    m_probeJobs.insert(path, process);
    connect(process, &QProcess::finished, this, [this, path, process](int exitCode, QProcess::ExitStatus status) {
        process->deleteLater();
        if (m_probeJobs.value(path) != process)
            return;
        m_probeJobs.remove(path);
        if (status != QProcess::NormalExit || exitCode != 0)
            return;
        emit audioProbed(path, !process->readAllStandardOutput().trimmed().isEmpty());
    });
    connect(process, &QProcess::errorOccurred, this, [this, path, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || m_probeJobs.value(path) != process)
            return;
        m_probeJobs.remove(path);
        process->deleteLater();
    });
    process->start(m_ffprobe, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-select_streams"), QStringLiteral("a"),
        QStringLiteral("-show_entries"), QStringLiteral("stream=index"),
        QStringLiteral("-of"), QStringLiteral("csv=p=0"),
        path,
    });
}

void RecordingMuter::mute(const QString &path)
{
    if (path.isEmpty() || m_muteJobs.contains(path))
        return;
    if (!QFileInfo::exists(path)) {
        emit muteFinished(path, QStringLiteral("The recording no longer exists."));
        return;
    }
    if (m_ffmpeg.isEmpty()) {
        emit muteFinished(path, QStringLiteral("Muting needs ffmpeg. Install it and try again."));
        return;
    }

    const QString temporary = createMutingTemporaryFile(path);
    if (temporary.isEmpty()) {
        emit muteFinished(path, QStringLiteral("Could not create a temporary file next to the recording."));
        return;
    }

    if (QProcess *probe = m_probeJobs.take(path)) {
        probe->disconnect(this);
        connect(probe, &QProcess::finished, probe, &QObject::deleteLater);
        probe->kill();
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    m_muteJobs.insert(path, {process, temporary});
    connect(process, &QProcess::finished, this, [this, path, process] { finishMute(path, process); });
    connect(process, &QProcess::errorOccurred, this, [this, path, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || m_muteJobs.value(path).process != process)
            return;
        const QString temporary = m_muteJobs.take(path).temporary;
        process->deleteLater();
        failMute(path, temporary, QStringLiteral("Could not start ffmpeg, so the audio was kept."));
    });
    emit muteStarted(path);
    process->start(m_ffmpeg, {
        QStringLiteral("-nostdin"),
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-y"),
        QStringLiteral("-i"), path,
        QStringLiteral("-map"), QStringLiteral("0"),
        QStringLiteral("-map"), QStringLiteral("-0:a"),
        QStringLiteral("-c"), QStringLiteral("copy"),
        temporary,
    });
}

void RecordingMuter::finishMute(const QString &path, QProcess *process)
{
    if (m_muteJobs.value(path).process != process)
        return;
    const QString temporary = m_muteJobs.take(path).temporary;
    process->deleteLater();

    if (process->exitStatus() != QProcess::NormalExit || process->exitCode() != 0) {
        const QList<QByteArray> lines = process->readAllStandardError().trimmed().split('\n');
        const QString detail = QString::fromLocal8Bit(lines.last()).trimmed();
        failMute(path, temporary, detail.isEmpty()
                           ? QStringLiteral("ffmpeg could not remove the audio, so the file is unchanged.")
                           : QStringLiteral("ffmpeg could not remove the audio, so the file is unchanged: %1").arg(detail));
        return;
    }

    if (QFileInfo(temporary).size() <= 0) {
        failMute(path, temporary, QStringLiteral("ffmpeg wrote an empty file, so the recording is unchanged."));
        return;
    }

    const QDateTime modified = QFileInfo(path).lastModified();
    QFile output(temporary);
    if (output.open(QIODevice::ReadWrite)) {
        output.setFileTime(modified, QFileDevice::FileModificationTime);
        output.close();
    }

    if (!copyOwnershipAndMode(path, temporary)) {
        failMute(path, temporary, QStringLiteral("Could not copy the recording's permissions, so it is unchanged."));
        return;
    }

    if (std::rename(QFile::encodeName(temporary).constData(), QFile::encodeName(path).constData()) != 0) {
        failMute(path, temporary, QStringLiteral("Could not replace the recording: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
        return;
    }

    emit audioProbed(path, false);
    emit muteFinished(path, {});
}

void RecordingMuter::failMute(const QString &path, const QString &temporary, const QString &error)
{
    QFile::remove(temporary);
    emit muteFinished(path, error);
}
