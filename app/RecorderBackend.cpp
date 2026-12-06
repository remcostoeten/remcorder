#include "RecorderBackend.h"

#include "AutoZoom.h"
#include "Branding.h"
#include "ExportPresets.h"
#include "RecordingFiles.h"

#include <QAction>
#include <QApplication>
#include <QAudioDevice>
#include <QAudioSink>
#include <QAudioSource>
#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMediaDevices>
#include <QMenu>
#include <QMimeData>
#include <QMimeDatabase>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <unistd.h>

#include <cmath>
#include <utility>

namespace {
constexpr auto organization = "RemcoStoeten";
constexpr auto application = "Remcorder";

constexpr double kBlurPreviewSeconds = 2.0;

QString frameRateFilter(double frameRate)
{
    return QStringLiteral("fps=%1").arg(frameRate, 0, 'f', 3);
}

QString blendFilter(const QString &strength, double frameRate)
{
    double shutterMilliseconds = 50.0;
    if (strength == QStringLiteral("subtle"))
        shutterMilliseconds = 30.0;
    else if (strength == QStringLiteral("strong"))
        shutterMilliseconds = 85.0;
    const int frames = qBound(2, qRound(frameRate * shutterMilliseconds / 1000.0), 16);

    QStringList weights;
    for (int index = 1; index <= frames; ++index)
        weights.append(QString::number(index));
    return QStringLiteral("tmix=frames=%1:weights=%2")
        .arg(frames)
        .arg(weights.join(QLatin1Char(' ')));
}

// Screen recordings are variable frame rate; resampling to a constant rate first
// keeps the blend window a fixed length of time instead of spanning idle gaps.
QString motionBlurFilter(const QString &strength, double frameRate)
{
    return frameRateFilter(frameRate) + QLatin1Char(',') + blendFilter(strength, frameRate);
}

QStringList mediaInfoArguments(const QString &path)
{
    return {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-show_entries"), QStringLiteral("stream=codec_type,width,height"),
        QStringLiteral("-of"), QStringLiteral("json"),
        path,
    };
}

QVariantMap mediaInfoMap(const ExportPresets::MediaInfo &info)
{
    return QVariantMap{
        {QStringLiteral("width"), info.width},
        {QStringLiteral("height"), info.height},
        {QStringLiteral("audioStreams"), info.audioStreams},
    };
}

ExportPresets::MediaInfo mediaInfoFromMap(const QVariantMap &map)
{
    ExportPresets::MediaInfo info;
    info.width = map.value(QStringLiteral("width"), 0).toInt();
    info.height = map.value(QStringLiteral("height"), 0).toInt();
    info.audioStreams = map.value(QStringLiteral("audioStreams"), -1).toInt();
    return info;
}

QString freeOutputPath(const QDir &directory, const QString &stem, const QString &suffix)
{
    QString candidate = directory.filePath(QStringLiteral("%1.%2").arg(stem, suffix));
    int index = 2;
    while (QFileInfo::exists(candidate)) {
        candidate = directory.filePath(
            QStringLiteral("%1-%2.%3").arg(stem).arg(index++).arg(suffix));
    }
    return candidate;
}

double probeFrameRate(const QString &path)
{
    constexpr double fallback = 60.0;
    const QString ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffprobe.isEmpty())
        return fallback;

    QProcess probe;
    probe.start(ffprobe, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-select_streams"), QStringLiteral("v:0"),
        QStringLiteral("-show_entries"), QStringLiteral("stream=r_frame_rate"),
        QStringLiteral("-of"), QStringLiteral("csv=p=0"),
        path,
    });
    if (!probe.waitForFinished(3000))
        return fallback;

    const QList<QByteArray> parts = probe.readAllStandardOutput().trimmed().split('/');
    const double numerator = parts.value(0).toDouble();
    const double denominator = parts.size() > 1 ? parts.at(1).toDouble() : 1.0;
    if (numerator <= 0.0 || denominator <= 0.0)
        return fallback;
    return qBound(1.0, numerator / denominator, 240.0);
}

QByteArray renderTones(const QAudioFormat &format, const QList<QPair<double, int>> &tones)
{
    const double rate = format.sampleRate();
    const double fadeFrames = qMax(1.0, rate * 0.006);
    const int channels = format.channelCount();
    const bool isFloat = format.sampleFormat() == QAudioFormat::Float;

    QByteArray data;
    for (const auto &tone : tones) {
        const double frequency = tone.first;
        const int frames = static_cast<int>(rate * tone.second / 1000.0);
        for (int frame = 0; frame < frames; ++frame) {
            double amplitude = 0.0;
            if (frequency > 0.0) {
                const double fade = std::min({1.0, frame / fadeFrames, (frames - frame) / fadeFrames});
                amplitude = 0.3 * fade * std::sin(2.0 * M_PI * frequency * frame / rate);
            }
            for (int channel = 0; channel < channels; ++channel) {
                if (isFloat) {
                    const float value = static_cast<float>(amplitude);
                    data.append(reinterpret_cast<const char *>(&value), sizeof(value));
                } else {
                    const qint16 value = static_cast<qint16>(amplitude * 32767.0);
                    data.append(reinterpret_cast<const char *>(&value), sizeof(value));
                }
            }
        }
    }
    return data;
}

QString firstValue(const QVariantList &items, const QString &fallback)
{
    if (items.isEmpty())
        return fallback;
    return items.first().toMap().value(QStringLiteral("value")).toString();
}

constexpr int kWaveformSampleRate = 4000;
constexpr int kWaveformBlockSamples = 80;
constexpr int kWaveformBuckets = 480;

bool containsValue(const QVariantList &items, const QString &value)
{
    for (const QVariant &item : items) {
        if (item.toMap().value(QStringLiteral("value")).toString() == value)
            return true;
    }
    return false;
}
}

RecorderBackend::RecorderBackend(QObject *parent)
    : QObject(parent)
{
    const QStringList arguments = QCoreApplication::arguments();
    const qsizetype trimIndex = arguments.indexOf(QStringLiteral("--trim"));
    if (trimIndex >= 0 && trimIndex + 1 < arguments.size())
        m_initialTrimPath = QFileInfo(arguments.at(trimIndex + 1)).absoluteFilePath();
    m_startHidden = m_initialTrimPath.isEmpty()
        && arguments.contains(QStringLiteral("--tray"))
        && trayAvailable();

    m_shortcuts = new GlobalShortcuts(
        QStringLiteral("remcorder"),
        {{QStringLiteral("toggle-recording"), QStringLiteral("Start or stop recording"), QStringLiteral("LOGO+SHIFT+r")},
         {QStringLiteral("toggle-pause"), QStringLiteral("Pause or resume recording"), QStringLiteral("LOGO+SHIFT+p")},
         {QStringLiteral("save-replay"), QStringLiteral("Save instant replay"), QStringLiteral("LOGO+ALT+r")}},
        this);
    connect(m_shortcuts, &GlobalShortcuts::changed, this, &RecorderBackend::shortcutsChanged);
    connect(m_shortcuts, &GlobalShortcuts::activated, this, &RecorderBackend::triggerShortcut);
    connect(m_shortcuts, &GlobalShortcuts::failed, this, &RecorderBackend::setError);

    m_muter = new RecordingMuter(this);
    connect(m_muter, &RecordingMuter::muteStarted, this, &RecorderBackend::muteStateChanged);
    connect(m_muter, &RecordingMuter::audioProbed, this, [this](const QString &path, bool hasAudio) {
        if (m_audioTracks.value(path) == QVariant(hasAudio))
            return;
        m_audioTracks.insert(path, hasAudio);
        emit audioTracksChanged();
    });
    connect(m_muter, &RecordingMuter::muteFinished, this, [this](const QString &path, const QString &error) {
        emit muteStateChanged();
        emit muteFinished(path, error);
    });

    loadSettings();
    setupTray();
    connect(this, &RecorderBackend::settingsChanged, this, &RecorderBackend::scheduleProfilePush);
    connect(this, &RecorderBackend::countdownChanged, this, &RecorderBackend::updateTray);

    m_clockTimer = new QTimer(this);
    m_clockTimer->setInterval(250);
    connect(m_clockTimer, &QTimer::timeout, this, &RecorderBackend::tickClock);

    m_errorTimer = new QTimer(this);
    m_errorTimer->setSingleShot(true);
    m_errorTimer->setInterval(8000);
    connect(m_errorTimer, &QTimer::timeout, this, [this] {
        if (m_errorMessage != m_daemonError)
            setError({});
    });

    m_daemon = new DaemonClient(socketPath(), this);
    connect(m_daemon, &DaemonClient::stateReceived, this, &RecorderBackend::applyState);
    connect(m_daemon, &DaemonClient::keysReceived, this, &RecorderBackend::applyKeystrokes);
    connect(m_daemon, &DaemonClient::connectedChanged, this, &RecorderBackend::setServiceAvailable);
    connect(m_daemon, &DaemonClient::attemptFailed, this, [this] {
        if (m_serviceStartRequested)
            return;
        m_serviceStartRequested = true;
        startService();
    });

    QTimer::singleShot(0, this, [this] {
        refreshDevices();
        m_daemon->start();
    });
}

RecorderBackend::~RecorderBackend()
{
    if (m_clickHighlightActive)
        armClickEffect(false);
    stopMicMonitor();
    if (m_audioApplicationsProcess) {
        m_audioApplicationsProcess->disconnect(this);
        m_audioApplicationsProcess->kill();
        m_audioApplicationsProcess->waitForFinished(500);
    }
    if (m_cueSink)
        m_cueSink->stop();
    if (m_trimProcess && m_trimProcess->state() != QProcess::NotRunning) {
        m_trimProcess->terminate();
        if (!m_trimProcess->waitForFinished(1500)) {
            m_trimProcess->kill();
            m_trimProcess->waitForFinished(500);
        }
    }
    if (!m_trimTemporaryFile.isEmpty())
        QFile::remove(m_trimTemporaryFile);
    cancelWaveform();
    cancelBlurPreview();
}

bool RecorderBackend::trayAvailable() const
{
    return QSystemTrayIcon::isSystemTrayAvailable();
}

void RecorderBackend::setCaptureSource(const QString &value)
{
    if (value.isEmpty() || value == m_captureSource)
        return;
    m_captureSource = value;
    saveSetting(QStringLiteral("captureSource"), value);
    if (m_choosingSource || m_selectionReady)
        abandonCaptureSelection();
    emit settingsChanged();
}

QString RecorderBackend::captureRegionLabel() const
{
    if (m_captureRegion.isEmpty())
        return QStringLiteral("No region selected");

    QStringList parts = m_captureRegion.split(QLatin1Char('+'));
    if (parts.size() != 3)
        return m_captureRegion;
    return QStringLiteral("%1 px at %2, %3")
        .arg(parts[0].replace(QLatin1Char('x'), QStringLiteral(" × ")),
             parts.at(1),
             parts.at(2));
}

void RecorderBackend::setCaptureRegionFromRect(qreal x,
                                               qreal y,
                                               qreal width,
                                               qreal height,
                                               qreal devicePixelRatio)
{
    // Wayland compositors hand out logical coordinates, X11 hands out device pixels,
    // and gpu-screen-recorder speaks whichever the session uses.
    const qreal scale = QGuiApplication::platformName().contains(QStringLiteral("wayland"))
        ? 1.0
        : (devicePixelRatio > 0 ? devicePixelRatio : 1.0);

    const int scaledWidth = qRound(width * scale);
    const int scaledHeight = qRound(height * scale);
    if (scaledWidth < 16 || scaledHeight < 16) {
        setError(QStringLiteral("That region is too small; drag a larger area."));
        return;
    }

    const QString region = QStringLiteral("%1x%2+%3+%4")
        .arg(scaledWidth)
        .arg(scaledHeight)
        .arg(qRound(x * scale))
        .arg(qRound(y * scale));
    if (region == m_captureRegion && m_captureSource == QStringLiteral("region"))
        return;

    m_captureRegion = region;
    m_captureSource = QStringLiteral("region");
    saveSetting(QStringLiteral("captureRegion"), region);
    saveSetting(QStringLiteral("captureSource"), m_captureSource);
    setError({});
    emit settingsChanged();
}

void RecorderBackend::clearCaptureRegion()
{
    if (m_captureRegion.isEmpty())
        return;
    m_captureRegion.clear();
    saveSetting(QStringLiteral("captureRegion"), m_captureRegion);
    emit settingsChanged();
}

void RecorderBackend::setDesktopAudioEnabled(bool value)
{
    if (value == m_desktopAudioEnabled)
        return;
    m_desktopAudioEnabled = value;
    saveSetting(QStringLiteral("desktopAudioEnabled"), value);
    emit settingsChanged();
}

void RecorderBackend::setMicrophoneEnabled(bool value)
{
    if (value == m_microphoneEnabled)
        return;
    m_microphoneEnabled = value;
    saveSetting(QStringLiteral("microphoneEnabled"), value);
    emit settingsChanged();
    syncMicMonitor();
}

void RecorderBackend::setOutputDevice(const QString &value)
{
    if (value.isEmpty() || value == m_outputDevice)
        return;
    m_outputDevice = value;
    saveSetting(QStringLiteral("outputDevice"), value);
    emit settingsChanged();
}

void RecorderBackend::setInputDevice(const QString &value)
{
    if (value.isEmpty() || value == m_inputDevice)
        return;
    m_inputDevice = value;
    saveSetting(QStringLiteral("inputDevice"), value);
    emit settingsChanged();
    if (micMonitorActive()) {
        stopMicMonitor();
        startMicMonitor();
    }
    loadMicGain();
}

void RecorderBackend::setApplicationAudioMode(const QString &value)
{
    static const QStringList modes{QStringLiteral("all"), QStringLiteral("only"), QStringLiteral("except")};
    if (!modes.contains(value) || value == m_applicationAudioMode)
        return;
    m_applicationAudioMode = value;
    saveSetting(QStringLiteral("applicationAudioMode"), value);
    emit settingsChanged();
}

void RecorderBackend::setApplicationAudioName(const QString &value)
{
    const QString name = value.trimmed();
    if (name.isEmpty() || name == m_applicationAudioName)
        return;
    m_applicationAudioName = name;
    saveSetting(QStringLiteral("applicationAudioName"), name);
    emit settingsChanged();
    emit audioApplicationsChanged();
}

QVariantList RecorderBackend::audioApplications() const
{
    QVariantList result;
    for (const QString &name : m_audioApplications) {
        const bool selected = name.compare(m_applicationAudioName, Qt::CaseInsensitive) == 0;
        result.append(QVariantMap{
            {QStringLiteral("value"), selected ? m_applicationAudioName : name},
            {QStringLiteral("name"), name},
        });
    }
    if (!m_applicationAudioName.isEmpty()
        && !m_audioApplications.contains(m_applicationAudioName, Qt::CaseInsensitive)) {
        result.prepend(QVariantMap{
            {QStringLiteral("value"), m_applicationAudioName},
            {QStringLiteral("name"), QStringLiteral("%1 (not playing)").arg(m_applicationAudioName)},
        });
    }
    return result;
}

void RecorderBackend::refreshAudioApplications()
{
    if (m_audioApplicationsProcess)
        return;
    auto *process = new QProcess(this);
    m_audioApplicationsProcess = process;
    const auto finish = [this, process](bool succeeded) {
        if (m_audioApplicationsProcess != process)
            return;
        m_audioApplicationsProcess = nullptr;
        process->deleteLater();
        if (succeeded) {
            QStringList names;
            const QStringList lines = QString::fromUtf8(process->readAllStandardOutput())
                                          .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &line : lines) {
                const QString name = line.trimmed();
                if (!name.isEmpty() && !names.contains(name, Qt::CaseInsensitive))
                    names << name;
            }
            m_audioApplications = names;
        }
        emit audioApplicationsChanged();
    };
    connect(process, &QProcess::finished, this, [finish](int exitCode, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit && exitCode == 0);
    });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(false);
    });
    QTimer::singleShot(3000, process, [process] { process->kill(); });
    process->start(QStringLiteral("gpu-screen-recorder"), {QStringLiteral("--list-application-audio")});
    emit audioApplicationsChanged();
}

void RecorderBackend::setQualityPreset(const QString &value)
{
    if (value.isEmpty() || value == m_qualityPreset)
        return;
    m_qualityPreset = value;
    saveSetting(QStringLiteral("qualityPreset"), value);
    emit settingsChanged();
}

void RecorderBackend::setOutputDirectory(const QString &value)
{
    const QString clean = QDir::cleanPath(value);
    if (clean.isEmpty() || clean == m_outputDirectory)
        return;
    m_outputDirectory = clean;
    saveSetting(QStringLiteral("outputDirectory"), clean);
    emit settingsChanged();
}

void RecorderBackend::setCaptureCursor(bool value)
{
    if (value == m_captureCursor)
        return;
    m_captureCursor = value;
    saveSetting(QStringLiteral("captureCursor"), value);
    emit settingsChanged();
}

void RecorderBackend::setSoundCuesEnabled(bool value)
{
    if (value == m_soundCuesEnabled)
        return;
    m_soundCuesEnabled = value;
    saveSetting(QStringLiteral("soundCuesEnabled"), value);
    if (value)
        playCue({{880.0, 70}});
    emit settingsChanged();
}

void RecorderBackend::setShowKeystrokes(bool value)
{
    if (value == m_showKeystrokes)
        return;
    m_showKeystrokes = value;
    saveSetting(QStringLiteral("showKeystrokes"), value);
    if (!value)
        clearKeystrokes();
    syncKeystrokes();
    pushKeystrokeOptions();
    updateTray();
    emit settingsChanged();
}

void RecorderBackend::setKeystrokePlacement(const QString &value)
{
    const QString clean = value == QStringLiteral("floating")
        ? QStringLiteral("floating")
        : QStringLiteral("pill");
    if (clean == m_keystrokePlacement)
        return;
    m_keystrokePlacement = clean;
    saveSetting(QStringLiteral("keystrokePlacement"), clean);
    emit settingsChanged();
}

namespace {

QString oneOf(const QString &value, const QStringList &allowed, const QString &fallback)
{
    return allowed.contains(value) ? value : fallback;
}

}

namespace {

constexpr auto kwinService = "org.kde.KWin";
constexpr auto effectsPath = "/Effects";
constexpr auto effectsInterface = "org.kde.kwin.Effects";
constexpr auto clickEffect = "mouseclick";

QDBusInterface kwinEffects()
{
    return QDBusInterface(QLatin1String(kwinService), QLatin1String(effectsPath),
                          QLatin1String(effectsInterface), QDBusConnection::sessionBus());
}

}

/**
 * KWin's mouseclick effect exists for exactly this ("useful for
 * screenrecordings/presentations"), and drawing our own is not an option: a
 * click-through overlay never receives pointer events, so a Wayland client
 * cannot know where the cursor is.
 */
bool RecorderBackend::clickHighlightSupported() const
{
    auto effects = kwinEffects();
    if (!effects.isValid())
        return false;
    const QDBusReply<bool> reply = effects.call(QStringLiteral("isEffectSupported"),
                                                QLatin1String(clickEffect));
    return reply.isValid() && reply.value();
}

// The effect only exposes a stateless toggle shortcut, but it reports its state
// in the support dump, so the toggle can be driven to a known value.
bool RecorderBackend::clickEffectArmed() const
{
    auto effects = kwinEffects();
    if (!effects.isValid())
        return false;
    const QDBusReply<QString> reply = effects.call(QStringLiteral("supportInformation"),
                                                   QLatin1String(clickEffect));
    if (!reply.isValid())
        return false;
    for (const QString &line : reply.value().split(QLatin1Char('\n'))) {
        if (line.trimmed().startsWith(QLatin1String("enabled:")))
            return line.trimmed().endsWith(QLatin1String("true"));
    }
    return false;
}

void RecorderBackend::armClickEffect(bool armed)
{
    auto effects = kwinEffects();
    if (!effects.isValid())
        return;

    if (armed) {
        const QDBusReply<bool> loaded = effects.call(QStringLiteral("isEffectLoaded"),
                                                     QLatin1String(clickEffect));
        if (loaded.isValid() && !loaded.value()) {
            seedClickEffectDefaults();
            effects.call(QStringLiteral("loadEffect"), QLatin1String(clickEffect));
            m_clickEffectLoadedHere = true;
        }
    }

    if (clickEffectArmed() != armed) {
        QDBusInterface(QStringLiteral("org.kde.kglobalaccel"),
                       QStringLiteral("/component/kwin"),
                       QStringLiteral("org.kde.kglobalaccel.Component"),
                       QDBusConnection::sessionBus())
            .call(QStringLiteral("invokeShortcut"), QStringLiteral("ToggleMouseClick"));
    }

    // Leaving an effect loaded that the user never enabled themselves would show
    // up in their System Settings as ours.
    if (!armed && m_clickEffectLoadedHere) {
        effects.call(QStringLiteral("unloadEffect"), QLatin1String(clickEffect));
        m_clickEffectLoadedHere = false;
    }
}

// A 20px ring one pixel wide is what KWin ships and is invisible on a 4K screen,
// so give the effect usable defaults the first time. An existing group means the
// user has their own settings and they are left alone.
void RecorderBackend::seedClickEffectDefaults() const
{
    if (QStandardPaths::findExecutable(QStringLiteral("kwriteconfig6")).isEmpty())
        return;
    QSettings kwin(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                       + QStringLiteral("/kwinrc"),
                   QSettings::IniFormat);
    if (kwin.childGroups().contains(QStringLiteral("Effect-mouseclick")))
        return;

    const QList<QPair<QString, QString>> defaults{
        {QStringLiteral("RingSize"), QStringLiteral("60")},
        {QStringLiteral("LineWidth"), QStringLiteral("4")},
        {QStringLiteral("RingCount"), QStringLiteral("3")},
        {QStringLiteral("ShowText"), QStringLiteral("false")},
    };
    for (const auto &[key, value] : defaults) {
        QProcess::execute(QStringLiteral("kwriteconfig6"),
                          {QStringLiteral("--file"), QStringLiteral("kwinrc"),
                           QStringLiteral("--group"), QStringLiteral("Effect-mouseclick"),
                           QStringLiteral("--key"), key, value});
    }
    // reconfigureEffect only re-reads KWin's in-memory config; the values above
    // were written to the file by another process, so KWin has to reload first.
    QDBusInterface(QLatin1String(kwinService), QStringLiteral("/KWin"),
                   QLatin1String(kwinService), QDBusConnection::sessionBus())
        .call(QStringLiteral("reconfigure"));
    kwinEffects().call(QStringLiteral("reconfigureEffect"), QLatin1String(clickEffect));
}

void RecorderBackend::syncClickHighlight()
{
    const bool wanted = m_recording && m_highlightClicks;
    if (wanted == m_clickHighlightActive)
        return;
    m_clickHighlightActive = wanted;
    armClickEffect(wanted);
}

void RecorderBackend::setHighlightClicks(bool value)
{
    if (value == m_highlightClicks)
        return;
    m_highlightClicks = value;
    saveSetting(QStringLiteral("highlightClicks"), value);
    syncClickHighlight();
    emit settingsChanged();
}

void RecorderBackend::setWebcamEnabled(bool value)
{
    if (value == m_webcamEnabled)
        return;
    m_webcamEnabled = value;
    saveSetting(QStringLiteral("webcamEnabled"), value);
    emit settingsChanged();
}

void RecorderBackend::setWebcamShape(const QString &value)
{
    const QString clean = oneOf(value, {QStringLiteral("circle"), QStringLiteral("square")},
                                QStringLiteral("circle"));
    if (clean == m_webcamShape)
        return;
    m_webcamShape = clean;
    saveSetting(QStringLiteral("webcamShape"), clean);
    emit settingsChanged();
}

void RecorderBackend::setWebcamCorner(const QString &value)
{
    const QString clean = oneOf(value,
                                {QStringLiteral("topLeft"), QStringLiteral("topRight"),
                                 QStringLiteral("bottomLeft"), QStringLiteral("bottomRight")},
                                QStringLiteral("bottomRight"));
    if (clean == m_webcamCorner)
        return;
    m_webcamCorner = clean;
    saveSetting(QStringLiteral("webcamCorner"), clean);
    emit settingsChanged();
}

void RecorderBackend::setWebcamSize(const QString &value)
{
    const QString clean = oneOf(value,
                                {QStringLiteral("small"), QStringLiteral("medium"), QStringLiteral("large")},
                                QStringLiteral("medium"));
    if (clean == m_webcamSize)
        return;
    m_webcamSize = clean;
    saveSetting(QStringLiteral("webcamSize"), clean);
    emit settingsChanged();
}

void RecorderBackend::setWebcamDevice(const QString &value)
{
    if (value == m_webcamDevice)
        return;
    m_webcamDevice = value;
    saveSetting(QStringLiteral("webcamDevice"), value);
    emit settingsChanged();
}

void RecorderBackend::setWebcamMirrored(bool value)
{
    if (value == m_webcamMirrored)
        return;
    m_webcamMirrored = value;
    saveSetting(QStringLiteral("webcamMirrored"), value);
    emit settingsChanged();
}

void RecorderBackend::pushKeystrokeOptions()
{
    if (!m_recording)
        return;
    const QJsonObject options{
        {QStringLiteral("keystrokes"), m_showKeystrokes},
        {QStringLiteral("keystroke_hold"), m_keystrokeHoldSeconds},
    };
    sendCommand({
        {QStringLiteral("action"), QStringLiteral("keystrokes")},
        {QStringLiteral("options"), options},
    }, 1500);
}

void RecorderBackend::setKeystrokeHoldSeconds(double value)
{
    const double clamped = qBound(0.5, value, 15.0);
    if (qFuzzyCompare(clamped, m_keystrokeHoldSeconds))
        return;
    m_keystrokeHoldSeconds = clamped;
    saveSetting(QStringLiteral("keystrokeHoldSeconds"), clamped);
    pushKeystrokeOptions();
    emit settingsChanged();
}

void RecorderBackend::syncKeystrokes()
{
    if (m_recording && m_showKeystrokes) {
        processKeystrokes();
        return;
    }
    if (m_keystrokeFadeTimer)
        m_keystrokeFadeTimer->stop();
    clearKeystrokes();
}

void RecorderBackend::applyKeystrokes(const QJsonObject &snapshot)
{
    m_keystrokeSnapshot = snapshot;
    if (m_recording && m_showKeystrokes)
        processKeystrokes();
}

void RecorderBackend::clearKeystrokes()
{
    m_keystrokeProcessed = {};
    m_keystrokeCutoffId = 0;
    const bool hadContent = !m_keystrokeTokens.isEmpty() || m_keystrokesVisible;
    m_keystrokeTokens.clear();
    m_keystrokesVisible = false;
    if (hadContent)
        emit keystrokesChanged();
}

void RecorderBackend::processKeystrokes()
{
    bool changed = false;
    if (m_keystrokeSnapshot != m_keystrokeProcessed) {
        m_keystrokeProcessed = m_keystrokeSnapshot;
        const QJsonObject &snapshot = m_keystrokeSnapshot;
        QVariantList tokens;
        for (const QJsonValue &entry : snapshot.value(QStringLiteral("tokens")).toArray()) {
            const QJsonObject token = entry.toObject();
            const qint64 id = token.value(QStringLiteral("id")).toInteger();
            if (id <= m_keystrokeCutoffId)
                continue;
            tokens.append(QVariantMap{
                {QStringLiteral("tokenId"), id},
                {QStringLiteral("text"), token.value(QStringLiteral("text")).toString()},
                {QStringLiteral("count"), token.value(QStringLiteral("count")).toInt()},
            });
        }
        const double hold = snapshot.value(QStringLiteral("hold_seconds")).toDouble();
        if (hold > 0)
            m_keystrokeHoldMs = int(hold * 1000);
        const QDateTime stamp = QDateTime::fromString(
            snapshot.value(QStringLiteral("updated_at")).toString(), Qt::ISODateWithMs);
        if (stamp.isValid())
            m_keystrokeUpdatedMs = stamp.toMSecsSinceEpoch();
        const QString error = snapshot.value(QStringLiteral("error")).toString();
        if (error != m_keystrokeError) {
            m_keystrokeError = error;
            changed = true;
        }
        if (tokens != m_keystrokeTokens) {
            m_keystrokeTokens = tokens;
            changed = true;
        }
    }

    const bool faded = QDateTime::currentMSecsSinceEpoch() - m_keystrokeUpdatedMs > m_keystrokeHoldMs;
    const bool visible = !m_keystrokeTokens.isEmpty() && !faded;
    if (visible != m_keystrokesVisible) {
        m_keystrokesVisible = visible;
        changed = true;
    }
    // Once the row has faded, anything still in the snapshot belongs to the old
    // row; drop it so the next key starts a fresh row at the left edge.
    if (faded && !m_keystrokeTokens.isEmpty()) {
        for (const QVariant &token : std::as_const(m_keystrokeTokens))
            m_keystrokeCutoffId = qMax(m_keystrokeCutoffId, token.toMap().value(QStringLiteral("tokenId")).toLongLong());
        m_keystrokeTokens.clear();
        changed = true;
    }
    if (m_keystrokesVisible) {
        if (!m_keystrokeFadeTimer) {
            m_keystrokeFadeTimer = new QTimer(this);
            m_keystrokeFadeTimer->setSingleShot(true);
            connect(m_keystrokeFadeTimer, &QTimer::timeout, this, &RecorderBackend::processKeystrokes);
        }
        const qint64 remaining = m_keystrokeUpdatedMs + m_keystrokeHoldMs - QDateTime::currentMSecsSinceEpoch();
        m_keystrokeFadeTimer->start(int(qBound(qint64(0), remaining, qint64(m_keystrokeHoldMs))) + 20);
    }
    if (changed)
        emit keystrokesChanged();
}

void RecorderBackend::setStartDelaySeconds(int value)
{
    const int clamped = qBound(0, value, 30);
    if (clamped == m_startDelaySeconds)
        return;
    m_startDelaySeconds = clamped;
    saveSetting(QStringLiteral("startDelaySeconds"), clamped);
    emit settingsChanged();
}

void RecorderBackend::startRecording()
{
    if (m_choosingSource) {
        abandonCaptureSelection();
        return;
    }
    if (m_countdownRemaining > 0) {
        cancelCountdown();
        return;
    }
    if (m_processingTrim) {
        setError(QStringLiteral("Wait for post-processing to finish before starting another recording."));
        return;
    }
    if (m_captureSource == QStringLiteral("region") && m_captureRegion.isEmpty()) {
        setError(QStringLiteral("Drag a region to capture before recording."));
        return;
    }
    if (!m_recording && m_captureSource == QStringLiteral("portal") && !m_selectionReady) {
        if (prepareCaptureSelection())
            return;
    }
    beginRecording();
}

void RecorderBackend::syncCountdown(qint64 remainingMilliseconds)
{
    if (remainingMilliseconds <= 0) {
        if (m_countdownTimer)
            m_countdownTimer->stop();
        if (m_countdownRemaining != 0) {
            m_countdownRemaining = 0;
            emit countdownChanged();
        }
        return;
    }
    if (!m_countdownTimer) {
        m_countdownTimer = new QTimer(this);
        m_countdownTimer->setInterval(100);
        connect(m_countdownTimer, &QTimer::timeout, this, &RecorderBackend::updateCountdown);
    }
    m_countdownEndsAt = QDateTime::currentMSecsSinceEpoch() + remainingMilliseconds;
    m_countdownTimer->start();
    updateCountdown();
}

void RecorderBackend::updateCountdown()
{
    const qint64 left = m_countdownEndsAt - QDateTime::currentMSecsSinceEpoch();
    const int remaining = left > 0 ? int((left + 999) / 1000) : 0;
    if (remaining == 0)
        m_countdownTimer->stop();
    if (remaining == m_countdownRemaining)
        return;
    m_countdownRemaining = remaining;
    emit countdownChanged();
    if (remaining > 0)
        playCountdownTick(remaining == 1);
}

bool RecorderBackend::prepareCaptureSelection()
{
    m_startAfterSelection = true;
    sendCommand({{QStringLiteral("action"), QStringLiteral("prepare-selection")}}, 4000,
                [this](const DaemonReply &reply) {
                    if (!m_startAfterSelection)
                        return;
                    const bool selecting = reply.state.value(QStringLiteral("selecting")).toBool();
                    if (reply.ok && selecting)
                        return;
                    m_startAfterSelection = false;
                    beginRecording();
                });
    return true;
}

void RecorderBackend::abandonCaptureSelection()
{
    m_startAfterSelection = false;
    sendCommand({{QStringLiteral("action"), QStringLiteral("cancel-selection")}}, 4000);
}

void RecorderBackend::cancelCountdown()
{
    if (m_countdownRemaining == 0)
        return;
    sendCommand({{QStringLiteral("action"), QStringLiteral("stop")}}, 1500);
}

QJsonObject RecorderBackend::recordingOptions() const
{
    QStringList audio;
    if (m_desktopAudioEnabled && m_applicationAudioMode != QStringLiteral("all")
        && !m_applicationAudioName.isEmpty()) {
        const QString prefix = m_applicationAudioMode == QStringLiteral("except")
            ? QStringLiteral("app-inverse:")
            : QStringLiteral("app:");
        audio << prefix + m_applicationAudioName;
    } else if (m_desktopAudioEnabled) {
        audio << m_outputDevice;
    }
    if (m_microphoneEnabled)
        audio << m_inputDevice;

    QString codec = QStringLiteral("vp9");
    QString quality = QStringLiteral("very_high");
    int fps = 60;
    if (m_qualityPreset == QStringLiteral("crisp")) {
        codec = QStringLiteral("vp9");
        quality = QStringLiteral("ultra");
    } else if (m_qualityPreset == QStringLiteral("compact")) {
        codec = QStringLiteral("vp9");
        quality = QStringLiteral("high");
        fps = 30;
    }

    QJsonObject options{
        {QStringLiteral("capture"), m_captureSource},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("audio"), audio.join(QLatin1Char('|'))},
        {QStringLiteral("codec"), codec},
        {QStringLiteral("quality"), quality},
        {QStringLiteral("output_directory"), m_outputDirectory},
        {QStringLiteral("cursor"), m_captureCursor},
        {QStringLiteral("keystrokes"), m_showKeystrokes},
        {QStringLiteral("keystroke_hold"), m_keystrokeHoldSeconds},
        {QStringLiteral("start_delay"), double(m_startDelaySeconds)},
        {QStringLiteral("replay_seconds"), m_replaySeconds},
    };
    if (m_captureSource == QStringLiteral("region"))
        options.insert(QStringLiteral("region"), m_captureRegion);
    return options;
}

void RecorderBackend::scheduleProfilePush()
{
    if (!m_profileTimer) {
        m_profileTimer = new QTimer(this);
        m_profileTimer->setSingleShot(true);
        m_profileTimer->setInterval(400);
        connect(m_profileTimer, &QTimer::timeout, this, &RecorderBackend::pushProfile);
    }
    m_profileTimer->start();
}

void RecorderBackend::pushProfile()
{
    if (!m_serviceAvailable)
        return;
    QJsonObject profile = recordingOptions();
    if (m_captureSource == QStringLiteral("region") && m_captureRegion.isEmpty()) {
        profile.remove(QStringLiteral("capture"));
        profile.remove(QStringLiteral("region"));
    }
    if (profile == m_pushedProfile)
        return;
    if (m_profilePushInFlight) {
        scheduleProfilePush();
        return;
    }
    m_profilePushInFlight = true;
    m_daemon->send({
        {QStringLiteral("action"), QStringLiteral("configure")},
        {QStringLiteral("options"), profile},
    }, [this, profile](const DaemonReply &reply) {
        m_profilePushInFlight = false;
        if (reply.delivered)
            m_pushedProfile = profile;
        else if (m_serviceAvailable)
            scheduleProfilePush();
    });
}

void RecorderBackend::beginRecording()
{
    if (m_desktopAudioEnabled || m_microphoneEnabled)
        refreshDevices();

    QJsonObject options = recordingOptions();
    if (m_captureSource == QStringLiteral("portal"))
        options.insert(QStringLiteral("restore_portal_session"), m_selectionReady);
    m_activeCodec = options.value(QStringLiteral("codec")).toString();
    sendCommand({
        {QStringLiteral("action"), QStringLiteral("start")},
        {QStringLiteral("options"), options},
    }, 3000);
}

void RecorderBackend::stopRecording()
{
    if (m_countdownRemaining > 0) {
        cancelCountdown();
        return;
    }
    sendCommand({{QStringLiteral("action"), QStringLiteral("stop")}}, 13000);
}

void RecorderBackend::discardRecording()
{
    if (m_countdownRemaining > 0) {
        cancelCountdown();
        return;
    }
    if (!m_recording)
        return;
    sendCommand({{QStringLiteral("action"), QStringLiteral("discard")}}, 13000,
                [this](const DaemonReply &reply) {
                    if (!reply.ok || reply.state.value(QStringLiteral("recording")).toBool())
                        return;
                    playDiscardCue();
                    m_lastNotificationPath.clear();
                    if (m_tray)
                        m_tray->showMessage(QStringLiteral("Recording discarded"),
                                            QStringLiteral("Nothing was saved."),
                                            QSystemTrayIcon::Information, 4000);
                });
}

void RecorderBackend::togglePause()
{
    sendCommand({{QStringLiteral("action"), QStringLiteral("toggle-pause")}}, 1500);
}

void RecorderBackend::setReplaySeconds(int value)
{
    const int clean = value <= 15 ? 15 : value <= 30 ? 30 : value <= 60 ? 60 : 120;
    if (clean == m_replaySeconds)
        return;
    m_replaySeconds = clean;
    saveSetting(QStringLiteral("replaySeconds"), clean);
    emit settingsChanged();
    updateTray();
    if (!m_replayArmed)
        return;
    m_replayRestartPending = true;
    sendCommand({{QStringLiteral("action"), QStringLiteral("replay-stop")}}, 13000,
                [this](const DaemonReply &reply) {
                    const bool restart = std::exchange(m_replayRestartPending, false);
                    if (!reply.ok || !restart)
                        return;
                    applyState(reply.state);
                    setReplayArmed(true);
                });
}

void RecorderBackend::setReplayArmed(bool armed)
{
    if (!armed) {
        m_replayRestartPending = false;
        if (m_replayArmed)
            sendCommand({{QStringLiteral("action"), QStringLiteral("replay-stop")}}, 13000);
        return;
    }
    if (m_replayArmed || m_recording || m_countdownRemaining > 0)
        return;
    if (m_captureSource == QStringLiteral("region") && m_captureRegion.isEmpty()) {
        setError(QStringLiteral("Drag a region to capture before turning on instant replay."));
        updateTray();
        return;
    }
    if (m_desktopAudioEnabled || m_microphoneEnabled)
        refreshDevices();
    QJsonObject options = recordingOptions();
    if (m_captureSource == QStringLiteral("portal"))
        options.insert(QStringLiteral("restore_portal_session"), m_selectionReady);
    sendCommand({
        {QStringLiteral("action"), QStringLiteral("replay-start")},
        {QStringLiteral("options"), options},
    }, 3000, [this](const DaemonReply &) { updateTray(); });
}

void RecorderBackend::saveReplay()
{
    if (!m_replayArmed) {
        setError(QStringLiteral("Turn on instant replay first."));
        return;
    }
    if (m_replaySaving)
        return;
    sendCommand({{QStringLiteral("action"), QStringLiteral("save-replay")}}, 13000);
}

void RecorderBackend::refreshDevices()
{
    m_monitors = discover(QStringLiteral("--list-monitors"), false);
    m_monitors.prepend(QVariantMap{
        {"value", "screen"},
        {"name", "Primary display"},
        {"detail", "Automatic"},
    });
    m_outputDevices = discover(QStringLiteral("--list-audio-devices"), false);
    m_inputDevices = discover(QStringLiteral("--list-audio-devices"), true);

    if (m_outputDevices.isEmpty())
        m_outputDevices.append(QVariantMap{{"value", "default_output"}, {"name", "Default output"}});
    if (m_inputDevices.isEmpty())
        m_inputDevices.append(QVariantMap{{"value", "default_input"}, {"name", "Default input"}});

    if (!containsValue(m_outputDevices, m_outputDevice))
        m_outputDevice = firstValue(m_outputDevices, QStringLiteral("default_output"));
    if (!containsValue(m_inputDevices, m_inputDevice))
        m_inputDevice = firstValue(m_inputDevices, QStringLiteral("default_input"));
    emit devicesChanged();
    emit settingsChanged();
}

void RecorderBackend::setUpShortcuts()
{
    saveSetting(QStringLiteral("globalShortcuts"), true);
    if (m_shortcuts->bound())
        m_shortcuts->configure();
    else
        m_shortcuts->enable();
}

void RecorderBackend::turnOffShortcuts()
{
    saveSetting(QStringLiteral("globalShortcuts"), false);
    m_shortcuts->disable();
}

void RecorderBackend::triggerShortcut(const QString &id)
{
    if (id == QStringLiteral("toggle-recording")) {
        if (m_recording || m_countdownRemaining > 0)
            stopRecording();
        else
            startRecording();
    } else if (id == QStringLiteral("toggle-pause") && m_recording) {
        togglePause();
    } else if (id == QStringLiteral("save-replay")) {
        saveReplay();
    }
}

QString RecorderBackend::autostartPath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/autostart/remcorder-tray.desktop");
}

bool RecorderBackend::startAtLogin() const
{
    return QFileInfo::exists(autostartPath());
}

void RecorderBackend::setStartAtLogin(bool value)
{
    if (value == startAtLogin())
        return;
    const QString path = autostartPath();
    if (value) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            setError(QStringLiteral("Could not write %1.").arg(path));
            return;
        }
        const QString entry = QStringLiteral("[Desktop Entry]\n"
                                             "Type=Application\n"
                                             "Name=Remcorder (tray)\n"
                                             "GenericName=Screen Recorder\n"
                                             "Comment=Keep Remcorder in the system tray, ready to record\n"
                                             "Exec=\"%1\" --tray\n"
                                             "Icon=remcorder\n"
                                             "Terminal=false\n"
                                             "Categories=AudioVideo;Recorder;\n"
                                             "NoDisplay=true\n"
                                             "X-GNOME-Autostart-enabled=true\n")
                                  .arg(QCoreApplication::applicationFilePath());
        file.write(entry.toUtf8());
    } else if (!QFile::remove(path)) {
        setError(QStringLiteral("Could not remove %1.").arg(path));
        return;
    }
    emit startAtLoginChanged();
}

void RecorderBackend::startService()
{
    setError(QStringLiteral("Starting the recorder service…"));
    QProcess::startDetached(QStringLiteral("systemctl"),
                            {QStringLiteral("--user"), QStringLiteral("start"),
                             QStringLiteral("remcorder.service")});
    m_daemon->reconnect();
    QTimer::singleShot(4000, this, [this] {
        if (!m_serviceAvailable)
            setError(QStringLiteral("The recorder service is unavailable. Install it with “make install”, then try again."));
    });
}

void RecorderBackend::openOutputDirectory()
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_outputDirectory));
}

void RecorderBackend::chooseOutputDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(
        nullptr, QStringLiteral("Choose where recordings are saved"), m_outputDirectory);
    if (!directory.isEmpty())
        setOutputDirectory(directory);
}

void RecorderBackend::openLastRecording()
{
    if (!m_lastOutputFile.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_lastOutputFile));
}

QString RecorderBackend::chooseVideoToTrim()
{
    return QFileDialog::getOpenFileName(
        nullptr,
        QStringLiteral("Choose a video to edit"),
        m_outputDirectory,
        QStringLiteral("Video files (*.mp4 *.m4v *.mkv *.webm *.mov *.avi *.wmv *.flv "
                       "*.mpg *.mpeg *.ts *.mts *.m2ts *.3gp *.ogv);;All files (*)"));
}

QString RecorderBackend::videoPathFromUrl(const QUrl &url) const
{
    if (!url.isLocalFile())
        return {};
    const QFileInfo info(url.toLocalFile());
    if (!info.isFile() || !info.isReadable())
        return {};
    const QMimeType type = QMimeDatabase().mimeTypeForFile(info);
    if (!type.name().startsWith(QLatin1String("video/")))
        return {};
    return info.absoluteFilePath();
}

QUrl RecorderBackend::fileUrl(const QString &path) const
{
    return QUrl::fromLocalFile(path);
}

void RecorderBackend::exportTrim(const QString &source,
                                 double startSeconds,
                                 double endSeconds,
                                 const QVariantList &segments,
                                 bool motionBlur,
                                 const QString &motionBlurStrength,
                                 double volume,
                                 const QString &format,
                                 int gifWidth,
                                 int gifFps,
                                 int sizeLimitMegabytes,
                                 const QVariantList &zoomKeyframes)
{
    if (!ExportPresets::isKnownFormat(format)) {
        setError(QStringLiteral("Unsupported export format: %1").arg(format));
        return;
    }
    if (m_recording || m_processingTrim) {
        setError(QStringLiteral("Wait for the current recording or post-processing task to finish."));
        return;
    }
    if (!QFileInfo::exists(source)) {
        setError(QStringLiteral("The selected recording is no longer available."));
        return;
    }
    const QList<ExportPresets::Segment> kept = ExportPresets::keptSegments(
        ExportPresets::segmentsFromVariant(segments), qMax(0.0, startSeconds), endSeconds);
    const double selectedDuration = ExportPresets::outputSeconds(kept);
    if (startSeconds < 0.0 || selectedDuration < 0.25) {
        setError(QStringLiteral("Choose at least a quarter-second range to export."));
        return;
    }

    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        setError(QStringLiteral("FFmpeg is unavailable, so the trim could not start."));
        return;
    }

    const double gain = qBound(0.0, volume, 1.0);
    const bool keepAudio = gain > 0.001;
    const bool segmented = !ExportPresets::isPlainSelection(kept);
    const int audioStreams = format != ExportPresets::kGif && (segmented || format == ExportPresets::kSizeLimit)
        ? mediaInfo(source).audioStreams
        : -1;
    const int audioKbps = format == ExportPresets::kSizeLimit
        ? ExportPresets::sizeLimitAudioKbps(keepAudio, audioStreams)
        : 0;
    const int videoKbps = format == ExportPresets::kSizeLimit
        ? ExportPresets::sizeLimitVideoKbps(selectedDuration, sizeLimitMegabytes, audioKbps)
        : 0;
    if (format == ExportPresets::kSizeLimit && videoKbps <= 0) {
        setError(QStringLiteral("This range is too long to fit under %1 MB. "
                                "Choose a shorter range or a larger limit.")
                     .arg(sizeLimitMegabytes));
        return;
    }

    std::unique_ptr<QTemporaryDir> passDirectory;
    if (format == ExportPresets::kSizeLimit) {
        passDirectory = std::make_unique<QTemporaryDir>();
        if (!passDirectory->isValid()) {
            setError(QStringLiteral("Could not create a temporary folder for the two-pass encode."));
            return;
        }
    }

    m_trimOutputFile = trimOutputPath(source, format, motionBlur, sizeLimitMegabytes);
    m_trimOutputStem = ExportPresets::outputStem(
        QFileInfo(source).completeBaseName(), format, motionBlur, sizeLimitMegabytes);
    const QFileInfo outputInfo(m_trimOutputFile);
    QDir().mkpath(outputInfo.absolutePath());
    m_trimTemporaryFile = outputInfo.dir().filePath(
        QStringLiteral(".%1.partial.%2")
            .arg(outputInfo.completeBaseName(), ExportPresets::outputSuffix(format)));
    QFile::remove(m_trimTemporaryFile);

    const bool zoomed = !zoomKeyframes.isEmpty();
    const double frameRate = motionBlur || segmented || zoomed ? probeFrameRate(source) : 0.0;
    ExportPresets::ExportRange range = ExportPresets::exportRange(source, kept, frameRate);
    if (zoomed) {
        const ExportPresets::MediaInfo info = mediaInfo(source);
        range.zoomFilter = AutoZoom::zoomFilter(
            AutoZoom::normalizedKeyframes(AutoZoom::keyframesFromVariant(zoomKeyframes), info.width, info.height),
            range.startSeconds, range.durationSeconds, info.width, info.height, frameRate);
    }
    const QString prefilter = motionBlur
        ? motionBlurFilter(motionBlurStrength, frameRate)
        : QString();
    m_trimPasses.clear();
    if (format == ExportPresets::kGif) {
        m_trimPasses.append(ExportPresets::gifArguments({
            range,
            prefilter,
            qMax(0, gifWidth),
            gifFps,
            m_trimTemporaryFile,
        }));
    } else if (format == ExportPresets::kSizeLimit) {
        const ExportPresets::SizeLimitPlan plan{
            range,
            prefilter,
            videoKbps,
            audioKbps > 0 ? ExportPresets::kSizeLimitAudioKbps : 0,
            gain,
            passDirectory->filePath(QStringLiteral("pass")),
            m_trimTemporaryFile,
            audioStreams,
        };
        m_trimPasses.append(ExportPresets::sizeLimitPassArguments(plan, 1));
        m_trimPasses.append(ExportPresets::sizeLimitPassArguments(plan, 2));
    } else {
        QString encoder;
        const QStringList encoderOptions = videoEncoderOptions(&encoder);
        m_trimPasses.append(ExportPresets::videoArguments({
            range,
            prefilter,
            encoder,
            encoderOptions,
            gain,
            audioStreams,
            m_trimTemporaryFile,
        }));
    }

    m_trimFfmpeg = ffmpeg;
    m_trimPassIndex = 0;
    m_trimPassDirectory = std::move(passDirectory);
    m_trimDurationMilliseconds = qMax<qint64>(
        250, static_cast<qint64>(selectedDuration * 1000.0));
    m_trimProgress = 0;
    m_processingTrim = true;
    startTrimPass();
    emit trimStateChanged();
    updateTray();
}

void RecorderBackend::startTrimPass()
{
    m_trimProgressBuffer.clear();
    m_trimProcess = new QProcess(this);
    m_trimProcess->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_trimProcess, &QProcess::readyReadStandardOutput,
            this, &RecorderBackend::updateTrimProgress);
    connect(m_trimProcess, &QProcess::finished,
            this, &RecorderBackend::finishTrim);
    m_trimProcess->start(m_trimFfmpeg, m_trimPasses.at(m_trimPassIndex));
    if (!m_trimProcess->waitForStarted(1500)) {
        setError(QStringLiteral("Trim export could not start. The source recording is unchanged."));
        m_trimProcess->deleteLater();
        m_trimProcess = nullptr;
        m_trimPasses.clear();
        m_trimPassDirectory.reset();
        QFile::remove(m_trimTemporaryFile);
        m_processingTrim = false;
    }
}

QVariantMap RecorderBackend::exportEstimate(const QString &source,
                                            double sourceSeconds,
                                            double startSeconds,
                                            double endSeconds,
                                            const QVariantList &segments,
                                            const QString &format,
                                            int gifWidth,
                                            int gifFps,
                                            int sizeLimitMegabytes,
                                            bool keepAudio,
                                            const QVariantMap &media) const
{
    const double selected = ExportPresets::outputSeconds(ExportPresets::keptSegments(
        ExportPresets::segmentsFromVariant(segments), qMax(0.0, startSeconds), endSeconds));
    const QFileInfo info(source);
    const qint64 plainBytes = ExportPresets::videoEstimateBytes(
        info.exists() ? info.size() : 0, sourceSeconds, selected);
    qint64 bytes = plainBytes;
    bool fits = true;
    const ExportPresets::MediaInfo probed = mediaInfoFromMap(media);
    if (format == ExportPresets::kGif) {
        bytes = ExportPresets::gifEstimateBytes(probed.width, probed.height, gifWidth, gifFps, selected);
    } else if (format == ExportPresets::kSizeLimit) {
        const int audioKbps = ExportPresets::sizeLimitAudioKbps(keepAudio, probed.audioStreams);
        const int videoKbps = ExportPresets::sizeLimitVideoKbps(selected, sizeLimitMegabytes, audioKbps);
        fits = videoKbps > 0;
        bytes = ExportPresets::bitrateEstimateBytes(selected, videoKbps + audioKbps);
    }
    return QVariantMap{
        {QStringLiteral("bytes"), bytes},
        {QStringLiteral("label"), bytes > 0 ? formatBytes(bytes) : QString()},
        {QStringLiteral("fits"), fits},
        {QStringLiteral("seconds"), selected},
    };
}

QVariantMap RecorderBackend::autoZoomData(const QString &path)
{
    QVariantMap data{
        {QStringLiteral("available"), false},
        {QStringLiteral("estimated"), false},
        {QStringLiteral("keyframes"), QVariantList{}},
        {QStringLiteral("width"), 0},
        {QStringLiteral("height"), 0},
        {QStringLiteral("message"), QStringLiteral("This video has no click log. Remcorder records one for "
                                                   "monitor and region captures.")},
    };
    QFile file(AutoZoom::sidecarPath(path));
    if (!file.open(QIODevice::ReadOnly))
        return data;
    const ExportPresets::MediaInfo info = mediaInfo(path);
    const AutoZoom::ClickLog log = AutoZoom::parseClickLog(file.readAll(), info.width, info.height);
    if (!log.valid) {
        data.insert(QStringLiteral("message"), QStringLiteral("The click log for this video could not be read."));
        return data;
    }
    const QList<AutoZoom::Keyframe> keyframes = AutoZoom::keyframesFromClicks(log.clicks, info.width, info.height);
    data.insert(QStringLiteral("available"), true);
    data.insert(QStringLiteral("estimated"), log.source != QStringLiteral("kwin"));
    data.insert(QStringLiteral("keyframes"), AutoZoom::keyframesToVariant(keyframes));
    data.insert(QStringLiteral("width"), info.width);
    data.insert(QStringLiteral("height"), info.height);
    data.insert(QStringLiteral("message"), keyframes.isEmpty()
        ? QStringLiteral("No clicks were recorded in this video.")
        : QString());
    return data;
}

QVariantList RecorderBackend::normalizeZoomKeyframes(const QVariantList &keyframes, int width, int height) const
{
    return AutoZoom::keyframesToVariant(
        AutoZoom::normalizedKeyframes(AutoZoom::keyframesFromVariant(keyframes), width, height));
}

QVariantMap RecorderBackend::zoomWindow(const QVariantList &keyframes, double seconds, int width, int height) const
{
    if (width <= 0 || height <= 0)
        return QVariantMap{{QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0},
                           {QStringLiteral("width"), 1.0}, {QStringLiteral("height"), 1.0}};
    const AutoZoom::Window window = AutoZoom::windowAt(AutoZoom::keyframesFromVariant(keyframes), seconds, width, height);
    return QVariantMap{
        {QStringLiteral("x"), window.x / width},
        {QStringLiteral("y"), window.y / height},
        {QStringLiteral("width"), window.width / width},
        {QStringLiteral("height"), window.height / height},
    };
}

void RecorderBackend::probeMedia(const QString &path)
{
    if (m_mediaProbeProcess) {
        m_mediaProbeProcess->disconnect(this);
        m_mediaProbeProcess->kill();
        m_mediaProbeProcess->deleteLater();
        m_mediaProbeProcess = nullptr;
    }
    const QFileInfo info(path);
    if (m_mediaInfoCache.contains(path)) {
        const CachedMediaInfo &cached = m_mediaInfoCache[path];
        if (cached.size == info.size() && cached.modified == info.lastModified()) {
            emit mediaInfoReady(path, mediaInfoMap(cached.info));
            return;
        }
    }
    const QString ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffprobe.isEmpty() || !info.exists()) {
        emit mediaInfoReady(path, mediaInfoMap({}));
        return;
    }

    auto *probe = new QProcess(this);
    m_mediaProbeProcess = probe;
    const qint64 size = info.size();
    const QDateTime modified = info.lastModified();
    connect(probe, &QProcess::finished, this,
            [this, probe, path, size, modified](int exitCode, QProcess::ExitStatus status) {
        if (m_mediaProbeProcess == probe)
            m_mediaProbeProcess = nullptr;
        probe->deleteLater();
        const ExportPresets::MediaInfo parsed = status == QProcess::NormalExit && exitCode == 0
            ? ExportPresets::parseMediaInfo(probe->readAllStandardOutput())
            : ExportPresets::MediaInfo{};
        m_mediaInfoCache.insert(path, {size, modified, parsed});
        emit mediaInfoReady(path, mediaInfoMap(parsed));
    });
    probe->start(ffprobe, mediaInfoArguments(path));
}

ExportPresets::MediaInfo RecorderBackend::mediaInfo(const QString &path)
{
    const QFileInfo info(path);
    if (m_mediaInfoCache.contains(path)) {
        const CachedMediaInfo &cached = m_mediaInfoCache[path];
        if (cached.size == info.size() && cached.modified == info.lastModified())
            return cached.info;
    }
    const QString ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffprobe.isEmpty())
        return {};
    QProcess probe;
    probe.start(ffprobe, mediaInfoArguments(path));
    if (!probe.waitForFinished(3000) || probe.exitCode() != 0)
        return {};
    const ExportPresets::MediaInfo parsed = ExportPresets::parseMediaInfo(probe.readAllStandardOutput());
    m_mediaInfoCache.insert(path, {info.size(), info.lastModified(), parsed});
    return parsed;
}

void RecorderBackend::loadWaveform(const QString &path)
{
    cancelWaveform();
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty() || !QFileInfo::exists(path)) {
        emit waveformReady(path, {});
        return;
    }

    m_waveformSource = path;
    m_waveformRemainder.clear();
    m_waveformBlocks.clear();
    m_waveformBlockPeak = 0.0f;
    m_waveformBlockFill = 0;
    m_waveformProcess = new QProcess(this);
    m_waveformProcess->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_waveformProcess, &QProcess::readyReadStandardOutput,
            this, &RecorderBackend::readWaveformSamples);
    connect(m_waveformProcess, &QProcess::finished,
            this, &RecorderBackend::finishWaveform);
    m_waveformProcess->start(ffmpeg, {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-i"), path,
        QStringLiteral("-map"), QStringLiteral("0:a:0"),
        QStringLiteral("-ac"), QStringLiteral("1"),
        QStringLiteral("-ar"), QString::number(kWaveformSampleRate),
        QStringLiteral("-f"), QStringLiteral("s16le"),
        QStringLiteral("-"),
    });
}

void RecorderBackend::cancelWaveform()
{
    if (!m_waveformProcess)
        return;
    m_waveformProcess->disconnect(this);
    m_waveformProcess->kill();
    m_waveformProcess->waitForFinished(300);
    m_waveformProcess->deleteLater();
    m_waveformProcess = nullptr;
}

void RecorderBackend::readWaveformSamples()
{
    if (!m_waveformProcess)
        return;
    m_waveformRemainder += m_waveformProcess->readAllStandardOutput();
    const qsizetype usable = m_waveformRemainder.size() & ~qsizetype(1);
    const auto *samples = reinterpret_cast<const qint16 *>(m_waveformRemainder.constData());
    for (qsizetype i = 0; i < usable / 2; ++i) {
        m_waveformBlockPeak = qMax(m_waveformBlockPeak, std::abs(samples[i]) / 32768.0f);
        if (++m_waveformBlockFill == kWaveformBlockSamples) {
            m_waveformBlocks.append(m_waveformBlockPeak);
            m_waveformBlockPeak = 0.0f;
            m_waveformBlockFill = 0;
        }
    }
    m_waveformRemainder.remove(0, usable);
}

void RecorderBackend::finishWaveform(int exitCode, QProcess::ExitStatus status)
{
    if (!m_waveformProcess)
        return;
    readWaveformSamples();
    if (m_waveformBlockFill > 0)
        m_waveformBlocks.append(m_waveformBlockPeak);
    m_waveformProcess->deleteLater();
    m_waveformProcess = nullptr;

    QVariantList peaks;
    if (status == QProcess::NormalExit && exitCode == 0 && !m_waveformBlocks.isEmpty()) {
        const qsizetype blocks = m_waveformBlocks.size();
        const qsizetype buckets = qMin<qsizetype>(kWaveformBuckets, blocks);
        QList<float> bucketPeaks(buckets, 0.0f);
        float loudest = 0.0f;
        for (qsizetype i = 0; i < blocks; ++i) {
            float &bucket = bucketPeaks[i * buckets / blocks];
            bucket = qMax(bucket, m_waveformBlocks.at(i));
            loudest = qMax(loudest, bucket);
        }
        const float scale = 1.0f / qMax(loudest, 0.05f);
        peaks.reserve(buckets);
        for (float peak : std::as_const(bucketPeaks))
            peaks.append(qMin(1.0f, peak * scale));
    }
    m_waveformBlocks.clear();
    emit waveformReady(m_waveformSource, peaks);
}

void RecorderBackend::renderBlurPreview(const QString &source,
                                        double startSeconds,
                                        const QString &strength)
{
    cancelBlurPreview();
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty() || !QFileInfo::exists(source)) {
        emit blurPreviewFailed(QStringLiteral("FFmpeg is unavailable, so no preview can be rendered."));
        return;
    }

    QDir directory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                         + QStringLiteral("/blur-preview"));
    directory.removeRecursively();
    directory.mkpath(QStringLiteral("."));
    ++m_blurPreviewRevision;
    m_blurPreviewBlurred = directory.filePath(
        QStringLiteral("blurred-%1.mp4").arg(m_blurPreviewRevision));
    m_blurPreviewSplit = directory.filePath(
        QStringLiteral("split-%1.mp4").arg(m_blurPreviewRevision));

    const double frameRate = probeFrameRate(source);
    const QString graph = QStringLiteral(
        "[0:v]scale='trunc(min(960,iw)/4)*4':-2,%1,split=2[original][blend];"
        "[blend]%2,split=2[blurred][half];"
        "[original]crop=iw/2:ih:0:0[left];"
        "[half]crop=iw/2:ih:iw/2:0[right];"
        "[left][right]hstack,drawbox=x=iw/2-1:y=0:w=2:h=ih:color=white@0.85:t=fill[split]")
        .arg(frameRateFilter(frameRate), blendFilter(strength, frameRate));
    const QStringList encode{
        QStringLiteral("-an"),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("ultrafast"),
        QStringLiteral("-crf"), QStringLiteral("20"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
    };

    QStringList arguments{
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-y"),
        QStringLiteral("-hwaccel"), QStringLiteral("auto"),
        QStringLiteral("-ss"), QString::number(qMax(0.0, startSeconds), 'f', 3),
        QStringLiteral("-t"), QString::number(kBlurPreviewSeconds, 'f', 3),
        QStringLiteral("-i"), source,
        QStringLiteral("-filter_complex"), graph,
        QStringLiteral("-map"), QStringLiteral("[blurred]"),
    };
    arguments.append(encode);
    arguments.append(m_blurPreviewBlurred);
    arguments.append({QStringLiteral("-map"), QStringLiteral("[split]")});
    arguments.append(encode);
    arguments.append(m_blurPreviewSplit);

    m_blurPreviewProcess = new QProcess(this);
    m_blurPreviewProcess->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_blurPreviewProcess, &QProcess::finished,
            this, &RecorderBackend::finishBlurPreview);
    m_blurPreviewProcess->start(ffmpeg, arguments);
}

void RecorderBackend::cancelBlurPreview()
{
    if (!m_blurPreviewProcess)
        return;
    m_blurPreviewProcess->disconnect(this);
    m_blurPreviewProcess->kill();
    m_blurPreviewProcess->waitForFinished(300);
    m_blurPreviewProcess->deleteLater();
    m_blurPreviewProcess = nullptr;
}

void RecorderBackend::finishBlurPreview(int exitCode, QProcess::ExitStatus status)
{
    if (!m_blurPreviewProcess)
        return;
    const QString detail = QString::fromUtf8(m_blurPreviewProcess->readAllStandardError()).trimmed();
    m_blurPreviewProcess->deleteLater();
    m_blurPreviewProcess = nullptr;

    const bool rendered = status == QProcess::NormalExit && exitCode == 0
        && QFileInfo(m_blurPreviewBlurred).size() > 0
        && QFileInfo(m_blurPreviewSplit).size() > 0;
    if (rendered) {
        emit blurPreviewReady(m_blurPreviewBlurred, m_blurPreviewSplit);
        return;
    }
    emit blurPreviewFailed(detail.isEmpty()
        ? QStringLiteral("The preview could not be rendered.")
        : detail.section(QLatin1Char('\n'), -1));
}

void RecorderBackend::openLastTrimmedRecording()
{
    if (!m_lastTrimmedOutputFile.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_lastTrimmedOutputFile));
}

void RecorderBackend::copyRecording(const QString &path)
{
    if (path.isEmpty())
        return;
    if (!QFileInfo::exists(path)) {
        setError(QStringLiteral("%1 no longer exists, so nothing was copied.").arg(QFileInfo(path).fileName()));
        return;
    }
    QGuiApplication::clipboard()->setMimeData(recordingMimeData(path));
    emit recordingCopied(path);
}

void RecorderBackend::copyLastRecording()
{
    copyRecording(m_lastOutputFile);
}

void RecorderBackend::setCopyOnStop(bool value)
{
    if (value == m_copyOnStop)
        return;
    m_copyOnStop = value;
    saveSetting(QStringLiteral("copyOnStop"), value);
    emit settingsChanged();
}

QStringList RecorderBackend::mutingRecordings() const
{
    return m_muter->mutingPaths();
}

void RecorderBackend::probeAudio(const QString &path)
{
    m_muter->probeAudio(path);
}

void RecorderBackend::muteRecording(const QString &path)
{
    if (!path.isEmpty() && path == m_renamingRecording) {
        emit muteFinished(path, QStringLiteral("Wait for the rename to finish before removing the audio."));
        return;
    }
    m_muter->mute(path);
}

void RecorderBackend::openRecentRecording(const QString &path)
{
    if (!path.isEmpty() && QFileInfo::exists(path))
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void RecorderBackend::revealRecording(const QString &path)
{
    if (path.isEmpty())
        return;
    const QFileInfo info(path);
    if (info.exists()) {
        QDBusInterface fileManager(QStringLiteral("org.freedesktop.FileManager1"),
                                   QStringLiteral("/org/freedesktop/FileManager1"),
                                   QStringLiteral("org.freedesktop.FileManager1"),
                                   QDBusConnection::sessionBus());
        if (fileManager.isValid()) {
            const QDBusReply<void> reply = fileManager.call(
                QStringLiteral("ShowItems"),
                QStringList{QUrl::fromLocalFile(info.absoluteFilePath()).toString()},
                QString());
            if (reply.isValid())
                return;
        }
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()));
}

void RecorderBackend::revealLastRecording()
{
    revealRecording(m_lastOutputFile);
}

QString RecorderBackend::renameLastRecording(const QString &name)
{
    if (m_lastOutputFile.isEmpty())
        return QStringLiteral("There is no recording to rename.");
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("Give the recording a name.");
    if (trimmed.contains(QLatin1Char('/')))
        return QStringLiteral("Use a plain file name without slashes.");
    if (m_muter->muting(m_lastOutputFile))
        return QStringLiteral("Wait for the audio to be removed before renaming.");
    const QString previous = m_lastOutputFile;
    m_renamingRecording = previous;
    sendCommand({{QStringLiteral("action"), QStringLiteral("rename")},
                 {QStringLiteral("path"), trimmed}},
                1500,
                [this, previous](const DaemonReply &reply) {
                    if (m_renamingRecording == previous)
                        m_renamingRecording.clear();
                    if (!reply.ok) {
                        emit renameFinished(reply.error);
                        return;
                    }
                    const QString renamed = reply.state.value(QStringLiteral("last_output_file")).toString();
                    if (!renamed.isEmpty() && renamed != previous) {
                        if (m_lastNotificationPath == previous)
                            m_lastNotificationPath = renamed;
                        const int recentIndex = m_recentRecordings.indexOf(QVariant(previous));
                        if (recentIndex >= 0) {
                            m_recentRecordings[recentIndex] = renamed;
                            saveSetting(QStringLiteral("recentRecordings"), m_recentRecordings);
                            emit recentRecordingsChanged();
                            updateRecentMenu();
                        }
                    }
                    emit renameFinished({});
                });
    return {};
}

QVariantMap RecorderBackend::recordingInfo(const QString &path) const
{
    const QFileInfo info(path);
    return QVariantMap{
        {QStringLiteral("exists"), info.exists()},
        {QStringLiteral("fileName"), info.fileName()},
        {QStringLiteral("baseName"), info.completeBaseName()},
        {QStringLiteral("suffix"), info.suffix()},
        {QStringLiteral("directory"), info.absolutePath()},
        {QStringLiteral("sizeBytes"), info.exists() ? info.size() : 0},
        {QStringLiteral("sizeLabel"), info.exists() ? formatBytes(info.size()) : QString()},
        {QStringLiteral("modifiedMs"), info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0},
    };
}

QString RecorderBackend::formatBytes(qint64 bytes) const
{
    constexpr double kib = 1024.0;
    if (bytes < kib)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < kib * kib)
        return QStringLiteral("%1 KB").arg(bytes / kib, 0, 'f', 0);
    if (bytes < kib * kib * kib)
        return QStringLiteral("%1 MB").arg(bytes / (kib * kib), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(bytes / (kib * kib * kib), 0, 'f', 2);
}

QString RecorderBackend::formatDuration(qint64 seconds) const
{
    seconds = qMax<qint64>(0, seconds);
    const qint64 hours = seconds / 3600;
    const qint64 minutes = (seconds % 3600) / 60;
    const qint64 remaining = seconds % 60;
    if (hours > 0)
        return QStringLiteral("%1:%2:%3").arg(hours, 2, 10, QLatin1Char('0'))
            .arg(minutes, 2, 10, QLatin1Char('0')).arg(remaining, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(remaining, 2, 10, QLatin1Char('0'));
}

void RecorderBackend::sendCommand(const QJsonObject &payload,
                                  int timeoutMilliseconds,
                                  DaemonClient::Callback done)
{
    m_daemon->send(payload, [this, done](const DaemonReply &reply) {
        if (reply.delivered && !m_daemon->connected())
            applyState(reply.state);
        if (reply.ok) {
            if (m_errorMessage != m_daemonError && m_serviceAvailable)
                setError({});
        } else {
            setError(reply.error);
        }
        if (done)
            done(reply);
    }, timeoutMilliseconds);
}

void RecorderBackend::applyState(const QJsonObject &state)
{
    const bool wasRecording = m_recording;
    const QString previousLast = m_lastOutputFile;

    const bool wasChoosingSource = m_choosingSource;
    const bool wasCapturing = m_recording && !m_awaitingFirstFrame;

    m_recording = state.value(QStringLiteral("recording")).toBool();
    m_paused = state.value(QStringLiteral("paused")).toBool();
    m_outputFile = state.value(QStringLiteral("output_file")).toString();
    m_lastOutputFile = state.value(QStringLiteral("last_output_file")).toString();
    m_awaitingFirstFrame = state.value(QStringLiteral("awaiting_first_frame")).toBool();
    m_choosingSource = state.value(QStringLiteral("selecting")).toBool();
    m_selectionReady = state.value(QStringLiteral("selection_ready")).toBool();
    m_replayArmed = state.value(QStringLiteral("replay")).toBool();
    m_replaySaving = state.value(QStringLiteral("replay_saving")).toBool();
    const int previousReplaySaves = std::exchange(
        m_replaySaves, state.value(QStringLiteral("replay_saves")).toInt());
    const int activeReplaySeconds = state.value(QStringLiteral("replay_seconds")).toInt();
    if (m_replayArmed && activeReplaySeconds > 0 && activeReplaySeconds != m_replaySeconds) {
        m_replaySeconds = activeReplaySeconds;
        emit settingsChanged();
    }
    syncCountdown(state.value(QStringLiteral("countdown_ms")).toInteger());

    m_elapsedBaseMs = state.contains(QStringLiteral("elapsed_ms"))
        ? state.value(QStringLiteral("elapsed_ms")).toInteger()
        : state.value(QStringLiteral("duration_seconds")).toInteger() * 1000;
    m_elapsedClock.restart();
    if (m_recording && !m_paused && !m_awaitingFirstFrame)
        m_clockTimer->start();
    else
        m_clockTimer->stop();
    const qint64 seconds = m_elapsedBaseMs / 1000;
    if (seconds != m_durationSeconds) {
        m_durationSeconds = seconds;
        emit durationChanged();
    }

    const QString stateError = state.value(QStringLiteral("last_error")).toString();
    if (stateError != m_daemonError) {
        const QString previousError = std::exchange(m_daemonError, stateError);
        if (!stateError.isEmpty())
            setError(stateError);
        else if (m_errorMessage == previousError)
            setError({});
    }

    emit stateChanged();
    updateTray();
    syncKeystrokes();
    syncClickHighlight();

    if (wasChoosingSource && !m_choosingSource) {
        const bool wanted = m_startAfterSelection;
        m_startAfterSelection = false;
        if (wanted && m_selectionReady)
            QTimer::singleShot(0, this, &RecorderBackend::beginRecording);
    }

    if (!wasCapturing && m_recording && !m_awaitingFirstFrame) {
        setMicPlaybackEnabled(false);
        playStartCue();
    }

    const bool justFinished = wasRecording && !m_recording
        && !m_lastOutputFile.isEmpty() && m_lastOutputFile != previousLast;
    if (justFinished) {
        playStopCue();
        notifyTray(QStringLiteral("Recording saved"), m_lastOutputFile);
        rememberRecentRecording(m_lastOutputFile);
        if (m_copyOnStop)
            copyRecording(m_lastOutputFile);
        emit recordingSaved(m_lastOutputFile);
    }

    const bool replayBaseline = previousReplaySaves < 0;
    if (replayBaseline && m_replaySaves > 0 && QFileInfo::exists(m_lastOutputFile))
        rememberRecentRecording(m_lastOutputFile);
    const bool replaySaved = !replayBaseline && m_replaySaves > previousReplaySaves
        && !m_lastOutputFile.isEmpty();
    if (replaySaved) {
        playStopCue();
        notifyTray(QStringLiteral("Replay saved"), m_lastOutputFile);
        rememberRecentRecording(m_lastOutputFile);
        emit recordingSaved(m_lastOutputFile);
    }
}

void RecorderBackend::tickClock()
{
    const qint64 seconds = (m_elapsedBaseMs + m_elapsedClock.elapsed()) / 1000;
    if (seconds == m_durationSeconds)
        return;
    m_durationSeconds = seconds;
    emit durationChanged();
    updateTray();
}

void RecorderBackend::setError(const QString &message)
{
    if (m_errorTimer) {
        if (message.isEmpty() || message == m_daemonError || !m_serviceAvailable)
            m_errorTimer->stop();
        else
            m_errorTimer->start();
    }
    if (message == m_errorMessage)
        return;
    m_errorMessage = message;
    emit errorChanged();
}

void RecorderBackend::setServiceAvailable(bool available)
{
    if (available == m_serviceAvailable)
        return;
    m_serviceAvailable = available;
    if (!available)
        m_replaySaves = -1;
    if (available) {
        m_daemonError.clear();
        setError({});
        m_pushedProfile = {};
        scheduleProfilePush();
    }
    emit serviceAvailableChanged();
    updateTray();
}

void RecorderBackend::loadSettings()
{
    QSettings settings(organization, application);
    m_captureSource = settings.value(QStringLiteral("captureSource"), QStringLiteral("screen")).toString();
    m_captureRegion = settings.value(QStringLiteral("captureRegion")).toString();
    m_desktopAudioEnabled = settings.value(QStringLiteral("desktopAudioEnabled"), true).toBool();
    m_microphoneEnabled = settings.value(QStringLiteral("microphoneEnabled"), false).toBool();
    m_outputDevice = settings.value(QStringLiteral("outputDevice"), QStringLiteral("default_output")).toString();
    m_inputDevice = settings.value(QStringLiteral("inputDevice"), QStringLiteral("default_input")).toString();
    m_applicationAudioMode = settings.value(QStringLiteral("applicationAudioMode"), QStringLiteral("all")).toString();
    if (m_applicationAudioMode != QStringLiteral("only") && m_applicationAudioMode != QStringLiteral("except"))
        m_applicationAudioMode = QStringLiteral("all");
    m_applicationAudioName = settings.value(QStringLiteral("applicationAudioName")).toString().trimmed();
    m_qualityPreset = settings.value(QStringLiteral("qualityPreset"), QStringLiteral("balanced")).toString();
    m_captureCursor = settings.value(QStringLiteral("captureCursor"), true).toBool();
    m_lastTrimmedOutputFile = settings.value(
        QStringLiteral("lastTrimmedOutputFile")).toString();
    if (!QFileInfo::exists(m_lastTrimmedOutputFile))
        m_lastTrimmedOutputFile.clear();
    m_soundCuesEnabled = settings.value(QStringLiteral("soundCuesEnabled"), true).toBool();
    m_copyOnStop = settings.value(QStringLiteral("copyOnStop"), false).toBool();
    if (settings.value(QStringLiteral("globalShortcuts"), false).toBool())
        m_shortcuts->enable();
    m_showKeystrokes = settings.value(QStringLiteral("showKeystrokes"), false).toBool();
    m_keystrokeHoldSeconds = qBound(
        0.5, settings.value(QStringLiteral("keystrokeHoldSeconds"), 2.5).toDouble(), 15.0);
    m_keystrokePlacement = settings.value(
        QStringLiteral("keystrokePlacement"), QStringLiteral("pill")).toString();
    m_highlightClicks = settings.value(QStringLiteral("highlightClicks"), false).toBool();
    m_webcamEnabled = settings.value(QStringLiteral("webcamEnabled"), false).toBool();
    m_webcamShape = oneOf(settings.value(QStringLiteral("webcamShape")).toString(),
                          {QStringLiteral("circle"), QStringLiteral("square")},
                          QStringLiteral("circle"));
    m_webcamCorner = oneOf(settings.value(QStringLiteral("webcamCorner")).toString(),
                           {QStringLiteral("topLeft"), QStringLiteral("topRight"),
                            QStringLiteral("bottomLeft"), QStringLiteral("bottomRight")},
                           QStringLiteral("bottomRight"));
    m_webcamSize = oneOf(settings.value(QStringLiteral("webcamSize")).toString(),
                         {QStringLiteral("small"), QStringLiteral("medium"), QStringLiteral("large")},
                         QStringLiteral("medium"));
    m_webcamDevice = settings.value(QStringLiteral("webcamDevice")).toString();
    m_webcamMirrored = settings.value(QStringLiteral("webcamMirrored"), true).toBool();
    m_startDelaySeconds = qBound(
        0, settings.value(QStringLiteral("startDelaySeconds"), 0).toInt(), 30);
    m_replaySeconds = settings.value(QStringLiteral("replaySeconds"), 30).toInt();
    if (!QList<int>{15, 30, 60, 120}.contains(m_replaySeconds))
        m_replaySeconds = 30;
    m_recentRecordings.clear();
    for (const QVariant &entry : settings.value(QStringLiteral("recentRecordings")).toList()) {
        if (QFileInfo::exists(entry.toString()))
            m_recentRecordings.append(entry);
    }

    const QString movies = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    m_outputDirectory = settings.value(
        QStringLiteral("outputDirectory"),
        QDir(movies.isEmpty() ? QDir::homePath() : movies).filePath(QStringLiteral("Recordings"))
    ).toString();
}

void RecorderBackend::saveSetting(const QString &key, const QVariant &value)
{
    QSettings settings(organization, application);
    settings.setValue(key, value);
}

void RecorderBackend::setupTray()
{
    if (!trayAvailable())
        return;

    m_tray = new QSystemTrayIcon(branding::trayIcon(), this);
    m_trayMenu = new QMenu;
    m_showAction = m_trayMenu->addAction(QStringLiteral("Open Remcorder"));
    m_trayMenu->addSeparator();
    m_recordAction = m_trayMenu->addAction(QStringLiteral("Start recording"));
    m_pauseAction = m_trayMenu->addAction(QStringLiteral("Pause"));
    m_stopAction = m_trayMenu->addAction(QStringLiteral("Stop and save"));
    m_discardAction = m_trayMenu->addAction(QStringLiteral("Stop without saving"));
    m_keystrokesAction = m_trayMenu->addAction(QStringLiteral("Show keystrokes"));
    m_keystrokesAction->setCheckable(true);
    m_keystrokesAction->setChecked(m_showKeystrokes);
    m_trayMenu->addSeparator();
    m_replayAction = m_trayMenu->addAction(QStringLiteral("Instant replay"));
    m_replayAction->setCheckable(true);
    m_saveReplayAction = m_trayMenu->addAction(QStringLiteral("Save replay"));
    m_replayLengthMenu = m_trayMenu->addMenu(QStringLiteral("Replay length"));
    for (int seconds : {15, 30, 60, 120}) {
        QAction *length = m_replayLengthMenu->addAction(QStringLiteral("%1 seconds").arg(seconds));
        length->setCheckable(true);
        length->setData(seconds);
        connect(length, &QAction::triggered, this, [this, seconds] { setReplaySeconds(seconds); });
    }
    m_trayMenu->addSeparator();
    m_openAction = m_trayMenu->addAction(QStringLiteral("Open recordings folder"));
    m_revealAction = m_trayMenu->addAction(QStringLiteral("Show last recording in folder"));
    m_openTrimAction = m_trayMenu->addAction(QStringLiteral("Open last trimmed copy"));
    m_copyPathAction = m_trayMenu->addAction(QStringLiteral("Copy last recording"));
    m_recentMenu = m_trayMenu->addMenu(QStringLiteral("Recent recordings"));
    m_quitAction = m_trayMenu->addAction(QStringLiteral("Quit"));

    connect(m_showAction, &QAction::triggered, this, &RecorderBackend::requestShow);
    connect(m_recordAction, &QAction::triggered, this, [this] {
        if (m_recording)
            emit requestShow();
        else
            startRecording();
    });
    connect(m_pauseAction, &QAction::triggered, this, &RecorderBackend::togglePause);
    connect(m_stopAction, &QAction::triggered, this, &RecorderBackend::stopRecording);
    connect(m_discardAction, &QAction::triggered, this, &RecorderBackend::discardRecording);
    connect(m_keystrokesAction, &QAction::toggled, this, &RecorderBackend::setShowKeystrokes);
    connect(m_replayAction, &QAction::triggered, this, &RecorderBackend::setReplayArmed);
    connect(m_saveReplayAction, &QAction::triggered, this, &RecorderBackend::saveReplay);
    connect(m_openAction, &QAction::triggered, this, &RecorderBackend::openOutputDirectory);
    connect(m_revealAction, &QAction::triggered, this, &RecorderBackend::revealLastRecording);
    connect(m_openTrimAction, &QAction::triggered,
            this, &RecorderBackend::openLastTrimmedRecording);
    connect(m_copyPathAction, &QAction::triggered, this, &RecorderBackend::copyLastRecording);
    connect(m_quitAction, &QAction::triggered, qApp, &QCoreApplication::quit);
    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
            emit requestShow();
    });
    connect(m_tray, &QSystemTrayIcon::messageClicked, this, [this] {
        if (!m_lastNotificationPath.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(m_lastNotificationPath));
    });

    m_tray->setContextMenu(m_trayMenu);
    m_tray->setToolTip(QStringLiteral("Remcorder"));
    m_tray->show();
    updateRecentMenu();
    updateTray();
}

void RecorderBackend::updateTray()
{
    if (!m_tray)
        return;
    m_recordAction->setEnabled(m_serviceAvailable && !m_recording && !m_processingTrim);
    m_recordAction->setText(m_countdownRemaining > 0
                                ? QStringLiteral("Cancel countdown")
                                : m_choosingSource
                                ? QStringLiteral("Cancel selection")
                                : QStringLiteral("Start recording"));
    m_pauseAction->setEnabled(m_serviceAvailable && m_recording);
    m_pauseAction->setText(m_paused ? QStringLiteral("Resume") : QStringLiteral("Pause"));
    m_stopAction->setEnabled(m_serviceAvailable && m_recording);
    m_discardAction->setEnabled(m_serviceAvailable && m_recording);
    if (m_keystrokesAction->isChecked() != m_showKeystrokes)
        m_keystrokesAction->setChecked(m_showKeystrokes);
    m_replayAction->setEnabled(m_serviceAvailable && !m_recording && m_countdownRemaining == 0);
    m_replayAction->setChecked(m_replayArmed);
    m_replayAction->setText(m_recording ? QStringLiteral("Instant replay (off while recording)")
                                        : QStringLiteral("Instant replay"));
    m_saveReplayAction->setEnabled(m_serviceAvailable && m_replayArmed && !m_replaySaving);
    m_saveReplayAction->setText(m_replaySaving ? QStringLiteral("Saving replay…")
                                               : QStringLiteral("Save last %1s").arg(m_replaySeconds));
    for (QAction *length : m_replayLengthMenu->actions())
        length->setChecked(length->data().toInt() == m_replaySeconds);
    if (m_trayShowsReplay != m_replayArmed) {
        m_trayShowsReplay = m_replayArmed;
        m_tray->setIcon(m_replayArmed ? branding::armedTrayIcon() : branding::trayIcon());
    }
    m_openTrimAction->setEnabled(!m_lastTrimmedOutputFile.isEmpty() && !m_processingTrim);
    m_copyPathAction->setEnabled(!m_lastOutputFile.isEmpty());
    m_revealAction->setEnabled(!m_lastOutputFile.isEmpty());
    m_quitAction->setEnabled(!m_processingTrim);
    if (m_processingTrim) {
        m_tray->setToolTip(QStringLiteral("Exporting trim · %1%").arg(m_trimProgress));
    } else if (m_countdownRemaining > 0) {
        m_tray->setToolTip(QStringLiteral("Remcorder · Starting in %1s").arg(m_countdownRemaining));
    } else if (m_choosingSource) {
        m_tray->setToolTip(QStringLiteral("Remcorder · Choose what to record"));
    } else if (m_recording && m_awaitingFirstFrame) {
        m_tray->setToolTip(QStringLiteral("Remcorder · Waiting for the first frame"));
    } else if (m_recording) {
        m_tray->setToolTip(QStringLiteral("%1 · %2")
                               .arg(m_paused ? QStringLiteral("Paused") : QStringLiteral("Recording"),
                                    formatDuration(m_durationSeconds)));
    } else if (m_replayArmed) {
        m_tray->setToolTip(QStringLiteral("Remcorder · Instant replay armed, last %1s").arg(m_replaySeconds));
    } else {
        m_tray->setToolTip(QStringLiteral("Remcorder · Ready"));
    }
}

void RecorderBackend::updateRecentMenu()
{
    if (!m_recentMenu)
        return;
    qDeleteAll(m_recentMenu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
    m_recentMenu->clear();
    if (m_recentRecordings.isEmpty()) {
        QAction *empty = m_recentMenu->addAction(QStringLiteral("No recordings yet"));
        empty->setEnabled(false);
        return;
    }
    for (const QVariant &entry : m_recentRecordings) {
        const QString path = entry.toString();
        QMenu *recording = m_recentMenu->addMenu(QFileInfo(path).fileName());
        QAction *open = recording->addAction(QStringLiteral("Open"));
        QAction *copy = recording->addAction(QStringLiteral("Copy to clipboard"));
        connect(open, &QAction::triggered, this, [this, path] { openRecentRecording(path); });
        connect(copy, &QAction::triggered, this, [this, path] { copyRecording(path); });
    }
}

void RecorderBackend::notifyTray(const QString &title, const QString &path)
{
    m_lastNotificationPath = path;
    if (m_tray)
        m_tray->showMessage(title, QFileInfo(path).fileName(), QSystemTrayIcon::Information, 5000);
}

void RecorderBackend::rememberRecentRecording(const QString &path)
{
    m_recentRecordings.removeAll(QVariant(path));
    m_recentRecordings.prepend(path);
    while (m_recentRecordings.size() > 5)
        m_recentRecordings.removeLast();
    saveSetting(QStringLiteral("recentRecordings"), m_recentRecordings);
    emit recentRecordingsChanged();
    updateRecentMenu();
}

void RecorderBackend::playCue(const QList<QPair<double, int>> &tones)
{
    if (!m_soundCuesEnabled || tones.isEmpty())
        return;

    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (device.isNull())
        return;

    QAudioFormat format;
    format.setSampleRate(44100);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format))
        format = device.preferredFormat();
    if (format.sampleFormat() != QAudioFormat::Int16
        && format.sampleFormat() != QAudioFormat::Float) {
        QApplication::beep();
        return;
    }

    const QByteArray samples = renderTones(format, tones);
    if (samples.isEmpty())
        return;

    releaseCueSink();

    auto *buffer = new QBuffer(this);
    buffer->setData(samples);
    buffer->open(QIODevice::ReadOnly);
    m_cueBuffer = buffer;

    m_cueSink = new QAudioSink(device, format, this);
    connect(m_cueSink, &QAudioSink::stateChanged, this, [this](QAudio::State state) {
        if (state == QAudio::IdleState)
            releaseCueSink();
    });
    m_cueSink->start(m_cueBuffer);
}

void RecorderBackend::releaseCueSink()
{
    if (m_cueSink) {
        m_cueSink->stop();
        m_cueSink->deleteLater();
        m_cueSink = nullptr;
    }
    if (m_cueBuffer) {
        m_cueBuffer->close();
        m_cueBuffer->deleteLater();
        m_cueBuffer = nullptr;
    }
}

void RecorderBackend::playStartCue()
{
    playCue({{784.0, 80}, {0.0, 30}, {1174.7, 130}});
}

void RecorderBackend::playStopCue()
{
    playCue({{1174.7, 80}, {0.0, 30}, {587.3, 170}});
}

void RecorderBackend::playDiscardCue()
{
    playCue({{587.3, 70}, {0.0, 30}, {392.0, 170}});
}

void RecorderBackend::playCountdownTick(bool last)
{
    if (last)
        playCue({{1046.5, 150}});
    else
        playCue({{659.3, 70}});
}

void RecorderBackend::updateTrimProgress()
{
    if (!m_trimProcess)
        return;
    m_trimProgressBuffer += m_trimProcess->readAllStandardOutput();

    qsizetype newline = -1;
    while ((newline = m_trimProgressBuffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_trimProgressBuffer.left(newline).trimmed();
        m_trimProgressBuffer.remove(0, newline + 1);
        if (!line.startsWith("out_time_us="))
            continue;
        bool ok = false;
        const qint64 microseconds = line.mid(sizeof("out_time_us=") - 1).toLongLong(&ok);
        if (!ok)
            continue;
        const int passProgress = qBound(
            0, static_cast<int>(microseconds / (m_trimDurationMilliseconds * 10)), 100);
        const int passes = qMax<int>(1, m_trimPasses.size());
        const int progress = qMin(99, (m_trimPassIndex * 100 + passProgress) / passes);
        if (progress != m_trimProgress) {
            m_trimProgress = progress;
            emit trimStateChanged();
            updateTray();
        }
    }
}

void RecorderBackend::finishTrim(int exitCode, QProcess::ExitStatus status)
{
    if (!m_trimProcess)
        return;

    const QString processError = QString::fromUtf8(m_trimProcess->readAllStandardError()).trimmed();
    const bool passSucceeded = status == QProcess::NormalExit && exitCode == 0;
    m_trimProcess->deleteLater();
    m_trimProcess = nullptr;

    if (passSucceeded && m_trimPassIndex + 1 < m_trimPasses.size()) {
        ++m_trimPassIndex;
        startTrimPass();
        emit trimStateChanged();
        updateTray();
        return;
    }

    const bool encoded = passSucceeded && QFileInfo(m_trimTemporaryFile).size() > 0;
    bool saved = encoded && QFile::rename(m_trimTemporaryFile, m_trimOutputFile);
    for (int attempt = 0; encoded && !saved && attempt < 5
         && QFileInfo::exists(m_trimOutputFile); ++attempt) {
        const QFileInfo taken(m_trimOutputFile);
        m_trimOutputFile = freeOutputPath(taken.dir(), m_trimOutputStem, taken.suffix());
        saved = QFile::rename(m_trimTemporaryFile, m_trimOutputFile);
    }

    if (saved) {
        m_lastTrimmedOutputFile = m_trimOutputFile;
        saveSetting(QStringLiteral("lastTrimmedOutputFile"), m_lastTrimmedOutputFile);
        m_trimProgress = 100;
        setError({});
        if (m_tray) {
            notifyTray(QStringLiteral("Trimmed copy ready"), m_trimOutputFile);
        }
    } else {
        QFile::remove(m_trimTemporaryFile);
        const QString detail = processError.isEmpty()
            ? QStringLiteral("The video encoder could not export the selected range.")
            : processError.section(QLatin1Char('\n'), -1);
        setError(QStringLiteral("The source is unchanged. Trim export failed: %1").arg(detail));
    }

    m_trimPasses.clear();
    m_trimPassIndex = 0;
    m_trimPassDirectory.reset();
    m_processingTrim = false;
    emit trimStateChanged();
    updateTray();
}

QString RecorderBackend::trimOutputPath(const QString &source,
                                        const QString &format,
                                        bool motionBlur,
                                        int sizeLimitMegabytes) const
{
    const QFileInfo sourceInfo(source);
    const QDir directory = QFileInfo(sourceInfo.absolutePath()).isWritable()
        ? sourceInfo.dir()
        : QDir(m_outputDirectory);
    return freeOutputPath(directory,
                          ExportPresets::outputStem(sourceInfo.completeBaseName(), format,
                                                    motionBlur, sizeLimitMegabytes),
                          ExportPresets::outputSuffix(format));
}

QStringList RecorderBackend::videoEncoderOptions(QString *encoder) const
{
    QProcess info;
    info.start(QStringLiteral("gpu-screen-recorder"), {QStringLiteral("--info")});
    info.waitForFinished(1500);
    const bool nvidia = QString::fromUtf8(info.readAllStandardOutput())
                            .contains(QStringLiteral("vendor|nvidia"));

    if (!nvidia) {
        *encoder = QStringLiteral("libx264");
        return {
            QStringLiteral("-preset"), QStringLiteral("fast"),
            QStringLiteral("-crf"), QStringLiteral("18"),
        };
    }

    if (m_activeCodec.startsWith(QStringLiteral("hevc")))
        *encoder = QStringLiteral("hevc_nvenc");
    else if (m_activeCodec.startsWith(QStringLiteral("av1")))
        *encoder = QStringLiteral("av1_nvenc");
    else
        *encoder = QStringLiteral("h264_nvenc");
    return {
        QStringLiteral("-preset"), QStringLiteral("p5"),
        QStringLiteral("-cq"), QStringLiteral("20"),
        QStringLiteral("-b:v"), QStringLiteral("0"),
    };
}

bool RecorderBackend::micGainSupported() const
{
    return !QStandardPaths::findExecutable(QStringLiteral("pactl")).isEmpty();
}

void RecorderBackend::setMicMonitorEnabled(bool value)
{
    if (value == m_micMonitorEnabled)
        return;
    m_micMonitorEnabled = value;
    emit micMonitorChanged();
    syncMicMonitor();
}

void RecorderBackend::setMicPlaybackEnabled(bool value)
{
    if (value == m_micPlaybackEnabled)
        return;
    m_micPlaybackEnabled = value;
    if (!value && m_micSink) {
        m_micSink->stop();
        m_micSink->deleteLater();
        m_micSink = nullptr;
        m_micSinkStream = nullptr;
    }
    emit micMonitorChanged();
    syncMicMonitor();
}

void RecorderBackend::setMicGain(qreal value)
{
    const qreal clamped = qBound(0.0, value, 1.5);
    if (qFuzzyCompare(clamped + 1.0, m_micGain + 1.0))
        return;
    m_micGain = clamped;
    emit micGainChanged();

    const QString pactl = QStandardPaths::findExecutable(QStringLiteral("pactl"));
    if (pactl.isEmpty())
        return;
    QProcess::startDetached(pactl, {
        QStringLiteral("set-source-volume"),
        pulseSourceName(),
        QStringLiteral("%1%").arg(qRound(clamped * 100.0)),
    });
}

void RecorderBackend::syncMicMonitor()
{
    const bool wanted = m_micMonitorEnabled && m_microphoneEnabled;
    if (wanted && !micMonitorActive())
        startMicMonitor();
    else if (!wanted && micMonitorActive())
        stopMicMonitor();
}

void RecorderBackend::startMicMonitor()
{
    QAudioDevice device = QMediaDevices::defaultAudioInput();
    if (m_inputDevice != QStringLiteral("default_input")) {
        const QList<QAudioDevice> inputs = QMediaDevices::audioInputs();
        for (const QAudioDevice &candidate : inputs) {
            if (QString::fromUtf8(candidate.id()) == m_inputDevice) {
                device = candidate;
                break;
            }
        }
    }
    if (device.isNull())
        return;

    QAudioFormat format;
    format.setSampleRate(48000);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format))
        format = device.preferredFormat();

    m_micFormat = format;
    m_micDeviceName = device.description();
    m_micSource = new QAudioSource(device, format, this);
    m_micSource->setBufferSize(format.bytesForDuration(40000));
    m_micStream = m_micSource->start();
    if (!m_micStream) {
        m_micSource->deleteLater();
        m_micSource = nullptr;
        setError(QStringLiteral("The microphone could not be opened for monitoring."));
        return;
    }
    connect(m_micStream, &QIODevice::readyRead, this, &RecorderBackend::readMicSamples);

    if (!m_micDecayTimer) {
        m_micDecayTimer = new QTimer(this);
        m_micDecayTimer->setInterval(60);
        connect(m_micDecayTimer, &QTimer::timeout, this, &RecorderBackend::decayMicLevel);
    }
    m_micPeakAge.start();
    m_micDecayTimer->start();
    loadMicGain();
    emit micMonitorChanged();
}

void RecorderBackend::stopMicMonitor()
{
    if (m_micDecayTimer)
        m_micDecayTimer->stop();
    if (m_micStream)
        disconnect(m_micStream, nullptr, this, nullptr);
    m_micStream = nullptr;
    if (m_micSource) {
        m_micSource->stop();
        m_micSource->deleteLater();
        m_micSource = nullptr;
    }
    if (m_micSink) {
        m_micSink->stop();
        m_micSink->deleteLater();
        m_micSink = nullptr;
        m_micSinkStream = nullptr;
    }
    m_micLevel = 0;
    m_micPeak = 0;
    emit micLevelChanged();
    emit micMonitorChanged();
}

void RecorderBackend::readMicSamples()
{
    if (!m_micStream)
        return;
    const QByteArray chunk = m_micStream->readAll();
    if (chunk.isEmpty())
        return;

    if (m_micPlaybackEnabled && !m_micSink) {
        m_micSink = new QAudioSink(QMediaDevices::defaultAudioOutput(), m_micFormat, this);
        m_micSinkStream = m_micSink->start();
    }
    if (m_micPlaybackEnabled && m_micSinkStream)
        m_micSinkStream->write(chunk);

    const int bytesPerSample = m_micFormat.bytesPerSample();
    const int channels = m_micFormat.channelCount();
    const int frameSize = bytesPerSample * channels;
    if (frameSize <= 0)
        return;
    const qsizetype frames = chunk.size() / frameSize;
    if (frames <= 0)
        return;

    double energy = 0;
    const char *cursor = chunk.constData();
    for (qsizetype frame = 0; frame < frames; ++frame) {
        float loudest = 0;
        for (int channel = 0; channel < channels; ++channel) {
            const float sample = m_micFormat.normalizedSampleValue(
                cursor + (frame * frameSize) + (channel * bytesPerSample));
            loudest = qMax(loudest, std::fabs(sample));
        }
        energy += static_cast<double>(loudest) * loudest;
    }

    const double rms = std::sqrt(energy / static_cast<double>(frames));
    const double decibels = rms > 0.000001 ? 20.0 * std::log10(rms) : -120.0;
    publishMicLevel(qBound(0.0, (decibels + 60.0) / 60.0, 1.0));
}

void RecorderBackend::publishMicLevel(qreal level)
{
    m_micLevel = level > m_micLevel ? level : (m_micLevel * 0.7) + (level * 0.3);
    if (level >= m_micPeak || m_micPeakAge.elapsed() > 1400) {
        m_micPeak = qMax(level, m_micLevel);
        m_micPeakAge.restart();
    }
    emit micLevelChanged();
}

void RecorderBackend::decayMicLevel()
{
    if (m_micLevel <= 0.001 && m_micPeak <= 0.001)
        return;
    m_micLevel = m_micLevel * 0.82;
    if (m_micPeakAge.elapsed() > 1400)
        m_micPeak = qMax(m_micLevel, m_micPeak * 0.9);
    if (m_micLevel < 0.002)
        m_micLevel = 0;
    if (m_micPeak < 0.002)
        m_micPeak = 0;
    emit micLevelChanged();
}

void RecorderBackend::loadMicGain()
{
    const QString pactl = QStandardPaths::findExecutable(QStringLiteral("pactl"));
    if (pactl.isEmpty())
        return;

    QProcess process;
    process.start(pactl, {QStringLiteral("get-source-volume"), pulseSourceName()});
    if (!process.waitForFinished(1200))
        return;

    static const QRegularExpression percentage(QStringLiteral("(\\d+)%"));
    const QRegularExpressionMatch match = percentage.match(
        QString::fromUtf8(process.readAllStandardOutput()));
    if (!match.hasMatch())
        return;

    const qreal gain = qBound(0.0, match.captured(1).toDouble() / 100.0, 1.5);
    if (qFuzzyCompare(gain + 1.0, m_micGain + 1.0))
        return;
    m_micGain = gain;
    emit micGainChanged();
}

QString RecorderBackend::pulseSourceName() const
{
    if (m_inputDevice.isEmpty() || m_inputDevice == QStringLiteral("default_input"))
        return QStringLiteral("@DEFAULT_SOURCE@");
    return m_inputDevice;
}

QString RecorderBackend::socketPath() const
{
    const QString override = qEnvironmentVariable("REMCORDER_SOCKET");
    if (!override.isEmpty())
        return override;
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty())
        runtime = QDir::tempPath() + QStringLiteral("/remcorder-%1").arg(getuid());
    return QDir(runtime).filePath(QStringLiteral("remcorder/remcorder.sock"));
}

QVariantList RecorderBackend::discover(const QString &argument, bool inputs) const
{
    QProcess process;
    process.start(QStringLiteral("gpu-screen-recorder"), {argument});
    if (!process.waitForFinished(2000))
        return {};

    QVariantList result;
    const QStringList lines = QString::fromUtf8(process.readAllStandardOutput())
                                  .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const qsizetype separator = line.indexOf(QLatin1Char('|'));
        const QString value = separator >= 0 ? line.left(separator).trimmed() : line.trimmed();
        const QString detail = separator >= 0 ? line.mid(separator + 1).trimmed() : QString();
        if (value.isEmpty())
            continue;

        if (argument == QStringLiteral("--list-audio-devices")) {
            const bool isInput = value == QStringLiteral("default_input")
                || (value.contains(QStringLiteral("input")) && !value.endsWith(QStringLiteral(".monitor")));
            const bool isOutput = value == QStringLiteral("default_output") || value.endsWith(QStringLiteral(".monitor"));
            if ((inputs && !isInput) || (!inputs && !isOutput))
                continue;
        }

        QVariantMap item;
        item.insert(QStringLiteral("value"), value);
        item.insert(QStringLiteral("name"), detail.isEmpty() ? value : detail);
        item.insert(QStringLiteral("detail"), argument == QStringLiteral("--list-monitors") ? detail : value);
        result.append(item);
    }
    return result;
}
