#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantList>

namespace ExportPresets {

inline const QString kVideo = QStringLiteral("video");
inline const QString kGif = QStringLiteral("gif");
inline const QString kSizeLimit = QStringLiteral("size");

constexpr int kSizeLimitAudioKbps = 128;
constexpr int kMinimumVideoKbps = 150;
constexpr int kMaximumVideoKbps = 16000;
constexpr double kSizeLimitSafetyMargin = 0.94;
constexpr double kGifBytesPerPixel = 0.04;
constexpr double kMinimumSegmentSeconds = 0.05;
constexpr double kMaximumSegmentSpeed = 8.0;

struct MediaInfo
{
    int width = 0;
    int height = 0;
    int audioStreams = -1;
};

struct Segment
{
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    double speed = 1.0;
    bool removed = false;
};

struct ExportRange
{
    QString source;
    double startSeconds = 0.0;
    double durationSeconds = 0.0;
    QList<Segment> segments;
    double frameRate = 0.0;
    QString zoomFilter;
};

struct SizeLimitPlan
{
    ExportRange range;
    QString prefilter;
    int videoKbps = 0;
    int audioKbps = 0;
    double volume = 1.0;
    QString passLogPrefix;
    QString output;
    int audioStreams = 1;
};

struct VideoPlan
{
    ExportRange range;
    QString prefilter;
    QString encoder;
    QStringList encoderOptions;
    double volume = 1.0;
    int audioStreams = 1;
    QString output;
};

struct GifPlan
{
    ExportRange range;
    QString prefilter;
    int width = 0;
    int fps = 15;
    QString output;
};

/**
 * @name segmentsFromVariant
 * @description Reads editor timeline segments from QML, where each entry is a
 * map with start, end, speed and removed. Speeds are clamped to 1x to 8x and
 * entries without a positive length are skipped.
 *
 * @example
 * const QList<Segment> timeline = segmentsFromVariant(segments);
 */
QList<Segment> segmentsFromVariant(const QVariantList &list);

/**
 * @name keptSegments
 * @description Clips the timeline to the outer trim range, drops removed and
 * near-empty segments and returns what is exported, in source order. An empty
 * timeline keeps the whole range at normal speed.
 *
 * @example
 * const QList<Segment> kept = keptSegments(timeline, 2.0, 40.0);
 */
QList<Segment> keptSegments(const QList<Segment> &timeline, double startSeconds, double endSeconds);

/**
 * @name isPlainSelection
 * @description Tells whether the kept segments are one stretch at normal speed,
 * which exports as a plain trim without a segment filtergraph.
 *
 * @example
 * if (isPlainSelection(kept)) range.segments.clear();
 */
bool isPlainSelection(const QList<Segment> &kept);

/**
 * @name outputSeconds
 * @description Returns the length of the export after removed segments are
 * dropped and sped-up segments are shortened.
 *
 * @example
 * const double seconds = outputSeconds(kept);
 */
double outputSeconds(const QList<Segment> &kept);

/**
 * @name exportRange
 * @description Builds the export range for the kept segments: the outer span
 * that FFmpeg reads, plus the segments themselves when the selection needs a
 * filtergraph to cut or speed up parts of it.
 *
 * @example
 * const ExportRange range = exportRange("in.mp4", kept, 60.0);
 */
ExportRange exportRange(const QString &source, const QList<Segment> &kept, double frameRate);

/**
 * @name atempoChain
 * @description Builds the atempo filters for a speed-up, chaining factors of 2
 * so every step stays inside the range older FFmpeg builds accept.
 *
 * @example
 * atempoChain(8.0); // "atempo=2,atempo=2,atempo=2"
 */
QString atempoChain(double speed);

/**
 * @name segmentFilter
 * @description Builds one filtergraph that trims every kept segment, speeds
 * it up with setpts and atempo, joins the pieces with concat and then runs the
 * video filter over the result. The range's zoom filter runs on the source
 * before it is cut, so zoom timing follows the cuts and speed changes. Video
 * ends in [vout] and each of the given audio streams in [aout0], [aout1] and
 * so on. Segment times are relative to the range start, since FFmpeg seeks
 * there before decoding.
 *
 * @example
 * const QString graph = segmentFilter(range, QStringLiteral("fps=60.000"), 1, 0.5);
 */
QString segmentFilter(const ExportRange &range, const QString &videoFilter, int audioStreams, double volume);

/**
 * @name videoArguments
 * @description Builds the FFmpeg arguments for a normal video export with the
 * given encoder, volume and optional prefilter such as motion blur, cutting and
 * speeding up segments when the range has any. The range's zoom filter runs
 * before the prefilter.
 *
 * @example
 * process.start(ffmpeg, videoArguments(plan));
 */
QStringList videoArguments(const VideoPlan &plan);

/**
 * @name isKnownFormat
 * @description Tells whether a format string is one of the supported exports:
 * video, gif or size.
 *
 * @example
 * if (!isKnownFormat(format)) return;
 */
bool isKnownFormat(const QString &format);

/**
 * @name parseMediaInfo
 * @description Reads the first video stream's dimensions and the number of
 * audio streams from ffprobe JSON output. Unknown values stay 0 for the
 * dimensions and -1 for the audio stream count.
 *
 * @example
 * const MediaInfo info = parseMediaInfo(probe.readAllStandardOutput());
 */
MediaInfo parseMediaInfo(const QByteArray &json);

/**
 * @name sizeLimitAudioKbps
 * @description Returns the combined audio bitrate a size-limited export keeps
 * for every audio stream, 0 when the audio is muted or the source has none, and
 * one stream's worth when the stream count is unknown.
 *
 * @example
 * const int kbps = sizeLimitAudioKbps(true, info.audioStreams);
 */
int sizeLimitAudioKbps(bool keepAudio, int audioStreams);

/**
 * @name sizeLimitVideoKbps
 * @description Returns the video bitrate that keeps a range of the given length
 * under the size limit after the audio bitrate and a safety margin, or 0 when
 * the range is too long to reach a watchable bitrate.
 *
 * @example
 * const int kbps = sizeLimitVideoKbps(30.0, 10, kSizeLimitAudioKbps);
 */
int sizeLimitVideoKbps(double seconds, int limitMegabytes, int audioKbps);

/**
 * @name bitrateEstimateBytes
 * @description Estimates the file size of an encode at a fixed total bitrate.
 *
 * @example
 * const qint64 bytes = bitrateEstimateBytes(30.0, 2300 + 128);
 */
qint64 bitrateEstimateBytes(double seconds, int totalKbps);

/**
 * @name videoEstimateBytes
 * @description Estimates the size of a plain trim by scaling the source size to
 * the selected share of its duration.
 *
 * @example
 * const qint64 bytes = videoEstimateBytes(info.size(), 120.0, 30.0);
 */
qint64 videoEstimateBytes(qint64 sourceBytes, double sourceSeconds, double selectedSeconds);

/**
 * @name gifOutputWidth
 * @description Resolves the GIF width, where 0 or anything wider than the
 * source keeps the source width. With an unknown source width it returns the
 * requested width, which the filter caps at the source width.
 *
 * @example
 * const int width = gifOutputWidth(1920, 720);
 */
int gifOutputWidth(int sourceWidth, int requestedWidth);

/**
 * @name gifEstimateBytes
 * @description Gives a rough GIF size from the output dimensions, frame rate
 * and length, tuned for screen recordings with mostly static content.
 *
 * @example
 * const qint64 bytes = gifEstimateBytes(1920, 1080, 480, 15, 8.0);
 */
qint64 gifEstimateBytes(int sourceWidth, int sourceHeight, int requestedWidth, int fps, double seconds);

/**
 * @name outputStem
 * @description Builds the export file name without extension in the editor's
 * naming style, such as recording-trim, recording-trim-blur or
 * recording-trim-25mb.
 *
 * @example
 * const QString stem = outputStem("recording", kSizeLimit, false, 25);
 */
QString outputStem(const QString &baseName, const QString &format, bool motionBlur, int limitMegabytes);

/**
 * @name outputSuffix
 * @description Returns the file extension for an export format.
 *
 * @example
 * const QString suffix = outputSuffix(kGif);
 */
QString outputSuffix(const QString &format);

/**
 * @name gifFilter
 * @description Builds a single filtergraph that resamples, scales down to at
 * most the given width without upscaling, generates a palette and applies it,
 * after an optional prefilter such as motion blur.
 *
 * @example
 * const QString filter = gifFilter({}, 480, 15);
 */
QString gifFilter(const QString &prefilter, int width, int fps);

/**
 * @name gifArguments
 * @description Builds the FFmpeg arguments for a palette based GIF export that
 * reports progress on stdout.
 *
 * @example
 * process.start(ffmpeg, gifArguments(plan));
 */
QStringList gifArguments(const GifPlan &plan);

/**
 * @name sizeLimitPassArguments
 * @description Builds the FFmpeg arguments for one pass of a two-pass libx264
 * encode. Pass 1 analyses video only and writes nothing; pass 2 writes the
 * output with every audio stream at the plan's per-stream bitrate. Frames are
 * cropped to even dimensions for yuv420p.
 *
 * @example
 * const QStringList first = sizeLimitPassArguments(plan, 1);
 * const QStringList second = sizeLimitPassArguments(plan, 2);
 */
QStringList sizeLimitPassArguments(const SizeLimitPlan &plan, int pass);

}
