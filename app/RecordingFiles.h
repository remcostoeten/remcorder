#pragma once

#include <QHash>
#include <QObject>
#include <QString>

class QMimeData;
class QProcess;

QMimeData *recordingMimeData(const QString &path);
QString createMutingTemporaryFile(const QString &path);

class RecordingMuter final : public QObject
{
    Q_OBJECT

public:
    explicit RecordingMuter(QObject *parent = nullptr);
    ~RecordingMuter() override;

    void setPrograms(const QString &ffmpeg, const QString &ffprobe);
    bool muting(const QString &path) const { return m_muteJobs.contains(path); }
    QStringList mutingPaths() const { return m_muteJobs.keys(); }

    void probeAudio(const QString &path);
    void mute(const QString &path);

signals:
    void audioProbed(const QString &path, bool hasAudio);
    void muteStarted(const QString &path);
    void muteFinished(const QString &path, const QString &error);

private:
    void finishMute(const QString &path, QProcess *process);
    void failMute(const QString &path, const QString &temporary, const QString &error);

    struct MuteJob
    {
        QProcess *process = nullptr;
        QString temporary;
    };

    QString m_ffmpeg;
    QString m_ffprobe;
    QHash<QString, MuteJob> m_muteJobs;
    QHash<QString, QProcess *> m_probeJobs;
};
