#pragma once

#include "DaemonClient.h"
#include "ExportPresets.h"
#include "GlobalShortcuts.h"

#include <QAudioFormat>
#include <QElapsedTimer>
#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QDateTime>
#include <QHash>
#include <QTemporaryDir>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

class QAction;
class QAudioSink;
class QAudioSource;
class QIODevice;
class QMenu;
class RecordingMuter;
class QTimer;

class RecorderBackend final : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool recording READ recording NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY stateChanged)
    Q_PROPERTY(bool serviceAvailable READ serviceAvailable NOTIFY serviceAvailableChanged)
    Q_PROPERTY(bool trayAvailable READ trayAvailable CONSTANT)
    Q_PROPERTY(QString initialTrimPath READ initialTrimPath CONSTANT)
    Q_PROPERTY(bool startHidden READ startHidden CONSTANT)
    Q_PROPERTY(qint64 durationSeconds READ durationSeconds NOTIFY durationChanged)
    Q_PROPERTY(QString outputFile READ outputFile NOTIFY stateChanged)
    Q_PROPERTY(QString lastOutputFile READ lastOutputFile NOTIFY stateChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorChanged)
    Q_PROPERTY(bool processingTrim READ processingTrim NOTIFY trimStateChanged)
    Q_PROPERTY(int trimProgress READ trimProgress NOTIFY trimStateChanged)
    Q_PROPERTY(QString lastTrimmedOutputFile READ lastTrimmedOutputFile NOTIFY trimStateChanged)
    Q_PROPERTY(QVariantList monitors READ monitors NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList outputDevices READ outputDevices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList inputDevices READ inputDevices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList audioApplications READ audioApplications NOTIFY audioApplicationsChanged)
    Q_PROPERTY(bool audioApplicationsLoading READ audioApplicationsLoading NOTIFY audioApplicationsChanged)

    Q_PROPERTY(QString captureSource READ captureSource WRITE setCaptureSource NOTIFY settingsChanged)
    Q_PROPERTY(QString captureRegion READ captureRegion NOTIFY settingsChanged)
    Q_PROPERTY(QString captureRegionLabel READ captureRegionLabel NOTIFY settingsChanged)
    Q_PROPERTY(bool desktopAudioEnabled READ desktopAudioEnabled WRITE setDesktopAudioEnabled NOTIFY settingsChanged)
    Q_PROPERTY(bool microphoneEnabled READ microphoneEnabled WRITE setMicrophoneEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString outputDevice READ outputDevice WRITE setOutputDevice NOTIFY settingsChanged)
    Q_PROPERTY(QString inputDevice READ inputDevice WRITE setInputDevice NOTIFY settingsChanged)
    Q_PROPERTY(QString applicationAudioMode READ applicationAudioMode WRITE setApplicationAudioMode NOTIFY settingsChanged)
    Q_PROPERTY(QString applicationAudioName READ applicationAudioName WRITE setApplicationAudioName NOTIFY settingsChanged)
    Q_PROPERTY(QString qualityPreset READ qualityPreset WRITE setQualityPreset NOTIFY settingsChanged)
    Q_PROPERTY(QString outputDirectory READ outputDirectory WRITE setOutputDirectory NOTIFY settingsChanged)
    Q_PROPERTY(bool captureCursor READ captureCursor WRITE setCaptureCursor NOTIFY settingsChanged)
    Q_PROPERTY(bool soundCuesEnabled READ soundCuesEnabled WRITE setSoundCuesEnabled NOTIFY settingsChanged)
    Q_PROPERTY(bool shortcutsAvailable READ shortcutsAvailable NOTIFY shortcutsChanged)
    Q_PROPERTY(bool shortcutsBound READ shortcutsBound NOTIFY shortcutsChanged)
    Q_PROPERTY(QVariantList shortcutList READ shortcutList NOTIFY shortcutsChanged)
    Q_PROPERTY(bool startAtLogin READ startAtLogin WRITE setStartAtLogin NOTIFY startAtLoginChanged)
    Q_PROPERTY(bool showKeystrokes READ showKeystrokes WRITE setShowKeystrokes NOTIFY settingsChanged)
    Q_PROPERTY(double keystrokeHoldSeconds READ keystrokeHoldSeconds WRITE setKeystrokeHoldSeconds NOTIFY settingsChanged)
    Q_PROPERTY(QString keystrokePlacement READ keystrokePlacement WRITE setKeystrokePlacement NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList keystrokeTokens READ keystrokeTokens NOTIFY keystrokesChanged)
    Q_PROPERTY(bool keystrokesVisible READ keystrokesVisible NOTIFY keystrokesChanged)
    Q_PROPERTY(QString keystrokeError READ keystrokeError NOTIFY keystrokesChanged)
    Q_PROPERTY(bool highlightClicks READ highlightClicks WRITE setHighlightClicks NOTIFY settingsChanged)
    Q_PROPERTY(bool clickHighlightSupported READ clickHighlightSupported CONSTANT)
    Q_PROPERTY(bool webcamEnabled READ webcamEnabled WRITE setWebcamEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString webcamShape READ webcamShape WRITE setWebcamShape NOTIFY settingsChanged)
    Q_PROPERTY(QString webcamCorner READ webcamCorner WRITE setWebcamCorner NOTIFY settingsChanged)
    Q_PROPERTY(QString webcamSize READ webcamSize WRITE setWebcamSize NOTIFY settingsChanged)
    Q_PROPERTY(QString webcamDevice READ webcamDevice WRITE setWebcamDevice NOTIFY settingsChanged)
    Q_PROPERTY(bool webcamMirrored READ webcamMirrored WRITE setWebcamMirrored NOTIFY settingsChanged)
    Q_PROPERTY(int startDelaySeconds READ startDelaySeconds WRITE setStartDelaySeconds NOTIFY settingsChanged)
    Q_PROPERTY(bool countingDown READ countingDown NOTIFY countdownChanged)
    Q_PROPERTY(int countdownRemaining READ countdownRemaining NOTIFY countdownChanged)
    Q_PROPERTY(bool choosingSource READ choosingSource NOTIFY stateChanged)
    Q_PROPERTY(bool awaitingFirstFrame READ awaitingFirstFrame NOTIFY stateChanged)
    Q_PROPERTY(QVariantList recentRecordings READ recentRecordings NOTIFY recentRecordingsChanged)
    Q_PROPERTY(bool copyOnStop READ copyOnStop WRITE setCopyOnStop NOTIFY settingsChanged)
    Q_PROPERTY(QStringList mutingRecordings READ mutingRecordings NOTIFY muteStateChanged)
    Q_PROPERTY(QVariantMap audioTracks READ audioTracks NOTIFY audioTracksChanged)
    Q_PROPERTY(bool replayArmed READ replayArmed NOTIFY stateChanged)
    Q_PROPERTY(bool replaySaving READ replaySaving NOTIFY stateChanged)
    Q_PROPERTY(int replaySeconds READ replaySeconds WRITE setReplaySeconds NOTIFY settingsChanged)

    Q_PROPERTY(bool micMonitorEnabled READ micMonitorEnabled WRITE setMicMonitorEnabled NOTIFY micMonitorChanged)
    Q_PROPERTY(bool micMonitorActive READ micMonitorActive NOTIFY micMonitorChanged)
    Q_PROPERTY(bool micPlaybackEnabled READ micPlaybackEnabled WRITE setMicPlaybackEnabled NOTIFY micMonitorChanged)
    Q_PROPERTY(QString micDeviceName READ micDeviceName NOTIFY micMonitorChanged)
    Q_PROPERTY(qreal micLevel READ micLevel NOTIFY micLevelChanged)
    Q_PROPERTY(qreal micPeak READ micPeak NOTIFY micLevelChanged)
    Q_PROPERTY(qreal micGain READ micGain WRITE setMicGain NOTIFY micGainChanged)
    Q_PROPERTY(bool micGainSupported READ micGainSupported CONSTANT)

public:
    explicit RecorderBackend(QObject *parent = nullptr);
    ~RecorderBackend() override;

    bool recording() const { return m_recording; }
    bool paused() const { return m_paused; }
    bool serviceAvailable() const { return m_serviceAvailable; }
    bool trayAvailable() const;
    QString initialTrimPath() const { return m_initialTrimPath; }
    bool startHidden() const { return m_startHidden; }
    qint64 durationSeconds() const { return m_durationSeconds; }
    QString outputFile() const { return m_outputFile; }
    QString lastOutputFile() const { return m_lastOutputFile; }
    QString errorMessage() const { return m_errorMessage; }
    bool processingTrim() const { return m_processingTrim; }
    int trimProgress() const { return m_trimProgress; }
    QString lastTrimmedOutputFile() const { return m_lastTrimmedOutputFile; }
    QVariantList monitors() const { return m_monitors; }
    QVariantList outputDevices() const { return m_outputDevices; }
    QVariantList inputDevices() const { return m_inputDevices; }
    QVariantList audioApplications() const;
    bool audioApplicationsLoading() const { return m_audioApplicationsProcess != nullptr; }

    QString captureSource() const { return m_captureSource; }
    QString captureRegion() const { return m_captureRegion; }
    QString captureRegionLabel() const;
    bool desktopAudioEnabled() const { return m_desktopAudioEnabled; }
    bool microphoneEnabled() const { return m_microphoneEnabled; }
    QString outputDevice() const { return m_outputDevice; }
    QString inputDevice() const { return m_inputDevice; }
    QString applicationAudioMode() const { return m_applicationAudioMode; }
    QString applicationAudioName() const { return m_applicationAudioName; }
    QString qualityPreset() const { return m_qualityPreset; }
    QString outputDirectory() const { return m_outputDirectory; }
    bool captureCursor() const { return m_captureCursor; }
    bool soundCuesEnabled() const { return m_soundCuesEnabled; }
    bool shortcutsAvailable() const { return m_shortcuts->available(); }
    bool shortcutsBound() const { return m_shortcuts->bound(); }
    QVariantList shortcutList() const { return m_shortcuts->shortcuts(); }
    bool startAtLogin() const;
    void setStartAtLogin(bool value);
    bool showKeystrokes() const { return m_showKeystrokes; }
    QVariantList keystrokeTokens() const { return m_keystrokeTokens; }
    bool keystrokesVisible() const { return m_keystrokesVisible; }
    QString keystrokeError() const { return m_keystrokeError; }
    void setShowKeystrokes(bool value);
    double keystrokeHoldSeconds() const { return m_keystrokeHoldSeconds; }
    void setKeystrokeHoldSeconds(double value);
    QString keystrokePlacement() const { return m_keystrokePlacement; }
    void setKeystrokePlacement(const QString &value);
    bool highlightClicks() const { return m_highlightClicks; }
    void setHighlightClicks(bool value);
    bool clickHighlightSupported() const;
    bool webcamEnabled() const { return m_webcamEnabled; }
    void setWebcamEnabled(bool value);
    QString webcamShape() const { return m_webcamShape; }
    void setWebcamShape(const QString &value);
    QString webcamCorner() const { return m_webcamCorner; }
    void setWebcamCorner(const QString &value);
    QString webcamSize() const { return m_webcamSize; }
    void setWebcamSize(const QString &value);
    QString webcamDevice() const { return m_webcamDevice; }
    void setWebcamDevice(const QString &value);
    bool webcamMirrored() const { return m_webcamMirrored; }
    void setWebcamMirrored(bool value);
    int startDelaySeconds() const { return m_startDelaySeconds; }
    bool countingDown() const { return m_countdownRemaining > 0; }
    int countdownRemaining() const { return m_countdownRemaining; }
    bool choosingSource() const { return m_choosingSource; }
    bool awaitingFirstFrame() const { return m_awaitingFirstFrame; }
    QVariantList recentRecordings() const { return m_recentRecordings; }
    bool copyOnStop() const { return m_copyOnStop; }
    void setCopyOnStop(bool value);
    QStringList mutingRecordings() const;
    QVariantMap audioTracks() const { return m_audioTracks; }
    bool replayArmed() const { return m_replayArmed; }
    bool replaySaving() const { return m_replaySaving; }
    int replaySeconds() const { return m_replaySeconds; }
    void setReplaySeconds(int value);

    bool micMonitorEnabled() const { return m_micMonitorEnabled; }
    bool micMonitorActive() const { return m_micSource != nullptr; }
    bool micPlaybackEnabled() const { return m_micPlaybackEnabled; }
    QString micDeviceName() const { return m_micDeviceName; }
    qreal micLevel() const { return m_micLevel; }
    qreal micPeak() const { return m_micPeak; }
    qreal micGain() const { return m_micGain; }
    bool micGainSupported() const;

    void setCaptureSource(const QString &value);
    void setDesktopAudioEnabled(bool value);
    void setMicrophoneEnabled(bool value);
    void setOutputDevice(const QString &value);
    void setInputDevice(const QString &value);
    void setApplicationAudioMode(const QString &value);
    void setApplicationAudioName(const QString &value);
    void setQualityPreset(const QString &value);
    void setOutputDirectory(const QString &value);
    void setCaptureCursor(bool value);
    void setSoundCuesEnabled(bool value);
    void setStartDelaySeconds(int value);
    void setMicMonitorEnabled(bool value);
    void setMicPlaybackEnabled(bool value);
    void setMicGain(qreal value);

    Q_INVOKABLE void setCaptureRegionFromRect(qreal x,
                                             qreal y,
                                             qreal width,
                                             qreal height,
                                             qreal devicePixelRatio);
    Q_INVOKABLE void clearCaptureRegion();
    Q_INVOKABLE void startRecording();
    Q_INVOKABLE void cancelCountdown();
    Q_INVOKABLE void stopRecording();
    Q_INVOKABLE void discardRecording();
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void setReplayArmed(bool armed);
    Q_INVOKABLE void saveReplay();
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void refreshAudioApplications();
    Q_INVOKABLE void startService();
    Q_INVOKABLE void setUpShortcuts();
    Q_INVOKABLE void turnOffShortcuts();
    Q_INVOKABLE void chooseOutputDirectory();
    Q_INVOKABLE void openOutputDirectory();
    Q_INVOKABLE void openLastRecording();
    Q_INVOKABLE QString chooseVideoToTrim();
    Q_INVOKABLE QString videoPathFromUrl(const QUrl &url) const;
    Q_INVOKABLE QUrl fileUrl(const QString &path) const;
    Q_INVOKABLE void exportTrim(const QString &source,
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
                                const QVariantList &zoomKeyframes);
    Q_INVOKABLE QVariantMap exportEstimate(const QString &source,
                                           double sourceSeconds,
                                           double startSeconds,
                                           double endSeconds,
                                           const QVariantList &segments,
                                           const QString &format,
                                           int gifWidth,
                                           int gifFps,
                                           int sizeLimitMegabytes,
                                           bool keepAudio,
                                           const QVariantMap &media) const;
    Q_INVOKABLE QVariantMap autoZoomData(const QString &path);
    Q_INVOKABLE QVariantList normalizeZoomKeyframes(const QVariantList &keyframes, int width, int height) const;
    Q_INVOKABLE QVariantMap zoomWindow(const QVariantList &keyframes, double seconds, int width, int height) const;
    Q_INVOKABLE void probeMedia(const QString &path);
    Q_INVOKABLE void loadWaveform(const QString &path);
    Q_INVOKABLE void cancelWaveform();
    Q_INVOKABLE void renderBlurPreview(const QString &source,
                                       double startSeconds,
                                       const QString &strength);
    Q_INVOKABLE void cancelBlurPreview();
    Q_INVOKABLE void openLastTrimmedRecording();
    Q_INVOKABLE QString formatDuration(qint64 seconds) const;
    Q_INVOKABLE void copyRecording(const QString &path);
    Q_INVOKABLE void copyLastRecording();
    Q_INVOKABLE void probeAudio(const QString &path);
    Q_INVOKABLE void muteRecording(const QString &path);
    Q_INVOKABLE void openRecentRecording(const QString &path);
    Q_INVOKABLE void revealRecording(const QString &path);
    Q_INVOKABLE void revealLastRecording();
    Q_INVOKABLE QString renameLastRecording(const QString &name);
    Q_INVOKABLE QVariantMap recordingInfo(const QString &path) const;
    Q_INVOKABLE QString formatBytes(qint64 bytes) const;

signals:
    void stateChanged();
    void durationChanged();
    void renameFinished(const QString &error);
    void serviceAvailableChanged();
    void devicesChanged();
    void audioApplicationsChanged();
    void settingsChanged();
    void shortcutsChanged();
    void startAtLoginChanged();
    void errorChanged();
    void trimStateChanged();
    void waveformReady(const QString &path, const QVariantList &peaks);
    void mediaInfoReady(const QString &path, const QVariantMap &info);
    void blurPreviewReady(const QString &blurredPath, const QString &splitPath);
    void blurPreviewFailed(const QString &message);
    void micMonitorChanged();
    void micLevelChanged();
    void micGainChanged();
    void recentRecordingsChanged();
    void countdownChanged();
    void keystrokesChanged();
    void requestShow();
    void recordingSaved(const QString &path);
    void recordingCopied(const QString &path);
    void muteStateChanged();
    void audioTracksChanged();
    void muteFinished(const QString &path, const QString &error);

private:
    void triggerShortcut(const QString &id);
    QString autostartPath() const;
    void sendCommand(const QJsonObject &payload,
                     int timeoutMilliseconds,
                     DaemonClient::Callback done = {});
    void applyState(const QJsonObject &state);
    void tickClock();
    void setError(const QString &message);
    void setServiceAvailable(bool available);
    void loadSettings();
    void saveSetting(const QString &key, const QVariant &value);
    void setupTray();
    void updateTray();
    void updateRecentMenu();
    void notifyTray(const QString &title, const QString &path);
    void rememberRecentRecording(const QString &path);
    QJsonObject recordingOptions() const;
    void scheduleProfilePush();
    void pushProfile();
    void beginRecording();
    void syncCountdown(qint64 remainingMilliseconds);
    void updateCountdown();
    bool prepareCaptureSelection();
    void abandonCaptureSelection();
    void playCue(const QList<QPair<double, int>> &tones);
    void releaseCueSink();
    void playStartCue();
    void playStopCue();
    void playDiscardCue();
    void playCountdownTick(bool last);
    void updateTrimProgress();
    void finishTrim(int exitCode, QProcess::ExitStatus status);
    void readWaveformSamples();
    void finishWaveform(int exitCode, QProcess::ExitStatus status);
    void finishBlurPreview(int exitCode, QProcess::ExitStatus status);
    void startTrimPass();
    ExportPresets::MediaInfo mediaInfo(const QString &path);
    QString trimOutputPath(const QString &source,
                           const QString &format,
                           bool motionBlur,
                           int sizeLimitMegabytes) const;
    QStringList videoEncoderOptions(QString *encoder) const;
    QString socketPath() const;
    void syncKeystrokes();
    void syncClickHighlight();
    bool clickEffectArmed() const;
    void armClickEffect(bool armed);
    void seedClickEffectDefaults() const;
    void pushKeystrokeOptions();
    void applyKeystrokes(const QJsonObject &snapshot);
    void processKeystrokes();
    void clearKeystrokes();
    QVariantList discover(const QString &argument, bool inputs) const;
    void syncMicMonitor();
    void startMicMonitor();
    void stopMicMonitor();
    void readMicSamples();
    void decayMicLevel();
    void publishMicLevel(qreal level);
    void loadMicGain();
    QString pulseSourceName() const;

    bool m_recording = false;
    bool m_paused = false;
    bool m_serviceAvailable = false;
    qint64 m_durationSeconds = 0;
    QString m_outputFile;
    QString m_lastOutputFile;
    QString m_errorMessage;
    QString m_initialTrimPath;
    bool m_startHidden = false;
    bool m_processingTrim = false;
    int m_trimProgress = 0;
    QString m_lastTrimmedOutputFile;
    QString m_trimOutputFile;
    QString m_trimTemporaryFile;
    qint64 m_trimDurationMilliseconds = 0;
    QByteArray m_trimProgressBuffer;
    QString m_trimFfmpeg;
    QList<QStringList> m_trimPasses;
    int m_trimPassIndex = 0;
    std::unique_ptr<QTemporaryDir> m_trimPassDirectory;
    QString m_trimOutputStem;
    struct CachedMediaInfo
    {
        qint64 size = 0;
        QDateTime modified;
        ExportPresets::MediaInfo info;
    };
    QHash<QString, CachedMediaInfo> m_mediaInfoCache;
    QProcess *m_mediaProbeProcess = nullptr;
    QVariantList m_monitors;
    QVariantList m_outputDevices;
    QVariantList m_inputDevices;
    QStringList m_audioApplications;
    QProcess *m_audioApplicationsProcess = nullptr;

    QString m_captureSource = QStringLiteral("screen");
    QString m_captureRegion;
    bool m_desktopAudioEnabled = true;
    bool m_microphoneEnabled = false;
    QString m_outputDevice = QStringLiteral("default_output");
    QString m_inputDevice = QStringLiteral("default_input");
    QString m_applicationAudioMode = QStringLiteral("all");
    QString m_applicationAudioName;
    QString m_qualityPreset = QStringLiteral("balanced");
    QString m_outputDirectory;
    bool m_captureCursor = true;
    QString m_activeCodec = QStringLiteral("h264");
    bool m_soundCuesEnabled = true;
    bool m_showKeystrokes = false;
    double m_keystrokeHoldSeconds = 2.5;
    QString m_keystrokePlacement = QStringLiteral("pill");
    qint64 m_keystrokeCutoffId = 0;
    QVariantList m_keystrokeTokens;
    bool m_keystrokesVisible = false;
    QString m_keystrokeError;
    QJsonObject m_keystrokeSnapshot;
    QJsonObject m_keystrokeProcessed;
    qint64 m_keystrokeUpdatedMs = 0;
    int m_keystrokeHoldMs = 2500;
    QTimer *m_keystrokeFadeTimer = nullptr;
    bool m_highlightClicks = false;
    bool m_clickEffectLoadedHere = false;
    bool m_clickHighlightActive = false;
    bool m_webcamEnabled = false;
    QString m_webcamShape = QStringLiteral("circle");
    QString m_webcamCorner = QStringLiteral("bottomRight");
    QString m_webcamSize = QStringLiteral("medium");
    QString m_webcamDevice;
    bool m_webcamMirrored = true;
    int m_startDelaySeconds = 0;
    int m_countdownRemaining = 0;
    QTimer *m_countdownTimer = nullptr;
    qint64 m_countdownEndsAt = 0;
    bool m_choosingSource = false;
    bool m_selectionReady = false;
    bool m_awaitingFirstFrame = false;
    bool m_startAfterSelection = false;
    QVariantList m_recentRecordings;
    bool m_copyOnStop = false;
    QVariantMap m_audioTracks;
    RecordingMuter *m_muter = nullptr;
    QString m_renamingRecording;
    bool m_replayArmed = false;
    bool m_replaySaving = false;
    int m_replaySeconds = 30;
    int m_replaySaves = -1;
    bool m_replayRestartPending = false;
    QString m_lastNotificationPath;

    DaemonClient *m_daemon = nullptr;
    GlobalShortcuts *m_shortcuts = nullptr;
    bool m_serviceStartRequested = false;
    bool m_profilePushInFlight = false;
    QString m_daemonError;
    QTimer *m_errorTimer = nullptr;
    QTimer *m_clockTimer = nullptr;
    QElapsedTimer m_elapsedClock;
    qint64 m_elapsedBaseMs = 0;

    bool m_micMonitorEnabled = false;
    bool m_micPlaybackEnabled = false;
    qreal m_micLevel = 0;
    qreal m_micPeak = 0;
    qreal m_micGain = 1.0;
    QString m_micDeviceName;
    QAudioFormat m_micFormat;
    QAudioSource *m_micSource = nullptr;
    QIODevice *m_micStream = nullptr;
    QAudioSink *m_micSink = nullptr;
    QIODevice *m_micSinkStream = nullptr;
    QTimer *m_micDecayTimer = nullptr;
    QAudioSink *m_cueSink = nullptr;
    QIODevice *m_cueBuffer = nullptr;
    QElapsedTimer m_micPeakAge;

    QTimer *m_profileTimer = nullptr;
    QJsonObject m_pushedProfile;
    QSystemTrayIcon *m_tray = nullptr;
    QMenu *m_trayMenu = nullptr;
    QAction *m_showAction = nullptr;
    QAction *m_recordAction = nullptr;
    QAction *m_pauseAction = nullptr;
    QAction *m_stopAction = nullptr;
    QAction *m_discardAction = nullptr;
    QAction *m_keystrokesAction = nullptr;
    QAction *m_replayAction = nullptr;
    QAction *m_saveReplayAction = nullptr;
    QMenu *m_replayLengthMenu = nullptr;
    bool m_trayShowsReplay = false;
    QAction *m_openAction = nullptr;
    QAction *m_revealAction = nullptr;
    QAction *m_openTrimAction = nullptr;
    QAction *m_copyPathAction = nullptr;
    QMenu *m_recentMenu = nullptr;
    QAction *m_quitAction = nullptr;
    QProcess *m_trimProcess = nullptr;
    QProcess *m_waveformProcess = nullptr;
    QString m_waveformSource;
    QByteArray m_waveformRemainder;
    QList<float> m_waveformBlocks;
    float m_waveformBlockPeak = 0.0f;
    int m_waveformBlockFill = 0;
    QProcess *m_blurPreviewProcess = nullptr;
    QString m_blurPreviewBlurred;
    QString m_blurPreviewSplit;
    int m_blurPreviewRevision = 0;
};
